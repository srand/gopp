// crypto/rand's randomness on Linux: getrandom(2), after Go's
// crypto/internal/sysrand (rand_getrandom.go).
#include "rand.hpp"

#include "runtime/runtime.hpp"

#include <sys/random.h>

#include <cerrno>
#include <cstring>
#include <string>

namespace gopp::rand {

void sysRead(std::span<byte> b) {
    std::size_t n = 0;
    while (n < b.size()) {
        ssize_t r = ::getrandom(b.data() + n, b.size() - n, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            std::string msg = "crypto/rand: failed to read random data (see https://go.dev/issue/66821): ";
            msg += std::strerror(errno);
            runtime::fatal(msg.c_str());
        }
        n += static_cast<std::size_t>(r);
    }
}

}  // namespace gopp::rand
