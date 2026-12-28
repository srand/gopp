// crypto/rand's randomness on macOS: arc4random_buf(3), after Go's
// crypto/internal/sysrand (rand_arc4random.go). It is seeded by the kernel,
// also after a fork, and can't fail.
#if defined(__APPLE__)

#include "rand.hpp"

#include <cstdlib>

namespace gopp::rand {

void sysRead(std::span<byte> b) { ::arc4random_buf(b.data(), b.size()); }

}  // namespace gopp::rand

#endif  // __APPLE__
