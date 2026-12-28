// github.com/fsnotify/fsnotify v1.10.1: backend_kqueue.go, for macOS,
// without the debug messages.
//
// kqueue watches open files: a watched directory has a descriptor of its
// own and one for each of its entries, and says only that its entries
// changed, so that new ones are found by reading it again.
//
// go++: one mutex guards the state, held while a watch is added or removed,
// where fsnotify has one for the maps alone. So a descriptor is closed once,
// Adds of one path at the same time open it once, and nothing is added after
// Close. An event of a watch that was just removed is dropped, where
// fsnotify sends one without a name.
#if defined(__APPLE__)

#include "fsnotify_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/sys/unix.hpp>

#include <array>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gopp::fsnotify {

const std::size_t defaultBufferSize = 0;

namespace {

// Watch all events (except NOTE_EXTEND, NOTE_LINK, NOTE_REVOKE)
constexpr uint32 noteAllEvents = unix::NOTE_DELETE_ | unix::NOTE_WRITE_ | unix::NOTE_ATTRIB_ | unix::NOTE_RENAME_;

std::string str(std::string_view s) { return std::string(s); }

struct watch {
    int wd = 0;
    string name;
    string linkName;  // In case of links; name is the target, and this is the link.
    bool isDir = false;
    uint32 dirFlags = 0;
};

// fsnotify's watches, under the backend's mutex.
struct watches {
    std::unordered_map<int, watch> wd;                              // wd → watch
    std::unordered_map<std::string, int> path;                      // pathname → wd
    std::unordered_map<std::string, std::unordered_set<int>> byDir;  // dirname(path) → wd
    std::unordered_set<std::string> seen;                           // Keep track of if we know this file exists.
    std::unordered_set<std::string> byUser;                         // Watches added with Watcher.Add()

    // The user's watches in the directory dir are left out.
    std::vector<string> watchesInDir(std::string_view dir) const {
        std::vector<string> l;
        auto it = byDir.find(str(dir));
        if (it == byDir.end()) return l;
        for (int fd : it->second) {
            auto w = wd.find(fd);
            if (w != wd.end() && !byUser.contains(str(w->second.name.view()))) l.push_back(w->second.name);
        }
        return l;
    }

    // A path that is another's link has no watch: its wd is -1.
    void addLink(std::string_view p) {
        path[str(p)] = -1;
        seen.insert(str(p));
    }

    void add(const watch& w) {
        path[str(w.name.view())] = w.wd;
        byDir[str(filepath::Dir(w.name).view())].insert(w.wd);
        wd[w.wd] = w;
    }

    watch* byWd(int fd) {
        auto it = wd.find(fd);
        return it == wd.end() ? nullptr : &it->second;
    }
    watch* byPath(std::string_view p) {
        auto it = path.find(str(p));
        return it == path.end() ? nullptr : byWd(it->second);
    }

    void remove(int fd, std::string_view p) {
        path.erase(str(p));
        byUser.erase(str(p));
        if (auto it = byDir.find(str(filepath::Dir(p).view())); it != byDir.end()) {
            it->second.erase(fd);
            if (it->second.empty()) byDir.erase(it);
        }
        wd.erase(fd);
        seen.erase(str(p));
    }

    void markSeen(std::string_view p, bool exists) {
        if (exists) seen.insert(str(p));
        else seen.erase(str(p));
    }
};

class kqueue final : public backend {
public:
    kqueue(chan<Event> ev, chan<error> errs, int kq, std::array<int, 2> closepipe)
        : shared_(std::move(ev), std::move(errs)), kq_(kq), closepipe_(closepipe) {}

    void start(ptr<kqueue> self) {
        go([self] { self->readEvents(); });
    }

    error Close() override {
        if (shared_.close()) return nullptr;
        std::lock_guard l(mu_);
        // Closing a descriptor removes its events from the queue, which
        // readEvents may have closed by now.
        for (const auto& [fd, _] : watches_.wd) unix::Close(fd);
        watches_ = watches{};
        unix::Close(closepipe_[1]);  // Send "quit" message to readEvents
        return nullptr;
    }

    // withOps' operations aren't filtered, as in fsnotify.
    error AddWith(std::string_view path, std::span<const addOpt>) override {
        std::lock_guard l(mu_);
        if (auto [_, err] = addWatch(path, noteAllEvents, false); err) return err;
        watches_.byUser.insert(str(path));
        return nullptr;
    }

    error Remove(std::string_view name) override {
        std::lock_guard l(mu_);
        return remove(name, true);
    }

