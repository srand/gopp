// The windows package of golang.org/x/sys (x/sys/windows), the part of it
// that Jolt needs on Windows: file locks (LockFileEx, UnlockFileEx), a
// volume's free space (GetDiskFreeSpaceEx), the machine's memory
// (GlobalMemoryStatusEx) and its processors (GetActiveProcessorCount);
// for its sandbox, job objects, threads, SIDs, access tokens (restricted
// ones too), ACLs and security descriptors, and AppContainers; console
// control events and console modes, file identities, and for fsnotify
// directory changes on completion ports (CreateFile, CreateIoCompletionPort,
// ReadDirectoryChanges, GetQueuedCompletionStatus). The registry is
// <gopp/sys/windows/registry.hpp>, services <gopp/sys/windows/svc.hpp>.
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
// Where go++ differs from x/sys:
// - Names are strings (UTF-8), not *uint16: GetDiskFreeSpaceEx,
//   CreateJobObject, GetNamedSecurityInfo, ...
// - SID, ACL and SECURITY_DESCRIPTOR are reference-counted objects that
//   own a copy of their bytes (ptr<SID>, ...), where x/sys's are pointers
//   into Go memory; the calls that return one return a copy (x/sys copies
//   too, into Go's heap). Pointer() gives the native pointer, for the
//   native structures (TRUSTEE_, SecurityAttributes), valid while the
//   object lives: keep it alive, as Go pins.
// - SIDAndAttributes holds a ptr<SID>; Tokengroups a vector of them.
// - Token is a struct over the handle, with x/sys's methods.
// - go++ additions that x/sys lacks: the AppContainer calls
//   (CreateAppContainerProfile, DeleteAppContainerProfile,
//   DeriveAppContainerSidFromAppContainerName) and SECURITY_CAPABILITIES,
//   CreateRestrictedToken, the integrity level of a token
//   (Token::GetIntegrityLevel, Token::SetIntegrityLevel), the CPU rate
//   and group affinity of a job (JOBOBJECT_CPU_RATE_CONTROL_INFORMATION,
//   GROUP_AFFINITY), its accounting (JOBOBJECT_BASIC_ACCOUNTING_INFORMATION)
//   IsProcessInJob, and logon sessions (LogonUser, CreateProcessWithLogon). A process is started in an AppContainer and a job
//   through syscall::SysProcAttr's go++ fields ProcThreadAttributes and
//   JobObject, which os/exec passes on.
#pragma once

#if defined(_WIN32)

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/syscall.hpp>

#include <span>
#include <string_view>
#include <tuple>
#include <vector>
#endif

// windows.h defines some of these names as macros, for its W and A
// functions: declare them under their own names whatever was included
// before. (A file that includes windows.h #undefs them to call them.)
#pragma push_macro("GetDiskFreeSpaceEx")
#pragma push_macro("CreateJobObject")
#pragma push_macro("ConvertStringSidToSid")
#pragma push_macro("ConvertSidToStringSid")
#pragma push_macro("GetNamedSecurityInfo")
#pragma push_macro("SetNamedSecurityInfo")
#pragma push_macro("CreateSemaphore")
#pragma push_macro("OpenSemaphore")
#pragma push_macro("CreateFile")
#pragma push_macro("GetFileAttributes")
#pragma push_macro("CreateNamedPipe")
#pragma push_macro("LogonUser")
#pragma push_macro("QueryDosDevice")
#pragma push_macro("GetCommandLine")
#undef CreateFile
#undef GetFileAttributes
#undef CreateNamedPipe
#undef LogonUser
#undef QueryDosDevice
#undef GetCommandLine
#undef GetDiskFreeSpaceEx
#undef CreateJobObject
#undef ConvertStringSidToSid
#undef ConvertSidToStringSid
#undef GetNamedSecurityInfo
#undef SetNamedSecurityInfo
#undef CreateSemaphore
#undef OpenSemaphore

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

// ---------------------------------------------------------------------------
// Errors, handles, processes and threads.

using syscall::ERROR_ACCESS_DENIED_;
using syscall::ERROR_ALREADY_EXISTS_;
using syscall::ERROR_FILE_NOT_FOUND_;
using syscall::ERROR_INSUFFICIENT_BUFFER_;
using syscall::ERROR_PROC_NOT_FOUND_;
using syscall::ERROR_MORE_DATA_;
using syscall::ERROR_OPERATION_ABORTED_;
// windows.ERROR_INVALID_PARAMETER
extern const error ERROR_INVALID_PARAMETER_;  // 87
// windows.ERROR_NOT_SUPPORTED
extern const error ERROR_NOT_SUPPORTED_;  // 50
// windows.ERROR_CALL_NOT_IMPLEMENTED
extern const error ERROR_CALL_NOT_IMPLEMENTED_;  // 120
// windows.ERROR_OBJECT_NOT_FOUND: SECURITY_DESCRIPTOR's DACL, Owner, ...
// when the descriptor has none.
extern const error ERROR_OBJECT_NOT_FOUND_;  // 4312

using syscall::InvalidHandle;

// windows.CloseHandle
gopp::error CloseHandle(Handle h);
// windows.CurrentProcess: the pseudo-handle of this process.
constexpr Handle CurrentProcess() noexcept { return ~Handle(0); }
// windows.CurrentThread: the pseudo-handle of this thread.
constexpr Handle CurrentThread() noexcept { return ~Handle(1); }
// windows.GetCurrentProcessId
uint32 GetCurrentProcessId() noexcept;

using syscall::GetExitCodeProcess;
using syscall::OpenProcess;
using syscall::TerminateProcess;
using syscall::WaitForSingleObject;
using syscall::INFINITE_;
using syscall::WAIT_FAILED_;
using syscall::WAIT_OBJECT_0_;
using syscall::WAIT_TIMEOUT_;
using syscall::CREATE_NEW_PROCESS_GROUP_;
using syscall::CREATE_SUSPENDED_;
inline constexpr uint32 CREATE_NO_WINDOW_ = 0x08000000;
inline constexpr uint32 NORMAL_PRIORITY_CLASS_ = 0x00000020;
inline constexpr uint32 HIGH_PRIORITY_CLASS_ = 0x00000080;
using syscall::PROCESS_QUERY_LIMITED_INFORMATION_;
using syscall::PROCESS_TERMINATE_;
using syscall::SYNCHRONIZE_;
inline constexpr uint32 PROCESS_SET_QUOTA_ = 0x0100;
inline constexpr uint32 PROCESS_ALL_ACCESS_ = 0x001FFFFF;

// windows.ResumeThread: the thread's previous suspend count.
std::pair<uint32, gopp::error> ResumeThread(Handle thread);
// windows.SuspendThread: the thread's previous suspend count.
std::pair<uint32, gopp::error> SuspendThread(Handle thread);

// windows.CTRL_C_EVENT and friends: the console's control events.
inline constexpr uint32 CTRL_C_EVENT_ = 0;
inline constexpr uint32 CTRL_BREAK_EVENT_ = 1;
inline constexpr uint32 CTRL_CLOSE_EVENT_ = 2;
inline constexpr uint32 CTRL_LOGOFF_EVENT_ = 5;
inline constexpr uint32 CTRL_SHUTDOWN_EVENT_ = 6;
// windows.GenerateConsoleCtrlEvent: sends ctrlEvent to the process group
// processGroupID (the pid of a process started with
// CREATE_NEW_PROCESS_GROUP_) of this process's console; CTRL_C_EVENT_
// can't be sent to a group, only CTRL_BREAK_EVENT_.
gopp::error GenerateConsoleCtrlEvent(uint32 ctrlEvent, uint32 processGroupID);

// windows.ENABLE_PROCESSED_INPUT and friends: a console input handle's
// modes (GetConsoleMode, SetConsoleMode).
inline constexpr uint32 ENABLE_PROCESSED_INPUT_ = 0x1;
inline constexpr uint32 ENABLE_LINE_INPUT_ = 0x2;
inline constexpr uint32 ENABLE_ECHO_INPUT_ = 0x4;
inline constexpr uint32 ENABLE_WINDOW_INPUT_ = 0x8;
inline constexpr uint32 ENABLE_MOUSE_INPUT_ = 0x10;
inline constexpr uint32 ENABLE_INSERT_MODE_ = 0x20;
inline constexpr uint32 ENABLE_QUICK_EDIT_MODE_ = 0x40;
inline constexpr uint32 ENABLE_EXTENDED_FLAGS_ = 0x80;
inline constexpr uint32 ENABLE_AUTO_POSITION_ = 0x100;
inline constexpr uint32 ENABLE_VIRTUAL_TERMINAL_INPUT_ = 0x200;
// windows.ENABLE_PROCESSED_OUTPUT and friends: a console screen buffer's
// (output handle's) modes. ENABLE_VIRTUAL_TERMINAL_PROCESSING_ makes the
// console interpret VT escape sequences (colours, cursor movement), on
// Windows 10 1511 and later.
inline constexpr uint32 ENABLE_PROCESSED_OUTPUT_ = 0x1;
inline constexpr uint32 ENABLE_WRAP_AT_EOL_OUTPUT_ = 0x2;
inline constexpr uint32 ENABLE_VIRTUAL_TERMINAL_PROCESSING_ = 0x4;
inline constexpr uint32 DISABLE_NEWLINE_AUTO_RETURN_ = 0x8;
inline constexpr uint32 ENABLE_LVB_GRID_WORLDWIDE_ = 0x10;
// windows.GetConsoleMode: the modes of a console handle (input or screen
// buffer). A handle that isn't a console's fails (ERROR_INVALID_HANDLE),
// which is how x/term's IsTerminal tells a console.
gopp::error GetConsoleMode(Handle console, uint32* mode);
// windows.SetConsoleMode: sets the modes of a console handle. A mode the
// console doesn't support (ENABLE_VIRTUAL_TERMINAL_PROCESSING_ before
// Windows 10) fails with ERROR_INVALID_PARAMETER_ and changes nothing.
gopp::error SetConsoleMode(Handle console, uint32 mode);

