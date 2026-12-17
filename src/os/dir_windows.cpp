// Reading directories on Windows, after Go 1.27.3's os/dir.go and
// dir_windows.go: GetFileInformationByHandleEx's FILE_ID_BOTH_DIR_INFO
// entries where the file system has file ids, FILE_FULL_DIR_INFO
// otherwise.
#if defined(_WIN32)

#include "internal.hpp"

#include <gopp/io.hpp>

#include "../runtime/windows.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <mutex>

namespace gopp::os {

namespace {

constexpr std::size_t dirBufSize = 64 * 1024;

// FILE_FULL_DIR_INFO and FILE_ID_BOTH_DIR_INFO, up to their names.
struct fullDirInfo {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
};
// The names follow the fields, unpadded: FILE_FULL_DIR_INFO's at 68.
constexpr std::size_t fullDirNameOffset = offsetof(FILE_FULL_DIR_INFO, FileName);

struct idBothDirInfo {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    CCHAR ShortNameLength;
    WCHAR ShortName[12];
    LARGE_INTEGER FileId;
};
constexpr std::size_t idBothNameOffset = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
static_assert(offsetof(FILE_ID_BOTH_DIR_INFO, FileId) == offsetof(idBothDirInfo, FileId));
static_assert(offsetof(FILE_FULL_DIR_INFO, EaSize) == offsetof(fullDirInfo, EaSize));

syscall::Filetime ft(LARGE_INTEGER t) {
    return syscall::Filetime{static_cast<uint32>(t.QuadPart & 0xffffffff), static_cast<uint32>(uint64(t.QuadPart) >> 32)};
}

// Go's dirInfo.init: the entries' class for the file system of h.
void initDir(detail::dirInfo& d, HANDLE h) {
    d.started = true;
    d.infoClass = FileFullDirectoryRestartInfo;
    // Use FileIdBothDirectoryRestartInfo if the file system supports it,
    // so that SameFile needn't open each entry.
    DWORD vol = 0, flags = 0;
    if (!::GetVolumeInformationByHandleW(h, nullptr, 0, &vol, nullptr, &flags, nullptr, 0)) {
        d.vol = 0;  // in case Windows wrote garbage to it
        return;
    }
    d.vol = vol;
    if (!(flags & FILE_SUPPORTS_OBJECT_IDS)) {
        // Without object ids, FILE_ID_BOTH_DIR_INFO's FileId isn't the
        // file's, and SameFile can't open entries by id either.
        return;
    }
    if (flags & FILE_SUPPORTS_OPEN_BY_FILE_ID) {
        d.infoClass = FileIdBothDirectoryRestartInfo;
    } else {
        // SameFile will open the entries by name: keep the directory's.
        wchar_t buf[MAX_PATH + 1];
        DWORD n = ::GetFinalPathNameByHandleW(h, buf, MAX_PATH + 1, FILE_NAME_OPENED);
        if (n > 0 && n <= MAX_PATH) {
            d.path = std::string(syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(buf), n)).view());
        }
    }
}

enum class readdirMode { name, dirEntry, fileInfo };

class dirEntry final : public DirEntry {
public:
    explicit dirEntry(ptr<detail::fileStat> fs) : fs_(std::move(fs)) {}
    string Name() const override { return fs_->Name(); }
    bool IsDir() const override { return fs_->IsDir(); }
    FileMode Type() const override { return fs_->Mode().Type(); }
    std::pair<ptr<FileInfo>, error> Info() const override { return {fs_, nullptr}; }

private:
    ptr<detail::fileStat> fs_;
};