    std::vector<string> WatchList() override {
        if (shared_.isClosed()) return {};
        std::lock_guard l(mu_);
        std::vector<string> out;
        out.reserve(watches_.byUser.size());
        for (const auto& p : watches_.byUser) out.emplace_back(p);
        return out;
    }

private:
    // remove, addWatch, watchDirectoryFiles, internalWatch and registerFd
    // are called with the mutex held.

    error remove(std::string_view path, bool unwatchFiles) {
        if (shared_.isClosed()) return nullptr;

        string name = filepath::Clean(path);
        watch* info = watches_.byPath(name);
        if (!info) return fmt::Errorf("{}: {}", fmt::W(ErrNonExistentWatch), name);
        int wd = info->wd;
        bool isDir = info->isDir;

        if (error err = registerFd(wd, unix::EV_DELETE_, 0)) return err;
        unix::Close(wd);
        watches_.remove(wd, name);

        // Find all watched paths that are in this directory that are not
        // external.
        if (unwatchFiles && isDir) {
            // Since these are internal, not much sense in propagating error
            // to the user, as that will just confuse them with an error
            // about a path they did not explicitly watch themselves.
            for (const auto& p : watches_.watchesInDir(name)) remove(p, true);
        }
        return nullptr;
    }

    // addWatch adds path to the watched file set; the flags are interpreted
    // as described in kevent(2).
    //
    // Returns the real path to the file which was added, with symlinks
    // resolved.
    std::pair<string, error> addWatch(std::string_view path, uint32 flags, bool listDir) {
        if (shared_.isClosed()) return {string(), ErrClosed};

        string name = filepath::Clean(path);

        watch info;
        bool alreadyWatching = false;
        if (watch* w = watches_.byPath(name)) {
            info = *w;
            alreadyWatching = true;
        }
        if (!alreadyWatching) {
            auto [fi, err] = os::Lstat(name);
            if (err) return {string(), err};

            // Don't watch sockets or named pipes.
            if (fi->Mode() & (os::ModeSocket | os::ModeNamedPipe)) return {string(), nullptr};

            // Follow symlinks, but only for paths added with Add(), and not
            // paths we're adding from internalWatch from a listdir.
            if (!listDir && (fi->Mode() & os::ModeSymlink)) {
                auto [link, lerr] = os::Readlink(name);
                if (lerr) return {string(), lerr};
                if (!filepath::IsAbs(link)) link = filepath::Join(filepath::Dir(name), link);

                if (watches_.byPath(link)) {
                    // Add to watches so we don't get spurious Create events
                    // later on when we diff the directories.
                    watches_.addLink(name);
                    return {link, nullptr};
                }

                info.linkName = name;
                name = link;
                std::tie(fi, err) = os::Lstat(name);
                if (err) return {string(), err};
            }

            auto [fd, oerr] = unix::Open(name, unix::O_EVTONLY_ | unix::O_CLOEXEC_, 0);
            if (oerr) return {string(), oerr};
            info.wd = fd;
            info.name = name;
            info.isDir = fi->IsDir();
        }

        if (error err = registerFd(info.wd, unix::EV_ADD_ | unix::EV_CLEAR_ | unix::EV_ENABLE_, flags)) {
            // One that was watched already keeps its descriptor.
            if (!alreadyWatching) unix::Close(info.wd);
            return {string(), err};
        }

        if (!alreadyWatching) watches_.add(info);

        // Watch the directory if it has not been watched before, or if it was
        // watched before, but perhaps only a NOTE_DELETE
        // (watchDirectoryFiles)
        if (info.isDir) {
            bool watchDir = (flags & unix::NOTE_WRITE_) && (!alreadyWatching || !(info.dirFlags & unix::NOTE_WRITE_));
            watches_.byWd(info.wd)->dirFlags = flags;
            if (watchDir) {
                if (error err = watchDirectoryFiles(info.linkName.empty() ? name : info.linkName)) {
                    return {string(), err};
                }
            }
        }
        return {name, nullptr};
    }

    // watchDirectoryFiles to mimic inotify when adding a watch on a directory
    error watchDirectoryFiles(const string& dirPath) {
        auto [files, err] = os::ReadDir(dirPath);
        if (err) return err;

        for (const auto& f : files) {
            string path = filepath::Join(dirPath, f->Name());

            auto [fi, ierr] = f->Info();
            if (ierr) return fmt::Errorf("{}: {}", strconv::Quote(path), fmt::W(ierr));

            auto [cleanPath, werr] = internalWatch(path, *fi);
            if (werr) {
                // No permission, or the entry resolved to a missing target
                // (e.g. a dangling symlink): not a problem, just skip. But do
                // mark it as seen to prevent it from being picked up as a
                // "new" file later (it still shows up in the directory
                // listing).
                if (!isPermission(werr) && !errors::Is(werr, os::ErrNotExist)) {
                    return fmt::Errorf("{}: {}", strconv::Quote(path), fmt::W(werr));
                }
                cleanPath = filepath::Clean(path);
            }

            watches_.markSeen(cleanPath, true);
        }
        return nullptr;
    }

