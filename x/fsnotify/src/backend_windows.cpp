// github.com/fsnotify/fsnotify v1.10.1: backend_windows.go, without the
// recursive watches (fsnotify's enableRecurse, which only its tests turn
// on).
//
// go++: as in fsnotify, a reader fiber waits on a completion port of its
// own, in GetQueuedCompletionStatus (a blocking call, which keeps its
// thread as LockOSThread does), and Add, Remove and Close hand it their
// work over channels and wake it with PostQueuedCompletionStatus.
// Differences:
// - The watches stay alive while a read they started is pending (Go's
//   garbage collector keeps them), and a completion finds its watch by its
//   Overlapped in a map rather than by a cast.
// - The fiber may move between threads, so a read is cancelled with
//   CancelIoEx (any thread's) where fsnotify, locked to its thread, uses
//   CancelIo; ERROR_NOT_FOUND (nothing to cancel) is no error.
// - sendError, like sendEvent, puts back the done request it sees, so that
//   Close isn't left waiting; ERROR_MORE_DATA takes the whole buffer
//   (fsnotify takes the size of the slice header).
#if defined(_WIN32)

#include "fsnotify_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/sys/windows.hpp>
#include <gopp/syscall.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace gopp::fsnotify {

const std::size_t defaultBufferSize = 50;

namespace {

bool isSameOrDescendantPath(std::string_view path, std::string_view root) {
    if (path == root) return true;
    return path.size() > root.size() && path.starts_with(root) && path[root.size()] == filepath::Separator;
}

// These options are from the old golang.org/x/exp/winfsnotify, where you
// could add various options to the watch. This has long since been
// removed.
constexpr uint64 sysFSALLEVENTS = 0xfff;
constexpr uint64 sysFSCREATE = 0x100;
constexpr uint64 sysFSDELETE = 0x200;
constexpr uint64 sysFSDELETESELF = 0x400;
constexpr uint64 sysFSMODIFY = 0x2;
constexpr uint64 sysFSMOVE = 0xc0;
constexpr uint64 sysFSMOVEDFROM = 0x40;
constexpr uint64 sysFSMOVEDTO = 0x80;
constexpr uint64 sysFSMOVESELF = 0x800;
constexpr uint64 sysFSIGNORED = 0x8000;

constexpr int opAddWatch = 0;
constexpr int opRemoveWatch = 1;

constexpr uint64 provisional = uint64(1) << 32;

struct input : object {
    int op = 0;
    string path;
    uint32 flags = 0;
    int bufsize = 0;
    chan<error> reply = make_chan<error>();
};

struct inode {
    windows::Handle handle = 0;
    uint32 volume = 0;
    uint64 index = 0;
};

struct watch : object {
    windows::Overlapped ov;
    inode ino;                           // i-number
    string path;                         // Directory path
    uint64 mask = 0;                     // Directory itself is being watched with these notify flags
    std::map<std::string, uint64> names;  // Map of names being watched and their notify flags
    std::string rename;                  // Remembers the old name while renaming a file
    std::vector<byte> buf;               // buffer
    int pending = 0;                     // go++: reads started and not completed
    bool dead = false;                   // go++: no longer in watches; freed once nothing is pending

