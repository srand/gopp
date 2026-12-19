// x/sys/windows, after golang.org/x/sys v0.49.0's windows package
// (zsyscall_windows.go, types_windows.go): the calls of
// <gopp/sys/windows.hpp> but the security ones (security_windows.cpp):
// file locks, free space, memory and processors, handles and threads,
// console events, file ids, job objects. Linux's builds, which glob
// x/sys/src/*.cpp, compile this file to nothing.
#if defined(_WIN32)

#include <gopp/sys/windows.hpp>

#include <gopp/runtime.hpp>

#include <windows.h>
// windows.h names the W or A function with the macro; this file defines
// x/sys's function of that name.
#undef GetDiskFreeSpaceEx
#undef CreateJobObject
#undef CreateSemaphore
#undef OpenSemaphore
#undef CreateFile
#undef GetFileAttributes

#include <cstddef>

#include <vector>

namespace gopp::windows {

static_assert(LOCKFILE_FAIL_IMMEDIATELY_ == LOCKFILE_FAIL_IMMEDIATELY && LOCKFILE_EXCLUSIVE_LOCK_ == LOCKFILE_EXCLUSIVE_LOCK);
static_assert(ALL_PROCESSOR_GROUPS_ == ALL_PROCESSOR_GROUPS);
static_assert(sizeof(MemoryStatusEx) == sizeof(MEMORYSTATUSEX));
static_assert(sizeof(Overlapped) == sizeof(OVERLAPPED));

static_assert(sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION) == sizeof(::JOBOBJECT_BASIC_LIMIT_INFORMATION) &&
              offsetof(JOBOBJECT_BASIC_LIMIT_INFORMATION, ActiveProcessLimit) ==
                  offsetof(::JOBOBJECT_BASIC_LIMIT_INFORMATION, ActiveProcessLimit) &&
              offsetof(JOBOBJECT_BASIC_LIMIT_INFORMATION, SchedulingClass) ==
                  offsetof(::JOBOBJECT_BASIC_LIMIT_INFORMATION, SchedulingClass));
static_assert(sizeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION) == sizeof(::JOBOBJECT_EXTENDED_LIMIT_INFORMATION) &&
              offsetof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION, ProcessMemoryLimit) ==
                  offsetof(::JOBOBJECT_EXTENDED_LIMIT_INFORMATION, ProcessMemoryLimit) &&
              offsetof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION, PeakJobMemoryUsed) ==
                  offsetof(::JOBOBJECT_EXTENDED_LIMIT_INFORMATION, PeakJobMemoryUsed));
static_assert(sizeof(JOBOBJECT_BASIC_ACCOUNTING_INFORMATION) == sizeof(::JOBOBJECT_BASIC_ACCOUNTING_INFORMATION) &&
              offsetof(JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, ActiveProcesses) ==
                  offsetof(::JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, ActiveProcesses));
static_assert(sizeof(JOBOBJECT_CPU_RATE_CONTROL_INFORMATION) == sizeof(::JOBOBJECT_CPU_RATE_CONTROL_INFORMATION));
static_assert(sizeof(JOBOBJECT_BASIC_UI_RESTRICTIONS) == sizeof(::JOBOBJECT_BASIC_UI_RESTRICTIONS));
static_assert(sizeof(GROUP_AFFINITY) == sizeof(::GROUP_AFFINITY) &&
              offsetof(GROUP_AFFINITY, Group) == offsetof(::GROUP_AFFINITY, Group));
static_assert(sizeof(FILE_ID_INFO) == sizeof(::FILE_ID_INFO) &&
              offsetof(FILE_ID_INFO, FileId) == offsetof(::FILE_ID_INFO, FileId));
static_assert(FileIdInfo == ::FileIdInfo);
static_assert(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE_ == JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE &&
              JOB_OBJECT_LIMIT_ACTIVE_PROCESS_ == JOB_OBJECT_LIMIT_ACTIVE_PROCESS &&
              JOB_OBJECT_LIMIT_PROCESS_MEMORY_ == JOB_OBJECT_LIMIT_PROCESS_MEMORY &&
              JOB_OBJECT_LIMIT_JOB_MEMORY_ == JOB_OBJECT_LIMIT_JOB_MEMORY &&
              JOB_OBJECT_LIMIT_AFFINITY_ == JOB_OBJECT_LIMIT_AFFINITY &&
              JOB_OBJECT_LIMIT_BREAKAWAY_OK_ == JOB_OBJECT_LIMIT_BREAKAWAY_OK &&
              JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK_ == JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK &&
              JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION_ == JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION);
