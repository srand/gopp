// github.com/fsnotify/fsnotify v1.10.1: backend_inotify.go, without the
// recursive watches (fsnotify's enableRecurse, which only its tests turn
// on) and the unportable operations.
//
// go++: the inotify descriptor is an os::File on the poller, as in
// fsnotify: its reader fiber parks in Read, and Close wakes it with
// ErrClosed. handleEvent sends the error of a moved watch's removal after
// unlocking, where fsnotify sends it holding the mutex (which Close takes).
#if defined(__linux__)

#include "fsnotify_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/sys/unix.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace gopp::fsnotify {

const std::size_t defaultBufferSize = 0;

namespace {

struct watch {
    uint32 wd = 0;     // Watch descriptor (as returned by the inotify_add_watch() syscall)
    uint32 flags = 0;  // inotify flags of this watch (see inotify(7) for the list of valid flags)
    string path;       // Watch path.
};

struct koekje {
    uint32 cookie = 0;
    string path;
};

class watches {
public:
    watch* byPath(std::string_view path) {
        auto it = path_.find(std::string(path));
        return it == path_.end() ? nullptr : byWd(it->second);
    }
    watch* byWd(uint32 wd) {
        auto it = wd_.find(wd);
        return it == wd_.end() ? nullptr : &it->second;
    }
    bool hasPath(std::string_view path) const { return path_.contains(std::string(path)); }
    std::size_t len() const { return wd_.size(); }
    void remove(const watch& w) {
        path_.erase(std::string(w.path.view()));
        wd_.erase(w.wd);
    }

    // removePath: the watch descriptors of path, which it forgets.
    std::pair<std::vector<uint32>, error> removePath(std::string_view path) {
        auto it = path_.find(std::string(path));
        if (it == path_.end()) return {{}, fmt::Errorf("{}: {}", fmt::W(ErrNonExistentWatch), path)};
        uint32 wd = it->second;
        path_.erase(it);
        wd_.erase(wd);
        return {{wd}, nullptr};
    }

    // updatePath: f gets the watch of path (nullptr if none) and returns
    // the watch to keep, or an error.
    template <typename F>
    error updatePath(std::string_view path, F&& f) {
        uint32 wd = 0;
        bool ok = false;
        watch* existing = nullptr;
        if (auto it = path_.find(std::string(path)); it != path_.end()) {
            wd = it->second;
            ok = true;
            existing = byWd(wd);
        }
        auto [upd, err] = f(existing);
        if (err) return err;
        if (upd) {
            watch u = *upd;
            wd_[u.wd] = u;
            path_[std::string(u.path.view())] = u.wd;
            if (ok && u.wd != wd) wd_.erase(wd);
        }
        return nullptr;
    }

    std::vector<string> paths() const {
        std::vector<string> out;
        out.reserve(path_.size());
        for (const auto& [p, _] : path_) out.emplace_back(p);
        return out;
    }

private:
    std::unordered_map<uint32, watch> wd_;         // wd → watch
    std::unordered_map<std::string, uint32> path_;  // pathname → wd
};

class inotify final : public backend {
public:
    inotify(chan<Event> ev, chan<error> errs, int fd)
        : shared_(ev, errs), fd_(fd), inotifyFile_(os::NewFile(uintptr(fd), "")) {}

    void start(ptr<inotify> self) {
        go([self] { self->readEvents(); });
    }

    error Close() override {
        if (shared_.close()) return nullptr;
        // Causes any blocking reads to return with an error, provided the
        // file still supports deadline operations.
        if (error err = inotifyFile_->Close()) return err;
        doneResp_.recv();  // Wait for readEvents() to finish.
        return nullptr;
    }

    error AddWith(std::string_view path, std::span<const addOpt> opts) override {
        if (shared_.isClosed()) return ErrClosed;
        withOpts with = getOptions(opts);

        uint32 flags = 0;
        if (with.op.Has(fsnotify::Create)) flags |= unix::IN_CREATE_;
        if (with.op.Has(Write)) flags |= unix::IN_MODIFY_;
        if (with.op.Has(fsnotify::Remove)) flags |= unix::IN_DELETE_ | unix::IN_DELETE_SELF_;
        if (with.op.Has(Rename)) flags |= unix::IN_MOVED_TO_ | unix::IN_MOVED_FROM_ | unix::IN_MOVE_SELF_;
        if (with.op.Has(Chmod)) flags |= unix::IN_ATTRIB_;

        std::lock_guard l(shared_.mu);
        return add(filepath::Clean(path), flags);
    }

