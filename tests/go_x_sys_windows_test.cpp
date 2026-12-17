// go++ tests of x/sys/windows (<gopp/sys/windows.hpp>): file locks
// between two handles of a file, as cmd/go's lockedfile takes them with
// LockFileEx, the free space of the temporary directory's volume, the
// machine's memory and processors. x/sys's own tests of these calls are
// none (zsyscall_windows.go is generated).
#if defined(_WIN32)
#include <gopp/os.hpp>
#include <gopp/sys/windows.hpp>

#include <gtest/gtest.h>

using namespace gopp;

namespace {

error lock(os::File& f, uint32 flags) {
    windows::Overlapped ol;
    return windows::LockFileEx(windows::Handle(f.Fd()), flags, 0, ~uint32(0), ~uint32(0), &ol);
}

error unlock(os::File& f) {
    windows::Overlapped ol;
    return windows::UnlockFileEx(windows::Handle(f.Fd()), 0, ~uint32(0), ~uint32(0), &ol);
}

}  // namespace

TEST(GoXSysWindows, LockFileExBetweenTwoHandles) {
    auto [a, err] = os::CreateTemp("", "TestLockFileEx");
    ASSERT_FALSE(err) << err;
    auto [b, oerr] = os::OpenFile(a->Name().view(), os::O_RDWR_, 0);
    ASSERT_FALSE(oerr) << oerr;
    const uint32 now = windows::LOCKFILE_FAIL_IMMEDIATELY_;
    // Shared locks share; an exclusive one waits for them.
    EXPECT_FALSE(lock(*a, now));
    EXPECT_FALSE(lock(*b, now));
    EXPECT_EQ(lock(*b, now | windows::LOCKFILE_EXCLUSIVE_LOCK_), windows::ERROR_LOCK_VIOLATION_);
    EXPECT_FALSE(unlock(*a));
    EXPECT_FALSE(unlock(*b));
    // Windows says ERROR_NOT_LOCKED_, wine 11 ERROR_LOCK_VIOLATION_.
    EXPECT_TRUE(unlock(*b));
    // An exclusive lock excludes the other handle until it is released.
    EXPECT_FALSE(lock(*a, now | windows::LOCKFILE_EXCLUSIVE_LOCK_));
    EXPECT_EQ(lock(*b, now), windows::ERROR_LOCK_VIOLATION_);
    EXPECT_FALSE(unlock(*a));
    EXPECT_FALSE(lock(*b, now | windows::LOCKFILE_EXCLUSIVE_LOCK_));
    // Closing the handle releases its locks.
    b->Close();
    EXPECT_FALSE(lock(*a, now | windows::LOCKFILE_EXCLUSIVE_LOCK_));
    a->Close();
    os::Remove(a->Name().view());
}

TEST(GoXSysWindows, GetDiskFreeSpaceEx) {
    uint64 avail = 0, total = 0, free = 0;
    ASSERT_FALSE(windows::GetDiskFreeSpaceEx(os::TempDir().view(), &avail, &total, &free));
    EXPECT_GT(total, 0u);
    EXPECT_LE(free, total);
    EXPECT_LE(avail, total);
    EXPECT_TRUE(windows::GetDiskFreeSpaceEx("Q:\\no\\such\\volume", nullptr, nullptr, nullptr));
}

TEST(GoXSysWindows, GlobalMemoryStatusEx) {
    windows::MemoryStatusEx m;
    ASSERT_FALSE(windows::GlobalMemoryStatusEx(&m));
    EXPECT_EQ(m.Length, sizeof(m));
    EXPECT_GT(m.TotalPhys, 0u);
    EXPECT_LE(m.AvailPhys, m.TotalPhys);
}

TEST(GoXSysWindows, GetActiveProcessorCount) {
    EXPECT_GE(windows::GetActiveProcessorCount(windows::ALL_PROCESSOR_GROUPS_), 1u);
}

#endif  // _WIN32
