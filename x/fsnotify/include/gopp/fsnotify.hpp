// The fsnotify package of github.com/fsnotify/fsnotify (v1.10.1): file
// system notifications, for Linux (inotify), macOS (kqueue) and Windows
// (ReadDirectoryChangesW).
//
//     auto [w, err] = fsnotify::NewWatcher();
//     if (err) return err;
//     go([w] {
//         for (;;) {
//             bool done = false;
//             select(recv(w->Events, [&](fsnotify::Event e, bool ok) {
//                        if (!ok) done = true;
//                        else if (e.Has(fsnotify::Write)) log::Println("modified:", e.Name);
//                    }),
//                    recv(w->Errors, [&](error err, bool ok) {
//                        if (!ok) done = true;
//                        else log::Println("error:", err);
//                    }));
//             if (done) return;
//         }
//     });
//     err = w->Add("/tmp");   // a directory: its entries' changes, not recursively
//     ...
//     w->Close();             // closes Events and Errors
//
// A Watcher watches a set of paths and sends their changes on its Events
// channel, and errors on its Errors channel; Close closes both. Watching
// is not recursive: a directory's entries are watched, not those of its
// subdirectories. The systems' notes are Watcher's below.
//
// Where go++ differs from fsnotify:
// - The FEN backend (illumos) is not ported, and kqueue's is for macOS,
//   not the BSDs.
// - Recursive watches ("dir/..."), which fsnotify keeps behind a switch
//   that only its tests turn on, are not ported: a path ending in "..."
//   is a path like any other. Neither are the unportable operations
//   (UnportableOpen, UnportableRead, UnportableCloseWrite,
//   UnportableCloseRead) and WithOps, which fsnotify v1.10.1 doesn't
//   export.
// - FSNOTIFY_DEBUG (debug messages on stderr) is not ported.
// - Watcher is held by ptr (Go's *Watcher). Its reader fiber holds it
//   too: a Watcher that isn't closed is never freed, as the goroutine of
//   a Watcher that isn't closed never exits in Go.
// - WatchList returns an empty vector where fsnotify returns nil (after
//   Close).
// - Event's renamedFrom, which String prints, is a public member: C++ has
//   no package-private fields, and an Event is an aggregate.
#pragma once

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/chan.hpp>
#include <gopp/errors.hpp>
#include <gopp/ptr.hpp>
#include <gopp/string.hpp>

#include <array>
#include <cstddef>
#include <functional>
#include <ostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#endif

namespace gopp::fsnotify {

// fsnotify.Op: a set of file operations, as bits; check them with Has
// (an Event may have several). It converts from uint32, and to it
// explicitly.
class Op {
public:
    constexpr Op(uint32 o = 0) noexcept : o_(o) {}
    constexpr explicit operator uint32() const noexcept { return o_; }

    // Op.Has: whether o has any of h's operations.
    constexpr bool Has(Op h) const noexcept { return (o_ & h.o_) != 0; }
    // Op.String: the operations by name, "CREATE|WRITE", or "[no events]".
    string String() const;

    friend constexpr Op operator|(Op a, Op b) noexcept { return a.o_ | b.o_; }
    friend constexpr Op operator&(Op a, Op b) noexcept { return a.o_ & b.o_; }
    // Go's ^o; o & ~b is Go's o &^ b.
    friend constexpr Op operator~(Op a) noexcept { return ~a.o_; }
    constexpr Op& operator|=(Op b) noexcept { return o_ |= b.o_, *this; }
    constexpr Op& operator&=(Op b) noexcept { return o_ &= b.o_, *this; }
    friend constexpr bool operator==(Op a, Op b) noexcept { return a.o_ == b.o_; }

    friend std::ostream& operator<<(std::ostream& os, Op o) { return os << o.String().view(); }

private:
    uint32 o_;
};

// The operations fsnotify reports; see Watcher for what each means on
// each system.
inline constexpr Op Create = 1u << 0;  // a new pathname was created
// The pathname was written to; this does *not* mean the write has
// finished, and a write can be followed by more writes. On Windows a
// Write on a directory can also mean that its entries changed.
inline constexpr Op Write = 1u << 1;
// The path was removed; any watches on it are removed. Some "remove"
// operations may be a Rename if the file is actually moved (to the
// trash, for example).
inline constexpr Op Remove = 1u << 2;
// The path was renamed to something else; any watches on it are removed.
inline constexpr Op Rename = 1u << 3;
// The file's attributes changed. Some software (indexers, anti-virus,
// backups) changes them often: acting on Chmod is seldom a good idea.
inline constexpr Op Chmod = 1u << 4;

// fsnotify.Event: a file system notification.
struct Event {
    // The path of the file or directory, relative to what was added:
    // Add("dir") gives "dir/file", Add("/path/to/dir")
    // "/path/to/dir/file".
    string Name{};
    // The operations; a bitmask, as some systems send several at once.
    // Check it with Has rather than ==.
    fsnotify::Op Op{};
    // For a Create that is the new name of a rename, the old path, when
    // both are watched (unexported in fsnotify; reliable for watched
    // directories only, not watched files). String prints it.
    string renamedFrom{};

    // Event.Has: whether the event has the operation op.
    bool Has(fsnotify::Op op) const noexcept { return Op.Has(op); }
    // Event.String: the operations and the quoted name:
    // `CREATE        "/file"`, with ` ← "/old"` after a rename's name.
    string String() const;