// The attributes of a process's attribute list (UpdateProcThreadAttribute),
// for syscall::SysProcAttr's ProcThreadAttributes. StartProcess sets
// PARENT_PROCESS and HANDLE_LIST itself. SECURITY_CAPABILITIES, JOB_LIST,
// CHILD_PROCESS_POLICY and ALL_APPLICATION_PACKAGES_POLICY are go++'s
// (x/sys doesn't name them).
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_PARENT_PROCESS_ = 0x00020000;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_HANDLE_LIST_ = 0x00020002;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_GROUP_AFFINITY_ = 0x00030003;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_PREFERRED_NODE_ = 0x00020004;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_IDEAL_PROCESSOR_ = 0x00030005;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY_ = 0x00020007;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES_ = 0x00020009;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_PROTECTION_LEVEL_ = 0x0002000b;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_JOB_LIST_ = 0x0002000d;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY_ = 0x0002000e;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY_ = 0x0002000f;
inline constexpr uintptr PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE_ = 0x00020016;
// The values of PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY_ (a uint32).
inline constexpr uint32 PROCESS_CREATION_CHILD_PROCESS_RESTRICTED_ = 0x01;
inline constexpr uint32 PROCESS_CREATION_CHILD_PROCESS_OVERRIDE_ = 0x02;
// The value of PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY_ (a
// uint32) that leaves an AppContainer out of ALL APPLICATION PACKAGES: a
// "less privileged" AppContainer, which reads only what grants it or ALL
// RESTRICTED APPLICATION PACKAGES access.
inline constexpr uint32 PROCESS_CREATION_ALL_APPLICATION_PACKAGES_OPT_OUT_ = 0x01;

// windows.SecurityAttributes: SECURITY_ATTRIBUTES. SecurityDescriptor is
// a SECURITY_DESCRIPTOR's Pointer() (or null).
struct SecurityAttributes {
    uint32 Length = 0;
    const void* SecurityDescriptor = nullptr;
    uint32 InheritHandle = 0;
};

// go++: ntdll's NtCreateSymbolicLinkObject: a link name in the object
// directory dir to the object target, which lives until the handle is closed.
std::pair<Handle, gopp::error> NtCreateSymbolicLinkObject(Handle dir, std::string_view name, std::string_view target,
                                                          const SecurityAttributes* attr);

// go++: ntdll's NtOpenDirectoryObject: the object directory name, closed with
// CloseHandle. "\\??" is this process's own logon session's, where Windows
// looks a device's name up (a drive's letter, NUL, pipe) before the machine's.
inline constexpr uint32 DIRECTORY_QUERY_ = 0x1;
inline constexpr uint32 DIRECTORY_TRAVERSE_ = 0x2;
inline constexpr uint32 DIRECTORY_CREATE_OBJECT_ = 0x4;
inline constexpr uint32 DIRECTORY_CREATE_SUBDIRECTORY_ = 0x8;
std::pair<Handle, gopp::error> NtOpenDirectoryObject(std::string_view name, uint32 access);

// windows.GetCommandLine: the command line this process was started with, as
// it is; a string in place of Go's *uint16.
string GetCommandLine();

// windows.QueryDosDevice: what the device name name ("C:") leads to in the
// object manager, "\\Device\\HarddiskVolume3", or "\\??\\C:\\dir" for a drive
// that subst made. Its current target only.
std::pair<string, gopp::error> QueryDosDevice(std::string_view name);

// ---------------------------------------------------------------------------
// File identities.

using syscall::ByHandleFileInformation;
// windows.GetFileInformationByHandle: among others the volume's serial
// number and the file's index, which identify the file (os.SameFile
// compares them).
using syscall::GetFileInformationByHandle;

// windows.FILE_ID_INFO: the 128-bit file id, unique on ReFS too, where
// the 64-bit index of ByHandleFileInformation may not be.
struct FILE_ID_INFO {
    uint64 VolumeSerialNumber = 0;
    uint8 FileId[16] = {};
};
// windows.FileIdInfo, for GetFileInformationByHandleEx.
inline constexpr uint32 FileIdInfo = 18;
// windows.GetFileInformationByHandleEx
gopp::error GetFileInformationByHandleEx(Handle handle, uint32 cls, void* outBuffer, uint32 outBufferLen);

// ---------------------------------------------------------------------------
// Job objects.

// windows.JOBOBJECT_BASIC_LIMIT_INFORMATION
struct JOBOBJECT_BASIC_LIMIT_INFORMATION {
    int64 PerProcessUserTimeLimit = 0;
    int64 PerJobUserTimeLimit = 0;
    uint32 LimitFlags = 0;
    uintptr MinimumWorkingSetSize = 0;
    uintptr MaximumWorkingSetSize = 0;
    uint32 ActiveProcessLimit = 0;
    uintptr Affinity = 0;
    uint32 PriorityClass = 0;
    uint32 SchedulingClass = 0;
};

// windows.IO_COUNTERS
struct IO_COUNTERS {
    uint64 ReadOperationCount = 0;
    uint64 WriteOperationCount = 0;
    uint64 OtherOperationCount = 0;
    uint64 ReadTransferCount = 0;
    uint64 WriteTransferCount = 0;
    uint64 OtherTransferCount = 0;
};

// windows.JOBOBJECT_EXTENDED_LIMIT_INFORMATION
struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION {
    JOBOBJECT_BASIC_LIMIT_INFORMATION BasicLimitInformation;
    IO_COUNTERS IoInfo;
    uintptr ProcessMemoryLimit = 0;
    uintptr JobMemoryLimit = 0;
    uintptr PeakProcessMemoryUsed = 0;
    uintptr PeakJobMemoryUsed = 0;
};

// windows.JOBOBJECT_BASIC_UI_RESTRICTIONS
struct JOBOBJECT_BASIC_UI_RESTRICTIONS {
    uint32 UIRestrictionsClass = 0;
};

// go++: JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, the job's times (100 ns
// units) and processes (JobObjectBasicAccountingInformation).
struct JOBOBJECT_BASIC_ACCOUNTING_INFORMATION {
    int64 TotalUserTime = 0;
    int64 TotalKernelTime = 0;
    int64 ThisPeriodTotalUserTime = 0;
    int64 ThisPeriodTotalKernelTime = 0;
    uint32 TotalPageFaultCount = 0;
    uint32 TotalProcesses = 0;
    uint32 ActiveProcesses = 0;
    uint32 TotalTerminatedProcesses = 0;
};

// go++: JOBOBJECT_CPU_RATE_CONTROL_INFORMATION
// (JobObjectCpuRateControlInformation). Value is CpuRate (with
// JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP_: the share of the machine's CPU
// time, in 1/100 of a percent), Weight (with ..._WEIGHT_BASED_, 1 to 9),
// or MinRate | MaxRate << 16 (with ..._MIN_MAX_RATE_), as the C union.
struct JOBOBJECT_CPU_RATE_CONTROL_INFORMATION {
    uint32 ControlFlags = 0;
    uint32 Value = 0;
};
inline constexpr uint32 JOB_OBJECT_CPU_RATE_CONTROL_ENABLE_ = 0x1;
inline constexpr uint32 JOB_OBJECT_CPU_RATE_CONTROL_WEIGHT_BASED_ = 0x2;
inline constexpr uint32 JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP_ = 0x4;
inline constexpr uint32 JOB_OBJECT_CPU_RATE_CONTROL_NOTIFY_ = 0x8;
inline constexpr uint32 JOB_OBJECT_CPU_RATE_CONTROL_MIN_MAX_RATE_ = 0x10;