    uint64 name(const std::string& n) const {
        auto it = names.find(n);
        return it == names.end() ? 0 : it->second;
    }
};

using indexMap = std::unordered_map<uint64, ptr<watch>>;
using watchMap = std::unordered_map<uint32, indexMap>;

ptr<watch> get(watchMap& m, const inode& ino) {
    auto i = m.find(ino.volume);
    if (i == m.end()) return nullptr;
    auto j = i->second.find(ino.index);
    return j == i->second.end() ? nullptr : j->second;
}

void set(watchMap& m, const inode& ino, ptr<watch> w) { m[ino.volume][ino.index] = std::move(w); }

uint32 toWindowsFlags(uint64 mask) {
    uint32 m = 0;
    if (mask & sysFSMODIFY) m |= windows::FILE_NOTIFY_CHANGE_LAST_WRITE_;
    if (mask & (sysFSMOVE | sysFSCREATE | sysFSDELETE)) {
        m |= windows::FILE_NOTIFY_CHANGE_FILE_NAME_ | windows::FILE_NOTIFY_CHANGE_DIR_NAME_;
    }
    return m;
}

uint64 toFSnotifyFlags(uint32 action) {
    switch (action) {
        case windows::FILE_ACTION_ADDED_: return sysFSCREATE;
        case windows::FILE_ACTION_REMOVED_: return sysFSDELETE;
        case windows::FILE_ACTION_MODIFIED_: return sysFSMODIFY;
        case windows::FILE_ACTION_RENAMED_OLD_NAME_: return sysFSMOVEDFROM;
        case windows::FILE_ACTION_RENAMED_NEW_NAME_: return sysFSMOVEDTO;
    }
    return 0;
}

Event newEvent(string name, uint32 mask) {
    Event e{.Name = std::move(name)};
    if ((mask & sysFSCREATE) == sysFSCREATE || (mask & sysFSMOVEDTO) == sysFSMOVEDTO) e.Op |= Create;
    if ((mask & sysFSDELETE) == sysFSDELETE || (mask & sysFSDELETESELF) == sysFSDELETESELF) e.Op |= fsnotify::Remove;
    if ((mask & sysFSMODIFY) == sysFSMODIFY) e.Op |= Write;
    if ((mask & sysFSMOVE) == sysFSMOVE || (mask & sysFSMOVESELF) == sysFSMOVESELF ||
        (mask & sysFSMOVEDFROM) == sysFSMOVEDFROM) {
        e.Op |= Rename;
    }
    return e;
}

class readDirChangesW final : public backend {
public:
    readDirChangesW(chan<Event> ev, chan<error> errs, windows::Handle port)
        : Events(std::move(ev)), Errors(std::move(errs)), port_(port) {}

    void start(ptr<readDirChangesW> self) {
        go([self] { self->readEvents(); });
    }

    error Close() override {
        {
            std::lock_guard l(mu_);
            if (closed_) return nullptr;
            closed_ = true;
        }
        // Send "done" message to the reader goroutine
        auto ch = make_chan<error>();
        done_.send(ch);
        if (error err = wakeupReader()) return err;
        return ch.recv();
    }

    error AddWith(std::string_view name, std::span<const addOpt> opts) override {
        if (isClosed()) return ErrClosed;
        withOpts with = getOptions(opts);
        if (with.bufsize < 4096) {
            return errors::New("fsnotify.WithBufferSize: buffer size cannot be smaller than 4096 bytes");
        }
        auto in = make_ptr<input>();
        in->op = opAddWatch;
        in->path = filepath::Clean(name);
        in->flags = uint32(sysFSALLEVENTS);
        in->bufsize = with.bufsize;
        input_.send(in);
        if (error err = wakeupReader()) return err;
        return in->reply.recv();
    }

    error Remove(std::string_view name) override {
        if (isClosed()) return nullptr;
        auto in = make_ptr<input>();
        in->op = opRemoveWatch;
        in->path = filepath::Clean(name);
        input_.send(in);
        if (error err = wakeupReader()) return err;
        return in->reply.recv();
    }

    std::vector<string> WatchList() override {
        if (isClosed()) return {};
        std::lock_guard l(mu_);
        std::vector<string> entries;
        for (const auto& [_, index] : watches_) {
            for (const auto& [_, w] : index) {
                for (const auto& [name, _] : w->names) entries.push_back(filepath::Join(w->path, name));
                // the directory itself is being watched
                if (w->mask != 0) entries.push_back(w->path);
            }
        }
        return entries;
    }

    // remWatch, for the tests (TestWindowsRemWatch).
    error remWatchForTest(std::string_view path) { return remWatch(filepath::Clean(path)); }

private:
    bool isClosed() {
        std::lock_guard l(mu_);
        return closed_;
    }

