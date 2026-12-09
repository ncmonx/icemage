#pragma once
// core::sha256 -- in-process SHA-256 (FIPS 180-4). No OpenSSL, no child
// process: hashing hundreds of small files (MCP skill manifests) must not
// spawn certutil/sha256sum per file.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace icmg::core {

class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t len);
    std::string finalHex();  // lowercase hex; object is spent afterwards

private:
    void block(const unsigned char* p);
    std::uint32_t h_[8];
    unsigned char buf_[64];
    std::size_t bufLen_ = 0;
    std::uint64_t total_ = 0;
};

std::string sha256Hex(std::string_view data);

// Lowercase hex digest of a file's raw bytes; "" when it cannot be read.
std::string sha256HexOfFile(const std::filesystem::path& path);

} // namespace icmg::core
