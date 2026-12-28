// fsnotify's internals: the backend interface (fsnotify.go), the state the
// backends share (shared.go), and the options fsnotify doesn't export.
#pragma once

#include <gopp/fsnotify.hpp>
#include <gopp/sync.hpp>

#include <span>
#include <string_view>
#include <vector>

namespace gopp::fsnotify {

// fsnotify's backend: what Watcher's methods forward to.
class backend : public object {
public:
    virtual error AddWith(std::string_view path, std::span<const addOpt> opts) = 0;
    virtual error Remove(std::string_view path) = 0;
    virtual std::vector<string> WatchList() = 0;
    virtual error Close() = 0;
};

// newBackend: the system's backend, sending on ev and errs.
std::pair<ptr<backend>, error> newBackend(chan<Event> ev, chan<error> errs);

// defaultBufferSize: the capacity of NewWatcher's Events channel.
extern const std::size_t defaultBufferSize;

// getOptions: the defaults, with opts applied.
withOpts getOptions(std::span<const addOpt> opts);

// withOps: the operations to watch for (unexported in fsnotify, which its
// tests use).
addOpt withOps(Op op);

// fsnotify.shared: the done channel and its mutex.
struct shared {
    chan<Event> Events;
    chan<error> Errors;
    chan<empty> done = make_chan<empty>();
    sync::Mutex mu;

    shared(chan<Event> ev, chan<error> errs) : Events(std::move(ev)), Errors(std::move(errs)) {}

    // Returns true if the event was sent, or false if watcher is closed.
    bool sendEvent(Event e);
    // Returns true if the error was sent, or false if watcher is closed.
    bool sendError(error err);
    bool isClosed();
    // Mark as closed; returns true if it was already closed.
    bool close();
};

// backendOf: the Watcher's backend, for the tests (fsnotify's w.b).
ptr<backend> backendOf(const Watcher& w);

// inotifyWatchCount: the number of watches of an inotify backend, for the
// tests (TestRemoveState's w.b.(*inotify).watches.len()); 0 elsewhere.
std::size_t inotifyWatchCount(const ptr<backend>& b);

#if defined(__APPLE__)
// kqueueWatchCounts: the sizes of the kqueue backend's maps, for the tests
// (TestRemoveState's and TestCloseClearsWatchState's w.b.(*kqueue).watches).
struct kqueueCounts {
    std::size_t wd = 0, path = 0, byDir = 0, seen = 0, byUser = 0;
};
kqueueCounts kqueueWatchCounts(const ptr<backend>& b);
#endif

#if defined(_WIN32)
// windowsRemWatch: the Windows backend's remWatch, for the tests
// (TestWindowsRemWatch).
error windowsRemWatch(const ptr<backend>& b, std::string_view path);
#endif

}  // namespace gopp::fsnotify