    void sendEvent(string name, string renamedFrom, uint64 mask) {
        if (mask == 0) return;
        Event event = newEvent(std::move(name), uint32(mask));
        event.renamedFrom = std::move(renamedFrom);
        select(gopp::recv(done_, [&](chan<error> ch) { done_.send(ch); }), gopp::send(Events, std::move(event), [] {}));
    }

    // Returns true if the error was sent, or false if watcher is closed.
    bool sendError(error err) {
        if (!err) return true;
        bool sent = false;
        select(gopp::recv(done_, [&](chan<error> ch) { done_.send(ch); }),
               gopp::send(Errors, std::move(err), [&] { sent = true; }));
        return sent;
    }

    error wakeupReader() {
        if (error err = windows::PostQueuedCompletionStatus(port_, 0, 0, nullptr)) {
            return os::NewSyscallError("PostQueuedCompletionStatus", err);
        }
        return nullptr;
    }

    std::pair<string, error> getDir(const string& pathname) {
        auto [attr, err] = windows::GetFileAttributes(pathname);
        if (err) return {string(), os::NewSyscallError("GetFileAttributes", err)};
        if (attr & windows::FILE_ATTRIBUTE_DIRECTORY_) return {pathname, nullptr};
        return {filepath::Clean(filepath::Split(pathname).first), nullptr};
    }

    std::pair<inode, error> getIno(const string& path) {
        auto [h, err] = windows::CreateFile(
            path, windows::FILE_LIST_DIRECTORY_,
            windows::FILE_SHARE_READ_ | windows::FILE_SHARE_WRITE_ | windows::FILE_SHARE_DELETE_, nullptr,
            windows::OPEN_EXISTING_, windows::FILE_FLAG_BACKUP_SEMANTICS_ | windows::FILE_FLAG_OVERLAPPED_, 0);
        if (err) return {inode{}, os::NewSyscallError("CreateFile", err)};

        syscall::ByHandleFileInformation fi;
        if (error ierr = windows::GetFileInformationByHandle(h, &fi)) {
            windows::CloseHandle(h);
            return {inode{}, os::NewSyscallError("GetFileInformationByHandle", ierr)};
        }
        return {inode{.handle = h,
                      .volume = fi.VolumeSerialNumber,
                      .index = uint64(fi.FileIndexHigh) << 32 | uint64(fi.FileIndexLow)},
                nullptr};
    }

    // Must run within the I/O thread.
    error addWatch(const string& pathname, uint64 flags, int bufsize) {
        auto [dir, err] = getDir(pathname);
        if (err) return err;
        auto [ino, ierr] = getIno(dir);
        if (ierr) return ierr;

        ptr<watch> watchEntry;
        {
            std::lock_guard l(mu_);
            watchEntry = get(watches_, ino);
        }
        if (!watchEntry) {
            if (auto [_, perr] = windows::CreateIoCompletionPort(ino.handle, port_, 0, 0); perr) {
                windows::CloseHandle(ino.handle);
                return os::NewSyscallError("CreateIoCompletionPort", perr);
            }
            watchEntry = make_ptr<watch>();
            watchEntry->ino = ino;
            watchEntry->path = dir;
            watchEntry->buf.resize(std::size_t(bufsize));
            live_[&watchEntry->ov] = watchEntry;
            {
                std::lock_guard l(mu_);
                set(watches_, ino, watchEntry);
            }
            flags |= provisional;
        } else {
            windows::CloseHandle(ino.handle);
        }
        std::string base(filepath::Base(pathname).view());
        {
            std::lock_guard l(mu_);
            if (pathname == dir) watchEntry->mask |= flags;
            else watchEntry->names[base] |= flags;
        }

        if (error serr = startRead(watchEntry)) return serr;

        std::lock_guard l(mu_);
        if (pathname == dir) watchEntry->mask &= ~provisional;
        else if (auto it = watchEntry->names.find(base); it != watchEntry->names.end()) it->second &= ~provisional;
        return nullptr;
    }

