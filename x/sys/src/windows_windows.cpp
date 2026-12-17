// x/sys/windows, after golang.org/x/sys v0.49.0's windows package
// (zsyscall_windows.go, types_windows.go): the calls of
// <gopp/sys/windows.hpp>. Linux's builds, which glob x/sys/src/*.cpp,
// compile this file to nothing.
#if defined(_WIN32)

#include <gopp/sys/windows.hpp>

#include <gopp/runtime.hpp>

#include <windows.h>
// windows.h names the W or A function with the macro; this file defines
// x/sys's function of that name.
#undef GetDiskFreeSpaceEx

#include <vector>

namespace gopp::windows {

static_assert(LOCKFILE_FAIL_IMMEDIATELY_ == LOCKFILE_FAIL_IMMEDIATELY && LOCKFILE_EXCLUSIVE_LOCK_ == LOCKFILE_EXCLUSIVE_LOCK);
static_assert(ALL_PROCESSOR_GROUPS_ == ALL_PROCESSOR_GROUPS);
static_assert(sizeof(MemoryStatusEx) == sizeof(MEMORYSTATUSEX));
static_assert(sizeof(Overlapped) == sizeof(OVERLAPPED));

const error ERROR_LOCK_VIOLATION_ = syscall::errnoError(ERROR_LOCK_VIOLATION);
const error ERROR_NOT_LOCKED_ = syscall::errnoError(ERROR_NOT_LOCKED);

namespace {

// The last error of a failed call as an error, as syscall's.
gopp::error lastErr() {
    DWORD e = ::GetLastError();
    return syscall::errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

OVERLAPPED toNative(const Overlapped* o) {
    OVERLAPPED n{};
    if (o) {
        n.Offset = o->Offset;
        n.OffsetHigh = o->OffsetHigh;
        n.hEvent = reinterpret_cast<HANDLE>(o->HEvent);
    }
    return n;
}

}  // namespace

gopp::error LockFileEx(Handle file, uint32 flags, uint32 reserved, uint32 bytesLow, uint32 bytesHigh,
                       Overlapped* overlapped) {
    OVERLAPPED n = toNative(overlapped);
    BOOL ok;
    {
        runtime::blockingCall b;
        ok = ::LockFileEx(reinterpret_cast<HANDLE>(file), flags, reserved, bytesLow, bytesHigh, &n);
    }
    return ok ? nullptr : lastErr();
}

gopp::error UnlockFileEx(Handle file, uint32 reserved, uint32 bytesLow, uint32 bytesHigh, Overlapped* overlapped) {
    OVERLAPPED n = toNative(overlapped);
    return ::UnlockFileEx(reinterpret_cast<HANDLE>(file), reserved, bytesLow, bytesHigh, &n) ? nullptr : lastErr();
}

gopp::error GetDiskFreeSpaceEx(std::string_view directoryName, uint64* freeBytesAvailableToCaller,
                               uint64* totalNumberOfBytes, uint64* totalNumberOfFreeBytes) {
    auto [name, err] = syscall::UTF16FromString(directoryName);
    if (err) return err;
    ULARGE_INTEGER avail{}, total{}, free{};
    BOOL ok;
    {
        runtime::blockingCall b;
        ok = ::GetDiskFreeSpaceExW(reinterpret_cast<const wchar_t*>(name.data()), &avail, &total, &free);
    }
    if (!ok) return lastErr();
    if (freeBytesAvailableToCaller) *freeBytesAvailableToCaller = avail.QuadPart;
    if (totalNumberOfBytes) *totalNumberOfBytes = total.QuadPart;
    if (totalNumberOfFreeBytes) *totalNumberOfFreeBytes = free.QuadPart;
    return nullptr;
}

gopp::error GlobalMemoryStatusEx(MemoryStatusEx* buf) {
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    if (!::GlobalMemoryStatusEx(&m)) return lastErr();
    *buf = MemoryStatusEx{m.dwLength,       m.dwMemoryLoad,   m.ullTotalPhys,    m.ullAvailPhys,
                          m.ullTotalPageFile, m.ullAvailPageFile, m.ullTotalVirtual, m.ullAvailVirtual,
                          m.ullAvailExtendedVirtual};
    return nullptr;
}

uint32 GetActiveProcessorCount(uint16 groupNumber) { return ::GetActiveProcessorCount(groupNumber); }

}  // namespace gopp::windows

#endif  // _WIN32
