// The insides of os::File on Windows, after Go's os/file_windows.go,
// types_windows.go and dir_windows.go; internal.hpp includes it.
#pragma once

#if !defined(_WIN32)
#error "internal_windows.hpp is for Windows builds only"
#endif

#include "../internal/poll/fd.hpp"
#include "../path/filepath/internal.hpp"

#include <gopp/os.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gopp::os {

namespace detail {

// The state of reading a directory (Go's dirInfo): a buffer of
// GetFileInformationByHandleEx's entries.
struct dirInfo {
    std::vector<byte> buf;  // buffer for directory I/O; empty at the end
    std::size_t bufp = 0;   // location of next record in buf
    bool started = false;   // whether init ran
    bool done = false;      // the directory is read to its end
    uint32 vol = 0;
    int infoClass = 0;  // type of entries in buf
    std::string path;   // absolute directory path, empty if the file system supports FILE_ID_BOTH_DIR_INFO
};

// How a File came to be (Go's newFileKind).
enum class fileKind { newFile, openFile, pipe, console };

struct fileImpl {
    fileImpl(syscall::Handle h, string name) : pfd(h), name(std::move(name)) {}
    // The insides of f.
    static fileImpl& of(File& f) noexcept { return *f.f_; }

    poll::FD pfd;
    string name;
    sync::Mutex dirMu;
    std::unique_ptr<dirInfo> dir;  // set while the directory is being read; under dirMu
    bool stdoutOrErr = false;
    bool appendMode = false;

    // Nothing to do on Windows: the standard streams are synchronous.
    void ready() noexcept {}
};

// Go's newFile: a File for h, its kind found from the handle for
// fileKind::newFile and openFile; nonBlocking for a handle opened for
// overlapped I/O.
ptr<File> newFile(syscall::Handle h, string name, fileKind kind, bool nonBlocking);

// os.fileStat on Windows (Go's types_windows.go).
class fileStat final : public FileInfo {
public:
    string Name() const override { return name; }
    int64 Size() const override { return int64(FileSizeHigh) << 32 | int64(FileSizeLow); }
    FileMode Mode() const override;
    time::Time ModTime() const override { return time::Unix(0, LastWriteTime.Nanoseconds()); }
    bool IsDir() const override { return Mode().IsDir(); }
    // Go's Sys() any: a *syscall.Win32FileAttributeData.
    const void* Sys() const override { return &sys_; }

    // Whether the file is a reparse point whose tag says it names another
    // file (a symbolic link, a junction, ...).
    bool isReparseTagNameSurrogate() const noexcept {
        return (FileAttributes & syscall::FILE_ATTRIBUTE_REPARSE_POINT_) && (ReparseTag & 0x20000000);
    }
    // Go's saveInfoFromPath: keeps the absolute path, for SameFile.
    error saveInfoFromPath(std::string_view path);
    // Go's loadFileId: the volume and file index, opened by path if not
    // known yet.
    error loadFileId() const;
    // Fills sys_ from the fields (Sys's value).
    void fillSys() noexcept;

    string name;
    uint32 FileAttributes = 0;
    syscall::Filetime CreationTime{};
    syscall::Filetime LastAccessTime{};
    syscall::Filetime LastWriteTime{};
    uint32 FileSizeHigh = 0;
    uint32 FileSizeLow = 0;
    uint32 ReparseTag = 0;
    uint32 filetype = 0;  // what syscall::GetFileType returned, if called

    // The file's identity, for SameFile; under mu, loaded from path if
    // it's set.
    mutable sync::Mutex mu;
    mutable std::string path;
    mutable uint32 vol = 0;
    mutable uint32 idxhi = 0;
    mutable uint32 idxlo = 0;
    mutable bool appendNameToPath = false;

private:
    syscall::Win32FileAttributeData sys_{};
};

// Go's statHandle: the FileInfo of the open handle h, named name.
std::pair<ptr<FileInfo>, error> statHandle(std::string_view name, syscall::Handle h);

// Go's readReparseLinkHandle: the target of the symbolic link or junction
// open as h (opened as the reparse point itself), ENOENT_ for another kind
// of reparse point.
std::pair<std::string, error> readReparseLinkHandle(syscall::Handle h);

// Go's syscallMode on Windows: the permission bits, which only say
// whether the file is read-only.
uint32 syscallMode(FileMode m);

// internal/filepathlite's VolumeNameLen.
inline std::size_t volumeNameLen(std::string_view path) noexcept { return filepath::detail::volumeNameLen(path); }

// Go's fixLongPath: path, with the \\?\ prefix if it's too long for
// Windows' calls (and they don't take long paths anyway).
std::string fixLongPath(std::string_view path);

// Go's splitPath and dirname with Windows' rules.
std::pair<std::string_view, std::string_view> splitPath(std::string_view path);
std::string dirname(std::string_view path);

}  // namespace detail

}  // namespace gopp::os