    std::pair<string, error> internalWatch(std::string_view name, const os::FileInfo& fi) {
        if (fi.IsDir()) {
            // mimic Linux providing delete events for subdirectories, but
            // preserve the flags used if currently watching subdirectory
            watch* info = watches_.byPath(name);
            return addWatch(name, (info ? info->dirFlags : 0) | unix::NOTE_DELETE_ | unix::NOTE_RENAME_, true);
        }

        // Watch file to mimic Linux inotify.
        return addWatch(name, noteAllEvents, true);
    }

    // Register events with the queue.
    error registerFd(int fd, int flags, uint32 fflags) {
        unix::Kevent_t change;
        unix::SetKevent(&change, fd, unix::EVFILT_VNODE_, flags);
        change.Fflags = fflags;
        return unix::Kevent(kq_, {&change, 1}, {}, nullptr).second;
    }

    static bool isPermission(const error& err) {
        return errors::Is(err, unix::EACCES_) || errors::Is(err, unix::EPERM_);
    }

    // readEvents reads from kqueue and converts the received kevents into
    // Event values that it sends down the Events channel.
    void readEvents() {
        run();
        shared_.Events.close();
        shared_.Errors.close();
        std::lock_guard l(mu_);  // a Remove or an Add may be using the queue
        unix::Close(kq_);
        unix::Close(closepipe_[0]);
    }

    void run() {
        std::array<unix::Kevent_t, 10> buf;
        for (;;) {
            auto [n, err] = unix::Kevent(kq_, {}, buf, nullptr);
            if (err) {
                if (!shared_.sendError(fmt::Errorf("fsnotify.readEvents: {}", fmt::W(err)))) return;
                continue;
            }

            for (int i = 0; i < n; i++) {
                int wd = int(buf[std::size_t(i)].Ident);
                // Shut down the loop when the pipe is closed, but only after
                // all other events have been processed.
                if (wd == closepipe_[0]) return;
                if (!handleEvent(wd, buf[std::size_t(i)].Fflags)) return;
            }
        }
    }

    // handleEvent: false if the watcher is closed.
    bool handleEvent(int wd, uint32 mask) {
        Event event;
        bool isDir = false;
        {
            std::lock_guard l(mu_);
            // Without a watch, it was removed since; and on macOS an event
            // with Ident 0 comes at times, for no descriptor of ours.
            watch* w = watches_.byWd(wd);
            if (!w) return true;
            isDir = w->isDir;
            event = newEvent(w->name, w->linkName, mask);

            if (event.Has(Rename) || event.Has(fsnotify::Remove)) {
                remove(event.Name, false);
                watches_.markSeen(event.Name, false);
            }
        }

        if (isDir && event.Has(Write) && !event.Has(fsnotify::Remove)) {
            dirChange(event.Name);
        } else if (!shared_.sendEvent(event)) {
            return false;
        }

        // Look for a file that may have overwritten this; for example,
        // mv f1 f2 will delete f2, then create f2.
        if (event.Has(fsnotify::Remove)) {
            string path = filepath::Clean(event.Name);
            if (isDir) {
                bool found;
                {
                    std::lock_guard l(mu_);
                    found = watches_.byPath(path) != nullptr;
                }
                if (found && !shared_.sendError(dirChange(path))) return false;
            } else if (auto [fi, err] = os::Lstat(path); !err) {
                if (!shared_.sendError(sendCreateIfNew(path, *fi))) return false;
            }
        }
        return true;
    }

    // newEvent returns an platform-independent Event based on kqueue Fflags.
    static Event newEvent(const string& name, const string& linkName, uint32 mask) {
        // If the user watched "/path/link" then emit events as "/path/link"
        // rather than "/path/target".
        Event e{.Name = linkName.empty() ? name : linkName};
        if (mask & unix::NOTE_DELETE_) e.Op |= fsnotify::Remove;
        if (mask & unix::NOTE_WRITE_) e.Op |= Write;
        if (mask & unix::NOTE_RENAME_) e.Op |= Rename;
        if (mask & unix::NOTE_ATTRIB_) e.Op |= Chmod;
        // No point sending a write and delete event at the same time: if it's
        // gone, then it's gone.
        if (e.Op.Has(Write) && e.Op.Has(fsnotify::Remove)) e.Op &= ~Write;
        return e;
    }

