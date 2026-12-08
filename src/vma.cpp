#include "vma.hpp"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

#include "md5.hpp"

#include <zlib.h>
#include <zstd.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vma {

namespace {

constexpr size_t kIoBuffer = 8u << 20;  // 8 MiB read and write buffers

// Native file reader without buffering; Source does the buffering.
class RawFile {
public:
    ~RawFile() { close(); }
    bool open(const fs::path& p) {
#ifdef _WIN32
        h_ = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        return h_ != INVALID_HANDLE_VALUE;
#else
        fd_ = ::open(p.c_str(), O_RDONLY);
        return fd_ >= 0;
#endif
    }
    void close() {
#ifdef _WIN32
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
#else
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
#endif
    }
    // Returns bytes read, 0 at end of file, SIZE_MAX on error.
    size_t readSome(uint8_t* dst, size_t n) {
#ifdef _WIN32
        DWORD got = 0;
        DWORD want = static_cast<DWORD>(std::min<size_t>(n, 64u << 20));
        if (!ReadFile(h_, dst, want, &got, nullptr)) return SIZE_MAX;
        return got;
#else
        ssize_t got = ::read(fd_, dst, n);
        return got < 0 ? SIZE_MAX : size_t(got);
#endif
    }

private:
#ifdef _WIN32
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

// Sequential reader for a backup: plain .vma, .vma.zst or .vma.gz. The
// compressed forms are decompressed on the fly, so no temporary .vma is
// needed. Everything downstream only ever reads forward.
class Source {
public:
    enum class Kind { Raw, Zstd, Gzip };

    ~Source() {
        if (zstd_) ZSTD_freeDStream(zstd_);
        if (gzipInit_) inflateEnd(&gz_);
    }

    bool open(const fs::path& p, std::string& err) {
        std::error_code ec;
        fileSize_ = fs::file_size(p, ec);
        if (ec || !file_.open(p)) {
            err = "Cannot open " + pathToUtf8(p) + (ec ? ": " + ec.message() : ".");
            return false;
        }
        in_.resize(kIoBuffer);
        if (!fill()) {
            err = "Cannot read " + pathToUtf8(p) + ".";
            return false;
        }
        const uint8_t* m = in_.data();
        if (inLen_ >= 4 && m[0] == 0x28 && m[1] == 0xB5 && m[2] == 0x2F && m[3] == 0xFD) {
            kind_ = Kind::Zstd;
            zstd_ = ZSTD_createDStream();
            if (!zstd_ || ZSTD_isError(ZSTD_initDStream(zstd_))) {
                err = "Cannot start the zstd decoder.";
                return false;
            }
        } else if (inLen_ >= 2 && m[0] == 0x1F && m[1] == 0x8B) {
            kind_ = Kind::Gzip;
            std::memset(&gz_, 0, sizeof gz_);
            if (inflateInit2(&gz_, 15 + 32) != Z_OK) {  // gzip header, multi member handled below
                err = "Cannot start the gzip decoder.";
                return false;
            }
            gzipInit_ = true;
        } else if (inLen_ >= 4 && m[0] == 0x89 && m[1] == 'L' && m[2] == 'Z' && m[3] == 'O') {
            err = "LZO compressed backups (.vma.lzo) are not supported. Decompress first: lzop -d backup.vma.lzo";
            return false;
        }
        return true;
    }

    Kind kind() const { return kind_; }
    const char* kindName() const { return kind_ == Kind::Zstd ? "zstd" : kind_ == Kind::Gzip ? "gzip" : ""; }
    uint64_t fileSize() const { return fileSize_; }
    // Bytes of the backup file consumed so far (compressed bytes for .zst and .gz).
    uint64_t consumed() const { return fileRead_ - (inLen_ - inPos_); }
    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }

