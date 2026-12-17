// crypto/rand, after Go 1.27.3's crypto/rand/rand.go and text.go. The
// randomness is the system's (sysRead): getrandom(2) on Linux
// (rand_linux.cpp), ProcessPrng on Windows (rand_windows.cpp).
#include <gopp/crypto/rand.hpp>

#include "rand.hpp"

#include <string>

namespace gopp::rand {

namespace {

struct reader final : io::Reader {
    std::pair<isize, error> Read(std::span<byte> p) override { return rand::Read(p); }
};

reader& theReader() {
    // Never destroyed, and counted once so that ptrs to it never free it.
    static reader* r = [] {
        auto* x = new reader;
        x->addRef();
        return x;
    }();
    return *r;
}

}  // namespace

io::Reader& Reader = theReader();

std::pair<isize, error> Read(std::span<byte> b) {
    sysRead(b);
    return {static_cast<isize>(b.size()), nullptr};
}

string Text() {
    static constexpr std::string_view base32alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    // ⌈log₃₂ 2¹²⁸⌉ = 26 chars
    byte src[26];
    Read(src);
    return string::build(sizeof(src), [&](char* p) {
        for (std::size_t i = 0; i < sizeof(src); i++) p[i] = base32alphabet[src[i] % 32];
    });
}

}  // namespace gopp::rand