    // Search the directory for new files and send an event for them.
    //
    // This functionality is to have the BSD watcher match the inotify, which
    // sends a create event for files created in a watched directory.
    error dirChange(const string& dir) {
        auto [files, err] = os::ReadDir(dir);
        if (err) {
            // Directory no longer exists: we can ignore this safely. kqueue
            // will still give us the correct events.
            if (errors::Is(err, os::ErrNotExist)) return nullptr;
            return fmt::Errorf("fsnotify.dirChange {}: {}", strconv::Quote(dir), fmt::W(err));
        }

        for (const auto& f : files) {
            auto [fi, ierr] = f->Info();
            if (ierr) {
                if (errors::Is(ierr, os::ErrNotExist)) return nullptr;
                return fmt::Errorf("fsnotify.dirChange: {}", fmt::W(ierr));
            }

            if (error serr = sendCreateIfNew(filepath::Join(dir, fi->Name()), *fi)) {
                // Don't need to send an error if this file isn't readable.
                if (isPermission(serr) || errors::Is(serr, os::ErrNotExist)) return nullptr;
                return fmt::Errorf("fsnotify.dirChange: {}", fmt::W(serr));
            }
        }
        return nullptr;
    }

    // Send a create event if the file isn't already being tracked, and start
    // watching this file.
    error sendCreateIfNew(const string& path, const os::FileInfo& fi) {
        bool seen;
        {
            std::lock_guard l(mu_);
            seen = watches_.seen.contains(str(path.view()));
        }
        if (!seen && !shared_.sendEvent(Event{.Name = path, .Op = Create})) return nullptr;

        // Like watchDirectoryFiles, but without doing another ReadDir.
        std::lock_guard l(mu_);
        auto [name, err] = internalWatch(path, fi);
        if (err) return err;
        watches_.markSeen(name, true);
        return nullptr;
    }

    shared shared_;
    int kq_;                        // File descriptor (as returned by the kqueue() syscall).
    std::array<int, 2> closepipe_;  // Pipe used for closing kq.
    sync::Mutex mu_;
    watches watches_;

    friend kqueueCounts fsnotify::kqueueWatchCounts(const ptr<backend>& b);
};

}  // namespace

std::size_t inotifyWatchCount(const ptr<backend>&) { return 0; }

kqueueCounts kqueueWatchCounts(const ptr<backend>& b) {
    auto* k = dynamic_cast<kqueue*>(b.get());
    if (!k) return {};
    std::lock_guard l(k->mu_);
    const watches& w = k->watches_;
    return {w.wd.size(), w.path.size(), w.byDir.size(), w.seen.size(), w.byUser.size()};
}

// newBackend creates a new kernel event queue.
//
// This registers a new event on closepipe, which will trigger an event when
// it's closed. This way we can use kevent() without timeout/polling; without
// the closepipe, it would block forever and we wouldn't be able to stop it at
// all.
std::pair<ptr<backend>, error> newBackend(chan<Event> ev, chan<error> errs) {
    // A child doesn't inherit a kqueue. ForkLock keeps one from inheriting
    // the pipe before it is close-on-exec.
    auto [kq, err] = unix::Kqueue();
    if (err) return {nullptr, err};

    std::array<int, 2> closepipe{-1, -1};
    {
        syscall::ForkLock.RLock();
        err = unix::Pipe(closepipe);
        if (!err) {
            unix::CloseOnExec(closepipe[0]);
            unix::CloseOnExec(closepipe[1]);
        }
        syscall::ForkLock.RUnlock();
    }
    if (err) {
        unix::Close(kq);
        return {nullptr, err};
    }

    // Register changes to listen on the closepipe.
    unix::Kevent_t change;
    unix::SetKevent(&change, closepipe[0], unix::EVFILT_READ_, unix::EV_ADD_ | unix::EV_ENABLE_ | unix::EV_ONESHOT_);
    if (error kerr = unix::Kevent(kq, {&change, 1}, {}, nullptr).second) {
        unix::Close(kq);
        unix::Close(closepipe[0]);
        unix::Close(closepipe[1]);
        return {nullptr, kerr};
    }

    auto w = make_ptr<kqueue>(std::move(ev), std::move(errs), kq, closepipe);
    w->start(w);
    return {w, nullptr};
}

}  // namespace gopp::fsnotify

#endif  // __APPLE__
