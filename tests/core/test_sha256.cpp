// core::sha256 -- in-process FIPS 180-4 digest (FIPS/NIST test vectors).
#include "../test_main.hpp"
#include "../../src/core/sha256.hpp"
#include <filesystem>
#include <fstream>
#include <string>

using namespace icmg;
namespace fs = std::filesystem;

TEST("sha256: empty string") {
    ASSERT_EQ(core::sha256Hex(""),
              std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

TEST("sha256: abc") {
    ASSERT_EQ(core::sha256Hex("abc"),
              std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

TEST("sha256: 448-bit two-block message") {
    ASSERT_EQ(core::sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

TEST("sha256: one million 'a' fed in uneven chunks") {
    core::Sha256 h;
    std::string chunk(997, 'a');
    size_t left = 1000000;
    while (left) {
        size_t n = left < chunk.size() ? left : chunk.size();
        h.update(chunk.data(), n);
        left -= n;
    }
    ASSERT_EQ(h.finalHex(),
              std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

TEST("sha256: file digest matches string digest; missing file -> empty") {
    fs::path p = fs::temp_directory_path() / "icmg_sha256_test.bin";
    { std::ofstream f(p, std::ios::binary); f << "abc"; }
    ASSERT_EQ(core::sha256HexOfFile(p), core::sha256Hex("abc"));
    fs::remove(p);
    ASSERT_EQ(core::sha256HexOfFile(p), std::string());
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