    // Must run within the I/O thread.
    error remWatch(const string& pathname) {
        auto [dir, err] = getDir(pathname);
        if (err) return err;
        auto [ino, ierr] = getIno(dir);
        if (ierr) return ierr;

        ptr<watch> w;
        {
            std::lock_guard l(mu_);
            w = get(watches_, ino);
        }
        if (!w) {
            windows::CloseHandle(ino.handle);
            return fmt::Errorf("{}: {}", fmt::W(ErrNonExistentWatch), pathname);
        }

        if (error cerr = windows::CloseHandle(ino.handle)) sendError(os::NewSyscallError("CloseHandle", cerr));
        if (pathname == dir) {
            uint64 mask;
            {
                std::lock_guard l(mu_);
                mask = w->mask;
                w->mask = 0;
            }
            sendEvent(w->path, string(), mask & sysFSIGNORED);
        } else {
            std::string name(filepath::Base(pathname).view());
            uint64 mask;
            {
                std::lock_guard l(mu_);
                mask = w->name(name);
                w->names.erase(name);
            }
            sendEvent(filepath::Join(w->path, name), string(), mask & sysFSIGNORED);
        }
        return startRead(w);
    }

    // Must run within the I/O thread.
    void deleteWatch(const ptr<watch>& w) {
        // Snapshot+clear under the lock so concurrent WatchList() readers
        // see a consistent state. sendEvent must run outside the lock since
        // it can block on the user-facing Events channel.
        std::map<std::string, uint64> names;
        uint64 mask;
        {
            std::lock_guard l(mu_);
            names.swap(w->names);
            mask = w->mask;
            w->mask = 0;
        }
        for (const auto& [name, m] : names) {
            if ((m & provisional) == 0) sendEvent(filepath::Join(w->path, name), string(), m & sysFSIGNORED);
        }
        if (mask != 0 && (mask & provisional) == 0) sendEvent(w->path, string(), mask & sysFSIGNORED);
    }

    // Must run within the I/O thread.
    error startRead(const ptr<watch>& w) {
        if (error err = syscall::CancelIoEx(w->ino.handle); err && !errors::Is(err, syscall::ERROR_NOT_FOUND_)) {
            sendError(os::NewSyscallError("CancelIo", err));
            deleteWatch(w);
        }
        uint32 mask = toWindowsFlags(w->mask);
        for (const auto& [_, m] : w->names) mask |= toWindowsFlags(m);
        if (mask == 0) {
            if (error err = windows::CloseHandle(w->ino.handle)) sendError(os::NewSyscallError("CloseHandle", err));
            {
                std::lock_guard l(mu_);
                if (auto i = watches_.find(w->ino.volume); i != watches_.end()) {
                    if (auto j = i->second.find(w->ino.index); j != i->second.end() && j->second == w) {
                        i->second.erase(j);
                    }
                }
            }
            retire(w);
            return nullptr;
        }

        error rdErr = windows::ReadDirectoryChanges(w->ino.handle, w->buf.data(), uint32(w->buf.size()), false, mask,
                                                    nullptr, &w->ov, 0);
        if (rdErr) {
            error err = os::NewSyscallError("ReadDirectoryChanges", rdErr);
            if (errors::Is(rdErr, syscall::ERROR_ACCESS_DENIED_) && (w->mask & provisional) == 0) {
                // Watched directory was probably removed
                sendEvent(w->path, string(), w->mask & sysFSDELETESELF);
                err = nullptr;
            }
            deleteWatch(w);
            startRead(w);
            return err;
        }
        w->pending++;
        return nullptr;
    }

    // retire: w is no longer watched; forget it once no read is pending.
    void retire(const ptr<watch>& w) {
        w->dead = true;
        if (w->pending <= 0) live_.erase(&w->ov);
    }