// go++: GROUP_AFFINITY, the processors of a processor group, for
// JobObjectGroupInformationEx (an array, one a group) and
// PROC_THREAD_ATTRIBUTE_GROUP_AFFINITY_.
struct GROUP_AFFINITY {
    uintptr Mask = 0;
    uint16 Group = 0;
    uint16 Reserved[3] = {};
};

// windows.JOB_OBJECT_LIMIT_*: JOBOBJECT_BASIC_LIMIT_INFORMATION's
// LimitFlags.
inline constexpr uint32 JOB_OBJECT_LIMIT_ACTIVE_PROCESS_ = 0x00000008;
inline constexpr uint32 JOB_OBJECT_LIMIT_AFFINITY_ = 0x00000010;
inline constexpr uint32 JOB_OBJECT_LIMIT_BREAKAWAY_OK_ = 0x00000800;
inline constexpr uint32 JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION_ = 0x00000400;
inline constexpr uint32 JOB_OBJECT_LIMIT_JOB_MEMORY_ = 0x00000200;
inline constexpr uint32 JOB_OBJECT_LIMIT_JOB_TIME_ = 0x00000004;
inline constexpr uint32 JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE_ = 0x00002000;
inline constexpr uint32 JOB_OBJECT_LIMIT_PRESERVE_JOB_TIME_ = 0x00000040;
inline constexpr uint32 JOB_OBJECT_LIMIT_PRIORITY_CLASS_ = 0x00000020;
inline constexpr uint32 JOB_OBJECT_LIMIT_PROCESS_MEMORY_ = 0x00000100;
inline constexpr uint32 JOB_OBJECT_LIMIT_PROCESS_TIME_ = 0x00000002;
inline constexpr uint32 JOB_OBJECT_LIMIT_SCHEDULING_CLASS_ = 0x00000080;
inline constexpr uint32 JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK_ = 0x00001000;
inline constexpr uint32 JOB_OBJECT_LIMIT_SUBSET_AFFINITY_ = 0x00004000;
inline constexpr uint32 JOB_OBJECT_LIMIT_WORKINGSET_ = 0x00000001;

// windows.JOB_OBJECT_UILIMIT_*
inline constexpr uint32 JOB_OBJECT_UILIMIT_DESKTOP_ = 0x00000040;
inline constexpr uint32 JOB_OBJECT_UILIMIT_DISPLAYSETTINGS_ = 0x00000010;
inline constexpr uint32 JOB_OBJECT_UILIMIT_EXITWINDOWS_ = 0x00000080;
inline constexpr uint32 JOB_OBJECT_UILIMIT_GLOBALATOMS_ = 0x00000020;
inline constexpr uint32 JOB_OBJECT_UILIMIT_HANDLES_ = 0x00000001;
inline constexpr uint32 JOB_OBJECT_UILIMIT_READCLIPBOARD_ = 0x00000002;
inline constexpr uint32 JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS_ = 0x00000008;
inline constexpr uint32 JOB_OBJECT_UILIMIT_WRITECLIPBOARD_ = 0x00000004;

// windows.JobObject*: the information classes of QueryInformationJobObject
// and SetInformationJobObject.
inline constexpr uint32 JobObjectBasicAccountingInformation = 1;
inline constexpr uint32 JobObjectBasicLimitInformation = 2;
inline constexpr uint32 JobObjectBasicProcessIdList = 3;
inline constexpr uint32 JobObjectBasicUIRestrictions = 4;
inline constexpr uint32 JobObjectSecurityLimitInformation = 5;
inline constexpr uint32 JobObjectEndOfJobTimeInformation = 6;
inline constexpr uint32 JobObjectAssociateCompletionPortInformation = 7;
inline constexpr uint32 JobObjectBasicAndIoAccountingInformation = 8;
inline constexpr uint32 JobObjectExtendedLimitInformation = 9;
inline constexpr uint32 JobObjectGroupInformation = 11;
inline constexpr uint32 JobObjectNotificationLimitInformation = 12;
inline constexpr uint32 JobObjectLimitViolationInformation = 13;
inline constexpr uint32 JobObjectGroupInformationEx = 14;
inline constexpr uint32 JobObjectCpuRateControlInformation = 15;
inline constexpr uint32 JobObjectNetRateControlInformation = 32;
inline constexpr uint32 JobObjectNotificationLimitInformation2 = 33;
inline constexpr uint32 JobObjectLimitViolationInformation2 = 34;

// windows.CreateJobObject: a new job object, named name unless it is
// empty, or the existing one of that name (the error is then nil, and
// syscall::GetLastError() ERROR_ALREADY_EXISTS_, as for CreateJobObjectW).
std::pair<Handle, gopp::error> CreateJobObject(const SecurityAttributes* jobAttr, std::string_view name);
// Semaphores, as kernel32 has them (x/sys/windows has none): GNU make's
// jobserver on Windows is a named semaphore, one count per free slot.
inline constexpr uint32 SEMAPHORE_MODIFY_STATE_ = 0x0002;
inline constexpr uint32 SEMAPHORE_ALL_ACCESS_ = 0x001F0003;
// go++: CreateSemaphore (CreateSemaphoreW): a new semaphore with
// initialCount of maximumCount counts free, named name unless it is empty,
// or the existing one of that name (the error is then nil, and
// syscall::GetLastError() ERROR_ALREADY_EXISTS_).
std::pair<Handle, gopp::error> CreateSemaphore(const SecurityAttributes* sa, int32 initialCount, int32 maximumCount,
                                               std::string_view name);
// go++: OpenSemaphore (OpenSemaphoreW): the semaphore of that name, with
// desiredAccess (SYNCHRONIZE_ to wait on it, SEMAPHORE_MODIFY_STATE_ to
// release it); ERROR_FILE_NOT_FOUND_ if there is none.
std::pair<Handle, gopp::error> OpenSemaphore(uint32 desiredAccess, bool inheritHandle, std::string_view name);
// go++: ReleaseSemaphore: gives back releaseCount counts; the count before
// in *previousCount unless it is null. ERROR_TOO_MANY_POSTS_ if that would
// exceed its maximum count. A count is taken by waiting on the semaphore
// (WaitForSingleObject).
gopp::error ReleaseSemaphore(Handle semaphore, int32 releaseCount, int32* previousCount);
// windows.ERROR_TOO_MANY_POSTS
extern const error ERROR_TOO_MANY_POSTS_;  // 298

// windows.AssignProcessToJobObject: process (with PROCESS_SET_QUOTA_ and
// PROCESS_TERMINATE_ access) joins the job, and so will the processes it
// starts. See syscall::SysProcAttr's JobObject for doing it before the
// process runs.
gopp::error AssignProcessToJobObject(Handle job, Handle process);
// windows.TerminateJobObject: ends every process of the job, with
// exitCode.
gopp::error TerminateJobObject(Handle job, uint32 exitCode);
// windows.QueryInformationJobObject: info is a JOBOBJECT_ structure of
// class's.
gopp::error QueryInformationJobObject(Handle job, int32 cls, void* info, uint32 infoLen, uint32* retlen);
// windows.SetInformationJobObject: info is a JOBOBJECT_ structure of
// class's (x/sys takes it as a uintptr).
std::pair<int, gopp::error> SetInformationJobObject(Handle job, uint32 cls, const void* info, uint32 infoLen);
// go++: IsProcessInJob, whether process is in job (or, with job 0, in
// any job).
gopp::error IsProcessInJob(Handle process, Handle job, bool* result);

// ---------------------------------------------------------------------------
// Security identifiers (SIDs).

// windows.SID: a security identifier, which identifies a user, a group,
// an AppContainer, an integrity level... go++'s owns a copy of its bytes.
class SID final : public object {
public:
    // Takes a copy of the SID at p, a native PSID.
    explicit SID(const void* p);

    // windows.(*SID).String: the SID's string form (S-1-5-...), or "" if
    // it can't be converted.
    string String() const;
    // windows.(*SID).Len: its length in bytes.
    int Len() const noexcept { return static_cast<int>(b_.size()); }
    // windows.(*SID).Copy
    std::pair<ptr<SID>, gopp::error> Copy() const;
    // windows.(*SID).Equals
    bool Equals(const ptr<SID>& sid2) const noexcept;
    // windows.(*SID).IsValid
    bool IsValid() const noexcept;
    // windows.(*SID).IsWellKnown
    bool IsWellKnown(uint32 sidType) const noexcept;
    // windows.(*SID).SubAuthorityCount
    uint8 SubAuthorityCount() const noexcept;
    // windows.(*SID).SubAuthority
    uint32 SubAuthority(uint32 idx) const noexcept;
    // windows.(*SID).LookupAccount: the name of the account the SID is, its
    // domain ("BUILTIN" and "Users" for S-1-5-32-545) and its SID_NAME_USE
    // type, as system (this machine if empty) knows them
    // (LookupAccountSidW).
    std::tuple<string, string, uint32, gopp::error> LookupAccount(std::string_view system) const;
    // go++: the native PSID, valid while this SID lives.
    void* Pointer() const noexcept { return const_cast<uint8*>(b_.data()); }

private:
    std::vector<uint8> b_;
};