    // Reads up to n bytes of VMA data. Returns fewer only at the end of the
    // stream or on error (check failed()).
    size_t read(void* dst, size_t n) {
        if (failed()) return 0;
        switch (kind_) {
            case Kind::Raw: return readRaw(static_cast<uint8_t*>(dst), n);
            case Kind::Zstd: return readZstd(static_cast<uint8_t*>(dst), n);
            case Kind::Gzip: return readGzip(static_cast<uint8_t*>(dst), n);
        }
        return 0;
    }

private:
    // Refills the input buffer once it is used up. False on read error.
    bool fill() {
        if (inPos_ < inLen_ || eof_) return true;
        size_t got = file_.readSome(in_.data(), in_.size());
        if (got == SIZE_MAX) {
            error_ = "Read error in the backup file.";
            return false;
        }
        inPos_ = 0;
        inLen_ = got;
        fileRead_ += got;
        if (got == 0) eof_ = true;
        return true;
    }

    size_t readRaw(uint8_t* out, size_t n) {
        size_t done = 0;
        while (done < n) {
            if (inPos_ == inLen_) {
                if (eof_) break;
                if (n - done >= in_.size()) {  // big request: read straight into the caller's buffer
                    size_t got = file_.readSome(out + done, n - done);
                    if (got == SIZE_MAX) {
                        error_ = "Read error in the backup file.";
                        break;
                    }
                    if (got == 0) {
                        eof_ = true;
                        break;
                    }
                    fileRead_ += got;
                    done += got;
                    continue;
                }
                if (!fill() || eof_) break;
            }
            size_t take = std::min(n - done, inLen_ - inPos_);
            std::memcpy(out + done, in_.data() + inPos_, take);
            inPos_ += take;
            done += take;
        }
        return done;
    }

    size_t readZstd(uint8_t* out, size_t n) {
        ZSTD_outBuffer ob{out, n, 0};
        while (ob.pos < ob.size) {
            if (!fill()) break;
            ZSTD_inBuffer ib{in_.data(), inLen_, inPos_};
            size_t before = ob.pos;
            size_t r = ZSTD_decompressStream(zstd_, &ob, &ib);
            inPos_ = ib.pos;
            if (ZSTD_isError(r)) {
                error_ = std::string("zstd data is damaged: ") + ZSTD_getErrorName(r);
                break;
            }
            // At end of file with nothing more coming out: the stream is done
            // (or cut short, which the caller sees as a short read).
            if (eof_ && inPos_ == inLen_ && ob.pos == before) break;
        }
        return ob.pos;
    }

    size_t readGzip(uint8_t* out, size_t n) {
        gz_.next_out = out;
        gz_.avail_out = static_cast<uInt>(n);
        while (gz_.avail_out) {
            if (!fill()) break;
            if (eof_ && inPos_ == inLen_ && gzipDone_) break;
            gz_.next_in = in_.data() + inPos_;
            gz_.avail_in = static_cast<uInt>(inLen_ - inPos_);
            uInt outBefore = gz_.avail_out;
            int r = inflate(&gz_, Z_NO_FLUSH);
            inPos_ = inLen_ - gz_.avail_in;
            if (r == Z_STREAM_END) {
                gzipDone_ = true;
                inflateReset(&gz_);  // pigz and concatenated files have several members
                continue;
            }
            if (r == Z_OK) {
                gzipDone_ = false;
                continue;
            }
            if (r == Z_BUF_ERROR && eof_ && inPos_ == inLen_ && gz_.avail_out == outBefore) break;
            if (r == Z_BUF_ERROR) continue;
            error_ = std::string("gzip data is damaged") + (gz_.msg ? std::string(": ") + gz_.msg : "");
            break;
        }
        return n - gz_.avail_out;
    }