    // readEvents reads from the I/O completion port, converts the received
    // events into Event objects and sends them via the Events channel.
    // Entry point to the I/O thread.
    void readEvents() {
        for (;;) {
            uint32 n = 0;
            uintptr key = 0;
            windows::Overlapped* ov = nullptr;
            // This error is handled after the watch == nil check below.
            error qErr = windows::GetQueuedCompletionStatus(port_, &n, &key, &ov, windows::INFINITE_);

            if (!ov) {
                chan<error> ch;
                bool closing = false;
                ptr<input> in;
                select(gopp::recv(done_,
                                  [&](chan<error> c) {
                                      ch = c;
                                      closing = true;
                                  }),
                       gopp::recv(input_, [&](ptr<input> i) { in = std::move(i); }), defaultCase([] {}));
                if (closing) {
                    finish(ch);
                    return;
                }
                if (in) {
                    switch (in->op) {
                        case opAddWatch: in->reply.send(addWatch(in->path, in->flags, in->bufsize)); break;
                        case opRemoveWatch: in->reply.send(remWatch(in->path)); break;
                    }
                }
                continue;
            }

            auto it = live_.find(ov);
            if (it == live_.end()) continue;
            ptr<watch> w = it->second;
            w->pending--;
            if (w->dead) {
                if (w->pending <= 0) live_.erase(it);
                continue;
            }

            if (qErr) {
                if (errors::Is(qErr, syscall::ERROR_MORE_DATA_)) {
                    // The i/o succeeded but the buffer is full. In theory
                    // we should be building up a full packet. In practice
                    // we can get away with just carrying on.
                    n = uint32(w->buf.size());
                } else if (errors::Is(qErr, syscall::ERROR_ACCESS_DENIED_)) {
                    // Watched directory was probably removed
                    sendEvent(w->path, string(), w->mask & sysFSDELETESELF);
                    deleteWatch(w);
                    startRead(w);
                    continue;
                } else if (errors::Is(qErr, syscall::ERROR_OPERATION_ABORTED_)) {
                    // CancelIo was called on this handle
                    continue;
                } else {
                    sendError(os::NewSyscallError("GetQueuedCompletionPort", qErr));
                    continue;
                }
            }

            handleEvents(w, n);

            if (error err = startRead(w)) sendError(err);
        }
    }