// windows.StringToSid: the SID of its string form (S-1-5-32-544, or an
// SDDL alias such as "BA" or "AC").
std::pair<ptr<SID>, gopp::error> StringToSid(std::string_view s);
// windows.ConvertStringSidToSid: StringToSid (x/sys's takes and returns
// native pointers).
std::pair<ptr<SID>, gopp::error> ConvertStringSidToSid(std::string_view stringSid);
// windows.ConvertSidToStringSid: the SID's string form, or the error.
std::pair<string, gopp::error> ConvertSidToStringSid(const ptr<SID>& sid);

// windows.WELL_KNOWN_SID_TYPE
using WELL_KNOWN_SID_TYPE = uint32;
// The well-known SIDs Jolt uses, of x/sys's WELL_KNOWN_SID_TYPE values.
inline constexpr WELL_KNOWN_SID_TYPE WinNullSid = 0;
inline constexpr WELL_KNOWN_SID_TYPE WinWorldSid = 1;
inline constexpr WELL_KNOWN_SID_TYPE WinLocalSid = 2;
inline constexpr WELL_KNOWN_SID_TYPE WinCreatorOwnerSid = 3;
inline constexpr WELL_KNOWN_SID_TYPE WinCreatorGroupSid = 4;
inline constexpr WELL_KNOWN_SID_TYPE WinNetworkSid = 13;
inline constexpr WELL_KNOWN_SID_TYPE WinInteractiveSid = 15;
inline constexpr WELL_KNOWN_SID_TYPE WinAuthenticatedUserSid = 17;
inline constexpr WELL_KNOWN_SID_TYPE WinRestrictedCodeSid = 18;
inline constexpr WELL_KNOWN_SID_TYPE WinLocalSystemSid = 22;
inline constexpr WELL_KNOWN_SID_TYPE WinLocalServiceSid = 23;
inline constexpr WELL_KNOWN_SID_TYPE WinNetworkServiceSid = 24;
inline constexpr WELL_KNOWN_SID_TYPE WinBuiltinDomainSid = 25;
inline constexpr WELL_KNOWN_SID_TYPE WinBuiltinAdministratorsSid = 26;
inline constexpr WELL_KNOWN_SID_TYPE WinBuiltinUsersSid = 27;
inline constexpr WELL_KNOWN_SID_TYPE WinBuiltinGuestsSid = 28;
inline constexpr WELL_KNOWN_SID_TYPE WinUntrustedLabelSid = 65;
inline constexpr WELL_KNOWN_SID_TYPE WinLowLabelSid = 66;
inline constexpr WELL_KNOWN_SID_TYPE WinMediumLabelSid = 67;
inline constexpr WELL_KNOWN_SID_TYPE WinHighLabelSid = 68;
inline constexpr WELL_KNOWN_SID_TYPE WinSystemLabelSid = 69;
inline constexpr WELL_KNOWN_SID_TYPE WinWriteRestrictedCodeSid = 70;
inline constexpr WELL_KNOWN_SID_TYPE WinCreatorOwnerRightsSid = 71;
inline constexpr WELL_KNOWN_SID_TYPE WinMediumPlusLabelSid = 79;
inline constexpr WELL_KNOWN_SID_TYPE WinLocalLogonSid = 80;
inline constexpr WELL_KNOWN_SID_TYPE WinApplicationPackageAuthoritySid = 83;
// ALL APPLICATION PACKAGES (S-1-15-2-1): every AppContainer is in it.
inline constexpr WELL_KNOWN_SID_TYPE WinBuiltinAnyPackageSid = 84;
inline constexpr WELL_KNOWN_SID_TYPE WinCapabilityInternetClientSid = 85;
inline constexpr WELL_KNOWN_SID_TYPE WinCapabilityInternetClientServerSid = 86;
inline constexpr WELL_KNOWN_SID_TYPE WinCapabilityPrivateNetworkClientServerSid = 87;
inline constexpr WELL_KNOWN_SID_TYPE WinLocalAccountSid = 105;
inline constexpr WELL_KNOWN_SID_TYPE WinLocalAccountAndAdministratorSid = 106;

// windows.CreateWellKnownSid: the well-known SID of sidType, for this
// machine.
std::pair<ptr<SID>, gopp::error> CreateWellKnownSid(WELL_KNOWN_SID_TYPE sidType);

// windows.SIDAndAttributes: a SID with its SE_GROUP_ attributes.
struct SIDAndAttributes {
    ptr<SID> Sid;
    uint32 Attributes = 0;
};

// windows.SE_GROUP_*: a group's attributes in a token.
inline constexpr uint32 SE_GROUP_MANDATORY_ = 0x00000001;
inline constexpr uint32 SE_GROUP_ENABLED_BY_DEFAULT_ = 0x00000002;
inline constexpr uint32 SE_GROUP_ENABLED_ = 0x00000004;
inline constexpr uint32 SE_GROUP_OWNER_ = 0x00000008;
inline constexpr uint32 SE_GROUP_USE_FOR_DENY_ONLY_ = 0x00000010;
inline constexpr uint32 SE_GROUP_INTEGRITY_ = 0x00000020;
inline constexpr uint32 SE_GROUP_INTEGRITY_ENABLED_ = 0x00000040;
inline constexpr uint32 SE_GROUP_LOGON_ID_ = 0xC0000000;
inline constexpr uint32 SE_GROUP_RESOURCE_ = 0x20000000;

// ---------------------------------------------------------------------------
// Access tokens.

// The access rights of a token.
inline constexpr uint32 TOKEN_ASSIGN_PRIMARY_ = 0x0001;
inline constexpr uint32 TOKEN_DUPLICATE_ = 0x0002;
inline constexpr uint32 TOKEN_IMPERSONATE_ = 0x0004;
inline constexpr uint32 TOKEN_QUERY_ = 0x0008;
inline constexpr uint32 TOKEN_QUERY_SOURCE_ = 0x0010;
inline constexpr uint32 TOKEN_ADJUST_PRIVILEGES_ = 0x0020;
inline constexpr uint32 TOKEN_ADJUST_GROUPS_ = 0x0040;
inline constexpr uint32 TOKEN_ADJUST_DEFAULT_ = 0x0080;
inline constexpr uint32 TOKEN_ADJUST_SESSIONID_ = 0x0100;
inline constexpr uint32 TOKEN_ALL_ACCESS_ = 0x000F01FF;

// windows.Token*: the information classes of GetTokenInformation.
inline constexpr uint32 TokenUser = 1;
inline constexpr uint32 TokenGroups = 2;
inline constexpr uint32 TokenPrivileges = 3;
inline constexpr uint32 TokenOwner = 4;
inline constexpr uint32 TokenPrimaryGroup = 5;
inline constexpr uint32 TokenDefaultDacl = 6;
inline constexpr uint32 TokenSource = 7;
inline constexpr uint32 TokenType = 8;
inline constexpr uint32 TokenImpersonationLevel = 9;
inline constexpr uint32 TokenStatistics = 10;
inline constexpr uint32 TokenRestrictedSids = 11;
inline constexpr uint32 TokenSessionId = 12;
inline constexpr uint32 TokenElevationType = 18;
inline constexpr uint32 TokenLinkedToken = 19;
inline constexpr uint32 TokenElevation = 20;
inline constexpr uint32 TokenHasRestrictions = 21;
inline constexpr uint32 TokenIntegrityLevel = 25;
inline constexpr uint32 TokenIsAppContainer = 29;
inline constexpr uint32 TokenCapabilities = 30;
inline constexpr uint32 TokenAppContainerSid = 31;
inline constexpr uint32 TokenAppContainerNumber = 32;

// windows.TokenPrimary and TokenImpersonation: a token's type
// (DuplicateTokenEx).
inline constexpr uint32 TokenPrimary = 1;
inline constexpr uint32 TokenImpersonation = 2;
// windows.Security*: impersonation levels.
inline constexpr uint32 SecurityAnonymous = 0;
inline constexpr uint32 SecurityIdentification = 1;
inline constexpr uint32 SecurityImpersonation = 2;
inline constexpr uint32 SecurityDelegation = 3;

// windows.LUID
struct LUID {
    uint32 LowPart = 0;
    int32 HighPart = 0;
};
// windows.LUIDAndAttributes
struct LUIDAndAttributes {
    LUID Luid;
    uint32 Attributes = 0;
};

// windows.Tokenuser
struct Tokenuser {
    SIDAndAttributes User;
};
// windows.Tokengroups: go++'s holds the groups in a vector.
struct Tokengroups {
    std::vector<SIDAndAttributes> Groups;
    // windows.(*Tokengroups).AllGroups
    const std::vector<SIDAndAttributes>& AllGroups() const noexcept { return Groups; }
};
// windows.Tokenmandatorylabel: a token's integrity level (TokenIntegrityLevel),
// a SID of WinLowLabelSid, WinMediumLabelSid, ... with SE_GROUP_INTEGRITY_.
struct Tokenmandatorylabel {
    SIDAndAttributes Label;
};