    RawFile file_;
    Kind kind_ = Kind::Raw;
    uint64_t fileSize_ = 0, fileRead_ = 0;
    std::vector<uint8_t> in_;
    size_t inPos_ = 0, inLen_ = 0;
    bool eof_ = false;
    std::string error_;
    ZSTD_DStream* zstd_ = nullptr;
    z_stream gz_{};
    bool gzipInit_ = false, gzipDone_ = false;
};

// Unbuffered native writer; DeviceOut does the buffering.
class OutFile {
public:
    ~OutFile() { close(); }
    // Creates the file. If the file system supports sparse files, the file is
    // marked sparse and sized to its final length so data can be written at
    // any offset without the file system zero filling everything before it.
    bool open(const fs::path& p, uint64_t size, bool& sparse) {
        sparse = false;
#ifdef _WIN32
        h_ = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                         nullptr);
        if (h_ == INVALID_HANDLE_VALUE) return false;
        DWORD bytes = 0;
        if (DeviceIoControl(h_, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytes, nullptr)) {
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(size);
            if (SetFilePointerEx(h_, li, nullptr, FILE_BEGIN) && SetEndOfFile(h_)) {
                sparse = true;
                pos_ = size;
            }
        }
        return true;
#else
        fd_ = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd_ < 0) return false;
#ifdef VMAX_NO_SPARSE  // test switch: exercise the non-sparse path
        (void)size;
#else
        sparse = ::ftruncate(fd_, static_cast<off_t>(size)) == 0;
#endif
        return true;
#endif
    }
    bool writeAt(uint64_t off, const uint8_t* p, size_t n) {
#ifdef _WIN32
        if (off != pos_) {
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(off);
            if (!SetFilePointerEx(h_, li, nullptr, FILE_BEGIN)) return false;
        }
        while (n) {
            DWORD put = 0, want = static_cast<DWORD>(std::min<size_t>(n, 64u << 20));
            if (!WriteFile(h_, p, want, &put, nullptr) || put == 0) return false;
            p += put;
            n -= put;
            off += put;
        }
#else
        while (n) {
            ssize_t put = ::pwrite(fd_, p, n, static_cast<off_t>(off));
            if (put <= 0) return false;
            p += put;
            n -= size_t(put);
            off += uint64_t(put);
        }
#endif
        pos_ = off;
        return true;
    }
    bool close() {
        bool ok = true;
#ifdef _WIN32
        if (h_ != INVALID_HANDLE_VALUE) ok = CloseHandle(h_) != 0;
        h_ = INVALID_HANDLE_VALUE;
#else
        if (fd_ >= 0) ok = ::close(fd_) == 0;
        fd_ = -1;
#endif
        return ok;
    }

private:
#ifdef _WIN32
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
    uint64_t pos_ = 0;
};

