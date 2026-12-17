// The parts of Go's internal/syscall/windows that os.Root needs (Go 1.27.3's
// at_windows.go, types_windows.go and reparse_windows.go): calls on names
// relative to a directory handle, through ntdll's NtCreateFile, NtOpenFile
// and NtSetInformationFile. The namespace is gopp::syscall::windows, after
// Go's package; it doesn't include <windows.h>, whose macros collide with
// Go's names, so the constants that share a name with a macro take a
// trailing underscore.
#pragma once

#if !defined(_WIN32)
#error "internal_windows.hpp is for Windows builds only"
#endif

#include <gopp/syscall.hpp>

#include <string_view>
#include <utility>

namespace gopp::syscall::windows {

// Openat flags supported by syscall.Open (Go's O_DIRECTORY): the target
// must be a directory.
inline constexpr uint64 O_DIRECTORY_ = 0x04000;

// Openat flags not supported by syscall.Open: Go's invented values, in the
// 33-63 bit range so as not to overlap the flags and attributes of
// syscall.Open.
inline constexpr uint64 O_NOFOLLOW_ANY_ = 0x200000000;  // disallow symlinks anywhere in the path
inline constexpr uint64 O_WRITE_ATTRS_ = 0x800000000;   // FILE_WRITE_ATTRIBUTES, used by Chmod

// File flags for os.OpenFile and Openat (Go's O_FILE_FLAG_ values, the
// FILE_FLAG_ values of CreateFileW).
inline constexpr uint64 O_FILE_FLAG_OPEN_NO_RECALL_ = 0x00100000;
inline constexpr uint64 O_FILE_FLAG_OPEN_REPARSE_POINT_ = 0x00200000;
inline constexpr uint64 O_FILE_FLAG_SESSION_AWARE_ = 0x00800000;
inline constexpr uint64 O_FILE_FLAG_POSIX_SEMANTICS_ = 0x01000000;
inline constexpr uint64 O_FILE_FLAG_BACKUP_SEMANTICS_ = 0x02000000;
inline constexpr uint64 O_FILE_FLAG_DELETE_ON_CLOSE_ = 0x04000000;
inline constexpr uint64 O_FILE_FLAG_SEQUENTIAL_SCAN_ = 0x08000000;
inline constexpr uint64 O_FILE_FLAG_RANDOM_ACCESS_ = 0x10000000;
inline constexpr uint64 O_FILE_FLAG_NO_BUFFERING_ = 0x20000000;
inline constexpr uint64 O_FILE_FLAG_OVERLAPPED_ = 0x40000000;
inline constexpr uint64 O_FILE_FLAG_WRITE_THROUGH_ = 0x80000000;

// NtCreateFile's CreateOptions that Deleteat takes.
inline constexpr uint32 FILE_DIRECTORY_FILE_ = 0x00000001;
inline constexpr uint32 FILE_NON_DIRECTORY_FILE_ = 0x00000040;

// windows.ERROR_INVALID_NAME (123): what a name with a '?' is in a Root.
extern const error ERROR_INVALID_NAME_;

// windows.Openat: opens name relative to the directory dirfd (or the
// working directory for InvalidHandle) with NtCreateFile, for syscall.Open's
// flags and O_DIRECTORY_, O_NOFOLLOW_ANY_ (no reparse point anywhere in
// name: ELOOP_; where Windows lacks OBJ_DONT_REPARSE, only single path
// components are allowed), O_WRITE_ATTRS_ and the O_FILE_FLAG_ values.
// perm without S_IWRITE_ makes a new file read-only. O_TRUNC_ truncates
// after opening.
std::pair<Handle, error> Openat(Handle dirfd, std::string_view name, uint64 flag, uint32 perm);

// windows.TestOpenatFallback: for tests only; when set, Openat behaves as
// on a system without OBJ_DONT_REPARSE (Windows 10 build 10240), which it
// makes up for with FILE_OPEN_REPARSE_POINT on single path components.
extern bool TestOpenatFallback;

// windows.Mkdirat: creates the directory name in dirfd.
error Mkdirat(Handle dirfd, std::string_view name, uint32 mode);

// windows.Deleteat: removes name in dirfd, a reparse point itself rather
// than what it leads to, with POSIX semantics where the file system has
// them (a read-only file too), else through deleteatFallback. options may
// be FILE_DIRECTORY_FILE_ or FILE_NON_DIRECTORY_FILE_, which make the
// other kind of file an error (ENOTDIR_, EISDIR_).
error Deleteat(Handle dirfd, std::string_view name, uint32 options);

// windows.TestDeleteatFallback: for tests only; when set, Deleteat always
// takes the fallback path.
extern bool TestDeleteatFallback;

// windows.Renameat: renames oldpath in olddirfd to newpath in newdirfd,
// replacing it, with POSIX semantics where the file system has them.
error Renameat(Handle olddirfd, std::string_view oldpath, Handle newdirfd, std::string_view newpath);

// windows.Linkat: a hard link newpath in newdirfd to oldpath in olddirfd.
error Linkat(Handle olddirfd, std::string_view oldpath, Handle newdirfd, std::string_view newpath);

// windows.SymlinkatFlags: a directory link, and a relative one (the flags
// Windows passes to different calls, SYMBOLIC_LINK_FLAG_DIRECTORY and
// SYMLINK_FLAG_RELATIVE).
using SymlinkatFlags = unsigned;
inline constexpr SymlinkatFlags SYMLINKAT_DIRECTORY_ = 1 << 0;
inline constexpr SymlinkatFlags SYMLINKAT_RELATIVE_ = 1 << 1;

// windows.Symlinkat: the symbolic link newname in newdirfd to oldname,
// set with FSCTL_SET_REPARSE_POINT, with SeCreateSymbolicLinkPrivilege
// acquired for the call if the process can (as CreateSymbolicLinkW does).
error Symlinkat(std::string_view oldname, Handle newdirfd, std::string_view newname, SymlinkatFlags flags);

// The NtCreateFile of os's readReparseLinkAt: name in dirfd opened for
// reading as the reparse point itself (FILE_OPEN_REPARSE_POINT).
std::pair<Handle, error> openReparsePointAt(Handle dirfd, std::string_view name);

}  // namespace gopp::syscall::windows
