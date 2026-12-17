// Go 1.27.3's internal/syscall/windows/at_windows.go: calls on names
// relative to a directory handle, for os.Root. ntdll's NtCreateFile,
// NtOpenFile and NtSetInformationFile take an OBJECT_ATTRIBUTES whose
// RootDirectory is the directory; their NTSTATUS becomes a Windows error
// code with RtlNtStatusToDosError (Go's NTStatus.Errno).
#if defined(_WIN32)

#include "internal_windows.hpp"

#include <gopp/errors.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/runtime.hpp>

#include "../runtime/windows.hpp"

#include <winioctl.h>
#include <winternl.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace gopp::syscall::windows {

const error ERROR_INVALID_NAME_ = errnoError(123);

bool TestDeleteatFallback = false;
bool TestOpenatFallback = false;

namespace {

// The NTSTATUS codes Go names (internal/syscall/windows's NTStatus
// constants). ntstatus.h can't be included beside <windows.h>.
constexpr NTSTATUS statusOf(uint32 s) noexcept { return static_cast<NTSTATUS>(s); }
constexpr NTSTATUS STATUS_OBJECT_NAME_COLLISION_ = statusOf(0xC0000035);
constexpr NTSTATUS STATUS_FILE_IS_A_DIRECTORY_ = statusOf(0xC00000BA);
constexpr NTSTATUS STATUS_NOT_A_DIRECTORY_ = statusOf(0xC0000103);
constexpr NTSTATUS STATUS_REPARSE_POINT_ENCOUNTERED_ = statusOf(0xC000050B);
constexpr NTSTATUS STATUS_NOT_SUPPORTED_ = statusOf(0xC00000BB);
constexpr NTSTATUS STATUS_INVALID_PARAMETER_ = statusOf(0xC000000D);
constexpr NTSTATUS STATUS_INVALID_INFO_CLASS_ = statusOf(0xC0000003);
constexpr NTSTATUS STATUS_ACCESS_DENIED_ = statusOf(0xC0000022);

// Values for OBJECT_ATTRIBUTES's Attributes (OBJ_DONT_REPARSE isn't in
// every winternl.h).
constexpr ULONG objInherit = 0x00000002;
constexpr ULONG objCaseInsensitive = 0x00000040;
constexpr ULONG objDontReparse = 0x00001000;

// NtCreateFile's dispositions and options (Go's names, from
// types_windows.go; FILE_SESSION_AWARE isn't in winnt.h).
constexpr ULONG fileOpen = 0x00000001;
constexpr ULONG fileCreate = 0x00000002;
constexpr ULONG fileOpenIf = 0x00000003;
constexpr ULONG fileDirectoryFile = 0x00000001;
constexpr ULONG fileWriteThrough = 0x00000002;
constexpr ULONG fileSequentialOnly = 0x00000004;
constexpr ULONG fileNoIntermediateBuffering = 0x00000008;
constexpr ULONG fileSynchronousIoNonalert = 0x00000020;
constexpr ULONG fileNonDirectoryFile = 0x00000040;
constexpr ULONG fileRandomAccess = 0x00000800;
constexpr ULONG fileDeleteOnClose = 0x00001000;
constexpr ULONG fileOpenForBackupIntent = 0x00004000;
constexpr ULONG fileSessionAware = 0x00040000;
constexpr ULONG fileOpenReparsePoint = 0x00200000;
constexpr ULONG fileOpenNoRecall = 0x00400000;

// Go's FileFlagsMask and ValidFileFlagsMask.
constexpr uint32 fileFlagsMask = 0xFFF00000;
constexpr uint32 validFileFlagsMask =
    O_FILE_FLAG_OPEN_REPARSE_POINT_ | O_FILE_FLAG_BACKUP_SEMANTICS_ | O_FILE_FLAG_OVERLAPPED_ |
    O_FILE_FLAG_OPEN_NO_RECALL_ | O_FILE_FLAG_SESSION_AWARE_ | O_FILE_FLAG_POSIX_SEMANTICS_ |
    O_FILE_FLAG_DELETE_ON_CLOSE_ | O_FILE_FLAG_SEQUENTIAL_SCAN_ | O_FILE_FLAG_NO_BUFFERING_ |
    O_FILE_FLAG_RANDOM_ACCESS_ | O_FILE_FLAG_WRITE_THROUGH_;

// NtSetInformationFile's classes.
constexpr int fileRenameInformation = 10;
constexpr int fileLinkInformation = 11;
constexpr int fileDispositionInformation = 13;
constexpr int fileDispositionInformationEx = 64;
constexpr int fileRenameInformationEx = 65;

// FILE_DISPOSITION_INFORMATION_EX's flags.
constexpr ULONG fileDispositionDelete = 0x00000001;
constexpr ULONG fileDispositionPosixSemantics = 0x00000002;
constexpr ULONG fileDispositionIgnoreReadonlyAttribute = 0x00000010;

// FILE_RENAME_INFORMATION_EX's flags.
constexpr ULONG fileRenameReplaceIfExists = 0x00000001;
constexpr ULONG fileRenamePosixSemantics = 0x00000002;

constexpr ULONG symlinkFlagRelative = 1;
constexpr ULONG ioReparseTagSymlink = 0xA000000C;

constexpr int errInvalidParameter = 87;
constexpr int errInvalidHandle = 6;

// Go's FILE_RENAME_INFORMATION, FILE_RENAME_INFORMATION_EX and
// FILE_LINK_INFORMATION, with their fixed MAX_PATH name buffers.
struct fileRenameInformation_ {
    BOOLEAN ReplaceIfExists;
    HANDLE RootDirectory;
    ULONG FileNameLength;
    uint16 FileName[MAX_PATH];
};
struct fileRenameInformationEx_ {
    ULONG Flags;
    HANDLE RootDirectory;
    ULONG FileNameLength;
    uint16 FileName[MAX_PATH];
};
using fileLinkInformation_ = fileRenameInformation_;

// The status of an NT call as an error: Go's NTStatus.Errno.
error ntErrno(NTSTATUS s) { return errnoError(static_cast<int>(::RtlNtStatusToDosError(s))); }

// Go's ntCreateFileError: maps NtCreateFile's errors to user-visible
// ones.
error ntCreateFileError(NTSTATUS s, uint64 flag) {
    switch (s) {
    case STATUS_REPARSE_POINT_ENCOUNTERED_: return ELOOP_;
    case STATUS_NOT_A_DIRECTORY_:
        // ENOTDIR is the errno returned by open when O_DIRECTORY is
        // specified and the target is not a directory. NtCreateFile can
        // return STATUS_NOT_A_DIRECTORY under other circumstances, such as
        // when opening "file/" where "file" is not a directory, so only map
        // it when O_DIRECTORY is set.
        if (flag & O_DIRECTORY_) return ENOTDIR_;
        break;
    case STATUS_FILE_IS_A_DIRECTORY_: return EISDIR_;
    case STATUS_OBJECT_NAME_COLLISION_: return EEXIST_;
    default: break;
    }
    return ntErrno(s);
}

// Go's OBJECT_ATTRIBUTES with its init: root and name (NewNTUnicodeString),
// "." being the directory itself. The name's UTF-16 lives in the object.
struct objectAttributes {
    OBJECT_ATTRIBUTES oa{};
    UNICODE_STRING objectName{};
    std::vector<uint16> s16;