    error Remove(std::string_view name) override {
        if (shared_.isClosed()) return nullptr;
        std::lock_guard l(shared_.mu);
        return remove(filepath::Clean(name));
    }

    std::vector<string> WatchList() override {
        if (shared_.isClosed()) return {};
        std::lock_guard l(shared_.mu);
        return watches_.paths();
    }

private:
    error add(const string& path, uint32 flags) {
        return watches_.updatePath(path, [&](watch* existing) -> std::pair<watch*, error> {
            if (existing) flags |= existing->flags | unix::IN_MASK_ADD_;

            auto [wd, err] = unix::InotifyAddWatch(fd_, path, flags);
            if (wd == -1) return {nullptr, err};

            if (watch* e = watches_.byWd(uint32(wd))) return {e, nullptr};

            if (!existing) {
                scratch_ = watch{.wd = uint32(wd), .flags = flags, .path = path};
                return {&scratch_, nullptr};
            }
            existing->wd = uint32(wd);
            existing->flags = flags;
            return {existing, nullptr};
        });
    }

    error remove(std::string_view name) {
        auto [wds, err] = watches_.removePath(name);
        if (err) return err;
        for (uint32 wd : wds) {
            // EBADF or EINVAL: see fsnotify's TODO; returned as it does.
            if (auto [_, rerr] = unix::InotifyRmWatch(fd_, wd); rerr) return rerr;
        }
        return nullptr;
    }

    // readEvents reads from the inotify file descriptor, converts the
    // received events into Event objects and sends them via the Events
    // channel.
    void readEvents() {
        std::vector<byte> buf(unix::SizeofInotifyEvent * 4096);  // Buffer for a maximum of 4096 raw events
        run(buf);
        doneResp_.close();
        shared_.Errors.close();
        shared_.Events.close();
    }

    void run(std::vector<byte>& buf) {
        for (;;) {
            if (shared_.isClosed()) return;

            auto [n, err] = inotifyFile_->Read(buf);
            if (err) {
                if (errors::Is(err, os::ErrClosed)) return;
                if (!shared_.sendError(err)) return;
                continue;
            }

            if (n < unix::SizeofInotifyEvent) {
                // Read was too short; EOF should really never happen.
                error e = n == 0 ? io::EOF_ : errors::New("notify: short read in readEvents()");
                if (!shared_.sendError(e)) return;
                continue;
            }

            // We don't know how many events we just read into the buffer
            // While the offset points to at least one whole event.
            isize offset = 0;
            while (offset <= n - unix::SizeofInotifyEvent) {
                unix::InotifyEvent in;
                std::memcpy(&in, buf.data() + offset, sizeof in);

                if (in.Mask & unix::IN_Q_OVERFLOW_) {
                    if (!shared_.sendError(ErrEventOverflow)) return;
                }

                std::string_view raw(reinterpret_cast<const char*>(buf.data()) + offset + unix::SizeofInotifyEvent,
                                     std::min<std::size_t>(in.Len, std::size_t(n - offset - unix::SizeofInotifyEvent)));
                while (!raw.empty() && raw.back() == '\0') raw.remove_suffix(1);

                auto [ev, sendErr] = handleEvent(in, raw);
                if (!shared_.sendError(sendErr)) return;
                if (!shared_.sendEvent(std::move(ev))) return;

                // Move to the next event in the buffer
                offset += unix::SizeofInotifyEvent + isize(in.Len);
            }
        }
    }