static_assert(JOB_OBJECT_CPU_RATE_CONTROL_ENABLE_ == JOB_OBJECT_CPU_RATE_CONTROL_ENABLE &&
              JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP_ == JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP &&
              JOB_OBJECT_CPU_RATE_CONTROL_WEIGHT_BASED_ == JOB_OBJECT_CPU_RATE_CONTROL_WEIGHT_BASED);
static_assert(JobObjectExtendedLimitInformation == ::JobObjectExtendedLimitInformation &&
              JobObjectBasicAccountingInformation == ::JobObjectBasicAccountingInformation &&
              JobObjectCpuRateControlInformation == ::JobObjectCpuRateControlInformation &&
              JobObjectGroupInformationEx == ::JobObjectGroupInformationEx &&
              JobObjectBasicUIRestrictions == ::JobObjectBasicUIRestrictions);
static_assert(PROC_THREAD_ATTRIBUTE_HANDLE_LIST_ == PROC_THREAD_ATTRIBUTE_HANDLE_LIST &&
              PROC_THREAD_ATTRIBUTE_PARENT_PROCESS_ == PROC_THREAD_ATTRIBUTE_PARENT_PROCESS &&
              PROC_THREAD_ATTRIBUTE_GROUP_AFFINITY_ == PROC_THREAD_ATTRIBUTE_GROUP_AFFINITY &&
              PROC_THREAD_ATTRIBUTE_JOB_LIST_ == PROC_THREAD_ATTRIBUTE_JOB_LIST &&
              PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY_ == PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY &&
              PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE_ == PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE &&
              PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY_ == PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY);
static_assert(CTRL_BREAK_EVENT_ == CTRL_BREAK_EVENT && CTRL_C_EVENT_ == CTRL_C_EVENT &&
              CTRL_CLOSE_EVENT_ == CTRL_CLOSE_EVENT && CTRL_SHUTDOWN_EVENT_ == CTRL_SHUTDOWN_EVENT);
static_assert(PROCESS_SET_QUOTA_ == PROCESS_SET_QUOTA && PROCESS_ALL_ACCESS_ == PROCESS_ALL_ACCESS);

const error ERROR_LOCK_VIOLATION_ = syscall::errnoError(ERROR_LOCK_VIOLATION);
const error ERROR_NOT_LOCKED_ = syscall::errnoError(ERROR_NOT_LOCKED);
const error ERROR_INVALID_PARAMETER_ = syscall::errnoError(ERROR_INVALID_PARAMETER);
const error ERROR_NOT_SUPPORTED_ = syscall::errnoError(ERROR_NOT_SUPPORTED);
const error ERROR_CALL_NOT_IMPLEMENTED_ = syscall::errnoError(ERROR_CALL_NOT_IMPLEMENTED);
const error ERROR_OBJECT_NOT_FOUND_ = syscall::errnoError(ERROR_OBJECT_NOT_FOUND);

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

// ---------------------------------------------------------------------------
// Handles, processes, threads, console events, file ids.

namespace {

HANDLE h(Handle x) noexcept { return reinterpret_cast<HANDLE>(x); }

}  // namespace

gopp::error CloseHandle(Handle x) { return ::CloseHandle(h(x)) ? nullptr : lastErr(); }

uint32 GetCurrentProcessId() noexcept { return ::GetCurrentProcessId(); }

std::pair<uint32, gopp::error> ResumeThread(Handle thread) {
    DWORD n = ::ResumeThread(h(thread));
    if (n == static_cast<DWORD>(-1)) return {n, lastErr()};
    return {n, nullptr};
}

std::pair<uint32, gopp::error> SuspendThread(Handle thread) {
    DWORD n = ::SuspendThread(h(thread));
    if (n == static_cast<DWORD>(-1)) return {n, lastErr()};
    return {n, nullptr};
}

gopp::error GenerateConsoleCtrlEvent(uint32 ctrlEvent, uint32 processGroupID) {
    return ::GenerateConsoleCtrlEvent(ctrlEvent, processGroupID) ? nullptr : lastErr();
}

gopp::error GetConsoleMode(Handle console, uint32* mode) {
    DWORD m = 0;
    if (!::GetConsoleMode(h(console), &m)) return lastErr();
    if (mode) *mode = m;
    return nullptr;
}

gopp::error SetConsoleMode(Handle console, uint32 mode) { return ::SetConsoleMode(h(console), mode) ? nullptr : lastErr(); }

