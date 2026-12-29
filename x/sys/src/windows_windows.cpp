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
#include <winternl.h>
// windows.h names the W or A function with the macro; this file defines
// x/sys's function of that name.
#undef GetDiskFreeSpaceEx
#undef CreateJobObject
#undef CreateSemaphore
#undef OpenSemaphore
#undef CreateFile
#undef GetFileAttributes
#undef CreateNamedPipe
#undef LogonUser
#undef QueryDosDevice
#undef GetCommandLine

#include <cstddef>

#include <vector>

// ntdll's calls that winternl.h doesn't declare.
extern "C" {
NTSTATUS NTAPI NtCreateSymbolicLinkObject(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PUNICODE_STRING);
NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
NTSTATUS NTAPI NtOpenDirectoryObject(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
}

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

std::pair<Handle, gopp::error> NtOpenDirectoryObject(std::string_view name, uint32 access) {
    auto [n, nerr] = syscall::UTF16FromString(name);
    if (nerr) return {0, nerr};
    UNICODE_STRING un;
    ::RtlInitUnicodeString(&un, reinterpret_cast<const wchar_t*>(n.data()));
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &un, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    HANDLE d = nullptr;
    const NTSTATUS s = ::NtOpenDirectoryObject(&d, access, &oa);
    if (s < 0) return {0, syscall::errnoError(static_cast<int>(::RtlNtStatusToDosError(s)))};
    return {reinterpret_cast<Handle>(d), nullptr};
}

string GetCommandLine() {
    const wchar_t* l = ::GetCommandLineW();
    return syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(l), ::wcslen(l)));
}

std::pair<string, gopp::error> QueryDosDevice(std::string_view name) {
    auto [n, err] = syscall::UTF16FromString(name);
    if (err) return {string(), err};
    std::vector<uint16> buf(32768);
    const DWORD got = ::QueryDosDeviceW(reinterpret_cast<const wchar_t*>(n.data()), reinterpret_cast<wchar_t*>(buf.data()),
                                        static_cast<DWORD>(buf.size()));
    if (!got) return {string(), lastErr()};
    return {syscall::UTF16ToString(buf), nullptr};
}

std::pair<Token, gopp::error> LogonUser(std::string_view username, std::string_view domain, std::string_view password,
                                        uint32 logonType, uint32 logonProvider) {
    auto [u, uerr] = syscall::UTF16FromString(username);
    if (uerr) return {Token{}, uerr};
    auto [d, derr] = syscall::UTF16FromString(domain);
    if (derr) return {Token{}, derr};
    auto [p, perr] = syscall::UTF16FromString(password);
    if (perr) return {Token{}, perr};
    auto w = [](std::vector<uint16>& v) { return reinterpret_cast<wchar_t*>(v.data()); };
    HANDLE t = nullptr;
    BOOL ok;
    DWORD e = 0;
    {
        runtime::blockingCall b;
        ok = ::LogonUserW(w(u), w(d), w(p), logonType, logonProvider, &t);
        if (!ok) e = ::GetLastError();
    }
    if (!ok) return {Token{}, syscall::errnoError(static_cast<int>(e))};
    return {Token(reinterpret_cast<Handle>(t)), nullptr};
}

std::tuple<Handle, uint32, gopp::error> CreateProcessWithLogon(std::string_view username, std::string_view domain,
                                                               std::string_view password, uint32 logonFlags,
                                                               std::string_view commandLine, uint32 creationFlags,
                                                               std::string_view dir, std::span<const Handle, 3> files) {
    std::vector<uint16> text[5];
    const std::string_view from[5] = {username, domain, password, commandLine, dir};
    for (std::size_t i = 0; i < 5; ++i) {
        auto [t, err] = syscall::UTF16FromString(from[i]);
        if (err) return {0, 0, err};
        text[i] = std::move(t);
    }
    auto w = [&](std::size_t i) { return reinterpret_cast<wchar_t*>(text[i].data()); };
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = h(files[0]);
    si.hStdOutput = h(files[1]);
    si.hStdError = h(files[2]);
    PROCESS_INFORMATION pi{};
    BOOL ok;
    DWORD e = 0;
    {
        // The service Secondary Logon starts it: this waits for it.
        runtime::blockingCall b;
        ok = ::CreateProcessWithLogonW(w(0), w(1), w(2), logonFlags, nullptr, w(3), creationFlags, nullptr,
                                       dir.empty() ? nullptr : w(4), &si, &pi);
        if (!ok) e = ::GetLastError();
    }
    if (!ok) return {0, 0, syscall::errnoError(static_cast<int>(e))};
    ::CloseHandle(pi.hThread);
    return {reinterpret_cast<Handle>(pi.hProcess), static_cast<uint32>(pi.dwProcessId), nullptr};
}

