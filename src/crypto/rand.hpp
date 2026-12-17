// crypto/rand's source of randomness, the system's (rand_linux.cpp,
// rand_windows.cpp).
#pragma once

#include <gopp/base.hpp>

#include <span>

namespace gopp::rand {

// Go's crypto/internal/sysrand.Read: fills b with random bytes; stops the
// program if the system can't, as Go does.
void sysRead(std::span<byte> b);

}  // namespace gopp::rand