    // handleEvent: the event to send (none if its Op is 0), and an error
    // to send before it.
    std::pair<Event, error> handleEvent(const unix::InotifyEvent& in, std::string_view entry) {
        std::lock_guard l(shared_.mu);

        // If the event happened to the watched directory or the watched
        // file, the kernel doesn't append the filename to the event, but we
        // would like to always fill the the "Name" field with a valid
        // filename. We retrieve the path of the watch from the "paths" map.
        //
        // Can be nil if Remove() was called in another goroutine for this
        // path inbetween reading the events from the kernel and reading the
        // internal state. Not much we can do about it, so just skip. See
        // #616.
        watch* wp = watches_.byWd(uint32(in.Wd));
        if (!wp) return {};
        watch w = *wp;

        string name = w.path;
        if (in.Len > 0) name = string(std::string(w.path.view()) + "/" + std::string(entry));

        if (in.Mask & (unix::IN_IGNORED_ | unix::IN_UNMOUNT_)) {
            watches_.remove(w);
            return {};
        }

        // inotify will automatically remove the watch on deletes; just need
        // to clean our state here.
        if ((in.Mask & unix::IN_DELETE_SELF_) == unix::IN_DELETE_SELF_) watches_.remove(w);

        // We can't really update the state when a watched path is moved;
        // only IN_MOVE_SELF is sent and not IN_MOVED_{FROM,TO}. So remove
        // the watch.
        error rmErr;
        if ((in.Mask & unix::IN_MOVE_SELF_) == unix::IN_MOVE_SELF_) {
            if (error err = remove(w.path); err && !errors::Is(err, ErrNonExistentWatch)) rmErr = err;
        }

        // Skip if we're watching both this path and the parent; the parent
        // will already send a delete so no need to do it twice.
        if (in.Mask & unix::IN_DELETE_SELF_) {
            if (watches_.hasPath(filepath::Dir(w.path))) return {Event{}, rmErr};
        }

        return {newEvent(name, in.Mask, in.Cookie), rmErr};
    }

    Event newEvent(string name, uint32 mask, uint32 cookie) {
        Event e{.Name = std::move(name)};
        auto has = [mask](uint32 f) { return (mask & f) == f; };
        if (has(unix::IN_CREATE_) || has(unix::IN_MOVED_TO_)) e.Op |= Create;
        if (has(unix::IN_DELETE_SELF_) || has(unix::IN_DELETE_)) e.Op |= fsnotify::Remove;
        if (has(unix::IN_MODIFY_)) e.Op |= Write;
        if (has(unix::IN_MOVE_SELF_) || has(unix::IN_MOVED_FROM_)) e.Op |= Rename;
        if (has(unix::IN_ATTRIB_)) e.Op |= Chmod;

        // Store rename cookies in an array, with the index wrapping to 0
        // (fsnotify's LRU of ten): a MOVED_FROM sets the cookie, and the
        // MOVED_TO that usually comes next reads it. A file moved out of
        // the watched directory sets one that is never read.
        if (cookie != 0) {
            if (has(unix::IN_MOVED_FROM_)) {
                cookies_[cookieIndex_] = koekje{cookie, e.Name};
                cookieIndex_ = (cookieIndex_ + 1) % cookies_.size();
            } else if (has(unix::IN_MOVED_TO_)) {
                for (const auto& c : cookies_) {
                    if (c.cookie == cookie) {
                        e.renamedFrom = c.path;
                        break;
                    }
                }
            }
        }
        return e;
    }

    shared shared_;
    int fd_;
    ptr<os::File> inotifyFile_;
    watches watches_;
    watch scratch_;
    chan<empty> doneResp_ = make_chan<empty>();  // Channel to respond to Close
    // Only handleEvent, under the mutex, uses them.
    std::array<koekje, 10> cookies_;
    std::size_t cookieIndex_ = 0;

    friend std::size_t fsnotify::inotifyWatchCount(const ptr<backend>& b);
};

}  // namespace

std::size_t inotifyWatchCount(const ptr<backend>& b) {
    auto* in = dynamic_cast<inotify*>(b.get());
    if (!in) return 0;
    std::lock_guard l(in->shared_.mu);
    return in->watches_.len();
}

std::pair<ptr<backend>, error> newBackend(chan<Event> ev, chan<error> errs) {
    // Need to set nonblocking mode for SetDeadline to work, otherwise
    // blocking I/O operations won't terminate on close.
    auto [fd, errno_] = unix::InotifyInit1(unix::IN_CLOEXEC_ | unix::IN_NONBLOCK_);
    if (fd == -1) return {nullptr, fmt::Errorf("couldn't initialize inotify: {}", fmt::W(errno_))};

    auto w = make_ptr<inotify>(std::move(ev), std::move(errs), fd);
    w->start(w);
    return {w, nullptr};
}

}  // namespace gopp::fsnotify

#endif  // __linux__