std::pair<Handle, gopp::error> NtCreateSymbolicLinkObject(Handle dir, std::string_view name, std::string_view target,
                                                          const SecurityAttributes* attr) {
    auto [n, nerr] = syscall::UTF16FromString(name);
    if (nerr) return {0, nerr};
    auto [t, terr] = syscall::UTF16FromString(target);
    if (terr) return {0, terr};
    UNICODE_STRING un, ut;
    ::RtlInitUnicodeString(&un, reinterpret_cast<const wchar_t*>(n.data()));
    ::RtlInitUnicodeString(&ut, reinterpret_cast<const wchar_t*>(t.data()));
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &un, OBJ_CASE_INSENSITIVE, reinterpret_cast<HANDLE>(dir),
                               attr ? const_cast<void*>(attr->SecurityDescriptor) : nullptr);
    HANDLE l = nullptr;
    constexpr ACCESS_MASK SYMBOLIC_LINK_ALL_ACCESS = STANDARD_RIGHTS_REQUIRED | 0x1;
    const NTSTATUS s = ::NtCreateSymbolicLinkObject(&l, SYMBOLIC_LINK_ALL_ACCESS, &oa, &ut);
    if (s < 0) return {0, syscall::errnoError(static_cast<int>(::RtlNtStatusToDosError(s)))};
    return {reinterpret_cast<Handle>(l), nullptr};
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

const error ERROR_IO_PENDING_ = syscall::errnoError(ERROR_IO_PENDING);
const error ERROR_PIPE_CONNECTED_ = syscall::errnoError(ERROR_PIPE_CONNECTED);

namespace {

// An overlapped call starts the I/O, one without waits for it.
template <typename F>
gopp::error transfer(F call, uint32* done, Overlapped* overlapped) {
    DWORD n = 0;
    BOOL ok;
    DWORD e = 0;
    if (overlapped) {
        ok = call(&n);
        if (!ok) e = ::GetLastError();
    } else {
        runtime::blockingCall b;
        ok = call(&n);
        if (!ok) e = ::GetLastError();
    }
    if (done) *done = n;
    return ok ? nullptr : syscall::errnoError(static_cast<int>(e));
}

}  // namespace

gopp::error ReadFile(Handle fd, std::span<byte> p, uint32* done, Overlapped* overlapped) {
    return transfer([&](DWORD* n) { return ::ReadFile(h(fd), p.data(), static_cast<DWORD>(p.size()), n, reinterpret_cast<OVERLAPPED*>(overlapped)); },
                    done, overlapped);
}

gopp::error WriteFile(Handle fd, std::span<const byte> p, uint32* done, Overlapped* overlapped) {
    // An empty span's data may be null, which WriteFile takes for no bytes.
    return transfer([&](DWORD* n) { return ::WriteFile(h(fd), p.data(), static_cast<DWORD>(p.size()), n, reinterpret_cast<OVERLAPPED*>(overlapped)); },
                    done, overlapped);
}

std::pair<Handle, gopp::error> CreateNamedPipe(std::string_view name, uint32 flags, uint32 pipeMode, uint32 maxInstances,
                                               uint32 outSize, uint32 inSize, uint32 defaultTimeout,
                                               const SecurityAttributes* sa) {
    auto [n, err] = syscall::UTF16FromString(name);
    if (err) return {0, err};
    SECURITY_ATTRIBUTES attr{};
    if (sa) {
        attr.nLength = sizeof(attr);
        attr.lpSecurityDescriptor = const_cast<void*>(sa->SecurityDescriptor);
        attr.bInheritHandle = sa->InheritHandle ? TRUE : FALSE;
    }
    HANDLE p = ::CreateNamedPipeW(reinterpret_cast<const wchar_t*>(n.data()), flags, pipeMode, maxInstances, outSize, inSize,
                                  defaultTimeout, sa ? &attr : nullptr);
    if (p == INVALID_HANDLE_VALUE) return {InvalidHandle, lastErr()};
    return {reinterpret_cast<Handle>(p), nullptr};
}