    friend bool operator==(const Event&, const Event&) = default;
    friend std::ostream& operator<<(std::ostream& os, const Event& e) { return os << e.String().view(); }
};

// fsnotify.ErrNonExistentWatch: "fsnotify: can't remove non-existent
// watch", from Remove of a path that isn't watched (wrapped, with the
// path).
extern const error ErrNonExistentWatch;
// fsnotify.ErrClosed: "fsnotify: watcher already closed", from Add after
// Close.
extern const error ErrClosed;
// fsnotify.ErrEventOverflow: "fsnotify: queue or buffer overflow", sent
// on Errors when events were lost: inotify's queue overflowed
// (IN_Q_OVERFLOW; the fs.inotify.max_queued_events sysctl sets its size),
// or ReadDirectoryChangesW's buffer did (WithBufferSize sets its size).
extern const error ErrEventOverflow;

// The options of AddWith (fsnotify's unexported withOpts and addOpt).
struct withOpts {
    int bufsize = 65536;  // 64K
    Op op = Create | Write | Remove | Rename | Chmod;
};
using addOpt = std::function<void(withOpts*)>;

// fsnotify.WithBufferSize: the size of ReadDirectoryChangesW's buffer, on
// Windows; no effect elsewhere. The default, 64K, is the largest that
// works on all file systems (SMB's limit). Raise it if Errors reports
// ErrEventOverflow; AddWith fails below 4096.
addOpt WithBufferSize(int bytes);

class backend;

// fsnotify.Watcher: watches a set of paths and sends their changes on
// Events. Hold it by ptr, from NewWatcher.
//
// Events sends the changes; a "path" may be a file, a directory, a
// symbolic link, or a special file such as a FIFO:
//
//   Create  A path was created; Writes may follow if data is written to
//           a file.
//   Remove  A path was removed.
//   Rename  A path was renamed, with the old path as Name, and a Create
//           follows with the new one. Renames are sent for watched
//           paths only: a file moved into a watched directory from an
//           unwatched one is just a Create, and one moved out of it just
//           a Rename.
//   Write   A file or named pipe was written to; a truncate is a Write
//           too. One write may be several events, depending on when the
//           system syncs things to disk.
//   Chmod   Attributes changed. On Linux also sent when a file is
//           removed (a link to an inode is). Never sent on Windows.
//
// Linux: a removed file's Remove isn't sent until all its descriptors are
// closed, and a delete always sends a Chmod first. The
// fs.inotify.max_user_watches sysctl limits the watches per user (each
// path added is one), and fs.inotify.max_user_instances the instances
// (each Watcher is one); past them Add fails with ENOSPC, NewWatcher with
// EMFILE.
//
// macOS: kqueue watches open files, so a watched directory takes a
// descriptor for itself and one for each of its entries: large ones need a
// higher limit of open files (ulimit -n, 256 by default). Sockets and named
// pipes aren't watched. A rename's Create has no old path.
//
// Windows: paths may use / as well as \. When a watched directory is
// removed, its own Remove is sent, but those of its entries may or may
// not be. Changing a directory's entries updates its last-write time: a
// Write for the directory may come with its entries' events.
class Watcher : public object {
public:
    // Watcher.Events: the changes. NewWatcher's is unbuffered, but
    // buffered 50 on Windows.
    chan<Event> Events;
    // Watcher.Errors: the errors.
    chan<error> Errors;

    // Watcher.Add: starts watching path; AddWith with no options.
    //
    // Watching a path twice is a no-op. Paths that don't exist can't be
    // watched. A watch is removed when its path is removed or renamed
    // (on Windows, only when it is removed). Network file systems (NFS,
    // SMB, FUSE) and special ones (/proc, /sys) generally don't notify.
    // Returns ErrClosed after Close.
    //
    // A directory's entries are watched, those created later too, but not
    // its subdirectories' (it's not recursive). Watching single files is
    // seldom a good idea: editors and many other programs replace a file
    // by writing a new one and renaming it over the old one, which ends
    // the watch. Watch the directory and filter Event.Name instead.
    error Add(std::string_view path);
    // Watcher.AddWith: Add with options (WithBufferSize).
    template <typename... Opts>
    error AddWith(std::string_view path, Opts&&... opts) {
        std::array<addOpt, sizeof...(Opts)> o{addOpt(std::forward<Opts>(opts))...};
        return addWith(path, o);
    }
    // Watcher.Remove: stops watching path (only path: what was added
    // below it stays watched). ErrNonExistentWatch (wrapped) if path
    // isn't watched; nil after Close.
    error Remove(std::string_view path);
    // Watcher.Close: removes all watches and closes Events and Errors.
    // Closing again does nothing.
    error Close();
    // Watcher.WatchList: the paths added with Add and not removed, in no
    // particular order; none after Close.
    std::vector<string> WatchList();

    explicit Watcher(ptr<backend> b, chan<Event> ev, chan<error> errs);
    ~Watcher() override;

private:
    error addWith(std::string_view path, std::span<const addOpt> opts);
    friend ptr<backend> backendOf(const Watcher& w);

    ptr<backend> b_;
};

// fsnotify.NewWatcher: a new Watcher, its Events channel unbuffered, but
// buffered 50 on Windows.
std::pair<ptr<Watcher>, error> NewWatcher();
// fsnotify.NewBufferedWatcher: a new Watcher whose Events channel buffers
// sz events, for bursts of events that the kernel's buffer can't hold
// (raise the kernel's limits if you can, rather).
std::pair<ptr<Watcher>, error> NewBufferedWatcher(std::size_t sz);

}  // namespace gopp::fsnotify