gopp::error GetFileInformationByHandleEx(Handle handle, uint32 cls, void* outBuffer, uint32 outBufferLen) {
    BOOL ok;
    {
        runtime::blockingCall b;
        ok = ::GetFileInformationByHandleEx(h(handle), static_cast<FILE_INFO_BY_HANDLE_CLASS>(cls), outBuffer,
                                            outBufferLen);
    }
    return ok ? nullptr : lastErr();
}

// ---------------------------------------------------------------------------
// Job objects.

std::pair<Handle, gopp::error> CreateJobObject(const SecurityAttributes* jobAttr, std::string_view name) {
    std::vector<uint16> w;
    if (!name.empty()) {
        auto [n, err] = syscall::UTF16FromString(name);
        if (err) return {0, err};
        w = std::move(n);
    }
    HANDLE j = ::CreateJobObjectW(reinterpret_cast<LPSECURITY_ATTRIBUTES>(const_cast<SecurityAttributes*>(jobAttr)),
                                  w.empty() ? nullptr : reinterpret_cast<const wchar_t*>(w.data()));
    if (!j) return {0, lastErr()};
    return {reinterpret_cast<Handle>(j), nullptr};
}

namespace {
std::pair<std::vector<uint16>, gopp::error> wideName(std::string_view name) {
    if (name.empty()) return {{}, nullptr};
    return syscall::UTF16FromString(name);
}
}  // namespace

const error ERROR_TOO_MANY_POSTS_ = syscall::errnoError(ERROR_TOO_MANY_POSTS);

std::pair<Handle, gopp::error> CreateSemaphore(const SecurityAttributes* sa, int32 initialCount, int32 maximumCount,
                                               std::string_view name) {
    auto [w, err] = wideName(name);
    if (err) return {0, err};
    HANDLE s = ::CreateSemaphoreW(reinterpret_cast<LPSECURITY_ATTRIBUTES>(const_cast<SecurityAttributes*>(sa)), initialCount,
                                  maximumCount, w.empty() ? nullptr : reinterpret_cast<const wchar_t*>(w.data()));
    if (!s) return {0, lastErr()};
    return {reinterpret_cast<Handle>(s), nullptr};
}

std::pair<Handle, gopp::error> OpenSemaphore(uint32 desiredAccess, bool inheritHandle, std::string_view name) {
    auto [w, err] = wideName(name);
    if (err) return {0, err};
    if (w.empty()) return {0, syscall::errnoError(ERROR_INVALID_NAME)};
    HANDLE s = ::OpenSemaphoreW(desiredAccess, inheritHandle, reinterpret_cast<const wchar_t*>(w.data()));
    if (!s) return {0, lastErr()};
    return {reinterpret_cast<Handle>(s), nullptr};
}

gopp::error ReleaseSemaphore(Handle semaphore, int32 releaseCount, int32* previousCount) {
    LONG prev = 0;
    if (!::ReleaseSemaphore(h(semaphore), releaseCount, &prev)) return lastErr();
    if (previousCount) *previousCount = prev;
    return nullptr;
}

gopp::error AssignProcessToJobObject(Handle job, Handle process) {
    return ::AssignProcessToJobObject(h(job), h(process)) ? nullptr : lastErr();
}

gopp::error TerminateJobObject(Handle job, uint32 exitCode) {
    return ::TerminateJobObject(h(job), exitCode) ? nullptr : lastErr();
}

gopp::error QueryInformationJobObject(Handle job, int32 cls, void* info, uint32 infoLen, uint32* retlen) {
    DWORD n = 0;
    BOOL ok = ::QueryInformationJobObject(h(job), static_cast<JOBOBJECTINFOCLASS>(cls), info, infoLen, &n);
    if (retlen) *retlen = n;
    return ok ? nullptr : lastErr();
}

std::pair<int, gopp::error> SetInformationJobObject(Handle job, uint32 cls, const void* info, uint32 infoLen) {
    BOOL ok = ::SetInformationJobObject(h(job), static_cast<JOBOBJECTINFOCLASS>(cls), const_cast<void*>(info), infoLen);
    if (!ok) return {0, lastErr()};
    return {1, nullptr};
}

gopp::error IsProcessInJob(Handle process, Handle job, bool* result) {
    BOOL r = FALSE;
    if (!::IsProcessInJob(h(process), h(job), &r)) return lastErr();
    *result = r != FALSE;
    return nullptr;
}

static_assert(sizeof(FileNotifyInformation) == sizeof(FILE_NOTIFY_INFORMATION) &&
              offsetof(FileNotifyInformation, FileName) == offsetof(FILE_NOTIFY_INFORMATION, FileName));
