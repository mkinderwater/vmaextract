// Proxmox VMA backup reader and extractor.
//
// Layout reference (all integers big endian unless noted):
//   Header, 12288 bytes fixed part followed by the blob buffer, header_size total.
//   Extents follow the header: 512 byte extent header, then the 4 KiB data blocks
//   whose bits are set in each blockinfo mask, in blockinfo order.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace vma {

namespace fs = std::filesystem;

constexpr uint32_t kHeaderFixedSize = 12288;
constexpr uint32_t kExtentHeaderSize = 512;
constexpr uint32_t kBlockSize = 4096;
constexpr uint32_t kClusterSize = 65536;
constexpr int kBlockInfoCount = 59;

struct Device {
    int id = 0;
    std::string name;      // name as stored in the backup
    std::string fileName;  // safe output file name
    uint64_t size = 0;
};

struct Config {
    int index = 0;
    std::string name;      // name as stored in the backup
    std::string fileName;  // safe output file name
    std::string data;
};

enum class Md5State { Skipped, Ok, Mismatch };

struct Header {
    uint64_t fileSize = 0;
    std::array<uint8_t, 16> uuid{};
    int64_t ctime = 0;
    uint32_t blobBufferOffset = 0;
    uint32_t blobBufferSize = 0;
    uint32_t headerSize = 0;
    std::string compression;  // "", "zstd" or "gzip"
    Md5State md5 = Md5State::Skipped;
    std::vector<Config> configs;
    std::vector<Device> devices;
};

// Reads and validates the VMA header. Plain .vma, .vma.zst and .vma.gz are
// accepted; compressed files are decompressed as they are read. Returns false and sets err on failure.
bool readHeader(const fs::path& file, bool verifyMd5, Header& out, std::string& err);

struct Callbacks {
    std::function<void(const std::string&)> log;              // may be empty
    std::function<void(uint64_t done, uint64_t total)> progress;  // may be empty
    std::function<bool()> cancelled;                          // may be empty
};

struct ExtractOptions {
    fs::path source;
    fs::path destination;
    bool verifyMd5 = true;
    bool overwrite = false;
};

struct ExtractStats {
    uint64_t extents = 0;
    uint64_t dataBlocks = 0;
    uint64_t zeroBlocks = 0;
};

bool extract(const ExtractOptions& opt, const Callbacks& cb, ExtractStats& stats, std::string& err);

// Suggested output folder: the backup's name without .vma, .vma.zst or .vma.gz.
fs::path defaultDestination(const fs::path& backup);

std::string uuidToString(const std::array<uint8_t, 16>& u);
std::string formatBytes(uint64_t n);
std::string formatTime(int64_t epoch);
fs::path pathFromUtf8(const std::string& s);
std::string pathToUtf8(const fs::path& p);

}  // namespace vma