uint16_t be16(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
uint64_t be64(const uint8_t* p) { return (uint64_t(be32(p)) << 32) | be32(p + 4); }

bool readExact(Source& in, void* buf, size_t n) { return in.read(buf, n) == n; }

std::string cString(const std::string& s) {
    size_t z = s.find('\0');
    return z == std::string::npos ? s : s.substr(0, z);
}

std::string lower(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

// Names inside a VMA come from an untrusted file. Keep them to a safe
// character set so they can never escape the destination folder or hit a
// reserved Windows device name.
std::string sanitize(const std::string& raw, const std::string& fallback) {
    std::string s;
    for (unsigned char c : raw) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                  c == '-' || c == '_' || c == '+';
        s += ok ? char(c) : '_';
    }
    size_t i = 0;
    while (i < s.size() && s[i] == '.') ++i;
    s = s.substr(i);
    while (!s.empty() && s.back() == '.') s.pop_back();
    if (s.empty()) s = fallback;
    if (s.size() > 120) s.resize(120);
    std::string stem = lower(s.substr(0, s.find('.')));
    static const char* reserved[] = {"con",  "prn",  "aux",  "nul",  "com1", "com2", "com3", "com4",
                                     "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3",
                                     "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
    for (const char* r : reserved)
        if (stem == r) return "_" + s;
    return s;
}

std::string uniqueName(std::string name, std::set<std::string>& used) {
    if (used.insert(lower(name)).second) return name;
    size_t dot = name.rfind('.');
    std::string base = dot == std::string::npos ? name : name.substr(0, dot);
    std::string ext = dot == std::string::npos ? "" : name.substr(dot);
    for (int n = 2;; ++n) {
        std::string candidate = base + "-" + std::to_string(n) + ext;
        if (used.insert(lower(candidate)).second) return candidate;
    }
}

bool getBlob(const std::vector<uint8_t>& h, const Header& hd, uint32_t off, std::string& out) {
    // Offset 0 is reserved and means "no blob". The blob size is a little
    // endian 16 bit value followed by the data.
    if (off == 0) return false;
    uint64_t start = uint64_t(hd.blobBufferOffset) + off;
    uint64_t end = uint64_t(hd.blobBufferOffset) + hd.blobBufferSize;
    if (start + 2 > end) return false;
    uint32_t size = uint32_t(h[start]) | (uint32_t(h[start + 1]) << 8);
    if (start + 2 + size > end) return false;
    out.assign(reinterpret_cast<const char*>(&h[start + 2]), size);
    return true;
}

std::string hexOffset(uint64_t v) {
    char b[32];
    std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
    return b;
}

// Reads the header from the start of the stream and leaves the stream at
// the first extent.
bool readHeaderStream(Source& in, bool verifyMd5, Header& hd, std::string& err) {
    hd = Header{};
    hd.fileSize = in.fileSize();
    hd.compression = in.kindName();
    const bool raw = in.kind() == Source::Kind::Raw;
    if (raw && hd.fileSize < kHeaderFixedSize) {
        err = "File is too small to be a VMA backup (" + std::to_string(hd.fileSize) + " bytes).";
        return false;
    }
    std::vector<uint8_t> h(kHeaderFixedSize);
    if (!readExact(in, h.data(), h.size())) {
        err = in.failed() ? in.error() : "Could not read the VMA header.";
        return false;
    }

    if (std::memcmp(h.data(), "VMA\0", 4) != 0) {
        err = "Not a VMA file (bad magic).";
        return false;
    }
    uint32_t version = be32(&h[4]);
    if (version != 1) {
        err = "Unsupported VMA version " + std::to_string(version) + ".";
        return false;
    }

    std::copy(h.begin() + 8, h.begin() + 24, hd.uuid.begin());
    hd.ctime = static_cast<int64_t>(be64(&h[24]));
    hd.blobBufferOffset = be32(&h[48]);
    hd.blobBufferSize = be32(&h[52]);
    hd.headerSize = be32(&h[56]);

    if (hd.headerSize < kHeaderFixedSize || hd.headerSize > 64u * 1024 * 1024 ||
        (raw && hd.headerSize > hd.fileSize)) {
        err = "Invalid header size " + std::to_string(hd.headerSize) + ".";
        return false;
    }
    if (uint64_t(hd.blobBufferOffset) + hd.blobBufferSize > hd.headerSize) {
        err = "Blob buffer lies outside the header.";
        return false;
    }

    h.resize(hd.headerSize);
    if (!readExact(in, h.data() + kHeaderFixedSize, hd.headerSize - kHeaderFixedSize)) {
        err = in.failed() ? in.error() : "Could not read the full VMA header.";
        return false;
    }

    if (verifyMd5) {
        std::vector<uint8_t> copy = h;
        std::fill(copy.begin() + 32, copy.begin() + 48, uint8_t(0));
        Md5 md5;
        md5.update(copy.data(), copy.size());
        auto d = md5.digest();
        hd.md5 = std::memcmp(d.data(), &h[32], 16) == 0 ? Md5State::Ok : Md5State::Mismatch;
    }

    std::set<std::string> used;

    for (int i = 0; i < 256; ++i) {
        uint32_t nameOff = be32(&h[2044 + i * 4]);
        uint32_t dataOff = be32(&h[3068 + i * 4]);
        if (nameOff == 0) continue;
        Config c;
        c.index = i;
        std::string raw;
        if (!getBlob(h, hd, nameOff, raw) || !getBlob(h, hd, dataOff, c.data)) {
            err = "Config entry " + std::to_string(i) + " points outside the blob buffer.";
            return false;
        }
        c.name = cString(raw);
        c.fileName = uniqueName(sanitize(c.name, "config-" + std::to_string(i)), used);
        hd.configs.push_back(std::move(c));
    }

    // dev_id 0 is reserved and never used for data.
    for (int i = 1; i < 256; ++i) {
        const uint8_t* d = &h[4096 + i * 32];
        uint32_t nameOff = be32(d);
        uint64_t size = be64(d + 8);
        if (size == 0) continue;
        Device dev;
        dev.id = i;
        dev.size = size;
        std::string raw;
        if (!getBlob(h, hd, nameOff, raw)) {
            err = "Device " + std::to_string(i) + " name points outside the blob buffer.";
            return false;
        }
        dev.name = cString(raw);
        dev.fileName = uniqueName(sanitize(dev.name, "device-" + std::to_string(i)) + ".raw", used);
        hd.devices.push_back(std::move(dev));
    }
    return true;
}

constexpr uint64_t kSmallGap = 1u << 20;

// Buffered output for one disk image. Data is kept in a contiguous run and
// written in large chunks. Proxmox backs up running VMs, so clusters can
// arrive far out of order. On a sparse file the gaps are left as holes; on
// file systems without sparse support they are filled with zeros in bulk.
struct DeviceOut {
    const Device* dev = nullptr;
    fs::path path;
    OutFile file;
    std::vector<uint8_t> buf;
    size_t len = 0;        // bytes in buf
    uint64_t start = 0;    // file offset of buf[0]
    uint64_t end = 0;      // highest offset written to the file so far
    const Callbacks* cb = nullptr;
    bool cancelled = false;
    bool sparse = false;   // file is sparse and already full size: gaps stay as holes

    uint64_t cursor() const { return start + len; }

    bool flush() {
        if (!len) return true;
        if (!file.writeAt(start, buf.data(), len)) return false;
        start += len;
        len = 0;
        end = std::max(end, start);
        return true;
    }
    bool zeros(uint64_t n) {
        while (n) {
            size_t take = size_t(std::min<uint64_t>(n, buf.size() - len));
            std::memset(buf.data() + len, 0, take);
            len += take;
            n -= take;
            if (len == buf.size()) {
                if (!flush()) return false;
                if (cb && cb->cancelled && cb->cancelled()) {
                    cancelled = true;
                    return false;
                }
            }
        }
        return true;
    }
    bool moveTo(uint64_t off) {
        const uint64_t cur = cursor();
        if (off == cur) return true;
        // Short forward gap past everything written so far: pad it in the
        // buffer so writes stay large. Nothing has been written there yet.
        if (off > cur && start >= end && off - cur <= kSmallGap) return zeros(off - cur);
        if (!flush()) return false;
        if (off > end && !sparse) {
            // No sparse support (FAT32, exFAT): the gap has to be written.
            uint64_t gap = off - end;
            if (gap >= (256ull << 20) && cb && cb->log)
                cb->log("Writing " + formatBytes(gap) + " of zeros ahead of out of order data in " + dev->fileName +
                        " (no sparse file support on this drive)");
            start = end;
            return zeros(gap);
        }
        start = off;  // a hole in a sparse file, or a rewrite inside the written part
        return true;
    }
    bool put(uint64_t off, const uint8_t* p, size_t n) {
        if (!moveTo(off)) return false;
        if (len + n > buf.size() && !flush()) return false;
        std::memcpy(buf.data() + len, p, n);
        len += n;
        return true;
    }
};

void say(const Callbacks& cb, const std::string& s) {
    if (cb.log) cb.log(s);
}

}  // namespace

std::string uuidToString(const std::array<uint8_t, 16>& u) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
        s += hex[u[i] >> 4];
        s += hex[u[i] & 15];
    }
    return s;
}