// windows.Token: an access token, which says who a process is and what it
// may do.
struct Token {
    Handle Value = 0;

    constexpr Token() noexcept = default;
    constexpr explicit Token(Handle h) noexcept : Value(h) {}
    // The handle, for syscall::SysProcAttr's Token.
    constexpr operator Handle() const noexcept { return Value; }

    // windows.(Token).Close
    gopp::error Close() const;
    // windows.(Token).GetTokenUser
    std::pair<Tokenuser, gopp::error> GetTokenUser() const;
    // windows.(Token).GetTokenGroups
    std::pair<Tokengroups, gopp::error> GetTokenGroups() const;
    // windows.(Token).IsElevated
    bool IsElevated() const;
    // windows.(Token).IsMember: whether sid is an enabled group of the
    // token (CheckTokenMembership; the token must be an impersonation
    // token, as DuplicateTokenEx makes).
    std::pair<bool, gopp::error> IsMember(const ptr<SID>& sid) const;
    // windows.(Token).IsRestricted: whether the token has restricting SIDs
    // (CreateRestrictedToken's sidsToRestrict).
    std::pair<bool, gopp::error> IsRestricted() const;
    // go++: the token's integrity level (TokenIntegrityLevel).
    std::pair<Tokenmandatorylabel, gopp::error> GetIntegrityLevel() const;
    // go++: lowers the token's integrity level to label, a SID such as
    // CreateWellKnownSid(WinLowLabelSid) (SetTokenInformation with
    // TokenIntegrityLevel; the token needs TOKEN_ADJUST_DEFAULT_).
    gopp::error SetIntegrityLevel(const ptr<SID>& label) const;
    // go++: whether the token is an AppContainer's (TokenIsAppContainer).
    std::pair<bool, gopp::error> IsAppContainer() const;
    // go++: the AppContainer's SID of an AppContainer's token
    // (TokenAppContainerSid), nil for another token.
    std::pair<ptr<SID>, gopp::error> GetAppContainerSid() const;
};

// windows.GetCurrentProcessToken: the pseudo-token of this process, which
// needn't be closed.
constexpr Token GetCurrentProcessToken() noexcept { return Token(~Handle(3)); }

// windows.OpenProcessToken
gopp::error OpenProcessToken(Handle process, uint32 access, Token* token);
// windows.GetTokenInformation: the raw information of infoClass
// (Tokenuser and friends' native structures).
gopp::error GetTokenInformation(Token token, uint32 infoClass, void* info, uint32 infoLen, uint32* returnedLen);
// windows.SetTokenInformation
gopp::error SetTokenInformation(Token token, uint32 infoClass, const void* info, uint32 infoLen);
// windows.DuplicateTokenEx
gopp::error DuplicateTokenEx(Token existingToken, uint32 desiredAccess, const SecurityAttributes* tokenAttributes,
                             uint32 impersonationLevel, uint32 tokenType, Token* newToken);

// go++: CreateRestrictedToken's flags.
inline constexpr uint32 DISABLE_MAX_PRIVILEGE_ = 0x1;
inline constexpr uint32 SANDBOX_INERT_ = 0x2;
inline constexpr uint32 LUA_TOKEN_ = 0x4;
inline constexpr uint32 WRITE_RESTRICTED_ = 0x8;

// go++: CreateRestrictedToken (x/sys lacks it), a primary token made from
// existingToken (with TOKEN_DUPLICATE_ access) with sidsToDisable as
// deny-only groups, privilegesToDelete deleted (all but
// SeChangeNotifyPrivilege with DISABLE_MAX_PRIVILEGE_), and, if
// sidsToRestrict isn't empty, an access check that must pass for both the
// token's groups and sidsToRestrict (for writes only, with
// WRITE_RESTRICTED_).
gopp::error CreateRestrictedToken(Token existingToken, uint32 flags, std::span<const SIDAndAttributes> sidsToDisable,
                                  std::span<const LUIDAndAttributes> privilegesToDelete,
                                  std::span<const SIDAndAttributes> sidsToRestrict, Token* newToken);

// ---------------------------------------------------------------------------
// Logon sessions (go++'s: x/sys has none).

// go++: LogonUserW. With LOGON32_LOGON_NEW_CREDENTIALS_ and
// LOGON32_PROVIDER_WINNT50_ it takes any name and password: the token is this
// process's user's, in a logon session of its own. A process with such a
// token (syscall::SysProcAttr::Token) needs the caller to have
// SeAssignPrimaryTokenPrivilege, as a service that runs as LocalSystem has.
inline constexpr uint32 LOGON32_LOGON_NEW_CREDENTIALS_ = 9;
inline constexpr uint32 LOGON32_PROVIDER_WINNT50_ = 3;
std::pair<Token, gopp::error> LogonUser(std::string_view username, std::string_view domain, std::string_view password,
                                        uint32 logonType, uint32 logonProvider);
// go++: CreateProcessWithLogonW: starts commandLine in a new logon session,
// in the directory dir (this process's if empty) with the environment
// Windows makes for the user, and returns its handle and id. files are its standard input,
// output and error (0 for none); it inherits no other handle. With
// LOGON_NETCREDENTIALS_ONLY_ any name and password will do: the process runs
// as this process's user, with other credentials on the network only. It
// needs no privilege, but Windows's service Secondary Logon, and LocalSystem
// can't call it. commandLine holds at most 1024 characters.
inline constexpr uint32 LOGON_WITH_PROFILE_ = 1;
inline constexpr uint32 LOGON_NETCREDENTIALS_ONLY_ = 2;
std::tuple<Handle, uint32, gopp::error> CreateProcessWithLogon(std::string_view username, std::string_view domain,
                                                               std::string_view password, uint32 logonFlags,
                                                               std::string_view commandLine, uint32 creationFlags,
                                                               std::string_view dir, std::span<const Handle, 3> files);

// ---------------------------------------------------------------------------
// Access control lists and security descriptors.

using ACCESS_MASK = uint32;

// Access rights.
inline constexpr ACCESS_MASK DELETE_ = 0x00010000;
inline constexpr ACCESS_MASK READ_CONTROL_ = 0x00020000;
inline constexpr ACCESS_MASK WRITE_DAC_ = 0x00040000;
inline constexpr ACCESS_MASK WRITE_OWNER_ = 0x00080000;
inline constexpr ACCESS_MASK STANDARD_RIGHTS_REQUIRED_ = 0x000F0000;
inline constexpr ACCESS_MASK STANDARD_RIGHTS_READ_ = READ_CONTROL_;
inline constexpr ACCESS_MASK STANDARD_RIGHTS_WRITE_ = READ_CONTROL_;
inline constexpr ACCESS_MASK STANDARD_RIGHTS_EXECUTE_ = READ_CONTROL_;
inline constexpr ACCESS_MASK STANDARD_RIGHTS_ALL_ = 0x001F0000;
inline constexpr ACCESS_MASK MAXIMUM_ALLOWED_ = 0x02000000;
inline constexpr ACCESS_MASK GENERIC_READ_ = 0x80000000;
inline constexpr ACCESS_MASK GENERIC_WRITE_ = 0x40000000;
inline constexpr ACCESS_MASK GENERIC_EXECUTE_ = 0x20000000;
inline constexpr ACCESS_MASK GENERIC_ALL_ = 0x10000000;
// A file's and a directory's access rights.
inline constexpr ACCESS_MASK FILE_READ_DATA_ = 0x0001;
inline constexpr ACCESS_MASK FILE_LIST_DIRECTORY_ = 0x0001;
inline constexpr ACCESS_MASK FILE_WRITE_DATA_ = 0x0002;
inline constexpr ACCESS_MASK FILE_ADD_FILE_ = 0x0002;
inline constexpr ACCESS_MASK FILE_APPEND_DATA_ = 0x0004;
inline constexpr ACCESS_MASK FILE_ADD_SUBDIRECTORY_ = 0x0004;
inline constexpr ACCESS_MASK FILE_READ_EA_ = 0x0008;
inline constexpr ACCESS_MASK FILE_WRITE_EA_ = 0x0010;
inline constexpr ACCESS_MASK FILE_EXECUTE_ = 0x0020;
inline constexpr ACCESS_MASK FILE_TRAVERSE_ = 0x0020;
inline constexpr ACCESS_MASK FILE_DELETE_CHILD_ = 0x0040;
inline constexpr ACCESS_MASK FILE_READ_ATTRIBUTES_ = 0x0080;
inline constexpr ACCESS_MASK FILE_WRITE_ATTRIBUTES_ = 0x0100;
inline constexpr ACCESS_MASK FILE_ALL_ACCESS_ = 0x001F01FF;
inline constexpr ACCESS_MASK FILE_GENERIC_READ_ = 0x00120089;
inline constexpr ACCESS_MASK FILE_GENERIC_WRITE_ = 0x00120116;
inline constexpr ACCESS_MASK FILE_GENERIC_EXECUTE_ = 0x001200A0;

