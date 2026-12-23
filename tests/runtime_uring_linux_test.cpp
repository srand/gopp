// After each test, checks that the runtime's io_uring rings are still open:
// they are never closed, and a test that closes descriptors it doesn't own
// (a close_range over a span of them, say) can close one under the
// runtime. Without this check, the runtime fails later, in whichever test
// next submits to that ring ("io_uring_submit failed", EBADF or
// EOPNOTSUPP); with it, the run stops at the test that closed it.
#include "runtime/liburing.hpp"
#include "runtime/uring.hpp"

#include <gopp/runtime.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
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

// A ring's completion queue has room for 128 completions. When more calls
// complete on one ring before any is taken, the kernel keeps the rest aside,
// and moves them to the queue only when asked to: it doesn't announce them
// again. Every call returns all the same.
TEST(RuntimeUring, CallsReturnWhenMoreCompleteAtOnceThanTheQueueHolds) {
    using namespace gopp;
    using namespace std::chrono_literals;
    if (!runtime::uringHas(IORING_OP_TIMEOUT)) GTEST_SKIP() << "no io_uring";
    constexpr int calls = 8000;
    struct State {
        std::atomic<int> returned{0};
        std::atomic<int> wrong{0};
    };
    // Shared: the fibers of calls that never return outlive the test.
    auto st = std::make_shared<State>();
    // One moment for every call's timeout to end at.
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    __kernel_timespec at{now.tv_sec, now.tv_nsec + 300'000'000};
    if (at.tv_nsec >= 1'000'000'000) {
        at.tv_sec++;
        at.tv_nsec -= 1'000'000'000;
    }
    for (int i = 0; i < calls; i++) {
        go([st, at] {
            __kernel_timespec ts = at;
            int r = runtime::uring([&](io_uring_sqe* sqe) { io_uring_prep_timeout(sqe, &ts, 0, IORING_TIMEOUT_ABS); });
            if (r != -ETIME) st->wrong.fetch_add(1);
            st->returned.fetch_add(1);
        });
    }
    for (int i = 0; i < 1000 && st->returned.load() < calls; i++) time::Sleep(10ms);
    EXPECT_EQ(st->returned.load(), calls);
    EXPECT_EQ(st->wrong.load(), 0);
}
