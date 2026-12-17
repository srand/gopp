// The windows package of golang.org/x/sys (x/sys/windows), the beginning
// of it: the Win32 calls that Go's syscall package doesn't have and that
// Jolt needs on Windows: file locks (LockFileEx, UnlockFileEx), a
// volume's free space (GetDiskFreeSpaceEx), the machine's memory
// (GlobalMemoryStatusEx) and its processors (GetActiveProcessorCount).
//
//     windows::Overlapped ol;
//     err = windows::LockFileEx(windows::Handle(f->Fd()),
//                               windows::LOCKFILE_EXCLUSIVE_LOCK_, 0, ~0u, ~0u, &ol);
//
// Go's constants are C macros, so they carry a trailing _ here, as
// syscall's do. The calls that can wait (LockFileEx without
// LOCKFILE_FAIL_IMMEDIATELY_, the others touch the file system or the
// kernel only) are blocking calls: their thread hands its processor to
// another meanwhile, as Go's entersyscall does.
//
// Where go++ differs from x/sys: GetDiskFreeSpaceEx takes the directory's
// name as a string rather than a *uint16.
#pragma once

#if defined(_WIN32)

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/syscall.hpp>

#include <string_view>
#endif

namespace gopp::windows {

using syscall::Errno;
using syscall::Handle;

// windows.ERROR_LOCK_VIOLATION: the error of LockFileEx with
// LOCKFILE_FAIL_IMMEDIATELY_ when another handle holds the range.
extern const error ERROR_LOCK_VIOLATION_;  // 33
// windows.ERROR_NOT_LOCKED: the error of UnlockFileEx on a range that
// isn't locked.
extern const error ERROR_NOT_LOCKED_;  // 158

// windows.Overlapped: the offset of the range LockFileEx and UnlockFileEx
// lock (Offset, OffsetHigh); go++'s files are synchronous, HEvent unused.
struct Overlapped {
    uintptr Internal = 0;
    uintptr InternalHigh = 0;
    uint32 Offset = 0;
    uint32 OffsetHigh = 0;
    Handle HEvent = 0;
};

inline constexpr uint32 LOCKFILE_FAIL_IMMEDIATELY_ = 0x00000001;
inline constexpr uint32 LOCKFILE_EXCLUSIVE_LOCK_ = 0x00000002;

// windows.LockFileEx: locks bytesLow/bytesHigh bytes of the file from the
// offset in overlapped, shared or (LOCKFILE_EXCLUSIVE_LOCK_) exclusive;
// with LOCKFILE_FAIL_IMMEDIATELY_ it fails with ERROR_LOCK_VIOLATION_
// rather than waiting. A lock belongs to the handle, as flock(2)'s does to
// the open file.
gopp::error LockFileEx(Handle file, uint32 flags, uint32 reserved, uint32 bytesLow, uint32 bytesHigh,
                       Overlapped* overlapped);
// windows.UnlockFileEx: releases a range LockFileEx locked.
gopp::error UnlockFileEx(Handle file, uint32 reserved, uint32 bytesLow, uint32 bytesHigh, Overlapped* overlapped);

// windows.GetDiskFreeSpaceEx: the bytes free for this caller (its quota
// counted), the volume's size and its free bytes, of the volume that holds
// directoryName. A null pointer skips that value.
gopp::error GetDiskFreeSpaceEx(std::string_view directoryName, uint64* freeBytesAvailableToCaller,
                               uint64* totalNumberOfBytes, uint64* totalNumberOfFreeBytes);

// windows.MemoryStatusEx: GlobalMemoryStatusEx's result; Length is set
// by the call.
struct MemoryStatusEx {
    uint32 Length = 0;
    uint32 MemoryLoad = 0;
    uint64 TotalPhys = 0;
    uint64 AvailPhys = 0;
    uint64 TotalPageFile = 0;
    uint64 AvailPageFile = 0;
    uint64 TotalVirtual = 0;
    uint64 AvailVirtual = 0;
    uint64 AvailExtendedVirtual = 0;
};

// windows.GlobalMemoryStatusEx: the machine's physical and virtual memory.
gopp::error GlobalMemoryStatusEx(MemoryStatusEx* buf);

// windows.ALL_PROCESSOR_GROUPS: every group, for GetActiveProcessorCount.
inline constexpr uint16 ALL_PROCESSOR_GROUPS_ = 0xFFFF;

// windows.GetActiveProcessorCount: the active logical processors of a
// processor group, or of all of them; 0 on failure.
uint32 GetActiveProcessorCount(uint16 groupNumber);

}  // namespace gopp::windows

#endif  // _WIN32