// windows.SE_OBJECT_TYPE
using SE_OBJECT_TYPE = uint32;
inline constexpr SE_OBJECT_TYPE SE_UNKNOWN_OBJECT_TYPE_ = 0;
inline constexpr SE_OBJECT_TYPE SE_FILE_OBJECT_ = 1;
inline constexpr SE_OBJECT_TYPE SE_SERVICE_ = 2;
inline constexpr SE_OBJECT_TYPE SE_PRINTER_ = 3;
inline constexpr SE_OBJECT_TYPE SE_REGISTRY_KEY_ = 4;
inline constexpr SE_OBJECT_TYPE SE_LMSHARE_ = 5;
inline constexpr SE_OBJECT_TYPE SE_KERNEL_OBJECT_ = 6;
inline constexpr SE_OBJECT_TYPE SE_WINDOW_OBJECT_ = 7;

// windows.SECURITY_INFORMATION: which parts of a security descriptor
// GetNamedSecurityInfo and SetNamedSecurityInfo read or write.
using SECURITY_INFORMATION = uint32;
inline constexpr SECURITY_INFORMATION OWNER_SECURITY_INFORMATION_ = 0x00000001;
inline constexpr SECURITY_INFORMATION GROUP_SECURITY_INFORMATION_ = 0x00000002;
inline constexpr SECURITY_INFORMATION DACL_SECURITY_INFORMATION_ = 0x00000004;
inline constexpr SECURITY_INFORMATION SACL_SECURITY_INFORMATION_ = 0x00000008;
inline constexpr SECURITY_INFORMATION LABEL_SECURITY_INFORMATION_ = 0x00000010;
inline constexpr SECURITY_INFORMATION PROTECTED_DACL_SECURITY_INFORMATION_ = 0x80000000;
inline constexpr SECURITY_INFORMATION PROTECTED_SACL_SECURITY_INFORMATION_ = 0x40000000;
inline constexpr SECURITY_INFORMATION UNPROTECTED_DACL_SECURITY_INFORMATION_ = 0x20000000;
inline constexpr SECURITY_INFORMATION UNPROTECTED_SACL_SECURITY_INFORMATION_ = 0x10000000;

// windows.SECURITY_DESCRIPTOR_CONTROL
using SECURITY_DESCRIPTOR_CONTROL = uint16;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_OWNER_DEFAULTED_ = 0x0001;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_GROUP_DEFAULTED_ = 0x0002;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_DACL_PRESENT_ = 0x0004;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_DACL_DEFAULTED_ = 0x0008;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_SACL_PRESENT_ = 0x0010;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_SACL_DEFAULTED_ = 0x0020;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_DACL_AUTO_INHERITED_ = 0x0400;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_SACL_AUTO_INHERITED_ = 0x0800;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_DACL_PROTECTED_ = 0x1000;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_SACL_PROTECTED_ = 0x2000;
inline constexpr SECURITY_DESCRIPTOR_CONTROL SE_SELF_RELATIVE_ = 0x8000;

// windows.ACCESS_MODE: what SetEntriesInAcl does with an EXPLICIT_ACCESS_.
using ACCESS_MODE = uint32;
inline constexpr ACCESS_MODE NOT_USED_ACCESS_ = 0;
inline constexpr ACCESS_MODE GRANT_ACCESS_ = 1;
inline constexpr ACCESS_MODE SET_ACCESS_ = 2;
inline constexpr ACCESS_MODE DENY_ACCESS_ = 3;
inline constexpr ACCESS_MODE REVOKE_ACCESS_ = 4;
inline constexpr ACCESS_MODE SET_AUDIT_SUCCESS_ = 5;
inline constexpr ACCESS_MODE SET_AUDIT_FAILURE_ = 6;

// EXPLICIT_ACCESS_'s Inheritance and an ACE's flags.
inline constexpr uint32 NO_INHERITANCE_ = 0x0;
inline constexpr uint32 SUB_OBJECTS_ONLY_INHERIT_ = 0x1;
inline constexpr uint32 SUB_CONTAINERS_ONLY_INHERIT_ = 0x2;
inline constexpr uint32 SUB_CONTAINERS_AND_OBJECTS_INHERIT_ = 0x3;
inline constexpr uint32 INHERIT_NO_PROPAGATE_ = 0x4;
inline constexpr uint32 INHERIT_ONLY_ = 0x8;
inline constexpr uint32 INHERITED_ACCESS_ENTRY_ = 0x10;
inline constexpr uint32 OBJECT_INHERIT_ACE_ = 0x1;
inline constexpr uint32 CONTAINER_INHERIT_ACE_ = 0x2;
inline constexpr uint32 NO_PROPAGATE_INHERIT_ACE_ = 0x4;
inline constexpr uint32 INHERIT_ONLY_ACE_ = 0x8;
inline constexpr uint32 INHERITED_ACE_ = 0x10;
inline constexpr uint32 VALID_INHERIT_FLAGS_ = 0x1F;

// windows.MULTIPLE_TRUSTEE_OPERATION, TRUSTEE_FORM and TRUSTEE_TYPE.
using MULTIPLE_TRUSTEE_OPERATION = uint32;
inline constexpr MULTIPLE_TRUSTEE_OPERATION NO_MULTIPLE_TRUSTEE_ = 0;
inline constexpr MULTIPLE_TRUSTEE_OPERATION TRUSTEE_IS_IMPERSONATE_ = 1;
using TRUSTEE_FORM = uint32;
inline constexpr TRUSTEE_FORM TRUSTEE_IS_SID_ = 0;
inline constexpr TRUSTEE_FORM TRUSTEE_IS_NAME_ = 1;
inline constexpr TRUSTEE_FORM TRUSTEE_BAD_FORM_ = 2;
using TRUSTEE_TYPE = uint32;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_UNKNOWN_ = 0;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_USER_ = 1;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_GROUP_ = 2;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_DOMAIN_ = 3;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_ALIAS_ = 4;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_WELL_KNOWN_GROUP_ = 5;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_DELETED_ = 6;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_INVALID_ = 7;
inline constexpr TRUSTEE_TYPE TRUSTEE_IS_COMPUTER_ = 8;

// windows.TrusteeValue: TRUSTEE_'s pointer: a SID's (TrusteeValueFromSID).
using TrusteeValue = uintptr;
// windows.TrusteeValueFromSID: sid's native pointer. sid must outlive the
// TRUSTEE_ (Go pins it).
inline TrusteeValue TrusteeValueFromSID(const ptr<SID>& sid) noexcept {
    return sid ? reinterpret_cast<TrusteeValue>(sid->Pointer()) : 0;
}

// windows.TRUSTEE (TRUSTEE_W's layout).
struct TRUSTEE_ {
    TRUSTEE_* MultipleTrustee = nullptr;
    MULTIPLE_TRUSTEE_OPERATION MultipleTrusteeOperation = NO_MULTIPLE_TRUSTEE_;
    TRUSTEE_FORM TrusteeForm = TRUSTEE_IS_SID_;
    TRUSTEE_TYPE TrusteeType = TRUSTEE_IS_UNKNOWN_;
    uintptr TrusteeValue = 0;  // a windows::TrusteeValue
};

// windows.EXPLICIT_ACCESS (EXPLICIT_ACCESS_W's layout): an entry for
// ACLFromEntries.
struct EXPLICIT_ACCESS_ {
    ACCESS_MASK AccessPermissions = 0;
    ACCESS_MODE AccessMode = NOT_USED_ACCESS_;
    uint32 Inheritance = NO_INHERITANCE_;
    TRUSTEE_ Trustee;
};

// windows.ACE_HEADER
struct ACE_HEADER {
    uint8 AceType = 0;
    uint8 AceFlags = 0;
    uint16 AceSize = 0;
};
// windows.ACCESS_ALLOWED_ACE (and ACCESS_DENIED_ACE, the same layout).
struct ACCESS_ALLOWED_ACE {
    ACE_HEADER Header;
    ACCESS_MASK Mask = 0;
    uint32 SidStart = 0;
    // go++: a copy of the ACE's SID, which starts at SidStart.
    ptr<SID> Sid() const;
};
// The ACE types of an ACE_HEADER.
inline constexpr uint8 ACCESS_ALLOWED_ACE_TYPE_ = 0;
inline constexpr uint8 ACCESS_DENIED_ACE_TYPE_ = 1;