// Go's File.readdir: up to n entries (all if n <= 0), each given to add
// with its name and fileStat (nullptr in readdirMode::name).
template <typename Add>
error readdir(File& f, detail::fileImpl& fi, int n, readdirMode mode, std::size_t& count, Add&& add) {
    std::lock_guard l(fi.dirMu);
    if (!fi.dir) fi.dir = std::make_unique<detail::dirInfo>();
    detail::dirInfo& d = *fi.dir;
    HANDLE h = reinterpret_cast<HANDLE>(fi.pfd.Sysfd());
    if (!d.started) initDir(d, h);
    bool wantAll = n <= 0;
    if (wantAll) n = -1;
    while (n != 0 && !d.done) {
        // Refill the buffer if necessary.
        if (d.bufp == 0) {
            if (d.buf.empty()) d.buf.resize(dirBufSize);
            BOOL ok;
            {
                runtime::blockingCall b;
                ok = ::GetFileInformationByHandleEx(h, static_cast<FILE_INFO_BY_HANDLE_CLASS>(d.infoClass), d.buf.data(),
                                                    static_cast<DWORD>(d.buf.size()));
            }
            if (!ok) {
                DWORD e = ::GetLastError();
                if (e == ERROR_NO_MORE_FILES) {
                    d.buf.clear();
                    d.buf.shrink_to_fit();
                    d.done = true;
                    break;
                }
                if (e == ERROR_FILE_NOT_FOUND &&
                    (d.infoClass == FileIdBothDirectoryRestartInfo || d.infoClass == FileFullDirectoryRestartInfo)) {
                    // GetFileInformationByHandleEx doesn't document the
                    // return error codes when the info class is
                    // FileIdBothDirectoryRestartInfo, but MS-FSA 2.1.5.6.3
                    // [1] specifies that the underlying file system driver
                    // should return STATUS_NO_SUCH_FILE when there are no
                    // more files: an empty root directory.
                    d.done = true;
                    break;
                }
                error err = syscall::errnoError(static_cast<int>(e));
                if (auto [s, serr] = f.Stat(); s && !s->IsDir()) {
                    return detail::pathError("readdir", fi.name.view(), syscall::ENOTDIR_);
                }
                return detail::pathError("GetFileInformationByHandleEx", fi.name.view(), err);
            }
            if (d.infoClass == FileIdBothDirectoryRestartInfo) d.infoClass = FileIdBothDirectoryInfo;
            else if (d.infoClass == FileFullDirectoryRestartInfo) d.infoClass = FileFullDirectoryInfo;
        }
        // Drain the buffer.
        bool islast = false;
        while (n != 0 && !islast) {
            const byte* entry = d.buf.data() + d.bufp;
            bool idBoth = d.infoClass == FileIdBothDirectoryInfo;
            fullDirInfo info;  // the fields both have
            std::memcpy(&info, entry, sizeof(info));
            std::size_t nameOff = idBoth ? idBothNameOffset : fullDirNameOffset;
            std::vector<uint16> nameu(info.FileNameLength / 2);
            std::memcpy(nameu.data(), entry + nameOff, nameu.size() * 2);
            d.bufp += info.NextEntryOffset;
            islast = info.NextEntryOffset == 0;
            if (islast) d.bufp = 0;
            if ((nameu.size() == 1 && nameu[0] == '.') || (nameu.size() == 2 && nameu[0] == '.' && nameu[1] == '.')) {
                // Skip "." and "..".
                continue;
            }
            string name = syscall::UTF16ToString(nameu);
            ptr<detail::fileStat> fs;
            if (mode != readdirMode::name) {
                fs = make_ptr<detail::fileStat>();
                fs->FileAttributes = info.FileAttributes;
                fs->CreationTime = ft(info.CreationTime);
                fs->LastAccessTime = ft(info.LastAccessTime);
                fs->LastWriteTime = ft(info.LastWriteTime);
                fs->FileSizeHigh = static_cast<uint32>(uint64(info.EndOfFile.QuadPart) >> 32);
                fs->FileSizeLow = static_cast<uint32>(info.EndOfFile.QuadPart & 0xffffffff);
                // The reparse tag of a reparse point is in EaSize.
                fs->ReparseTag = info.EaSize;
                if (idBoth) {
                    idBothDirInfo ib;
                    std::memcpy(&ib, entry, sizeof(ib));
                    fs->idxhi = static_cast<uint32>(uint64(ib.FileId.QuadPart) >> 32);
                    fs->idxlo = static_cast<uint32>(ib.FileId.QuadPart & 0xffffffff);
                } else if (!d.path.empty()) {
                    // SameFile opens the entry by its name.
                    fs->appendNameToPath = true;
                    fs->path = d.path;
                }
                fs->name = name;
                fs->vol = d.vol;
                fs->fillSys();
            }
            add(std::move(name), std::move(fs));
            count++;
            n--;
        }
    }
    if (!wantAll && count == 0) return io::EOF_;
    return nullptr;
}

}  // namespace

std::pair<std::vector<string>, error> File::Readdirnames(int n) {
    std::vector<string> names;
    std::size_t count = 0;
    error err = readdir(*this, *f_, n, readdirMode::name, count,
                        [&](string name, ptr<detail::fileStat>) { names.push_back(std::move(name)); });
    return {std::move(names), err};
}

std::pair<std::vector<ptr<DirEntry>>, error> File::ReadDir(int n) {
    std::vector<ptr<DirEntry>> dirents;
    std::size_t count = 0;
    error err = readdir(*this, *f_, n, readdirMode::dirEntry, count, [&](string, ptr<detail::fileStat> fs) {
        dirents.push_back(make_ptr<dirEntry>(std::move(fs)));
    });
    return {std::move(dirents), err};
}

std::pair<std::vector<ptr<FileInfo>>, error> File::Readdir(int n) {
    std::vector<ptr<FileInfo>> infos;
    std::size_t count = 0;
    error err = readdir(*this, *f_, n, readdirMode::fileInfo, count,
                        [&](string, ptr<detail::fileStat> fs) { infos.push_back(std::move(fs)); });
    return {std::move(infos), err};
}

std::pair<std::vector<ptr<DirEntry>>, error> ReadDir(std::string_view name) {
    auto [f, err] = Open(name);
    if (err) return {{}, err};
    auto [dirs, rerr] = f->ReadDir(-1);
    f->Close();
    std::sort(dirs.begin(), dirs.end(), [](const ptr<DirEntry>& a, const ptr<DirEntry>& b) {
        return a->Name().view() < b->Name().view();
    });
    return {std::move(dirs), rerr};
}

}  // namespace gopp::os

#endif  // _WIN32
