// crypto/rand's randomness on Windows: ProcessPrng, the system's
// user-mode random number generator (bcryptprimitives.dll), as Go 1.22
// and later read it (crypto/internal/sysrand/rand_windows.go).
#if defined(_WIN32)

#include "rand.hpp"

#include "runtime/runtime.hpp"

#include "runtime/windows.hpp"

#include <algorithm>
#include <atomic>

namespace gopp::rand {

namespace {

using processPrngFn = BOOL(WINAPI*)(PBYTE, SIZE_T);

// ProcessPrng from bcryptprimitives.dll in System32, loaded once. Loading
// neither blocks for long nor parks.
processPrngFn processPrng() {
    static const processPrngFn fn = [] {
        HMODULE m = ::LoadLibraryExW(L"bcryptprimitives.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return processPrngFn(nullptr);
        return reinterpret_cast<processPrngFn>(reinterpret_cast<void*>(::GetProcAddress(m, "ProcessPrng")));
    }();
    return fn;
}

}  // namespace

void sysRead(std::span<byte> b) {
    processPrngFn fn = processPrng();
    if (!fn) runtime::fatal("crypto/rand: failed to read random data (see https://go.dev/issue/66821): ProcessPrng not found");
    // ProcessPrng always succeeds (it returns TRUE); its length is a SIZE_T.
    fn(reinterpret_cast<PBYTE>(b.data()), b.size());
}

}  // namespace gopp::rand

#endif  // _WIN32