// windows.ACL: an access control list. go++'s owns a copy of its bytes.
class ACL final : public object {
public:
    // Takes a copy of the ACL at p, a native PACL.
    explicit ACL(const void* p);
    // go++: the number of its ACEs (the AceCount field).
    uint16 AceCount() const noexcept;
    // go++: the native PACL, valid while this ACL lives.
    void* Pointer() const noexcept { return const_cast<uint8*>(b_.data()); }

private:
    std::vector<uint8> b_;
};

// windows.GetAce: the index'th ACE of acl, a pointer into it (valid while
// acl lives).
std::pair<const ACCESS_ALLOWED_ACE*, gopp::error> GetAce(const ptr<ACL>& acl, uint32 aceIndex);

// windows.ACLFromEntries: SetEntriesInAcl's, a new ACL of mergedACL (if not
// nil) with explicitEntries applied: GRANT_ACCESS_ adds to a trustee's
// access, SET_ACCESS_ replaces it, DENY_ACCESS_ adds a denying ACE,
// REVOKE_ACCESS_ removes the trustee's.
std::pair<ptr<ACL>, gopp::error> ACLFromEntries(std::span<const EXPLICIT_ACCESS_> explicitEntries,
                                                const ptr<ACL>& mergedACL);
// windows.SECURITY_DESCRIPTOR, in self-relative form: an object's owner,
// group, DACL and SACL. go++'s owns a copy of its bytes.
class SECURITY_DESCRIPTOR final : public object {
public:
    // Takes a copy of the self-relative security descriptor at p.
    explicit SECURITY_DESCRIPTOR(const void* p);

    // windows.(*SECURITY_DESCRIPTOR).Control
    std::tuple<SECURITY_DESCRIPTOR_CONTROL, uint32, gopp::error> Control() const;
    // windows.(*SECURITY_DESCRIPTOR).DACL: ERROR_OBJECT_NOT_FOUND_ if it
    // has none; a nil ACL for a null DACL (which grants everyone all).
    std::tuple<ptr<ACL>, bool, gopp::error> DACL() const;
    // windows.(*SECURITY_DESCRIPTOR).SACL
    std::tuple<ptr<ACL>, bool, gopp::error> SACL() const;
    // windows.(*SECURITY_DESCRIPTOR).Owner
    std::tuple<ptr<SID>, bool, gopp::error> Owner() const;
    // windows.(*SECURITY_DESCRIPTOR).Group
    std::tuple<ptr<SID>, bool, gopp::error> Group() const;
    // windows.(*SECURITY_DESCRIPTOR).Length
    uint32 Length() const noexcept { return static_cast<uint32>(b_.size()); }
    // windows.(*SECURITY_DESCRIPTOR).IsValid
    bool IsValid() const noexcept;
    // windows.(*SECURITY_DESCRIPTOR).String: its SDDL form, "" on failure.
    string String() const;
    // go++: the native PSECURITY_DESCRIPTOR, valid while this lives.
    void* Pointer() const noexcept { return const_cast<uint8*>(b_.data()); }

private:
    std::vector<uint8> b_;
};

// windows.SecurityDescriptorFromString: the security descriptor of its
// SDDL form ("O:BAD:P(A;OICI;FA;;;SY)").
std::pair<ptr<SECURITY_DESCRIPTOR>, gopp::error> SecurityDescriptorFromString(std::string_view sddl);
// windows.GetNamedSecurityInfo: the parts securityInformation names of the
// security descriptor of the object objectName (a file's path, a
// registry key's "MACHINE\SOFTWARE\...", ...).
std::pair<ptr<SECURITY_DESCRIPTOR>, gopp::error> GetNamedSecurityInfo(std::string_view objectName,
                                                                      SE_OBJECT_TYPE objectType,
                                                                      SECURITY_INFORMATION securityInformation);
// windows.SetNamedSecurityInfo: sets the parts securityInformation names;
// with PROTECTED_DACL_SECURITY_INFORMATION_ the DACL stops inheriting from
// the object's parent, with UNPROTECTED_ it inherits again. Windows
// propagates an inheritable DACL to the files and directories below
// objectName.
gopp::error SetNamedSecurityInfo(std::string_view objectName, SE_OBJECT_TYPE objectType,
                                 SECURITY_INFORMATION securityInformation, const ptr<SID>& owner,
                                 const ptr<SID>& group, const ptr<ACL>& dacl, const ptr<ACL>& sacl);
// windows.GetSecurityInfo: GetNamedSecurityInfo of an open handle.
std::pair<ptr<SECURITY_DESCRIPTOR>, gopp::error> GetSecurityInfo(Handle handle, SE_OBJECT_TYPE objectType,
                                                                 SECURITY_INFORMATION securityInformation);
// windows.SetSecurityInfo: SetNamedSecurityInfo of an open handle.
gopp::error SetSecurityInfo(Handle handle, SE_OBJECT_TYPE objectType, SECURITY_INFORMATION securityInformation,
                            const ptr<SID>& owner, const ptr<SID>& group, const ptr<ACL>& dacl,
                            const ptr<ACL>& sacl);

// ---------------------------------------------------------------------------
// AppContainers (go++: x/sys has none of these). The calls are userenv's,
// loaded when first called: where Windows (or wine) lacks one, it fails
// with ERROR_PROC_NOT_FOUND_. Their HRESULTs that wrap a Windows error
// (HRESULT_FROM_WIN32) are that error, so that errors::Is(err,
// fs::ErrExist) holds for an existing profile; others are the HRESULT as an
// Errno.

// go++: CreateAppContainerProfile: creates the AppContainer profile name
// (at most 64 characters: letters, digits, '.', '-' and '_'), with
// capabilities (SIDs such as CreateWellKnownSid(
// WinCapabilityInternetClientSid)), and returns its SID. An existing
// profile is ERROR_ALREADY_EXISTS_: DeriveAppContainerSidFromAppContainerName
// then gives its SID.
std::pair<ptr<SID>, gopp::error> CreateAppContainerProfile(std::string_view name, std::string_view displayName,
                                                           std::string_view description,
                                                           std::span<const SIDAndAttributes> capabilities);
// go++: DeleteAppContainerProfile, with Windows's result as the error,
// except that deleting a profile that doesn't exist succeeds (Windows
// reports it as ERROR_NOT_FOUND or a file or path not found).
gopp::error DeleteAppContainerProfile(std::string_view name);
// go++: DeriveAppContainerSidFromAppContainerName: the SID of the
// AppContainer name (S-1-15-2-...), whether its profile exists or not.
std::pair<ptr<SID>, gopp::error> DeriveAppContainerSidFromAppContainerName(std::string_view name);

// go++: SECURITY_CAPABILITIES, what makes a new process an AppContainer's:
// its SID and capabilities. ProcThreadAttribute gives the attribute for
// syscall::SysProcAttr's ProcThreadAttributes; it points into this
// object, which must live, unmoved and unchanged, until StartProcess (or
// exec::Cmd's Start) returns:
//
//     windows::SECURITY_CAPABILITIES caps;
//     caps.AppContainerSid = sid;
//     syscall::SysProcAttr sys;
//     sys.ProcThreadAttributes = {caps.ProcThreadAttribute()};
//     cmd->SysProcAttr = sys;
struct SECURITY_CAPABILITIES {
    ptr<SID> AppContainerSid;
    std::vector<SIDAndAttributes> Capabilities;

    // PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES_ with the native
    // structure, which it (re)builds from the fields.
    syscall::ProcThreadAttribute ProcThreadAttribute();

    // The native structure and its capabilities (SID_AND_ATTRIBUTES), for
    // ProcThreadAttribute; not to be set.
    struct native_t {
        void* AppContainerSid = nullptr;
        void* Capabilities = nullptr;
        uint32 CapabilityCount = 0;
        uint32 Reserved = 0;
    };
    struct nativeSid_t {
        void* Sid = nullptr;
        uint32 Attributes = 0;
    };
    native_t native_{};
    std::vector<nativeSid_t> caps_{};
};

// Files, I/O completion ports and directory changes, for fsnotify
// (ReadDirectoryChangesW on a completion port of its own).

inline constexpr uint32 FILE_SHARE_READ_ = 0x00000001;
inline constexpr uint32 FILE_SHARE_WRITE_ = 0x00000002;
inline constexpr uint32 FILE_SHARE_DELETE_ = 0x00000004;
inline constexpr uint32 OPEN_EXISTING_ = 3;
inline constexpr uint32 FILE_FLAG_BACKUP_SEMANTICS_ = 0x02000000;
inline constexpr uint32 FILE_FLAG_OVERLAPPED_ = 0x40000000;
inline constexpr uint32 FILE_ATTRIBUTE_DIRECTORY_ = 0x00000010;