    objectAttributes() = default;
    objectAttributes(const objectAttributes&) = delete;
    objectAttributes& operator=(const objectAttributes&) = delete;

    error init(Handle root, std::string_view name) {
        if (name == ".") name = "";
        auto [s, err] = UTF16FromString(name);
        if (err) return err;
        s16 = std::move(s);
        std::size_t n = s16.size() * 2;
        if (n > (1 << 16) - 1) return EINVAL_;
        objectName.Length = static_cast<USHORT>(n - 2);  // without the NUL
        objectName.MaximumLength = static_cast<USHORT>(n);
        objectName.Buffer = reinterpret_cast<PWSTR>(s16.data());
        oa.ObjectName = &objectName;
        if (root != InvalidHandle) oa.RootDirectory = reinterpret_cast<HANDLE>(root);
        oa.Length = sizeof(oa);
        return nullptr;
    }
};

NTSTATUS ntCreateFile(HANDLE* h, ACCESS_MASK access, objectAttributes& oa, ULONG fileAttrs, ULONG share,
                      ULONG disposition, ULONG options) {
    IO_STATUS_BLOCK iosb{};
    runtime::blockingCall b;
    return ::NtCreateFile(h, access, &oa.oa, &iosb, nullptr, fileAttrs, share, disposition, options, nullptr, 0);
}

NTSTATUS ntOpenFile(HANDLE* h, ACCESS_MASK access, objectAttributes& oa, ULONG share, ULONG options) {
    IO_STATUS_BLOCK iosb{};
    runtime::blockingCall b;
    return ::NtOpenFile(h, access, &oa.oa, &iosb, share, options);
}

NTSTATUS ntSetInformationFile(HANDLE h, void* info, ULONG len, int infoClass) {
    IO_STATUS_BLOCK iosb{};
    runtime::blockingCall b;
    return ::NtSetInformationFile(h, &iosb, info, len, static_cast<FILE_INFORMATION_CLASS>(infoClass));
}

error lastErr() {
    DWORD e = ::GetLastError();
    return errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

// Go's deleteatFallback: deletes the open file h for older Windows
// versions and file systems without POSIX semantics, clearing its
// read-only attribute first.
error deleteatFallback(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION data;
    if (::GetFileInformationByHandle(h, &data) && (data.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) {
        // Remove the read-only attribute. Reopen the file, as it was
        // opened without FILE_WRITE_ATTRIBUTES access to maximize
        // compatibility in the happy path.
        HANDLE wh = ::ReOpenFile(h, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
        if (wh == INVALID_HANDLE_VALUE) return lastErr();
        FILE_BASIC_INFO fbi{};
        fbi.FileAttributes = data.dwFileAttributes & ~DWORD(FILE_ATTRIBUTE_READONLY);
        BOOL ok = ::SetFileInformationByHandle(wh, FileBasicInfo, &fbi, sizeof(fbi));
        error err = ok ? nullptr : lastErr();
        ::CloseHandle(wh);
        if (err) return err;
    }
    FILE_DISPOSITION_INFO di{};
    di.DeleteFile = TRUE;
    if (!::SetFileInformationByHandle(h, FileDispositionInfo, &di, sizeof(di))) return lastErr();
    return nullptr;
}

// The UTF-16 of name into a MAX_PATH buffer, and its length in bytes
// without the NUL; EINVAL_ if it doesn't fit.
error copyName(std::string_view name, uint16 (&buf)[MAX_PATH], ULONG* length) {
    auto [p16, err] = UTF16FromString(name);
    if (err) return err;
    if (p16.size() > MAX_PATH) return EINVAL_;
    std::copy(p16.begin(), p16.end(), buf);
    *length = static_cast<ULONG>((p16.size() - 1) * 2);
    return nullptr;
}

// Go's withPrivilege: runs f with the named privilege enabled for the
// thread if it can be, else runs f anyway (which should then fail with a
// fitting error). The impersonation is the thread's, so all of it, f
// included, runs as one blocking call, during which the fiber doesn't
// leave its thread (Go locks the OS thread).
template <typename F>
error withPrivilege(const wchar_t* privilege, F&& f) {
    runtime::blockingCall b;
    if (!::ImpersonateSelf(SecurityImpersonation)) return f();
    struct revert {
        ~revert() { ::RevertToSelf(); }
    } revert_;
    HANDLE token;
    if (!::OpenThreadToken(::GetCurrentThread(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, FALSE, &token)) return f();
    struct closer {
        HANDLE h;
        ~closer() { ::CloseHandle(h); }
    } closer_{token};
    TOKEN_PRIVILEGES tokenPriv{};
    if (!::LookupPrivilegeValueW(nullptr, privilege, &tokenPriv.Privileges[0].Luid)) return f();
    tokenPriv.PrivilegeCount = 1;
    tokenPriv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!::AdjustTokenPrivileges(token, FALSE, &tokenPriv, 0, nullptr, nullptr)) return f();
    return f();
}

// Go's symlinkat, which runs inside withPrivilege's blocking call: it
// makes no blocking calls of its own.
error symlinkat(std::string_view oldname, Handle newdirfd, std::string_view newname, SymlinkatFlags flags) {
    auto [oldnameu16, err] = UTF16FromString(oldname);
    if (err) return err;
    oldnameu16.pop_back();  // trim off the terminating NUL

    ULONG options = (flags & SYMLINKAT_DIRECTORY_) ? fileDirectoryFile : fileNonDirectoryFile;
    objectAttributes objAttrs;
    if (error e = objAttrs.init(newdirfd, newname)) return e;
    HANDLE h;
    IO_STATUS_BLOCK iosb{};
    NTSTATUS st = ::NtCreateFile(&h, SYNCHRONIZE | FILE_WRITE_ATTRIBUTES | DELETE, &objAttrs.oa, &iosb, nullptr,
                                 FILE_ATTRIBUTE_NORMAL, 0, fileCreate,
                                 fileOpenReparsePoint | fileOpenForBackupIntent | fileSynchronousIoNonalert | options,
                                 nullptr, 0);
    if (st != 0) return ntCreateFileError(st, 0);
    struct closer {
        HANDLE h;
        ~closer() { ::CloseHandle(h); }
    } closer_{h};

    // The REPARSE_DATA_BUFFER of a symbolic link, followed by the link
    // target (as substitute name and print name both).
    struct reparseDataBuffer {
        ULONG ReparseTag;
        USHORT ReparseDataLength;
        USHORT Reserved;
        USHORT SubstituteNameOffset;
        USHORT SubstituteNameLength;
        USHORT PrintNameOffset;
        USHORT PrintNameLength;
        ULONG Flags;
    };
    constexpr std::size_t headerSize = offsetof(reparseDataBuffer, SubstituteNameOffset);
    constexpr std::size_t bufferSize = sizeof(reparseDataBuffer);
    std::vector<byte> rdbbuf(bufferSize + 2 * oldnameu16.size());
    reparseDataBuffer rdb{};
    rdb.ReparseTag = ioReparseTagSymlink;
    rdb.ReparseDataLength = static_cast<USHORT>(rdbbuf.size() - headerSize);
    rdb.SubstituteNameOffset = 0;
    rdb.SubstituteNameLength = static_cast<USHORT>(2 * oldnameu16.size());
    rdb.PrintNameOffset = 0;
    rdb.PrintNameLength = rdb.SubstituteNameLength;
    if (flags & SYMLINKAT_RELATIVE_) rdb.Flags = symlinkFlagRelative;
    std::memcpy(rdbbuf.data(), &rdb, sizeof(rdb));
    if (!oldnameu16.empty()) std::memcpy(rdbbuf.data() + bufferSize, oldnameu16.data(), 2 * oldnameu16.size());

    DWORD bytesReturned = 0;
    if (!::DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, rdbbuf.data(), static_cast<DWORD>(rdbbuf.size()), nullptr, 0,
                           &bytesReturned, nullptr)) {
        error e = lastErr();
        // Creating the symlink has failed, so try to remove the file.
        struct {
            BOOLEAN DeleteFile;
        } di{TRUE};
        IO_STATUS_BLOCK iosb2{};
        ::NtSetInformationFile(h, &iosb2, &di, sizeof(di), static_cast<FILE_INFORMATION_CLASS>(fileDispositionInformation));
        return e;
    }
    return nullptr;
}

// The result of openatFallback: a handle, or an NTSTATUS or a Win32 error.
struct fallbackResult {
    HANDLE h = nullptr;
    NTSTATUS st = 0;
    error err;
};

// Go's openatFallback: O_NOFOLLOW_ANY for a single path component on
// Windows versions that do not support OBJ_DONT_REPARSE (including Windows
// 10 build 10240; go.dev/issue/78131).
fallbackResult openatFallback(std::string_view name, ACCESS_MASK access, const objectAttributes& attrs0, ULONG fileAttrs,
                              ULONG disposition, ULONG options) {
    // FILE_OPEN_REPARSE_POINT only prevents following the final component.
    // All current production callers that request O_NOFOLLOW_ANY pass a
    // single component: os.Root splits paths (including symlink targets)
    // before opening each component, and RemoveAll passes a basename or a
    // directory entry name relative to an open parent directory. Thus this
    // fallback also supports multi-component paths passed to those APIs.
    // Reject other paths here rather than weaken O_NOFOLLOW_ANY: this is
    // not a general replacement for OBJ_DONT_REPARSE.
    if (!attrs0.oa.RootDirectory || name == ".." || name.find_first_of("\\/:") != name.npos) {
        return {nullptr, STATUS_INVALID_PARAMETER_, nullptr};
    }
    OBJECT_ATTRIBUTES attrs = attrs0.oa;
    attrs.Attributes &= ~objDontReparse;
    HANDLE h;
    {
        IO_STATUS_BLOCK iosb{};
        runtime::blockingCall b;
        NTSTATUS st = ::NtCreateFile(&h, access, &attrs, &iosb, nullptr, fileAttrs,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, disposition,
                                     (options | fileOpenReparsePoint) & ~fileDeleteOnClose, nullptr, 0);
        if (st != 0) return {nullptr, st, nullptr};
    }
    // Inspect the handle, not the path, before truncation or
    // delete-on-close. Skip this check if opening the reparse point itself
    // was requested, or if O_CREAT|O_EXCL requires creating a new file
    // without following links.
    if (!(options & fileOpenReparsePoint)) {
        BY_HANDLE_FILE_INFORMATION info;
        if (!::GetFileInformationByHandle(h, &info)) {
            error err = lastErr();
            ::CloseHandle(h);
            return {nullptr, 0, err};
        }
        if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            ::CloseHandle(h);
            return {nullptr, STATUS_REPARSE_POINT_ENCOUNTERED_, nullptr};
        }
    }
    if (!(options & fileDeleteOnClose)) return {h, 0, nullptr};
    struct closer {
        HANDLE h;
        ~closer() { ::CloseHandle(h); }
    } closer_{h};

    // Only enable deletion after checking for a reparse point. An empty
    // name relative to h reopens the same file, even if it has been
    // renamed or its directory entry has been replaced since the first
    // open. The file already exists, including when created with O_EXCL.
    UNICODE_STRING empty{};
    attrs.RootDirectory = h;
    attrs.ObjectName = &empty;
    HANDLE dh;
    IO_STATUS_BLOCK iosb{};
    runtime::blockingCall b;
    NTSTATUS st = ::NtOpenFile(&dh, access, &attrs, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               options | fileOpenReparsePoint);
    if (st != 0) return {nullptr, st, nullptr};
    return {dh, 0, nullptr};
}

}  // namespace

std::pair<Handle, error> Openat(Handle dirfd, std::string_view name, uint64 flag, uint32 perm) {
    if (name.empty()) return {InvalidHandle, ERROR_FILE_NOT_FOUND_};

    ACCESS_MASK access = 0;
    ULONG options = 0;
    // Map Win32 file flags to NT create options.
    uint32 fileFlags = static_cast<uint32>(flag) & fileFlagsMask;
    if (fileFlags & ~validFileFlagsMask) return {InvalidHandle, fs::ErrInvalid};
    if (!(fileFlags & O_FILE_FLAG_OVERLAPPED_)) options |= fileSynchronousIoNonalert;
    if (fileFlags & O_FILE_FLAG_DELETE_ON_CLOSE_) access |= DELETE;
    auto setOptionFlag = [&](ULONG ntFlag, uint64 win32Flag) {
        if (fileFlags & win32Flag) options |= ntFlag;
    };
    setOptionFlag(fileNoIntermediateBuffering, O_FILE_FLAG_NO_BUFFERING_);
    setOptionFlag(fileWriteThrough, O_FILE_FLAG_WRITE_THROUGH_);
    setOptionFlag(fileSequentialOnly, O_FILE_FLAG_SEQUENTIAL_SCAN_);
    setOptionFlag(fileRandomAccess, O_FILE_FLAG_RANDOM_ACCESS_);
    setOptionFlag(fileOpenForBackupIntent, O_FILE_FLAG_BACKUP_SEMANTICS_);
    setOptionFlag(fileSessionAware, O_FILE_FLAG_SESSION_AWARE_);
    setOptionFlag(fileDeleteOnClose, O_FILE_FLAG_DELETE_ON_CLOSE_);
    setOptionFlag(fileOpenNoRecall, O_FILE_FLAG_OPEN_NO_RECALL_);
    setOptionFlag(fileOpenReparsePoint, O_FILE_FLAG_OPEN_REPARSE_POINT_);

    switch (flag & (O_RDONLY_ | O_WRONLY_ | O_RDWR_)) {
    case O_RDONLY_:
        // FILE_GENERIC_READ includes FILE_LIST_DIRECTORY.
        access |= FILE_GENERIC_READ;
        break;
    case O_WRONLY_:
        access |= FILE_GENERIC_WRITE;
        options |= fileNonDirectoryFile;
        break;
    case O_RDWR_:
        access |= FILE_GENERIC_READ | FILE_GENERIC_WRITE;
        options |= fileNonDirectoryFile;
        break;
    default:
        // Stat opens files without requesting read or write permissions,
        // but we still need to request SYNCHRONIZE.
        access |= SYNCHRONIZE;
        break;
    }
    if (flag & O_CREAT_) access |= FILE_GENERIC_WRITE;
    if (fileFlags & O_FILE_FLAG_NO_BUFFERING_) {
        // Disable buffering implies no implicit append access.
        access &= ~ACCESS_MASK(FILE_APPEND_DATA);
    }
    if (flag & O_APPEND_) {
        access |= FILE_APPEND_DATA;
        // Remove FILE_WRITE_DATA access unless O_TRUNC is set, in which
        // case we need it to truncate the file.
        if (!(flag & O_TRUNC_)) access &= ~ACCESS_MASK(FILE_WRITE_DATA);
    }
    if (flag & O_DIRECTORY_) {
        options |= fileDirectoryFile;
        access |= FILE_LIST_DIRECTORY;
    }
    if (flag & O_SYNC_) options |= fileWriteThrough;
    if (flag & O_WRITE_ATTRS_) access |= FILE_WRITE_ATTRIBUTES;
    // Allow File.Stat.
    access |= STANDARD_RIGHTS_READ | FILE_READ_ATTRIBUTES | FILE_READ_EA;

    objectAttributes objAttrs;
    if (flag & O_NOFOLLOW_ANY_) objAttrs.oa.Attributes |= objDontReparse;
    if (!(flag & O_CLOEXEC_)) objAttrs.oa.Attributes |= objInherit;
    if (!(fileFlags & O_FILE_FLAG_POSIX_SEMANTICS_)) objAttrs.oa.Attributes |= objCaseInsensitive;
    if (error err = objAttrs.init(dirfd, name)) return {InvalidHandle, err};

    // Not FILE_OVERWRITE/FILE_OVERWRITE_IF, because when opening a file
    // with FILE_ATTRIBUTE_READONLY these replace an existing file with a
    // new, read-only one. O_TRUNC truncates the file after opening instead.
    ULONG disposition;
    if ((flag & (O_CREAT_ | O_EXCL_)) == uint64(O_CREAT_ | O_EXCL_)) {
        disposition = fileCreate;
        options |= fileOpenReparsePoint;  // don't follow symlinks
    } else if (flag & O_CREAT_) {
        disposition = fileOpenIf;
    } else {
        disposition = fileOpen;
    }

    ULONG fileAttrs = FILE_ATTRIBUTE_NORMAL;
    if (!(perm & S_IWRITE_)) fileAttrs = FILE_ATTRIBUTE_READONLY;

    HANDLE h;
    NTSTATUS st;
    if (TestOpenatFallback && (flag & O_NOFOLLOW_ANY_)) {
        st = STATUS_INVALID_PARAMETER_;
    } else {
        st = ntCreateFile(&h, SYNCHRONIZE | access, objAttrs, fileAttrs,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, disposition,
                          fileOpenForBackupIntent | options);
    }
    if (st == STATUS_INVALID_PARAMETER_ && (flag & O_NOFOLLOW_ANY_)) {
        auto [fh, fst, ferr] = openatFallback(name, SYNCHRONIZE | access, objAttrs, fileAttrs, disposition,
                                              fileOpenForBackupIntent | options);
        // The fallback can also fail with a Win32 error.
        if (ferr) return {InvalidHandle, ferr};
        h = fh;
        st = fst;
    }
    if (st != 0) return {InvalidHandle, ntCreateFileError(st, flag)};
    Handle fd = reinterpret_cast<Handle>(h);

    if (flag & O_TRUNC_) {
        error err = Ftruncate(fd, 0);
        if (int c = err ? errors::As<Errno>(err)->Code : 0; c == errInvalidParameter || c == errInvalidHandle) {
            // ERROR_INVALID_PARAMETER means truncation is not supported on
            // this file handle. Unix's O_TRUNC specification says to
            // ignore O_TRUNC on named pipes and terminal devices; we do the
            // same. (Wine fails with ERROR_INVALID_HANDLE where Windows
            // fails with ERROR_INVALID_PARAMETER, as in syscall::Open.)
            if (auto [t, err1] = GetFileType(fd); !err1 && (t == FILE_TYPE_PIPE_ || t == FILE_TYPE_CHAR_)) err = nullptr;
        }
        if (err) {
            ::CloseHandle(h);
            return {InvalidHandle, err};
        }
    }
    return {fd, nullptr};
}

error Mkdirat(Handle dirfd, std::string_view name, uint32) {
    objectAttributes objAttrs;
    if (error err = objAttrs.init(dirfd, name)) return err;
    HANDLE h;
    NTSTATUS st = ntCreateFile(&h, FILE_GENERIC_READ, objAttrs, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, fileCreate, fileDirectoryFile | fileOpenReparsePoint);
    if (st != 0) return ntCreateFileError(st, 0);
    ::CloseHandle(h);
    return nullptr;
}

error Deleteat(Handle dirfd, std::string_view name, uint32 options) {
    if (name == ".") {
        // NtOpenFile's documentation isn't explicit about what happens when
        // deleting ".". Make this an error consistent with that of POSIX.
        return EINVAL_;
    }
    objectAttributes objAttrs;
    if (error err = objAttrs.init(dirfd, name)) return err;
    HANDLE h;
    constexpr ULONG share = FILE_SHARE_DELETE | FILE_SHARE_READ | FILE_SHARE_WRITE;
    NTSTATUS st = ntOpenFile(&h, FILE_READ_ATTRIBUTES | DELETE, objAttrs, share,
                             fileOpenReparsePoint | fileOpenForBackupIntent | options);
    if (st != 0) {
        if (st != STATUS_ACCESS_DENIED_) return ntCreateFileError(st, 0);
        // Access denied, try opening with DELETE only. This may succeed if
        // the file has restrictive permissions but the caller has delete
        // child permission on the parent directory.
        st = ntOpenFile(&h, DELETE, objAttrs, share, fileOpenReparsePoint | fileOpenForBackupIntent | options);
        if (st != 0) return ntCreateFileError(st, 0);
    }
    struct closer {
        HANDLE h;
        ~closer() { ::CloseHandle(h); }
    } closer_{h};

    if (TestDeleteatFallback) return deleteatFallback(h);

    // First, attempt to delete the file using POSIX semantics (which
    // permit a file to be deleted while it is still open). This matches
    // the behavior of DeleteFileW. FILE_DISPOSITION_INFORMATION_EX and
    // FILE_DISPOSITION_POSIX_SEMANTICS need Windows 10 1607,
    // FILE_DISPOSITION_IGNORE_READONLY_ATTRIBUTE 1809; some file systems,
    // like FAT32, don't support POSIX semantics.
    struct {
        ULONG Flags;
    } info{fileDispositionDelete | fileDispositionPosixSemantics |
           // This differs from DeleteFileW, but matches os.Remove's
           // behavior on Unix platforms of permitting deletion of read-only
           // files.
           fileDispositionIgnoreReadonlyAttribute};
    st = ntSetInformationFile(h, &info, sizeof(info), fileDispositionInformationEx);
    switch (st) {
    case 0: return nullptr;
    case STATUS_INVALID_INFO_CLASS_:  // the operating system doesn't support FileDispositionInformationEx
    case STATUS_INVALID_PARAMETER_:   // the operating system doesn't support one of the flags
    case STATUS_NOT_SUPPORTED_:       // the file system doesn't support FILE_DISPOSITION_INFORMATION_EX or one of the flags
        return deleteatFallback(h);
    default: return ntErrno(st);
    }
}

error Renameat(Handle olddirfd, std::string_view oldpath, Handle newdirfd, std::string_view newpath) {
    objectAttributes objAttrs;
    if (error err = objAttrs.init(olddirfd, oldpath)) return err;
    HANDLE h;
    NTSTATUS st = ntOpenFile(&h, SYNCHRONIZE | DELETE, objAttrs, FILE_SHARE_DELETE | FILE_SHARE_READ | FILE_SHARE_WRITE,
                             fileOpenReparsePoint | fileOpenForBackupIntent | fileSynchronousIoNonalert);
    if (st != 0) return ntCreateFileError(st, 0);
    struct closer {
        HANDLE h;
        ~closer() { ::CloseHandle(h); }
    } closer_{h};

    fileRenameInformationEx_ renameInfoEx{};
    renameInfoEx.Flags = fileRenameReplaceIfExists | fileRenamePosixSemantics;
    renameInfoEx.RootDirectory = reinterpret_cast<HANDLE>(newdirfd);
    if (error err = copyName(newpath, renameInfoEx.FileName, &renameInfoEx.FileNameLength)) return err;
    st = ntSetInformationFile(h, &renameInfoEx, sizeof(renameInfoEx), fileRenameInformationEx);
    if (st == 0) return nullptr;

    // If the prior rename failed, the filesystem might not support POSIX
    // semantics (for example, FAT), or might not have implemented
    // FILE_RENAME_INFORMATION_EX. Try again.
    fileRenameInformation_ renameInfo{};
    renameInfo.ReplaceIfExists = TRUE;
    renameInfo.RootDirectory = reinterpret_cast<HANDLE>(newdirfd);
    std::copy(std::begin(renameInfoEx.FileName), std::end(renameInfoEx.FileName), renameInfo.FileName);
    renameInfo.FileNameLength = renameInfoEx.FileNameLength;
    st = ntSetInformationFile(h, &renameInfo, sizeof(renameInfo), fileRenameInformation);
    return st == 0 ? nullptr : ntErrno(st);
}

error Linkat(Handle olddirfd, std::string_view oldpath, Handle newdirfd, std::string_view newpath) {
    objectAttributes objAttrs;
    if (error err = objAttrs.init(olddirfd, oldpath)) return err;
    HANDLE h;
    NTSTATUS st = ntOpenFile(&h, SYNCHRONIZE | FILE_WRITE_ATTRIBUTES, objAttrs,
                             FILE_SHARE_DELETE | FILE_SHARE_READ | FILE_SHARE_WRITE,
                             fileOpenReparsePoint | fileOpenForBackupIntent | fileSynchronousIoNonalert);
    if (st != 0) return ntCreateFileError(st, 0);
    struct closer {
        HANDLE h;
        ~closer() { ::CloseHandle(h); }
    } closer_{h};

    fileLinkInformation_ linkInfo{};
    linkInfo.RootDirectory = reinterpret_cast<HANDLE>(newdirfd);
    if (error err = copyName(newpath, linkInfo.FileName, &linkInfo.FileNameLength)) return err;
    st = ntSetInformationFile(h, &linkInfo, sizeof(linkInfo), fileLinkInformation);
    return st == 0 ? nullptr : ntErrno(st);
}

error Symlinkat(std::string_view oldname, Handle newdirfd, std::string_view newname, SymlinkatFlags flags) {
    // Temporarily acquire symlink-creating privileges if possible. This is
    // the behavior of CreateSymbolicLinkW. (When passed the
    // SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE flag, CreateSymbolicLinkW
    // ignores errors in acquiring privileges, as we do here.)
    return withPrivilege(L"SeCreateSymbolicLinkPrivilege",
                         [&] { return symlinkat(oldname, newdirfd, newname, flags); });
}

std::pair<Handle, error> openReparsePointAt(Handle dirfd, std::string_view name) {
    objectAttributes objAttrs;
    if (error err = objAttrs.init(dirfd, name)) return {InvalidHandle, err};
    HANDLE h;
    NTSTATUS st = ntCreateFile(&h, FILE_GENERIC_READ, objAttrs, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, fileOpen,
                               fileSynchronousIoNonalert | fileOpenReparsePoint);
    if (st != 0) return {InvalidHandle, ntErrno(st)};
    return {reinterpret_cast<Handle>(h), nullptr};
}

}  // namespace gopp::syscall::windows

#endif  // _WIN32