std::string formatBytes(uint64_t n) {
    const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double v = double(n);
    int u = 0;
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    char b[64];
    if (u == 0)
        std::snprintf(b, sizeof b, "%llu B", static_cast<unsigned long long>(n));
    else
        std::snprintf(b, sizeof b, "%.2f %s", v, units[u]);
    return b;
}

std::string formatTime(int64_t epoch) {
    std::time_t t = static_cast<std::time_t>(epoch);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &t) != 0) return std::to_string(epoch);
#else
    if (!localtime_r(&t, &tm)) return std::to_string(epoch);
#endif
    char b[64];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm);
    return b;
}

fs::path pathFromUtf8(const std::string& s) { return fs::u8path(s); }
std::string pathToUtf8(const fs::path& p) { return p.u8string(); }

bool readHeader(const fs::path& file, bool verifyMd5, Header& out, std::string& err) {
    Source in;
    if (!in.open(file, err)) return false;
    return readHeaderStream(in, verifyMd5, out, err);
}

fs::path defaultDestination(const fs::path& backup) {
    // backup.vma, backup.vma.zst and backup.vma.gz all give "backup".
    std::string name = pathToUtf8(backup.filename());
    for (const char* ext : {".zst", ".gz", ".lzo", ".vma"}) {
        size_t n = std::strlen(ext);
        if (name.size() > n && lower(name.substr(name.size() - n)) == ext) name.resize(name.size() - n);
    }
    return backup.parent_path() / pathFromUtf8(name);
}

