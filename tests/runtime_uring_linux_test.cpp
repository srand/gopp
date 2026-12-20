// After each test, checks that the runtime's io_uring rings are still open:
// they are never closed, and a test that closes descriptors it doesn't own
// (a close_range over a span of them, say) can close one under the
// runtime. Without this check, the runtime fails later, in whichever test
// next submits to that ring ("io_uring_submit failed", EBADF or
// EOPNOTSUPP); with it, the run stops at the test that closed it.
#include "runtime/uring.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

// What /proc/self/fd/<fd> links to, or "" if fd isn't open.
std::string fdTarget(int fd) {
    std::string path = "/proc/self/fd/" + std::to_string(fd);
    char buf[256];
    ssize_t n = ::readlink(path.c_str(), buf, sizeof buf);
    return n < 0 ? std::string() : std::string(buf, static_cast<std::size_t>(n));
}

class ringListener final : public testing::EmptyTestEventListener {
public:
    void OnTestEnd(const testing::TestInfo& t) override {
        // Without /proc there is nothing to check with.
        if (::access("/proc/self/fd", F_OK) != 0) return;
        for (int fd : gopp::runtime::uringRingFds()) {
            std::string target = fdTarget(fd);
            if (target == "anon_inode:[io_uring]") continue;
            std::fprintf(stderr, "%s.%s closed the runtime's io_uring ring %d (now %s)\n", t.test_suite_name(),
                         t.name(), fd, target.empty() ? "closed" : target.c_str());
            std::fflush(nullptr);
            // The ring's next call would be a fatal error.
            std::_Exit(1);
        }
    }
};

const bool registered = [] {
    testing::UnitTest::GetInstance()->listeners().Append(new ringListener);
    return true;
}();

}  // namespace