static_assert(FILE_NOTIFY_CHANGE_FILE_NAME_ == FILE_NOTIFY_CHANGE_FILE_NAME &&
              FILE_NOTIFY_CHANGE_DIR_NAME_ == FILE_NOTIFY_CHANGE_DIR_NAME &&
              FILE_NOTIFY_CHANGE_LAST_WRITE_ == FILE_NOTIFY_CHANGE_LAST_WRITE &&
              FILE_ACTION_RENAMED_NEW_NAME_ == FILE_ACTION_RENAMED_NEW_NAME && OPEN_EXISTING_ == OPEN_EXISTING &&
              FILE_SHARE_DELETE_ == FILE_SHARE_DELETE && FILE_FLAG_BACKUP_SEMANTICS_ == FILE_FLAG_BACKUP_SEMANTICS &&
              FILE_FLAG_OVERLAPPED_ == FILE_FLAG_OVERLAPPED);

std::pair<Handle, gopp::error> CreateFile(std::string_view name, uint32 access, uint32 mode,
                                          const SecurityAttributes* sa, uint32 createmode, uint32 attrs,
                                          Handle templatefile) {
    auto [w, err] = syscall::UTF16FromString(name);
    if (err) return {syscall::InvalidHandle, err};
    HANDLE r = runtime::blocking([&] {
        return ::CreateFileW(reinterpret_cast<const wchar_t*>(w.data()), access, mode,
                             reinterpret_cast<LPSECURITY_ATTRIBUTES>(const_cast<SecurityAttributes*>(sa)), createmode,
                             attrs, h(templatefile));
    });
    if (r == INVALID_HANDLE_VALUE) return {syscall::InvalidHandle, lastErr()};
    return {reinterpret_cast<Handle>(r), nullptr};
}

std::pair<uint32, gopp::error> GetFileAttributes(std::string_view name) {
    auto [w, err] = syscall::UTF16FromString(name);
    if (err) return {INVALID_FILE_ATTRIBUTES, err};
    DWORD a = runtime::blocking([&] { return ::GetFileAttributesW(reinterpret_cast<const wchar_t*>(w.data())); });
    if (a == INVALID_FILE_ATTRIBUTES) return {a, lastErr()};
    return {a, nullptr};
}

std::pair<Handle, gopp::error> CreateIoCompletionPort(Handle filehandle, Handle cphandle, uintptr key,
                                                      uint32 threadcnt) {
    HANDLE r = ::CreateIoCompletionPort(h(filehandle), h(cphandle), key, threadcnt);
    if (!r) return {0, lastErr()};
    return {reinterpret_cast<Handle>(r), nullptr};
}

gopp::error GetQueuedCompletionStatus(Handle cphandle, uint32* qty, uintptr* key, Overlapped** overlapped,
                                      uint32 timeout) {
    DWORD n = 0;
    ULONG_PTR k = 0;
    OVERLAPPED* o = nullptr;
    BOOL ok;
    DWORD e = 0;
    {
        runtime::blockingCall b;
        ok = ::GetQueuedCompletionStatus(h(cphandle), &n, &k, &o, timeout);
        if (!ok) e = ::GetLastError();
    }
    if (qty) *qty = n;
    if (key) *key = k;
    // Overlapped has OVERLAPPED's layout (the static_assert above): the
    // pointer is the one the I/O was started with.
    if (overlapped) *overlapped = reinterpret_cast<Overlapped*>(o);
    if (!ok) return syscall::errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
    return nullptr;
}

gopp::error PostQueuedCompletionStatus(Handle cphandle, uint32 qty, uintptr key, Overlapped* overlapped) {
    return ::PostQueuedCompletionStatus(h(cphandle), qty, key, reinterpret_cast<OVERLAPPED*>(overlapped))
               ? nullptr
               : lastErr();
}

gopp::error ReadDirectoryChanges(Handle handle, byte* buf, uint32 buflen, bool watchSubTree, uint32 mask,
                                 uint32* retlen, Overlapped* overlapped, uintptr completionRoutine) {
    DWORD n = 0;
    BOOL ok = ::ReadDirectoryChangesW(h(handle), buf, buflen, watchSubTree ? TRUE : FALSE, mask, retlen ? &n : nullptr,
                                      reinterpret_cast<OVERLAPPED*>(overlapped),
                                      reinterpret_cast<LPOVERLAPPED_COMPLETION_ROUTINE>(completionRoutine));
    if (retlen) *retlen = n;
    return ok ? nullptr : lastErr();
}

gopp::error CancelIo(Handle s) { return ::CancelIo(h(s)) ? nullptr : lastErr(); }

}  // namespace gopp::windows

#endif  // _WIN32