// ReadDirectoryChanges's mask.
inline constexpr uint32 FILE_NOTIFY_CHANGE_FILE_NAME_ = 0x001;
inline constexpr uint32 FILE_NOTIFY_CHANGE_DIR_NAME_ = 0x002;
inline constexpr uint32 FILE_NOTIFY_CHANGE_ATTRIBUTES_ = 0x004;
inline constexpr uint32 FILE_NOTIFY_CHANGE_SIZE_ = 0x008;
inline constexpr uint32 FILE_NOTIFY_CHANGE_LAST_WRITE_ = 0x010;
inline constexpr uint32 FILE_NOTIFY_CHANGE_LAST_ACCESS_ = 0x020;
inline constexpr uint32 FILE_NOTIFY_CHANGE_CREATION_ = 0x040;
inline constexpr uint32 FILE_NOTIFY_CHANGE_SECURITY_ = 0x100;

// FileNotifyInformation's Action.
inline constexpr uint32 FILE_ACTION_ADDED_ = 0x00000001;
inline constexpr uint32 FILE_ACTION_REMOVED_ = 0x00000002;
inline constexpr uint32 FILE_ACTION_MODIFIED_ = 0x00000003;
inline constexpr uint32 FILE_ACTION_RENAMED_OLD_NAME_ = 0x00000004;
inline constexpr uint32 FILE_ACTION_RENAMED_NEW_NAME_ = 0x00000005;

// windows.FileNotifyInformation: FILE_NOTIFY_INFORMATION, one entry of
// ReadDirectoryChanges's buffer; FileName is the first of the name's
// FileNameLength bytes (UTF-16, not terminated).
struct FileNotifyInformation {
    uint32 NextEntryOffset = 0;
    uint32 Action = 0;
    uint32 FileNameLength = 0;
    uint16 FileName = 0;
};

// windows.CreateFile: opens name (CreateFileW), with x/sys's arguments;
// sa may be null. name is UTF-8, not x/sys's *uint16.
std::pair<Handle, gopp::error> CreateFile(std::string_view name, uint32 access, uint32 mode,
                                          const SecurityAttributes* sa, uint32 createmode, uint32 attrs,
                                          Handle templatefile);
// windows.GetFileAttributes: name's attributes (FILE_ATTRIBUTE_DIRECTORY_
// and the like).
std::pair<uint32, gopp::error> GetFileAttributes(std::string_view name);
// windows.CreateIoCompletionPort: a new completion port if cphandle is 0
// (and filehandle InvalidHandle), or associates filehandle with cphandle
// under key; returns the port.
std::pair<Handle, gopp::error> CreateIoCompletionPort(Handle filehandle, Handle cphandle, uintptr key,
                                                      uint32 threadcnt);
// windows.GetQueuedCompletionStatus: waits up to timeout milliseconds
// (INFINITE_ for ever) for a completion on cphandle, and stores
// its byte count, key and Overlapped (the one the I/O was started with,
// or a post's, null for none). An I/O that failed is its error, with
// the outputs set. A blocking call: its thread hands its processor to
// another meanwhile.
gopp::error GetQueuedCompletionStatus(Handle cphandle, uint32* qty, uintptr* key, Overlapped** overlapped,
                                      uint32 timeout);
// windows.PostQueuedCompletionStatus: queues a completion on cphandle,
// which GetQueuedCompletionStatus returns as it is.
gopp::error PostQueuedCompletionStatus(Handle cphandle, uint32 qty, uintptr key, Overlapped* overlapped);
// windows.ReadDirectoryChanges: ReadDirectoryChangesW on the directory
// handle (opened with FILE_LIST_DIRECTORY_ and
// FILE_FLAG_BACKUP_SEMANTICS_). With an overlapped handle and an
// Overlapped, the call starts the read and returns; buf and *overlapped
// must then live, unmoved, until it completes. completionRoutine must be 0.
gopp::error ReadDirectoryChanges(Handle handle, byte* buf, uint32 buflen, bool watchSubTree, uint32 mask,
                                 uint32* retlen, Overlapped* overlapped, uintptr completionRoutine);
// windows.ReadFile and WriteFile: one read or write of p on fd, with the
// bytes done in *done if done isn't null. With an overlapped handle and an
// Overlapped, the call starts the I/O and returns ERROR_IO_PENDING_ if it
// isn't done at once; p and *overlapped must then live, unmoved, until it
// completes. Without an Overlapped, a blocking call: its thread hands its
// processor to another meanwhile.
gopp::error ReadFile(Handle fd, std::span<byte> p, uint32* done, Overlapped* overlapped);
gopp::error WriteFile(Handle fd, std::span<const byte> p, uint32* done, Overlapped* overlapped);
extern const error ERROR_IO_PENDING_;      // 997
extern const error ERROR_PIPE_CONNECTED_;  // 535

// windows.CreateNamedPipe: an instance of the named pipe name
// ("\\\\.\\pipe\\..."), the server's end, with CreateNamedPipeW's
// arguments; sa may be null.
inline constexpr uint32 PIPE_ACCESS_INBOUND_ = 0x1;
inline constexpr uint32 PIPE_ACCESS_OUTBOUND_ = 0x2;
inline constexpr uint32 PIPE_ACCESS_DUPLEX_ = 0x3;
inline constexpr uint32 FILE_FLAG_FIRST_PIPE_INSTANCE_ = 0x00080000;
inline constexpr uint32 PIPE_TYPE_BYTE_ = 0x0;
inline constexpr uint32 PIPE_TYPE_MESSAGE_ = 0x4;
inline constexpr uint32 PIPE_READMODE_MESSAGE_ = 0x2;
inline constexpr uint32 PIPE_REJECT_REMOTE_CLIENTS_ = 0x8;
inline constexpr uint32 PIPE_UNLIMITED_INSTANCES_ = 255;
std::pair<Handle, gopp::error> CreateNamedPipe(std::string_view name, uint32 flags, uint32 pipeMode, uint32 maxInstances,
                                               uint32 outSize, uint32 inSize, uint32 defaultTimeout,
                                               const SecurityAttributes* sa);
// windows.ConnectNamedPipe: waits for a client of the instance pipe. With an
// overlapped handle and an Overlapped it returns ERROR_IO_PENDING_, or
// ERROR_PIPE_CONNECTED_ for a client that came before the call, for which no
// completion is queued.
gopp::error ConnectNamedPipe(Handle pipe, Overlapped* overlapped);
// windows.DisconnectNamedPipe: ends the connection of the server's end pipe,
// which ConnectNamedPipe can then wait for another client with.
gopp::error DisconnectNamedPipe(Handle pipe);
// windows.SetFileCompletionNotificationModes: with
// FILE_SKIP_COMPLETION_PORT_ON_SUCCESS_, I/O on handle that is done at once
// (the call returned no error) queues no completion.
inline constexpr uint8 FILE_SKIP_COMPLETION_PORT_ON_SUCCESS_ = 1;
inline constexpr uint8 FILE_SKIP_SET_EVENT_ON_HANDLE_ = 2;
gopp::error SetFileCompletionNotificationModes(Handle handle, uint8 flags);
// go++: NtQueryInformationFile's FilePipeLocalInformation of either end of a
// named pipe (x/sys has none). A read that waits at the other end lowers
// WriteQuotaAvailable below this end's OutboundQuota, as does what was
// written and not read yet.
struct FILE_PIPE_LOCAL_INFORMATION {
    uint32 NamedPipeType = 0;
    uint32 NamedPipeConfiguration = 0;
    uint32 MaximumInstances = 0;
    uint32 CurrentInstances = 0;
    uint32 InboundQuota = 0;
    uint32 ReadDataAvailable = 0;
    uint32 OutboundQuota = 0;
    uint32 WriteQuotaAvailable = 0;
    uint32 NamedPipeState = 0;
    uint32 NamedPipeEnd = 0;
};
std::pair<FILE_PIPE_LOCAL_INFORMATION, gopp::error> NtQueryPipeLocalInformation(Handle pipe);

// go++: makes the directory link a junction to the directory target, an
// absolute path of a volume of this machine. Unlike os::Symlink, it needs no
// privilege. os::Remove removes it, and os::RemoveAll doesn't follow it.
gopp::error CreateJunction(std::string_view link, std::string_view target);
// windows.CancelIo: cancels the I/O that this thread started on s.
gopp::error CancelIo(Handle s);

}  // namespace gopp::windows

#pragma pop_macro("GetDiskFreeSpaceEx")
#pragma pop_macro("CreateJobObject")
#pragma pop_macro("ConvertStringSidToSid")
#pragma pop_macro("ConvertSidToStringSid")
#pragma pop_macro("GetNamedSecurityInfo")
#pragma pop_macro("SetNamedSecurityInfo")
#pragma pop_macro("CreateSemaphore")
#pragma pop_macro("OpenSemaphore")
#pragma pop_macro("CreateFile")
#pragma pop_macro("GetFileAttributes")
#pragma pop_macro("CreateNamedPipe")
#pragma pop_macro("LogonUser")
#pragma pop_macro("QueryDosDevice")
#pragma pop_macro("GetCommandLine")

#endif  // _WIN32