bool extract(const ExtractOptions& opt, const Callbacks& cb, ExtractStats& stats, std::string& err) {
    stats = ExtractStats{};
    std::error_code ec;
    Source in;
    if (!in.open(opt.source, err)) return false;
    const uint64_t fileSize = in.fileSize();
    const bool raw = in.kind() == Source::Kind::Raw;

    Header hd;
    if (!readHeaderStream(in, opt.verifyMd5, hd, err)) return false;
    if (hd.md5 == Md5State::Mismatch) {
        err = "Header MD5 checksum mismatch. The backup may be damaged. Enable \"Skip MD5 checks\" to try anyway.";
        return false;
    }

    say(cb, "Backup UUID " + uuidToString(hd.uuid) + ", created " + formatTime(hd.ctime));
    say(cb, std::to_string(hd.devices.size()) + " disk(s), " + std::to_string(hd.configs.size()) +
                " config file(s), " + formatBytes(fileSize) + " on disk" +
                (raw ? std::string() : std::string(", ") + in.kindName() + " compressed, decompressing on the fly"));

    fs::create_directories(opt.destination, ec);
    if (ec) {
        err = "Cannot create destination " + pathToUtf8(opt.destination) + ": " + ec.message();
        return false;
    }

    if (!opt.overwrite) {
        std::vector<std::string> names;
        for (auto& c : hd.configs) names.push_back(c.fileName);
        for (auto& d : hd.devices) names.push_back(d.fileName);
        for (auto& n : names) {
            if (fs::exists(opt.destination / pathFromUtf8(n), ec)) {
                err = "Output file already exists: " + n + ". Enable \"Overwrite existing files\" or pick another folder.";
                return false;
            }
        }
    }

    for (auto& c : hd.configs) {
        fs::path p = opt.destination / pathFromUtf8(c.fileName);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(c.data.data(), static_cast<std::streamsize>(c.data.size()));
        out.close();
        if (!out) {
            err = "Failed writing " + pathToUtf8(p) + ".";
            return false;
        }
        say(cb, "Config  " + c.fileName + "  (" + formatBytes(c.data.size()) + ")");
    }

    std::map<int, DeviceOut> outs;
    for (auto& d : hd.devices) {
        DeviceOut& o = outs[d.id];
        o.dev = &d;
        o.path = opt.destination / pathFromUtf8(d.fileName);
        o.buf.resize(kIoBuffer);
        o.cb = &cb;
        if (!o.file.open(o.path, d.size, o.sparse)) {
            err = "Cannot create " + pathToUtf8(o.path) + ".";
            return false;
        }
        say(cb, "Disk    " + d.fileName + "  (" + d.name + ", " + formatBytes(d.size) + ")" +
                    (o.sparse ? "" : "  [not sparse]"));
    }

    // pos is the offset in the (uncompressed) VMA stream, used in messages.
    uint64_t pos = hd.headerSize;
    std::vector<uint8_t> eh(kExtentHeaderSize);
    std::vector<uint8_t> data;
    uint64_t beyondEnd = 0;

    struct Info {
        uint16_t mask;
        uint8_t dev;
        uint32_t cluster;
    } infos[kBlockInfoCount];

    if (cb.progress) cb.progress(in.consumed(), fileSize);

    for (;;) {
        if (cb.cancelled && cb.cancelled()) {
            err = "Cancelled by user.";
            return false;
        }
        size_t got = in.read(eh.data(), eh.size());
        if (in.failed()) {
            err = in.error() + " (VMA offset " + hexOffset(pos) + ")";
            return false;
        }
        if (got == 0) break;  // clean end of the backup
        if (got < eh.size()) {
            err = "Backup is truncated: extent header at offset " + hexOffset(pos) + " is incomplete (" +
                  std::to_string(got) + " bytes).";
            return false;
        }
        if (std::memcmp(eh.data(), "VMAE", 4) != 0) {
            err = "Missing extent magic at offset " + hexOffset(pos) + ".";
            return false;
        }
        if (std::memcmp(&eh[8], hd.uuid.data(), 16) != 0) {
            err = "Extent at offset " + hexOffset(pos) + " belongs to a different backup (UUID mismatch).";
            return false;
        }
        if (opt.verifyMd5) {
            std::vector<uint8_t> copy = eh;
            std::fill(copy.begin() + 24, copy.begin() + 40, uint8_t(0));
            Md5 md5;
            md5.update(copy.data(), copy.size());
            auto d = md5.digest();
            if (std::memcmp(d.data(), &eh[24], 16) != 0) {
                err = "Extent MD5 checksum mismatch at offset " + hexOffset(pos) + ".";
                return false;
            }
        }

        uint16_t blockCount = be16(&eh[6]);
        uint32_t dataBlocks = 0;
        for (int i = 0; i < kBlockInfoCount; ++i) {
            uint64_t v = be64(&eh[40 + i * 8]);
            infos[i].cluster = uint32_t(v & 0xffffffffu);
            infos[i].dev = uint8_t((v >> 32) & 0xff);
            infos[i].mask = uint16_t(v >> 48);
            if (infos[i].dev == 0) continue;
            if (outs.find(infos[i].dev) == outs.end()) {
                err = "Extent at offset " + hexOffset(pos) + " references unknown device " +
                      std::to_string(infos[i].dev) + ".";
                return false;
            }
            for (int b = 0; b < 16; ++b)
                if (infos[i].mask & (1u << b)) ++dataBlocks;
        }
        if (dataBlocks != blockCount) {
            err = "Extent at offset " + hexOffset(pos) + " declares " + std::to_string(blockCount) +
                  " blocks but its block map lists " + std::to_string(dataBlocks) + ".";
            return false;
        }

        uint64_t need = uint64_t(dataBlocks) * kBlockSize;
        data.resize(static_cast<size_t>(need));
        if (need && in.read(data.data(), data.size()) != need) {
            err = in.failed() ? in.error() + " (VMA offset " + hexOffset(pos) + ")"
                              : "Backup is truncated: extent at offset " + hexOffset(pos) + " is incomplete.";
            return false;
        }

        const uint8_t* src = data.data();
        for (int i = 0; i < kBlockInfoCount; ++i) {
            if (infos[i].dev == 0) continue;
            DeviceOut& o = outs[infos[i].dev];
            uint64_t clusterPos = uint64_t(infos[i].cluster) * kClusterSize;
            for (int b = 0; b < 16; ++b) {
                if (!(infos[i].mask & (1u << b))) {
                    // All-zero block: nothing stored, left as a hole and
                    // zero filled when the file is sized at the end.
                    ++stats.zeroBlocks;
                    continue;
                }
                uint64_t off = clusterPos + uint64_t(b) * kBlockSize;
                if (off < o.dev->size) {
                    size_t n = size_t(std::min<uint64_t>(kBlockSize, o.dev->size - off));
                    if (!o.put(off, src, n)) {
                        if (o.cancelled) {
                            err = "Cancelled by user.";
                            return false;
                        }
                        err = "Write failed for " + pathToUtf8(o.path) + " (disk full?).";
                        return false;
                    }
                } else {
                    ++beyondEnd;
                }
                ++stats.dataBlocks;
                src += kBlockSize;
            }
        }

        pos += kExtentHeaderSize + need;
        ++stats.extents;
        if (cb.progress) cb.progress(in.consumed(), fileSize);
    }

    for (auto& kv : outs) {
        DeviceOut& o = kv.second;
        bool ok = o.flush();
        if (!o.file.close() || !ok) {
            err = "Failed to finish writing " + pathToUtf8(o.path) + ".";
            return false;
        }
        // Extends the image to its real size; any trailing all-zero blocks
        // that were never written become zeros here.
        fs::resize_file(o.path, o.dev->size, ec);
        if (ec) {
            err = "Cannot set size of " + pathToUtf8(o.path) + ": " + ec.message();
            return false;
        }
    }

    if (beyondEnd)
        say(cb, "Warning: " + std::to_string(beyondEnd) + " block(s) lay past the end of their disk and were ignored.");
    say(cb, "Done. " + std::to_string(stats.extents) + " extents, " + std::to_string(stats.dataBlocks) +
                " data blocks, " + std::to_string(stats.zeroBlocks) + " zero blocks.");
    return true;
}

}  // namespace vma
