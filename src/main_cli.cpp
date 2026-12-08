// VMA Extract, command line version (same options as the original Python script).
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "vma.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

void usage() {
    std::printf(
        "VMA Extract (ICUBEDEV CGY)\n"
        "usage: vmaextract [-v] [-f] [--skip-hash] <backup> <destination>\n"
        "       vmaextract --info [--skip-hash] <backup>\n\n"
        "  <backup> is a .vma, .vma.zst or .vma.gz file; compressed backups are\n"
        "  decompressed on the fly.\n\n"
        "  -v, --verbose   print each step\n"
        "  -f, --force     overwrite output files that already exist\n"
        "  --skip-hash     do not verify header and extent MD5 checksums\n"
        "  --info          show the backup contents and exit\n");
}

int run(const std::vector<std::string>& args) {
    bool verbose = false, force = false, skipHash = false, info = false;
    std::vector<std::string> pos;
    for (auto& a : args) {
        if (a == "-v" || a == "--verbose") verbose = true;
        else if (a == "-f" || a == "--force") force = true;
        else if (a == "--skip-hash") skipHash = true;
        else if (a == "--info") info = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "Unknown option %s\n", a.c_str()); return 2; }
        else pos.push_back(a);
    }

    if (info) {
        if (pos.size() != 1) { usage(); return 2; }
        vma::Header h;
        std::string err;
        if (!vma::readHeader(vma::pathFromUtf8(pos[0]), !skipHash, h, err)) {
            std::fprintf(stderr, "Error: %s\n", err.c_str());
            return 1;
        }
        const char* md5 = h.md5 == vma::Md5State::Ok ? "OK" : h.md5 == vma::Md5State::Mismatch ? "MISMATCH" : "not checked";
        std::printf("UUID        %s\nCreated     %s\nHeader MD5  %s\nFile size   %s%s%s\n\n",
                    vma::uuidToString(h.uuid).c_str(), vma::formatTime(h.ctime).c_str(), md5,
                    vma::formatBytes(h.fileSize).c_str(), h.compression.empty() ? "" : ", ",
                    h.compression.empty() ? "" : (h.compression + " compressed").c_str());
        for (auto& d : h.devices)
            std::printf("disk   %-3d %-24s %14s  -> %s\n", d.id, d.name.c_str(), vma::formatBytes(d.size).c_str(),
                        d.fileName.c_str());
        for (auto& c : h.configs)
            std::printf("config     %-24s %14s  -> %s\n", c.name.c_str(), vma::formatBytes(c.data.size()).c_str(),
                        c.fileName.c_str());
        return h.md5 == vma::Md5State::Mismatch ? 1 : 0;
    }

    if (pos.size() != 2) { usage(); return 2; }

    vma::ExtractOptions opt;
    opt.source = vma::pathFromUtf8(pos[0]);
    opt.destination = vma::pathFromUtf8(pos[1]);
    opt.verifyMd5 = !skipHash;
    opt.overwrite = force;

    int lastPct = -1;
    vma::Callbacks cb;
    if (verbose) cb.log = [](const std::string& s) { std::printf("%s\n", s.c_str()); std::fflush(stdout); };
    cb.progress = [&](uint64_t d, uint64_t t) {
        int pct = t ? int(d * 100 / t) : 0;
        if (pct != lastPct) {
            lastPct = pct;
            std::fprintf(stderr, "\r%3d%%  %s of %s   ", pct, vma::formatBytes(d).c_str(), vma::formatBytes(t).c_str());
        }
    };
    vma::ExtractStats stats;
    std::string err;
    bool ok = vma::extract(opt, cb, stats, err);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }
    if (!verbose) std::printf("Done. %llu extents.\n", static_cast<unsigned long long>(stats.extents));
    return 0;
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, &s[0], n, nullptr, nullptr);
        args.push_back(s);
    }
    return run(args);
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv + 1, argv + argc)); }
#endif