gopp::error CreateJunction(std::string_view link, std::string_view target) {
    auto [full, ferr] = syscall::FullPath(target);
    if (ferr) return ferr;
    auto [l, lerr] = syscall::UTF16FromString(link);
    if (lerr) return lerr;
    // The substitute name and the print name, each with a NUL that the
    // lengths leave out.
    std::vector<uint16> names;
    std::array<uint16, 4> at{};
    for (std::size_t k = 0; k < 2; ++k) {
        auto [u, err] = syscall::UTF16FromString((k == 0 ? std::string("\\??\\") : std::string()) + std::string(full.view()));
        if (err) return err;
        at[2 * k] = static_cast<uint16>(names.size() * 2);
        at[2 * k + 1] = static_cast<uint16>((u.size() - 1) * 2);
        names.insert(names.end(), u.begin(), u.end());
    }
    // REPARSE_DATA_BUFFER: the tag, the length of what follows the header,
    // and the MountPointReparseBuffer.
    const std::size_t length = sizeof(at) + names.size() * 2;
    if (length + 8 > MAXIMUM_REPARSE_DATA_BUFFER_SIZE) return syscall::errnoError(ERROR_FILENAME_EXCED_RANGE);
    std::vector<uint16> data = {static_cast<uint16>(IO_REPARSE_TAG_MOUNT_POINT & 0xffff), static_cast<uint16>(IO_REPARSE_TAG_MOUNT_POINT >> 16),
                                static_cast<uint16>(length), 0};
    data.insert(data.end(), at.begin(), at.end());
    data.insert(data.end(), names.begin(), names.end());
    const auto* name = reinterpret_cast<const wchar_t*>(l.data());
    if (!::CreateDirectoryW(name, nullptr)) return lastErr();
    HANDLE d = ::CreateFileW(name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    gopp::error err = d == INVALID_HANDLE_VALUE ? lastErr() : nullptr;
    if (!err) {
        DWORD n = 0;
        if (!::DeviceIoControl(d, FSCTL_SET_REPARSE_POINT, data.data(), static_cast<DWORD>(data.size() * 2), nullptr, 0, &n, nullptr)) err = lastErr();
        ::CloseHandle(d);
    }
    if (err) ::RemoveDirectoryW(name);
    return err;
}

gopp::error DisconnectNamedPipe(Handle pipe) { return ::DisconnectNamedPipe(h(pipe)) ? nullptr : lastErr(); }

gopp::error SetFileCompletionNotificationModes(Handle handle, uint8 flags) {
    return ::SetFileCompletionNotificationModes(h(handle), flags) ? nullptr : lastErr();
}

std::pair<FILE_PIPE_LOCAL_INFORMATION, gopp::error> NtQueryPipeLocalInformation(Handle pipe) {
    constexpr int FilePipeLocalInformation = 24;  // of FILE_INFORMATION_CLASS
    FILE_PIPE_LOCAL_INFORMATION info;
    IO_STATUS_BLOCK io{};
    const NTSTATUS s = ::NtQueryInformationFile(h(pipe), &io, &info, sizeof(info), static_cast<FILE_INFORMATION_CLASS>(FilePipeLocalInformation));
    if (s < 0) return {info, syscall::errnoError(static_cast<int>(::RtlNtStatusToDosError(s)))};
    return {info, nullptr};
}

gopp::error ConnectNamedPipe(Handle pipe, Overlapped* overlapped) {
    return transfer([&](DWORD*) { return ::ConnectNamedPipe(h(pipe), reinterpret_cast<OVERLAPPED*>(overlapped)); }, nullptr, overlapped);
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
