// Minimal MD5 (RFC 1321), used to verify VMA header and extent checksums.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

class Md5 {
public:
    Md5();
    void update(const void* data, size_t len);
    std::array<uint8_t, 16> digest();

private:
    void transform(const uint8_t block[64]);
    uint32_t state_[4];
    uint64_t length_;
    uint8_t buffer_[64];
    size_t bufferLen_;
};