    void handleEvents(const ptr<watch>& w, uint32 n) {
        constexpr uint32 header = offsetof(windows::FileNotifyInformation, FileName);
        uint32 offset = 0;
        for (;;) {
            if (n == 0) {
                sendError(ErrEventOverflow);
                break;
            }
            if (offset + header > n) break;

            // Point "raw" to the event in the buffer
            struct {
                uint32 NextEntryOffset, Action, FileNameLength;
            } raw;
            static_assert(sizeof raw == header);
            std::memcpy(&raw, w->buf.data() + offset, header);

            // Create a buf that is the size of the path name
            std::vector<uint16> wname(std::min<std::size_t>(raw.FileNameLength, n - offset - header) / 2);
            std::memcpy(wname.data(), w->buf.data() + offset + header, wname.size() * 2);
            std::string name(syscall::UTF16ToString(wname).view());
            string fullname = filepath::Join(w->path, name);

            uint64 mask = 0;
            switch (raw.Action) {
                case windows::FILE_ACTION_REMOVED_: mask = sysFSDELETESELF; break;
                case windows::FILE_ACTION_MODIFIED_: mask = sysFSMODIFY; break;
                case windows::FILE_ACTION_RENAMED_OLD_NAME_: w->rename = name; break;
                case windows::FILE_ACTION_RENAMED_NEW_NAME_: {
                    // Update saved path of all sub-watches and rename the
                    // names entry under the lock so WatchList() can't
                    // observe a torn state.
                    string old = filepath::Join(w->path, w->rename);
                    std::lock_guard l(mu_);
                    for (auto& [_, index] : watches_) {
                        for (auto& [_, ww] : index) {
                            if (isSameOrDescendantPath(ww->path, old)) {
                                ww->path = filepath::Join(fullname, strings::TrimPrefix(ww->path, old));
                            }
                        }
                    }
                    if (uint64 m = w->name(w->rename); m != 0) {
                        w->names[name] |= m;
                        w->names.erase(w->rename);
                        mask = sysFSMOVESELF;
                    }
                    break;
                }
            }

            if (raw.Action != windows::FILE_ACTION_RENAMED_NEW_NAME_) sendEvent(fullname, string(), w->name(name) & mask);
            if (raw.Action == windows::FILE_ACTION_REMOVED_) {
                uint64 ignored;
                {
                    std::lock_guard l(mu_);
                    ignored = w->name(name) & sysFSIGNORED;
                    w->names.erase(name);
                }
                sendEvent(fullname, string(), ignored);
            }

            if (!w->rename.empty() && raw.Action == windows::FILE_ACTION_RENAMED_NEW_NAME_) {
                sendEvent(fullname, filepath::Join(w->path, w->rename), w->mask & toFSnotifyFlags(raw.Action));
            } else {
                sendEvent(fullname, string(), w->mask & toFSnotifyFlags(raw.Action));
            }

            if (raw.Action == windows::FILE_ACTION_RENAMED_NEW_NAME_) {
                sendEvent(filepath::Join(w->path, w->rename), string(), w->name(name) & mask);
            }

            // Move to the next event in the buffer
            if (raw.NextEntryOffset == 0) break;
            offset += raw.NextEntryOffset;

            // Error!
            if (offset >= n) {
                sendError(errors::New("Windows system assumed buffer larger than it is, events have likely been missed"));
                break;
            }
        }
    }

    // The "done" message: removes every watch, closes the port and the
    // channels, and answers Close.
    void finish(chan<error> ch) {
        std::vector<ptr<watch>> all;
        {
            std::lock_guard l(mu_);
            for (const auto& [_, index] : watches_) {
                for (const auto& [_, w] : index) all.push_back(w);
            }
        }
        for (const auto& w : all) {
            deleteWatch(w);
            startRead(w);
        }

        error err = windows::CloseHandle(port_);
        if (err) err = os::NewSyscallError("CloseHandle", err);
        Events.close();
        Errors.close();
        ch.send(err);
    }

    chan<Event> Events;
    chan<error> Errors;

    windows::Handle port_;                                  // Handle to completion port
    chan<ptr<input>> input_ = make_chan<ptr<input>>(1);     // Inputs to the reader are sent on this channel
    chan<chan<error>> done_ = make_chan<chan<error>>(1);
    sync::Mutex mu_;      // Protects access to watches, closed
    watchMap watches_;    // Map of watches (key: i-number)
    bool closed_ = false;  // Set to true when Close() is first called
    // go++: every watch that may have a read pending, by its Overlapped;
    // only the I/O fiber uses it.
    std::unordered_map<windows::Overlapped*, ptr<watch>> live_;
};

}  // namespace

std::size_t inotifyWatchCount(const ptr<backend>&) { return 0; }

error windowsRemWatch(const ptr<backend>& b, std::string_view path) {
    auto* r = dynamic_cast<readDirChangesW*>(b.get());
    if (!r) return errors::New("not the Windows backend");
    return r->remWatchForTest(path);
}

std::pair<ptr<backend>, error> newBackend(chan<Event> ev, chan<error> errs) {
    auto [port, err] = windows::CreateIoCompletionPort(windows::InvalidHandle, 0, 0, 0);
    if (err) return {nullptr, os::NewSyscallError("CreateIoCompletionPort", err)};
    auto w = make_ptr<readDirChangesW>(std::move(ev), std::move(errs), port);
    w->start(w);
    return {w, nullptr};
}

}  // namespace gopp::fsnotify

#endif  // _WIN32
