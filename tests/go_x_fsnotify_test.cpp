// Ported from github.com/fsnotify/fsnotify v1.10.1's fsnotify_test.go,
// helpers_test.go, backend_inotify_test.go, backend_kqueue_test.go and
// backend_windows_test.go,
// with their test names, and the scripts of testdata/watch-dir,
// watch-file and watch-symlink (tests/testdata/fsnotify), which
// GoFsnotify.Script runs, eight at a time, as fsnotify runs them in
// parallel.
//
// Left out: the scripts of testdata/watch-recurse and those that require
// op_* (the unportable operations), TestRemoveRecursiveDoesNotRemove-
// SiblingPrefixWatch, TestRenameRecursiveDoesNotRenameSiblingPrefixWatch,
// TestWindowsRemWatchRecurseNil and TestRemove's "remove with ... when
// non-recursive" (recursive watches), and the benchmarks; go++ ports
// neither. The scripts' "state" and "debug" commands do nothing
// (FSNOTIFY_DEBUG isn't ported). The tests don't run in parallel
// (t.Parallel), but the scripts do; TestClose's "double close" waits for
// its Close calls, so that no fiber outlives the test. On Windows, a test
// that needs symbolic links is skipped when the process can't make one
// (fsnotify checks for an administrator). Under wine, the scripts and the
// test whose events wine's ReadDirectoryChangesW doesn't give skip (isWine).
#include <gopp/chan.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/fsnotify.hpp>
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include "fsnotify_internal.hpp"
#if defined(_WIN32)
#include "runtime/windows.hpp"  // after go++'s headers: it defines macros
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

using namespace gopp;
using fsnotify::Chmod;
using fsnotify::Create;
using fsnotify::Event;
using fsnotify::Op;
using fsnotify::Remove;
using fsnotify::Rename;
using fsnotify::Watcher;
using fsnotify::Write;

namespace {

#if defined(_WIN32)
constexpr std::string_view GOOS = "windows";
#elif defined(__APPLE__)
constexpr std::string_view GOOS = "darwin";
#else
constexpr std::string_view GOOS = "linux";
#endif

// Whether the test runs under wine, whose ntdll exports wine_get_version.
// Its ReadDirectoryChangesW (over inotify) reports less than Windows does:
// no Remove when a rename replaces a file or for a watched directory that
// is removed, no Write for a directory whose entries change, and odd names
// for symbolic links. The checks that depend on those skip there.
bool isWine() {
#if defined(_WIN32)
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll && ::GetProcAddress(ntdll, "wine_get_version");
#else
    return false;
#endif
}

// The scripts whose events differ under wine (see isWine).
constexpr std::string_view wineDiffers[] = {
    "watch-dir/create-cyclic-symlink",
    "watch-dir/create-unresolvable-symlink",
    "watch-dir/remove-symlink",
    "watch-dir/rename-from-unwatched-overwrite",
    "watch-dir/rename-overwrite",
    "watch-dir/rename-symlink",
    "watch-dir/subdir",
    "watch-dir/symlink-dir",
    "watch-dir/symlink-file",
    "watch-file/overwrite-watched-file",
    "watch-file/overwrite-watched-file-with-watched-file",
};

// ---------------------------------------------------------------------------
// testing.T, for tests whose helpers run on other fibers too.

struct fatal {};
struct skipped {};

struct T : object {
    std::string name;
    sync::Mutex mu;
    std::vector<std::string> errs;
    std::string skipMsg;
    bool skip = false;

    void Errorf(std::string_view msg) {
        std::lock_guard l(mu);
        errs.emplace_back(msg);
    }
    [[noreturn]] void Fatalf(std::string_view msg) {
        Errorf(msg);
        throw fatal{};
    }
    [[noreturn]] void Skip(std::string_view msg = {}) {
        {
            std::lock_guard l(mu);
            skip = true;
            skipMsg = msg;
        }
        throw skipped{};
    }
    bool failed() {
        std::lock_guard l(mu);
        return !errs.empty();
    }
};

// run: f(t) as a subtest, t.Run(name, f).
template <typename F>
void run(std::string_view name, F&& f) {
    auto t = make_ptr<T>();
    t->name = name;
    try {
        f(*t);
    } catch (const fatal&) {
    } catch (const skipped&) {
    }
    std::lock_guard l(t->mu);
    for (const auto& e : t->errs) ADD_FAILURE() << name << ": " << e;
    if (t->skip && t->errs.empty()) fmt::Println("[  SKIP    ] {}: {}", name, t->skipMsg);
}

std::string str(const string& s) { return std::string(s.view()); }
std::string str(const error& e) { return e ? std::string(e.Error().view()) : std::string("<nil>"); }

// ---------------------------------------------------------------------------
// helpers_test.go

// We wait a little bit after most commands; gives the system some time to
// sync things and makes things more consistent across platforms.
void eventSeparator() { time::Sleep(50 * time::Millisecond); }
void waitForEvents() { time::Sleep(500 * time::Millisecond); }

std::string join(std::initializer_list<std::string_view> elem) {
    std::vector<std::string_view> v;
    for (auto e : elem) v.push_back(e);
    return str(filepath::Join(std::span<const std::string_view>(v)));
}

// Take advantage of the fact that join skips empty parameters.
bool shouldWait(std::initializer_list<std::string_view> path) {
    return std::none_of(path.begin(), path.end(), [](std::string_view p) { return p.empty(); });
}

constexpr std::string_view noWait = "";

// newWatcher initializes an fsnotify Watcher instance.
ptr<Watcher> newWatcher(T& t, std::initializer_list<std::string_view> add = {}) {
    auto [w, err] = fsnotify::NewWatcher();
    if (err) t.Fatalf("newWatcher: " + str(err));
    for (auto a : add) {
        if (error aerr = w->Add(a)) t.Fatalf(fmt::Sprint("newWatcher: add {}: {}", strconv::Quote(a), aerr));
    }
    return w;
}

// addWatch adds a watch for a directory
void addWatch(T& t, const ptr<Watcher>& w, std::initializer_list<std::string_view> path) {
    std::string p = join(path);
    if (error err = w->Add(p)) t.Fatalf(fmt::Sprint("addWatch({}): {}", strconv::Quote(p), err));
}

// rmWatch removes a watch.
void rmWatch(T& t, const ptr<Watcher>& w, std::initializer_list<std::string_view> path) {
    std::string p = join(path);
    if (error err = w->Remove(p)) t.Fatalf(fmt::Sprint("rmWatch({}): {}", strconv::Quote(p), err));
}

// Create n empty files with the prefix in the directory dir.
[[maybe_unused]] int createFiles(T& t, std::string_view dir, std::string_view prefix, int n, time::Duration d) {
    auto fmtNum = [](int n) {
        std::string s = fmt::Sprint("{:09}", n).str();
        return s.substr(0, 3) + "_" + s.substr(3, 3) + "_" + s.substr(6);
    };
    auto deadline = time::Now().Add(d);
    int created = 0;
    for (int i = 0; i < n; i++) {
        if (time::Now().After(deadline)) return created;
        std::string path = join({dir, std::string(prefix) + fmtNum(i)});
        auto [fp, err] = os::Create(path);
        if (err) {
            t.Errorf("create failed for " + fmtNum(i) + ": " + str(err));
            continue;
        }
        if (error cerr = fp->Close()) t.Errorf("close failed for " + fmtNum(i) + ": " + str(cerr));
        if (error rerr = os::Remove(path)) t.Errorf("remove failed for " + fmtNum(i) + ": " + str(rerr));
        created++;
    }
    return created;
}

#define FS_CMD(NAME, CALL)                                                                   \
    {                                                                                        \
        std::string p = join(path);                                                          \
        if (error err = (CALL)) t.Fatalf(fmt::Sprint(NAME "({}): {}", strconv::Quote(p), err)); \
        if (shouldWait(path)) eventSeparator();                                              \
    }

void mkdir(T& t, std::initializer_list<std::string_view> path) FS_CMD("mkdir", os::Mkdir(p, 0755))
void mkdirAll(T& t, std::initializer_list<std::string_view> path) FS_CMD("mkdirAll", os::MkdirAll(p, 0755))
void rm(T& t, std::initializer_list<std::string_view> path) FS_CMD("rm", os::Remove(p))
void rmAll(T& t, std::initializer_list<std::string_view> path) FS_CMD("rmAll", os::RemoveAll(p))
void chmod(T& t, os::FileMode mode, std::initializer_list<std::string_view> path) FS_CMD("chmod", os::Chmod(p, mode))
#if defined(_WIN32)
const error errNoFifo = errors::New("no FIFOs on Windows");
const error errNoNode = errors::New("no device nodes on Windows");
void mkfifo(T& t, std::initializer_list<std::string_view> path) FS_CMD("mkfifo", errNoFifo)
void mknod(T& t, int dev, std::initializer_list<std::string_view> path) FS_CMD("mknod", errNoNode)
#else
void mkfifo(T& t, std::initializer_list<std::string_view> path) FS_CMD("mkfifo", syscall::Mkfifo(p, 0644))
void mknod(T& t, int dev, std::initializer_list<std::string_view> path) FS_CMD("mknod", syscall::Mknod(p, 0644, dev))
#endif
void symlink(T& t, std::string_view target, std::initializer_list<std::string_view> path)
    FS_CMD("symlink", os::Symlink(target, p))
void mv(T& t, std::string_view src, std::initializer_list<std::string_view> path) FS_CMD("mv", os::Rename(src, p))
void cat(T& t, std::initializer_list<std::string_view> path) FS_CMD("cat", os::ReadFile(p).second)

void touch(T& t, std::initializer_list<std::string_view> path) {
    std::string p = join(path);
    auto [fp, err] = os::Create(p);
    if (err) t.Fatalf(fmt::Sprint("touch({}): {}", strconv::Quote(p), err));
    if (error cerr = fp->Close()) t.Fatalf(fmt::Sprint("touch({}): {}", strconv::Quote(p), cerr));
    if (shouldWait(path)) eventSeparator();
}

// echo > and echo >>
void echo(T& t, bool trunc, std::string_view data, std::initializer_list<std::string_view> path) {
    std::string n = trunc ? "echoTrunc" : "echoAppend";
    std::string p = join(path);
    error err = [&]() -> error {
        ptr<os::File> fp;
        error err;
        if (trunc) std::tie(fp, err) = os::Create(p);
        else std::tie(fp, err) = os::OpenFile(p, os::O_RDWR_ | os::O_CREATE_ | os::O_APPEND_, 0666);
        if (err) return err;
        if (error e = fp->Sync()) return e;
        if (shouldWait(path)) eventSeparator();
        if (error e = fp->WriteString(data).second) return e;
        if (error e = fp->Sync()) return e;
        if (shouldWait(path)) eventSeparator();
        return fp->Close();
    }();
    if (err) t.Fatalf(fmt::Sprint("{}({}): {}", n, strconv::Quote(p), err));
}
void echoAppend(T& t, std::string_view data, std::initializer_list<std::string_view> path) {
    echo(t, false, data, path);
}
void echoTrunc(T& t, std::string_view data, std::initializer_list<std::string_view> path) {
    echo(t, true, data, path);
}

// HasPrivilegesForSymlink: on Windows, whether this process can make
// symbolic links (fsnotify checks for an administrator); elsewhere true.
bool hasPrivilegesForSymlink() {
#if defined(_WIN32)
    static std::atomic<int> cached{-1};
    int c = cached.load();
    if (c >= 0) return c == 1;
    auto [dir, err] = os::MkdirTemp("", "gopp_fsnotify_symlink");
    if (err) return false;
    bool ok = !os::Symlink(join({str(dir), "target"}), join({str(dir), "link"}));
    os::RemoveAll(dir);
    cached = ok ? 1 : 0;
    return ok;
#else
    return true;
#endif
}

using Events = std::vector<Event>;

std::string toString(const Events& e) {
    std::string b;
    for (std::size_t i = 0; i < e.size(); i++) {
        if (i > 0) b += "\n";
        if (!e[i].renamedFrom.empty()) {
            b += fmt::Sprint("{:<8} {} ← {}", e[i].Op.String(), filepath::ToSlash(e[i].Name),
                             filepath::ToSlash(e[i].renamedFrom))
                     .str();
        } else {
            b += fmt::Sprint("{:<8} {}", e[i].Op.String(), filepath::ToSlash(e[i].Name)).str();
        }
    }
    return b;
}

std::string toString(const Event& e) { return toString(Events{e}); }

Events trimPrefix(Events e, std::string_view prefix) {
    for (auto& ev : e) {
        if (ev.Name == prefix) ev.Name = "/";
        else ev.Name = strings::TrimPrefix(ev.Name, prefix);
        if (ev.renamedFrom == prefix) ev.renamedFrom = "/";
        else ev.renamedFrom = strings::TrimPrefix(ev.renamedFrom, prefix);
    }
    return e;
}

std::string indent(const std::string& s) {
    std::string out = "\t";
    for (char c : s) {
        out += c;
        if (c == '\n') out += '\t';
    }
    return out;
}

// eventCollector: collects all events in an array.
//
//     auto w = newCollector(t);
//     w->collect(t);
//     .. do stuff ..
//     auto events = w->stop(t);
struct eventCollector : object {
    ptr<Watcher> w;
    Events e;
    sync::Mutex mu;
    chan<empty> done = make_chan<empty>();

    // stop collecting events and return what we've got.
    Events stop(T& t, time::Duration waitFor = time::Second) {
        waitForEvents();

        ptr<T> tp(&t);
        go([w = w, tp] {
            if (error err = w->Close()) tp->Errorf(str(err));
        });

        bool timedOut = false;
        select(gopp::recv(time::After(waitFor), [&] { timedOut = true; }), gopp::recv(done, [] {}));
        if (timedOut) t.Fatalf(fmt::Sprint("event stream was not closed after {}", waitFor));

        std::lock_guard l(mu);
        return e;
    }

    // Get all events we've found up to now and clear the event buffer.
    Events events(T&) {
        std::lock_guard l(mu);
        Events out;
        out.swap(e);
        return out;
    }

    // Start collecting events.
    void collect(T& t) {
        ptr<eventCollector> self(this);
        ptr<T> tp(&t);
        go([self, tp] {
            for (;;) {
                bool stop = false;
                select(gopp::recv(self->w->Errors,
                                  [&](error e, bool ok) {
                                      if (ok) tp->Errorf("eventCollector: unexpected error on Errors chan: " + str(e));
                                      stop = true;
                                  }),
                       gopp::recv(self->w->Events, [&](Event e, bool ok) {
                           if (!ok) {
                               stop = true;
                               return;
                           }
                           std::lock_guard l(self->mu);
                           self->e.push_back(std::move(e));
                       }));
                if (stop) {
                    self->done.send(empty{});
                    return;
                }
            }
        });
    }
};

ptr<eventCollector> newCollector(T& t, std::initializer_list<std::string_view> add = {}) {
    auto c = make_ptr<eventCollector>();
    c->w = newWatcher(t, add);
    return c;
}

// Create a new Events list from a string; for example:
//
//     CREATE        path
//     CREATE|WRITE  path
//
// Every event is one line, and any whitespace between the event and path
// are ignored. The path can optionally be surrounded in ". Anything after a
// "#" is ignored. Platform-specific tests can be added after GOOS (see
// fsnotify's newEvents).
Events newEvents(T& t, std::string_view s) {
    std::vector<std::string> groups{""};
    std::map<std::string, Events> events;
    int no = 0;
    for (auto lineS : strings::Split(s, "\n")) {
        no++;
        std::string_view line = lineS;
        if (auto i = line.find('#'); i != std::string_view::npos) line = line.substr(0, i);
        std::string l = str(strings::TrimSpace(line));
        if (l.empty()) continue;
        if (l.ends_with(':')) {
            groups.clear();
            for (auto g : strings::Split(strings::TrimRight(l, ":"), ",")) groups.push_back(str(strings::TrimSpace(g)));
            continue;
        }

        auto fields = strings::Fields(l);
        if (fields.size() != 2 && fields.size() != 4) {
            std::string f0 = str(strings::ToLower(fields[0]));
            if (f0 == "empty" || f0 == "no-events") {
                for (const auto& g : groups) events[g] = Events{};
                continue;
            }
            t.Fatalf(fmt::Sprint("newEvents: line {}: needs 2 or 4 fields: {}", no, l));
        }

        Op op;
        for (auto ee : strings::Split(fields[0], "|")) {
            std::string u = str(strings::ToUpper(ee));
            if (u == "CREATE") op |= Create;
            else if (u == "WRITE") op |= Write;
            else if (u == "REMOVE") op |= Remove;
            else if (u == "RENAME") op |= Rename;
            else if (u == "CHMOD") op |= Chmod;
            else t.Fatalf(fmt::Sprint("newEvents: line {} has unknown event {}: {}", no, strconv::Quote(ee), l));
        }

        string from;
        if (fields.size() > 2) {
            if (fields[2] != "←") t.Fatalf(fmt::Sprint("newEvents: line {}: invalid format: {}", no, l));
            from = strings::Trim(fields[3], "\"");
        }

        if (GOOS == "darwin") from = "";  // supportsRename: kqueue doesn't say
        for (const auto& g : groups) {
            events[g].push_back(Event{.Name = strings::Trim(fields[1], "\""), .Op = op, .renamedFrom = from});
        }
    }

    if (auto it = events.find(std::string(GOOS)); it != events.end()) return it->second;
    if (GOOS == "darwin") {  // the shortcut for all kqueue systems
        if (auto it = events.find("kqueue"); it != events.end()) return it->second;
    }
    return events[""];
}

bool isDescendantPath(std::string_view parent, std::string_view child) {
    if (child.empty()) return false;
    std::string p = str(strings::TrimRight(filepath::ToSlash(parent), "/"));
    std::string c = str(strings::TrimRight(filepath::ToSlash(child), "/"));
    if (p.empty()) p = "/";
    if (c.empty() || c == p) return false;
    if (p == "/") return c.starts_with("/");
    return c.starts_with(p + "/");
}

bool hasDescendantEvent(const Events& events, std::size_t i) {
    std::string parent = str(filepath::ToSlash(events[i].Name));
    if (parent.empty()) return false;
    parent = str(strings::TrimRight(parent, "/"));
    if (parent.empty()) parent = "/";
    for (std::size_t j = 0; j < events.size(); j++) {
        if (i == j) continue;
        if (isDescendantPath(parent, events[j].Name) || isDescendantPath(parent, events[j].renamedFrom)) return true;
    }
    return false;
}

Events normalizeEventsForCompare(const Events& events) {
    if (GOOS != "windows") return events;
    Events out;
    for (std::size_t i = 0; i < events.size(); i++) {
        if (events[i].Op == Write && hasDescendantEvent(events, i)) continue;
        out.push_back(events[i]);
    }
    return out;
}

void cmpEvents(T& t, std::string_view tmp, Events have, Events want) {
    have = normalizeEventsForCompare(trimPrefix(std::move(have), tmp));
    want = normalizeEventsForCompare(want);

    auto sorted = [](Events e) {
        std::sort(e.begin(), e.end(), [](const Event& a, const Event& b) { return toString(a) > toString(b); });
        return e;
    };
    if (toString(sorted(have)) != toString(sorted(want))) {
        t.Errorf("\nhave:\n" + indent(toString(have)) + "\nwant:\n" + indent(toString(want)));
    }
}

std::string tmppath(std::string_view tmp, std::string_view s) {
    if (s.empty()) return "";
    if (!s.starts_with("./")) return join({tmp, s});
    // Needed for creating relative links. Support that only with explicit
    // "./" – otherwise too easy to forget leading "/" and create files
    // outside of the tmp dir.
    return std::string(s);
}

// t.TempDir()
struct tempDir {
    std::string path;
    T& t;
    explicit tempDir(T& t) : t(t) {
        auto [d, err] = os::MkdirTemp("", "gopp_fsnotify");
        if (err) t.Fatalf("MkdirTemp: " + str(err));
        path = str(d);
    }
    ~tempDir() {
        if (error err = os::RemoveAll(path)) t.Errorf("TempDir RemoveAll cleanup: " + str(err));
    }
    operator std::string_view() const { return path; }
};

struct command {
    int line = 0;
    std::string cmd{};
    std::vector<std::string> args{};
};

void parseScript(T& t, std::string_view in) {
    std::vector<command> cmds;
    bool readW = false;
    std::string want;
    tempDir tmpd(t);
    std::string tmp = tmpd.path;

    int i = 0;
    for (auto lineS : strings::Split(in, "\n")) {
        i++;
        std::string line = str(strings::TrimSpace(lineS));
        if (line.empty() || line[0] == '#') continue;
        if (auto k = line.find('#'); k != std::string::npos) line = str(strings::TrimSpace(line.substr(0, k)));
        if (line == "Output:") {
            readW = true;
            continue;
        }
        if (readW) {
            want += line + "\n";
            continue;
        }

        command cmd{.line = i};
        bool q = false;
        std::string cur;
        auto app = [&] {
            if (cur.empty()) return;
            if (cmd.cmd.empty()) cmd.cmd = cur;
            else cmd.args.push_back(cur);
            cur.clear();
        };
        for (char c : line) {
            switch (c) {
                case ' ':
                case '\t':
                    if (q) cur += c;
                    else app();
                    break;
                case '"':
                case '\'': q = !q; break;
                default: cur += c;
            }
        }
        app();
        cmds.push_back(std::move(cmd));
    }

    std::vector<std::function<void()>> todo;
    auto w = newCollector(t);
    auto mustArg = [&](const command& c, std::size_t n) {
        if (c.args.size() != n) {
            t.Fatalf(fmt::Sprint("line {}: {} requires exactly {} argument (have {})", c.line, strconv::Quote(c.cmd), n,
                                 c.args.size()));
        }
    };
    auto parseOp = [&](const command& c, std::string_view o) -> Op {
        std::string l = str(strings::ToLower(o));
        if (l == "default") return Create | Write | Remove | Rename | Chmod;
        if (l == "create") return Create;
        if (l == "write") return Write;
        if (l == "remove") return Remove;
        if (l == "rename") return Rename;
        if (l == "chmod") return Chmod;
        t.Fatalf(fmt::Sprint("line {}: unknown: {}", c.line + 1, strconv::Quote(o)));
    };

    for (const auto& c : cmds) {
        if (c.cmd == "skip" || c.cmd == "require") {
            mustArg(c, 1);
            const std::string& a = c.args[0];
            if (a == "op_all" || a == "op_open" || a == "op_read" || a == "op_close_write" || a == "op_close_read") {
                t.Skip("go++ doesn't port the unportable operations");
            } else if (a == "always") {
                t.Skip();
            } else if (a == "symlink") {
                if (!hasPrivilegesForSymlink()) t.Skip(c.cmd + " symlink: no permission for symbolic links");
            } else if (a == "mkfifo") {
                if (GOOS == "windows") t.Skip("No named pipes on Windows");
            } else if (a == "mknod") {
                if (GOOS == "windows") t.Skip("No device nodes on Windows");
                if (GOOS == "darwin") t.Skip("needs root on macOS");
            } else if (a == "recurse") {
                t.Skip("go++ doesn't port the recursive watches");
            } else if (a == "filter") {
                if (GOOS != "linux") t.Skip("withOps() not yet supported on " + std::string(GOOS));
            } else if (a == "windows") {
                if (GOOS == "windows") t.Skip("Skipping on Windows");
            } else if (a == "netbsd" || a == "openbsd") {
            } else {
                t.Fatalf(fmt::Sprint("line {}: unknown {} reason: {}", c.line, c.cmd, strconv::Quote(a)));
            }
        } else if (c.cmd == "state" || c.cmd == "debug") {
            // go++: not ported (the backend's state, FSNOTIFY_DEBUG).
        } else if (c.cmd == "stop") {
            mustArg(c, 0);
            break;
        } else if (c.cmd == "watch") {
            if (c.args.empty()) t.Fatalf(fmt::Sprint("line {}: {} requires at least 1 argument", c.line, c.cmd));
            if (c.args.size() == 1) {
                todo.push_back([&t, w, p = tmppath(tmp, c.args[0])] { addWatch(t, w->w, {p}); });
                continue;
            }
            Op op;
            for (std::size_t k = 1; k < c.args.size(); k++) op |= parseOp(c, c.args[k]);
            todo.push_back([&t, w, op, line = c.line, p = tmppath(tmp, c.args[0])] {
                if (error err = w->w->AddWith(p, fsnotify::withOps(op))) {
                    t.Fatalf(fmt::Sprint("line {}: addWatch({}): {}", line + 1, strconv::Quote(p), err));
                }
            });
        } else if (c.cmd == "print") {
            todo.push_back([args = c.args] {
                std::string s;
                for (const auto& a : args) s += (s.empty() ? "" : " ") + a;
                fmt::Println("{}", s);
            });
        } else if (c.cmd == "unwatch") {
            mustArg(c, 1);
            todo.push_back([&t, w, p = tmppath(tmp, c.args[0])] { rmWatch(t, w->w, {p}); });
        } else if (c.cmd == "watchlist") {
            mustArg(c, 1);
            auto [n, err] = strconv::ParseInt(c.args[0], 10, 0);
            if (err) t.Fatalf(fmt::Sprint("line {}: {}", c.line, err));
            todo.push_back([&t, w, n, line = c.line] {
                auto wl = w->w->WatchList();
                if (int64(wl.size()) != n) {
                    t.Errorf(fmt::Sprint("line {}: watchlist has {} entries, not {}", line, wl.size(), n));
                }
            });
        } else if (c.cmd == "touch") {
            mustArg(c, 1);
            todo.push_back([&t, p = tmppath(tmp, c.args[0])] { touch(t, {p}); });
        } else if (c.cmd == "mkdir") {
            auto args = c.args;
            bool recur = false;
            if (args.size() == 2 && args[0] == "-p") {
                recur = true;
                args.erase(args.begin());
            }
            if (args.size() != 1) mustArg(c, 1);
            if (recur) todo.push_back([&t, p = tmppath(tmp, args[0])] { mkdirAll(t, {p}); });
            else todo.push_back([&t, p = tmppath(tmp, args[0])] { mkdir(t, {p}); });
        } else if (c.cmd == "ln") {
            mustArg(c, 3);
            if (c.args[0] != "-s") t.Fatalf(fmt::Sprint("line {}: only ln -s is supported", c.line));
            todo.push_back([&t, target = tmppath(tmp, c.args[1]), p = tmppath(tmp, c.args[2])] {
                symlink(t, target, {p});
            });
        } else if (c.cmd == "mkfifo") {
            mustArg(c, 1);
            todo.push_back([&t, p = tmppath(tmp, c.args[0])] { mkfifo(t, {p}); });
        } else if (c.cmd == "mknod") {
            mustArg(c, 2);
            auto [n, err] = strconv::ParseInt(c.args[0], 10, 0);
            if (err) t.Fatalf(fmt::Sprint("line {}: {}", c.line, err));
            todo.push_back([&t, n, p = tmppath(tmp, c.args[1])] { mknod(t, int(n), {p}); });
        } else if (c.cmd == "mv") {
            mustArg(c, 2);
            todo.push_back([&t, src = tmppath(tmp, c.args[0]), dst = tmppath(tmp, c.args[1])] { mv(t, src, {dst}); });
        } else if (c.cmd == "rm") {
            auto args = c.args;
            bool recur = false;
            if (args.size() == 2 && args[0] == "-r") {
                recur = true;
                args.erase(args.begin());
            }
            if (args.size() != 1) mustArg(c, 1);
            if (recur) todo.push_back([&t, p = tmppath(tmp, args[0])] { rmAll(t, {p}); });
            else todo.push_back([&t, p = tmppath(tmp, args[0])] { rm(t, {p}); });
        } else if (c.cmd == "chmod") {
            mustArg(c, 2);
            auto [n, err] = strconv::ParseUint(c.args[0], 8, 32);
            if (err) t.Fatalf(fmt::Sprint("line {}: {}", c.line, err));
            todo.push_back([&t, n, p = tmppath(tmp, c.args[1])] { chmod(t, os::FileMode(uint32(n)), {p}); });
        } else if (c.cmd == "cat") {
            mustArg(c, 1);
            todo.push_back([&t, p = tmppath(tmp, c.args[0])] { cat(t, {p}); });
        } else if (c.cmd == "echo") {
            if (c.args.size() < 2 || c.args.size() > 3) {
                t.Fatalf(fmt::Sprint("line {}: {} requires 2 or 3 arguments (have {})", c.line, strconv::Quote(c.cmd),
                                     c.args.size()));
            }
            std::string data, op, dst;
            if (c.args.size() == 2) {  // echo foo >dst
                data = c.args[0];
                op = c.args[1].substr(0, 1);
                dst = c.args[1].substr(1);
                if (dst.starts_with(">")) {
                    op += dst.substr(0, 1);
                    dst = dst.substr(1);
                }
            } else {  // echo foo > dst
                data = c.args[0];
                op = c.args[1];
                dst = c.args[2];
            }
            if (op == ">") todo.push_back([&t, data, p = tmppath(tmp, dst)] { echoTrunc(t, data, {p}); });
            else if (op == ">>") todo.push_back([&t, data, p = tmppath(tmp, dst)] { echoAppend(t, data, {p}); });
            else t.Fatalf(fmt::Sprint("line {}: echo requires > (truncate) or >> (append): echo data >file", c.line));
        } else if (c.cmd == "sleep") {
            mustArg(c, 1);
            auto [n, err] = strconv::ParseInt(strings::TrimRight(c.args[0], "ms"), 10, 0);
            if (err) t.Fatalf(fmt::Sprint("line {}: {}", c.line, err));
            todo.push_back([n] { time::Sleep(n * time::Millisecond); });
        } else {
            t.Errorf(fmt::Sprint("line {}: unknown command {}", c.line, strconv::Quote(c.cmd)));
        }
    }

    w->collect(t);
    try {
        for (const auto& d : todo) d();
    } catch (...) {
        w->w->Close();
        throw;
    }
    auto ev = w->stop(t);
    cmpEvents(t, tmp, ev, newEvents(t, want));
}

// ---------------------------------------------------------------------------
// The scripts of testdata/watch-dir, watch-file and watch-symlink.

constexpr unsigned char script0[] = {
#embed "testdata/fsnotify/watch-dir/bug-277" suffix(,)
    0};
constexpr unsigned char script1[] = {
#embed "testdata/fsnotify/watch-dir/bug-727" suffix(,)
    0};
constexpr unsigned char script2[] = {
#embed "testdata/fsnotify/watch-dir/create-cyclic-symlink" suffix(,)
    0};
constexpr unsigned char script3[] = {
#embed "testdata/fsnotify/watch-dir/create-dev" suffix(,)
    0};
constexpr unsigned char script4[] = {
#embed "testdata/fsnotify/watch-dir/create-dir" suffix(,)
    0};
constexpr unsigned char script5[] = {
#embed "testdata/fsnotify/watch-dir/create-empty-file" suffix(,)
    0};
constexpr unsigned char script6[] = {
#embed "testdata/fsnotify/watch-dir/create-fifo" suffix(,)
    0};
constexpr unsigned char script7[] = {
#embed "testdata/fsnotify/watch-dir/create-file-in-subdir" suffix(,)
    0};
constexpr unsigned char script8[] = {
#embed "testdata/fsnotify/watch-dir/create-file-with-data" suffix(,)
    0};
constexpr unsigned char script9[] = {
#embed "testdata/fsnotify/watch-dir/create-unresolvable-symlink" suffix(,)
    0};
constexpr unsigned char script10[] = {
#embed "testdata/fsnotify/watch-dir/dir-only" suffix(,)
    0};
constexpr unsigned char script11[] = {
#embed "testdata/fsnotify/watch-dir/make-file-unreadable" suffix(,)
    0};
constexpr unsigned char script12[] = {
#embed "testdata/fsnotify/watch-dir/multiple-creates" suffix(,)
    0};
constexpr unsigned char script13[] = {
#embed "testdata/fsnotify/watch-dir/only-chmod" suffix(,)
    0};
constexpr unsigned char script14[] = {
#embed "testdata/fsnotify/watch-dir/only-create" suffix(,)
    0};
constexpr unsigned char script15[] = {
#embed "testdata/fsnotify/watch-dir/only-remove" suffix(,)
    0};
constexpr unsigned char script16[] = {
#embed "testdata/fsnotify/watch-dir/only-rename" suffix(,)
    0};
constexpr unsigned char script17[] = {
#embed "testdata/fsnotify/watch-dir/only-write" suffix(,)
    0};
constexpr unsigned char script18[] = {
#embed "testdata/fsnotify/watch-dir/op-all" suffix(,)
    0};
constexpr unsigned char script19[] = {
#embed "testdata/fsnotify/watch-dir/op-closeread" suffix(,)
    0};
constexpr unsigned char script20[] = {
#embed "testdata/fsnotify/watch-dir/op-closewrite" suffix(,)
    0};
constexpr unsigned char script21[] = {
#embed "testdata/fsnotify/watch-dir/op-open" suffix(,)
    0};
constexpr unsigned char script22[] = {
#embed "testdata/fsnotify/watch-dir/op-read" suffix(,)
    0};
constexpr unsigned char script23[] = {
#embed "testdata/fsnotify/watch-dir/remove-symlink" suffix(,)
    0};
constexpr unsigned char script24[] = {
#embed "testdata/fsnotify/watch-dir/remove-while-watching-parent" suffix(,)
    0};
constexpr unsigned char script25[] = {
#embed "testdata/fsnotify/watch-dir/rename-file" suffix(,)
    0};
constexpr unsigned char script26[] = {
#embed "testdata/fsnotify/watch-dir/rename-from-other-watch" suffix(,)
    0};
constexpr unsigned char script27[] = {
#embed "testdata/fsnotify/watch-dir/rename-from-unwatched" suffix(,)
    0};
constexpr unsigned char script28[] = {
#embed "testdata/fsnotify/watch-dir/rename-from-unwatched-overwrite" suffix(,)
    0};
constexpr unsigned char script29[] = {
#embed "testdata/fsnotify/watch-dir/rename-nested-watched-dir" suffix(,)
    0};
constexpr unsigned char script30[] = {
#embed "testdata/fsnotify/watch-dir/rename-overwrite" suffix(,)
    0};
constexpr unsigned char script31[] = {
#embed "testdata/fsnotify/watch-dir/rename-symlink" suffix(,)
    0};
constexpr unsigned char script32[] = {
#embed "testdata/fsnotify/watch-dir/rename-to-unwatched" suffix(,)
    0};
constexpr unsigned char script33[] = {
#embed "testdata/fsnotify/watch-dir/rename-watched-dir" suffix(,)
    0};
constexpr unsigned char script34[] = {
#embed "testdata/fsnotify/watch-dir/subdir" suffix(,)
    0};
constexpr unsigned char script35[] = {
#embed "testdata/fsnotify/watch-dir/symlink-dir" suffix(,)
    0};
constexpr unsigned char script36[] = {
#embed "testdata/fsnotify/watch-dir/symlink-file" suffix(,)
    0};
constexpr unsigned char script37[] = {
#embed "testdata/fsnotify/watch-dir/truncate-file" suffix(,)
    0};
constexpr unsigned char script38[] = {
#embed "testdata/fsnotify/watch-dir/unreadable-file" suffix(,)
    0};
constexpr unsigned char script39[] = {
#embed "testdata/fsnotify/watch-dir/watch-dir-inside-watched" suffix(,)
    0};
constexpr unsigned char script40[] = {
#embed "testdata/fsnotify/watch-dir/watch-file-inside-watched-dir" suffix(,)
    0};
constexpr unsigned char script41[] = {
#embed "testdata/fsnotify/watch-dir/watch-twice" suffix(,)
    0};
constexpr unsigned char script42[] = {
#embed "testdata/fsnotify/watch-file/chmod" suffix(,)
    0};
constexpr unsigned char script43[] = {
#embed "testdata/fsnotify/watch-file/chmod-after-write" suffix(,)
    0};
constexpr unsigned char script44[] = {
#embed "testdata/fsnotify/watch-file/op-all" suffix(,)
    0};
constexpr unsigned char script45[] = {
#embed "testdata/fsnotify/watch-file/op-closeread" suffix(,)
    0};
constexpr unsigned char script46[] = {
#embed "testdata/fsnotify/watch-file/op-closewrite" suffix(,)
    0};
constexpr unsigned char script47[] = {
#embed "testdata/fsnotify/watch-file/op-open" suffix(,)
    0};
constexpr unsigned char script48[] = {
#embed "testdata/fsnotify/watch-file/op-read" suffix(,)
    0};
constexpr unsigned char script49[] = {
#embed "testdata/fsnotify/watch-file/overwrite-watched-file" suffix(,)
    0};
constexpr unsigned char script50[] = {
#embed "testdata/fsnotify/watch-file/overwrite-watched-file-with-watched-file" suffix(,)
    0};
constexpr unsigned char script51[] = {
#embed "testdata/fsnotify/watch-file/re-add-renamed-file" suffix(,)
    0};
constexpr unsigned char script52[] = {
#embed "testdata/fsnotify/watch-file/remove-watched-file" suffix(,)
    0};
constexpr unsigned char script53[] = {
#embed "testdata/fsnotify/watch-file/rename-watched-file" suffix(,)
    0};
constexpr unsigned char script54[] = {
#embed "testdata/fsnotify/watch-file/watch-twice" suffix(,)
    0};
constexpr unsigned char script55[] = {
#embed "testdata/fsnotify/watch-symlink/to-dir" suffix(,)
    0};
constexpr unsigned char script56[] = {
#embed "testdata/fsnotify/watch-symlink/to-dir-relative" suffix(,)
    0};
constexpr unsigned char script57[] = {
#embed "testdata/fsnotify/watch-symlink/to-file" suffix(,)
    0};
constexpr unsigned char script58[] = {
#embed "testdata/fsnotify/watch-symlink/to-file-relative" suffix(,)
    0};

struct scriptFile {
    std::string_view name;
    std::string_view text;
};

const scriptFile scripts[] = {
    {"watch-dir/bug-277", {reinterpret_cast<const char*>(script0), sizeof script0 - 1}},
    {"watch-dir/bug-727", {reinterpret_cast<const char*>(script1), sizeof script1 - 1}},
    {"watch-dir/create-cyclic-symlink", {reinterpret_cast<const char*>(script2), sizeof script2 - 1}},
    {"watch-dir/create-dev", {reinterpret_cast<const char*>(script3), sizeof script3 - 1}},
    {"watch-dir/create-dir", {reinterpret_cast<const char*>(script4), sizeof script4 - 1}},
    {"watch-dir/create-empty-file", {reinterpret_cast<const char*>(script5), sizeof script5 - 1}},
    {"watch-dir/create-fifo", {reinterpret_cast<const char*>(script6), sizeof script6 - 1}},
    {"watch-dir/create-file-in-subdir", {reinterpret_cast<const char*>(script7), sizeof script7 - 1}},
    {"watch-dir/create-file-with-data", {reinterpret_cast<const char*>(script8), sizeof script8 - 1}},
    {"watch-dir/create-unresolvable-symlink", {reinterpret_cast<const char*>(script9), sizeof script9 - 1}},
    {"watch-dir/dir-only", {reinterpret_cast<const char*>(script10), sizeof script10 - 1}},
    {"watch-dir/make-file-unreadable", {reinterpret_cast<const char*>(script11), sizeof script11 - 1}},
    {"watch-dir/multiple-creates", {reinterpret_cast<const char*>(script12), sizeof script12 - 1}},
    {"watch-dir/only-chmod", {reinterpret_cast<const char*>(script13), sizeof script13 - 1}},
    {"watch-dir/only-create", {reinterpret_cast<const char*>(script14), sizeof script14 - 1}},
    {"watch-dir/only-remove", {reinterpret_cast<const char*>(script15), sizeof script15 - 1}},
    {"watch-dir/only-rename", {reinterpret_cast<const char*>(script16), sizeof script16 - 1}},
    {"watch-dir/only-write", {reinterpret_cast<const char*>(script17), sizeof script17 - 1}},
    {"watch-dir/op-all", {reinterpret_cast<const char*>(script18), sizeof script18 - 1}},
    {"watch-dir/op-closeread", {reinterpret_cast<const char*>(script19), sizeof script19 - 1}},
    {"watch-dir/op-closewrite", {reinterpret_cast<const char*>(script20), sizeof script20 - 1}},
    {"watch-dir/op-open", {reinterpret_cast<const char*>(script21), sizeof script21 - 1}},
    {"watch-dir/op-read", {reinterpret_cast<const char*>(script22), sizeof script22 - 1}},
    {"watch-dir/remove-symlink", {reinterpret_cast<const char*>(script23), sizeof script23 - 1}},
    {"watch-dir/remove-while-watching-parent", {reinterpret_cast<const char*>(script24), sizeof script24 - 1}},
    {"watch-dir/rename-file", {reinterpret_cast<const char*>(script25), sizeof script25 - 1}},
    {"watch-dir/rename-from-other-watch", {reinterpret_cast<const char*>(script26), sizeof script26 - 1}},
    {"watch-dir/rename-from-unwatched", {reinterpret_cast<const char*>(script27), sizeof script27 - 1}},
    {"watch-dir/rename-from-unwatched-overwrite", {reinterpret_cast<const char*>(script28), sizeof script28 - 1}},
    {"watch-dir/rename-nested-watched-dir", {reinterpret_cast<const char*>(script29), sizeof script29 - 1}},
    {"watch-dir/rename-overwrite", {reinterpret_cast<const char*>(script30), sizeof script30 - 1}},
    {"watch-dir/rename-symlink", {reinterpret_cast<const char*>(script31), sizeof script31 - 1}},
    {"watch-dir/rename-to-unwatched", {reinterpret_cast<const char*>(script32), sizeof script32 - 1}},
    {"watch-dir/rename-watched-dir", {reinterpret_cast<const char*>(script33), sizeof script33 - 1}},
    {"watch-dir/subdir", {reinterpret_cast<const char*>(script34), sizeof script34 - 1}},
    {"watch-dir/symlink-dir", {reinterpret_cast<const char*>(script35), sizeof script35 - 1}},
    {"watch-dir/symlink-file", {reinterpret_cast<const char*>(script36), sizeof script36 - 1}},
    {"watch-dir/truncate-file", {reinterpret_cast<const char*>(script37), sizeof script37 - 1}},
    {"watch-dir/unreadable-file", {reinterpret_cast<const char*>(script38), sizeof script38 - 1}},
    {"watch-dir/watch-dir-inside-watched", {reinterpret_cast<const char*>(script39), sizeof script39 - 1}},
    {"watch-dir/watch-file-inside-watched-dir", {reinterpret_cast<const char*>(script40), sizeof script40 - 1}},
    {"watch-dir/watch-twice", {reinterpret_cast<const char*>(script41), sizeof script41 - 1}},
    {"watch-file/chmod", {reinterpret_cast<const char*>(script42), sizeof script42 - 1}},
    {"watch-file/chmod-after-write", {reinterpret_cast<const char*>(script43), sizeof script43 - 1}},
    {"watch-file/op-all", {reinterpret_cast<const char*>(script44), sizeof script44 - 1}},
    {"watch-file/op-closeread", {reinterpret_cast<const char*>(script45), sizeof script45 - 1}},
    {"watch-file/op-closewrite", {reinterpret_cast<const char*>(script46), sizeof script46 - 1}},
    {"watch-file/op-open", {reinterpret_cast<const char*>(script47), sizeof script47 - 1}},
    {"watch-file/op-read", {reinterpret_cast<const char*>(script48), sizeof script48 - 1}},
    {"watch-file/overwrite-watched-file", {reinterpret_cast<const char*>(script49), sizeof script49 - 1}},
    {"watch-file/overwrite-watched-file-with-watched-file", {reinterpret_cast<const char*>(script50), sizeof script50 - 1}},
    {"watch-file/re-add-renamed-file", {reinterpret_cast<const char*>(script51), sizeof script51 - 1}},
    {"watch-file/remove-watched-file", {reinterpret_cast<const char*>(script52), sizeof script52 - 1}},
    {"watch-file/rename-watched-file", {reinterpret_cast<const char*>(script53), sizeof script53 - 1}},
    {"watch-file/watch-twice", {reinterpret_cast<const char*>(script54), sizeof script54 - 1}},
    {"watch-symlink/to-dir", {reinterpret_cast<const char*>(script55), sizeof script55 - 1}},
    {"watch-symlink/to-dir-relative", {reinterpret_cast<const char*>(script56), sizeof script56 - 1}},
    {"watch-symlink/to-file", {reinterpret_cast<const char*>(script57), sizeof script57 - 1}},
    {"watch-symlink/to-file-relative", {reinterpret_cast<const char*>(script58), sizeof script58 - 1}},
};

}  // namespace

// fsnotify_test.go

TEST(GoFsnotify, Script) {
    // The scripts each wait half a second or more: they run in parallel,
    // eight at a time, as fsnotify's do (t.Parallel).
    auto sem = make_chan<empty>(8);
    sync::WaitGroup wg;
    std::vector<ptr<T>> ts;
    for (const auto& s : scripts) {
        auto t = make_ptr<T>();
        t->name = s.name;
        ts.push_back(t);
        wg.Add(1);
        sem.send(empty{});
        bool wine = isWine() && std::ranges::find(wineDiffers, s.name) != std::end(wineDiffers);
        go([&wg, sem, t, wine, text = s.text] {
            try {
                if (wine) t->Skip("wine's ReadDirectoryChangesW differs");
                parseScript(*t, text);
            } catch (const fatal&) {
            } catch (const skipped&) {
            }
            sem.recv();
            wg.Done();
        });
    }
    wg.Wait();
    int nskip = 0;
    for (const auto& t : ts) {
        std::lock_guard l(t->mu);
        for (const auto& e : t->errs) ADD_FAILURE() << t->name << ": " << e;
        if (t->skip) nskip++;
    }
    fmt::Println("[          ] {} scripts run, {} skipped", std::size(scripts) - std::size_t(nskip), nskip);
}

// Multiple writes to a file with the same fd.
TEST(GoFsnotify, WatchMultipleWrite) {
    run("WatchMultipleWrite", [](T& t) {
        auto w = newCollector(t);
        w->collect(t);
        tempDir tmp(t);

        echoAppend(t, "data", {tmp, "file"});
        addWatch(t, w->w, {tmp});
        auto [fp, err] = os::OpenFile(join({tmp, "file"}), os::O_RDWR_, 0);
        if (err) t.Fatalf(str(err));
        if (error e = fp->WriteString("X").second) t.Fatalf(str(e));
        if (error e = fp->Sync()) t.Fatalf(str(e));
        eventSeparator();
        if (error e = fp->WriteString("Y").second) t.Fatalf(str(e));
        if (error e = fp->Close()) t.Fatalf(str(e));

        cmpEvents(t, tmp, w->stop(t), newEvents(t, R"(
		write  /file  # write X
		write  /file  # write Y
	)"));
    });
}

// Remove watched file with open fd
TEST(GoFsnotify, WatchRemoveOpenFd) {
    if (GOOS == "windows") GTEST_SKIP() << "Windows hard-locks open files so this will never work";
    run("WatchRemoveOpenFd", [](T& t) {
        tempDir tmp(t);
        auto w = newCollector(t);
        w->collect(t);

        touch(t, {tmp, "/file"});

        auto [fp, err] = os::Open(join({tmp, "/file"}));
        if (err) t.Fatalf(str(err));

        addWatch(t, w->w, {tmp, "/file"});
        rm(t, {tmp, "/file"});

        cmpEvents(t, tmp, w->stop(t), newEvents(t, R"(
		remove   /file

		# inotify will just emit a CHMOD for the unlink, but won't actually
		# emit a REMOVE until the descriptor is closed. Bit odd, but not much
		# we can do about it. The REMOVE is tested in TestInotifyDeleteOpenFile()
		linux:
			chmod  /file
	)"));
        fp->Close();
    });
}

// Remove watched directory
TEST(GoFsnotify, WatchRemoveWatchedDir) {
    if (isWine()) GTEST_SKIP() << "wine reports no Remove for a watched directory that is removed";
    run("WatchRemoveWatchedDir", [](T& t) {
        tempDir tmpd(t);
        std::string tmp = tmpd.path;
        auto w = newCollector(t);
        w->collect(t);

        for (auto f : {"a", "b", "c", "d", "e", "f", "g"}) touch(t, {tmp, f});
        mkdir(t, {tmp, "h"});
        mkdir(t, {tmp, "h", "a"});
        mkdir(t, {tmp, "i"});
        mkdir(t, {tmp, "i", "a"});
        mkdir(t, {tmp, "j"});
        mkdir(t, {tmp, "j", "a"});
        addWatch(t, w->w, {tmp});
        rmAll(t, {tmp});

        if (GOOS != "windows") {
            cmpEvents(t, tmp, w->stop(t), newEvents(t, R"(
				remove    /
				remove    /a
				remove    /b
				remove    /c
				remove    /d
				remove    /e
				remove    /f
				remove    /g
				remove    /h
				remove    /i
				remove    /j)"));
            return;
        }

        // ReadDirectoryChangesW gives undefined results: not all files are
        // always present. So test only that 1) we got the directory itself,
        // and 2) we don't get events for unspected files.
        auto events = w->stop(t);
        bool found = false;
        for (const auto& e : events) {
            if (e.Name == tmp && e.Has(Remove)) {
                found = true;
                continue;
            }
            if (filepath::Dir(e.Name) != tmp) t.Errorf("unexpected event: " + str(e.String()));
        }
        if (!found) t.Fatalf("didn't see directory in:\n" + toString(events));
    });
}

namespace {

// A value shared with other fibers.
template <typename V>
struct box : object {
    V v{};
};

void chanClosed(T& t, const ptr<Watcher>& w) {
    // Need a small sleep as Close() on kqueue does all sorts of things,
    // which may take a little bit.
    if (GOOS == "darwin") time::Sleep(50 * time::Millisecond);
    auto tim = time::NewTimer(50 * time::Millisecond);
    for (;;) {
        int what = 0;  // 1 blocking, 2 timer, 3 closed
        select(defaultCase([&] { what = 1; }), gopp::recv(tim->C, [&] { what = 2; }),
               gopp::recv(w->Events, [&](Event, bool ok) {
                   if (!ok) what = 3;
               }));
        if (what == 1) t.Fatalf("blocking on Events");
        if (what == 2) t.Fatalf("Events not closed");
        if (what == 3) break;
    }
    int what = 0;
    error read;
    select(defaultCase([&] { what = 1; }), gopp::recv(w->Errors, [&](error err, bool ok) {
               if (ok) {
                   what = 2;
                   read = err;
               }
           }));
    if (what == 1) t.Fatalf("blocking on Errors");
    if (what == 2) t.Fatalf("Errors not closed; read:\n\t" + str(read));
}

}  // namespace

TEST(GoFsnotify, Close) {
    run("close", [](T& t) {
        auto w = newWatcher(t);
        if (error err = w->Close()) t.Fatalf(str(err));
        chanClosed(t, w);

        auto done = make_ptr<box<std::atomic<int>>>();
        go([w, done] {
            w->Close();
            done->v.store(1);
        });
        eventSeparator();
        if (done->v.load() == 0) t.Fatalf("double Close() test failed: second Close() call didn't return");

        tempDir tmp(t);
        if (!w->Add(tmp)) t.Fatalf("expected error on Watch() after Close(), got nil");
    });

    // Make sure that Close() works even when the Events channel isn't being
    // read.
    run("events not read", [](T& t) {
        tempDir tmp(t);
        auto w = newWatcher(t, {tmp});

        touch(t, {tmp, "file"});
        rm(t, {tmp, "file"});
        eventSeparator();
        if (error err = w->Close()) t.Fatalf(str(err));

        chanClosed(t, w);
    });

    // Make sure that calling Close() while REMOVE events are emitted doesn't
    // race.
    run("close while removing files", [](T& t) {
        tempDir tmp(t);

        std::vector<std::string> files;
        for (int i = 0; i < 200; i++) {
            std::string f = join({tmp, fmt::Sprint("file-{:03}", i).str()});
            touch(t, {f, noWait});
            files.push_back(f);
        }

        auto w = newWatcher(t, {tmp});

        auto startC = make_chan<empty>(), stopC = make_chan<empty>();
        auto errC = make_chan<error>();
        auto rmDone = make_chan<empty>();
        go([w, stopC] {
            for (;;) {
                bool stop = false;
                select(gopp::recv(w->Errors, [] {}), gopp::recv(w->Events, [] {}),
                       gopp::recv(stopC, [&] { stop = true; }));
                if (stop) return;
            }
        });
        ptr<T> tp(&t);
        go([startC, files, rmDone, tp] {
            startC.recv();
            for (const auto& f : files) {
                if (error err = os::Remove(f)) tp->Errorf(str(err));
            }
            rmDone.send(empty{});
        });
        go([startC, errC, w] {
            startC.recv();
            errC.send(w->Close());
        });
        startC.close();
        error err = errC.recv();
        rmDone.recv();
        stopC.close();
        if (err) t.Fatalf(str(err));
    });

    // Make sure Close() doesn't race when called more than once.
    auto doubleClose = [](T& t, bool buffered) {
        sync::WaitGroup wg;
        for (int i = 0; i < 150; i++) {
            auto [w, err] = buffered ? fsnotify::NewBufferedWatcher(4096) : fsnotify::NewWatcher();
            if (err) {
                if (str(err).find("too many") != std::string::npos) {  // syscall.EMFILE
                    time::Sleep(100 * time::Millisecond);
                    continue;
                }
                t.Fatalf(str(err));
            }
            for (int k = 0; k < 3; k++) {
                wg.Add(1);
                go([w, &wg] {
                    w->Close();
                    wg.Done();
                });
            }
        }
        wg.Wait();
    };
    run("double close/default", [&](T& t) { doubleClose(t, false); });
    run("double close/buffered=4096", [&](T& t) { doubleClose(t, true); });

    run("closes channels after read", [](T& t) {
        tempDir tmp(t);
        auto w = newCollector(t, {tmp});
        w->collect(t);
        touch(t, {tmp, "qwe"});
        touch(t, {tmp, "asd"});

        if (error err = w->w->Close()) t.Fatalf(str(err));
        chanClosed(t, w->w);
    });

    run("error after closed", [](T& t) {
        tempDir tmp(t);
        auto w = newWatcher(t, {tmp});
        if (error err = w->Close()) t.Fatalf(str(err));

        std::string file = join({tmp, "file"});
        touch(t, {file});
        if (error err = w->Add(file); !errors::Is(err, fsnotify::ErrClosed)) {
            t.Fatalf("wrong error for Add: " + str(err));
        }
        if (error err = w->Remove(file)) t.Fatalf("wrong error for Remove: " + str(err));
        if (auto l = w->WatchList(); !l.empty()) t.Fatalf("WatchList not nil");
    });
}

TEST(GoFsnotify, Add) {
    run("doesn't exist", [](T& t) {
        tempDir tmp(t);
        auto w = newWatcher(t);
        error err = w->Add(join({tmp, "non-existent"}));
        if (!err) t.Fatalf("err is nil");

        // TODO(v2): errors for this are inconsistent; should be fixed in v2.
        // See #144
        if (GOOS == "linux") {
            if (!dynamic_cast<const syscall::Errno*>(err.get())) t.Errorf("wrong error type: " + str(err));
        } else if (GOOS == "darwin") {
            if (!dynamic_cast<const os::PathError*>(err.get())) t.Errorf("wrong error type: " + str(err));
        } else {
            if (!dynamic_cast<const os::SyscallError*>(err.get())) t.Errorf("wrong error type: " + str(err));
        }
        w->Close();
    });

    run("permission denied", [](T& t) {
        if (GOOS == "windows") t.Skip("chmod doesn't work on Windows");
        if (os::Getuid() == 0) t.Skip("root reads unreadable directories");

        tempDir tmp(t);
        std::string dir = join({tmp, "dir-unreadable"});
        mkdir(t, {dir});
        touch(t, {dir, "/file"});
        chmod(t, 0, {dir});

        auto w = newWatcher(t);
        error err = w->Add(dir);
        w->Close();
        chmod(t, 0755, {dir});  // Make TempDir() cleanup work
        if (!err) t.Fatalf("error is nil");
        if (!errors::Is(err, syscall::EACCES_)) t.Errorf("not syscall.EACCESS: " + str(err));
    });

    // The second Add() should be a no-op
    run("add same dir twice", [](T& t) {
        tempDir tmp(t);
        auto w = newCollector(t);
        if (error err = w->w->Add(tmp)) t.Fatalf(str(err));
        if (error err = w->w->Add(tmp)) t.Fatalf(str(err));

        w->collect(t);
        touch(t, {tmp, "file"});
        rm(t, {tmp, "file"});

        cmpEvents(t, tmp, w->events(t), newEvents(t, R"(
			create /file
			remove /file
		)"));
        w->stop(t);
    });

    run("add same dir twice through symlink", [](T& t) {
        if (!hasPrivilegesForSymlink()) t.Skip("no permission for symbolic links");

        tempDir tmp(t);
        mkdir(t, {tmp, "dir"});
        symlink(t, join({tmp, "dir"}), {tmp, "link"});
        auto w = newCollector(t);
        if (error err = w->w->Add(join({tmp, "dir"}))) t.Fatalf(str(err));
        if (error err = w->w->Add(join({tmp, "link"}))) t.Fatalf(str(err));

        w->collect(t);
        touch(t, {tmp, "dir/file"});
        rm(t, {tmp, "dir/file"});

        cmpEvents(t, tmp, w->events(t), newEvents(t, R"(
			create /dir/file
			remove /dir/file
		)"));
        w->stop(t);
    });

    run("add same file twice", [](T& t) {
        tempDir tmp(t);
        touch(t, {tmp, "file"});

        auto w = newCollector(t);
        if (error err = w->w->Add(join({tmp, "file"}))) t.Fatalf(str(err));
        if (error err = w->w->Add(join({tmp, "file"}))) t.Fatalf(str(err));

        w->collect(t);
        echoAppend(t, "aaa", {tmp, "file"});
        rm(t, {tmp, "file"});

        cmpEvents(t, tmp, w->events(t), newEvents(t, R"(
			write /file
			remove /file

			linux:
				write /file
				chmod /file
				remove /file
		)"));
        w->stop(t);
    });

    run("add same file twice through symlink", [](T& t) {
        if (!hasPrivilegesForSymlink()) t.Skip("no permission for symbolic links");

        tempDir tmp(t);
        touch(t, {tmp, "file"});
        symlink(t, join({tmp, "file"}), {tmp, "link"});

        auto w = newCollector(t);
        if (error err = w->w->Add(join({tmp, "file"}))) t.Fatalf(str(err));
        if (error err = w->w->Add(join({tmp, "link"}))) t.Fatalf(str(err));

        w->collect(t);
        echoAppend(t, "aaa", {tmp, "file"});
        rm(t, {tmp, "file"});

        cmpEvents(t, tmp, w->events(t), newEvents(t, R"(
			write /file
			remove /file

			linux:
				write /file
				chmod /file
				remove /file
		)"));
        w->stop(t);
    });

    run("not reading events", [](T& t) {
        auto w = newWatcher(t);

        tempDir tmp(t);
        mkdir(t, {tmp, "/dir1"});
        mkdir(t, {tmp, "/dir2"});
        addWatch(t, w, {tmp, "/dir1"});
        addWatch(t, w, {tmp, "/dir2"});

        auto sorted = [](std::vector<string> v) {
            std::vector<std::string> s;
            for (const auto& x : v) s.push_back(str(x));
            std::sort(s.begin(), s.end());
            return s;
        };
        {
            auto have = sorted(w->WatchList());
            std::vector<std::string> want{join({tmp, "/dir1"}), join({tmp, "/dir2"})};
            if (have != want) t.Errorf("WatchList has the wrong entries");
        }
        if (error err = w->Remove(join({tmp, "/dir1"}))) t.Fatalf(str(err));
        {
            auto have = sorted(w->WatchList());
            std::vector<std::string> want{join({tmp, "/dir2"})};
            if (have != want) t.Errorf("WatchList has the wrong entries after Remove");
        }
        w->Close();
    });
}

TEST(GoFsnotify, Remove) {
    run("works", [](T& t) {
        tempDir tmp(t);
        touch(t, {tmp, "file"});

        auto w = newCollector(t);
        w->collect(t);
        addWatch(t, w->w, {tmp});
        if (error err = w->w->Remove(tmp)) t.Fatalf(str(err));

        time::Sleep(200 * time::Millisecond);
        echoAppend(t, "data", {tmp, "file"});
        chmod(t, 0700, {tmp, "file"});

        auto have = w->stop(t);
        if (!have.empty()) t.Errorf("received events; expected none:\n" + toString(have));
    });

    run("remove same dir twice", [](T& t) {
        tempDir tmp(t);
        touch(t, {tmp, "file"});

        auto w = newWatcher(t);
        addWatch(t, w, {tmp});

        if (error err = w->Remove(tmp)) t.Fatalf(str(err));
        error err = w->Remove(tmp);
        w->Close();
        if (!err) t.Fatalf("no error");
        if (!errors::Is(err, fsnotify::ErrNonExistentWatch)) t.Fatalf("wrong error: " + str(err));
    });

    run("remove same dir twice through symlink", [](T& t) {
        if (!hasPrivilegesForSymlink()) t.Skip("no permission for symbolic links");

        tempDir tmp(t);
        mkdir(t, {tmp, "dir"});
        symlink(t, join({tmp, "dir"}), {tmp, "link"});

        auto w = newWatcher(t);
        addWatch(t, w, {tmp, "dir"});
        addWatch(t, w, {tmp, "link"});

        if (error err = w->Remove(join({tmp, "dir"}))) t.Fatalf(str(err));
        error err = w->Remove(join({tmp, "link"}));
        w->Close();
        if (!err) t.Fatalf("no error");
        if (!errors::Is(err, fsnotify::ErrNonExistentWatch)) t.Fatalf("wrong error: " + str(err));
    });

    run("remove same file twice", [](T& t) {
        tempDir tmp(t);
        touch(t, {tmp, "file"});

        auto w = newWatcher(t);
        addWatch(t, w, {tmp, "file"});

        if (error err = w->Remove(join({tmp, "file"}))) t.Fatalf(str(err));
        error err = w->Remove(join({tmp, "file"}));
        w->Close();
        if (!err) t.Fatalf("no error");
        if (!errors::Is(err, fsnotify::ErrNonExistentWatch)) t.Fatalf("wrong error: " + str(err));
    });

    run("remove same file twice through symlink", [](T& t) {
        if (!hasPrivilegesForSymlink()) t.Skip("no permission for symbolic links");
        // TODO: I'm not sure if this is due to a problem in our code, or
        // just a limitation of Windows, but very few people are using links
        // in Windows and even fewer links to files, so whatever.
        if (GOOS == "windows") t.Skip("fails on Windows");

        tempDir tmp(t);
        touch(t, {tmp, "file"});
        symlink(t, join({tmp, "file"}), {tmp, "link"});

        auto w = newWatcher(t);
        addWatch(t, w, {tmp, "file"});
        addWatch(t, w, {tmp, "link"});

        if (error err = w->Remove(join({tmp, "file"}))) t.Fatalf(str(err));
        error err = w->Remove(join({tmp, "link"}));
        w->Close();
        if (!err) t.Fatalf("no error");
        if (!errors::Is(err, fsnotify::ErrNonExistentWatch)) t.Fatalf("wrong error: " + str(err));
    });

    // Make sure that concurrent calls to Remove() don't race.
    run("no race", [](T& t) {
        tempDir tmp(t);
        touch(t, {tmp, "file"});

        for (int i = 0; i < 10; i++) {
            auto w = newWatcher(t);
            addWatch(t, w, {tmp});

            auto done = make_chan<empty>();
            std::string dir = tmp.path;
            go([w, done, dir] {
                w->Remove(dir);
                done.send(empty{});
            });
            go([w, done, dir] {
                w->Remove(dir);
                done.send(empty{});
            });
            done.recv();
            done.recv();
            w->Close();
        }
    });

    // Make sure file handles are correctly released.
    //
    // regression test for #42 see
    // https://gist.github.com/timshannon/603f92824c5294269797
    run("release file handles", [](T& t) {
        auto w = newWatcher(t);

        // consume the events
        auto werr = make_ptr<box<error>>();
        sync::WaitGroup wg;
        wg.Add(1);
        go([w, werr, &wg] {
            for (;;) {
                bool stop = false;
                select(gopp::recv(w->Errors,
                                  [&](error e) {
                                      werr->v = e;
                                      stop = true;
                                  }),
                       gopp::recv(w->Events, [] {}));
                if (stop) break;
            }
            wg.Done();
        });

        tempDir tmp(t);
        std::string dir = join({tmp, "child"});
        addWatch(t, w, {tmp});
        mkdir(t, {dir});
        addWatch(t, w, {dir});  // start watching child
        rmWatch(t, w, {dir});   // stop watching child
        rmAll(t, {dir});        // delete child dir

        // Child dir should no longer exist
        auto [_, err] = os::Stat(dir);
        if (!err) t.Errorf("dir " + strconv::Quote(dir).str() + " should no longer exist!");
        else if (!dynamic_cast<const os::PathError*>(err.get())) t.Errorf("Expected a PathError, got " + str(err));

        w->Close();
        wg.Wait();

        if (werr->v) t.Fatalf(str(werr->v));
    });
}

TEST(GoFsnotify, EventString) {
    struct {
        Event in;
        std::string_view want;
    } tests[] = {
        {Event{}, R"([no events]   "")"},
        {Event{.Name = "/file", .Op = 0}, R"([no events]   "/file")"},
        {Event{.Name = "/file", .Op = Chmod | Create}, R"(CREATE|CHMOD  "/file")"},
        {Event{.Name = "/file", .Op = Rename}, R"(RENAME        "/file")"},
        {Event{.Name = "/file", .Op = Remove}, R"(REMOVE        "/file")"},
        {Event{.Name = "/file", .Op = Write | Chmod}, R"(WRITE|CHMOD   "/file")"},
    };
    for (const auto& tt : tests) EXPECT_EQ(tt.in.String().view(), tt.want);
}

TEST(GoFsnotify, WatchList) {
    run("WatchList", [](T& t) {
        tempDir tmp(t);
        std::string file = join({tmp, "file"});
        std::string other = join({tmp, "other"});

        touch(t, {file});
        touch(t, {other});

        auto w = newWatcher(t, {file, tmp});

        std::vector<std::string> have;
        for (const auto& p : w->WatchList()) have.push_back(str(p));
        std::sort(have.begin(), have.end());
        std::vector<std::string> want{tmp.path, file};
        if (have != want) t.Errorf("WatchList has the wrong entries");
        w->Close();
    });
}

TEST(GoFsnotify, OpHas) {
    struct {
        std::string_view name;
        Op o, h;
        bool want;
    } tests[] = {
        {"single bit match", Remove, Remove, true},
        {"single bit no match", Remove, Create, false},
        {"two bits match", Remove | Create, Create, true},
        {"two bits no match", Remove | Create, Chmod, false},
    };
    for (const auto& tt : tests) EXPECT_EQ(tt.o.Has(tt.h), tt.want) << tt.name;
}

TEST(GoFsnotify, Race) {
    // Would panic on inotify: https://github.com/fsnotify/fsnotify/issues/616
    run("add and remove watches", [](T& t) {
        tempDir tmp(t);
        auto w = newCollector(t, {tmp});
        w->collect(t);

        std::string dir = join({tmp, "/dir"});
        sync::WaitGroup wg;
        wg.Add(400);
        for (int i = 0; i < 100; i++) {
            go([&wg, dir] {
                os::MkdirAll(dir, 0755);
                wg.Done();
            });
            go([&wg, dir] {
                os::RemoveAll(dir);
                wg.Done();
            });
            go([&wg, dir, w] {
                w->w->Add(dir);
                wg.Done();
            });
            go([&wg, dir, w] {
                w->w->Remove(dir);
                wg.Done();
            });
        }
        wg.Wait();
        w->stop(t);
    });

    // Race when deleting watched directory, creating it again, and
    // re-adding it.
    run("remove self", [](T& t) {
        // TODO: seems to hang forever on Windows; possibly related to:
        // https://github.com/fsnotify/fsnotify/issues/656
        if (GOOS == "windows") t.Skip("hangs on windows");
        // As fsnotify: close(2) of a watched descriptor sometimes hangs.
        if (GOOS == "darwin") t.Skip("hangs on macOS");

        tempDir tmp(t);
        auto w = newCollector(t, {tmp});
        w->collect(t);

        std::string dir = join({tmp, "/dir"});
        sync::WaitGroup wg;
        w->w->Add(dir);
        wg.Add(2000);
        for (int i = 0; i < 1000; i++) {
            go([&wg, dir] {
                os::RemoveAll(dir);
                wg.Done();
            });
            go([&wg, dir] {
                os::MkdirAll(dir, 0755);
                wg.Done();
            });
            w->w->Add(dir);
        }
        wg.Wait();
        w->stop(t);
    });
}

TEST(GoFsnotify, NewWatcher) {
    auto [w, err] = fsnotify::NewWatcher();
    ASSERT_FALSE(err) << err;
    std::size_t defaultSz = GOOS == "windows" ? 50 : 0;
    EXPECT_EQ(w->Events.cap(), defaultSz) << "cap of NewWatcher()";
    w->Close();

    std::tie(w, err) = fsnotify::NewBufferedWatcher(0);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(w->Events.cap(), 0u) << "cap of NewBufferedWatcher(0)";
    w->Close();

    std::tie(w, err) = fsnotify::NewBufferedWatcher(42);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(w->Events.cap(), 42u) << "cap of NewBufferedWatcher(42)";
    w->Close();
}

#if defined(__APPLE__)

// backend_kqueue_test.go

TEST(GoFsnotify, RemoveState) {
    run("RemoveState", [](T& t) {
        tempDir tmp(t);
        std::string dir = join({tmp, "dir"});
        std::string file = join({dir, "file"});
        mkdir(t, {dir});
        touch(t, {file});

        auto w = newWatcher(t, {tmp});
        addWatch(t, w, {tmp});
        addWatch(t, w, {file});

        auto counts = [&] { return fsnotify::kqueueWatchCounts(fsnotify::backendOf(*w)); };
        auto check = [&](std::size_t wantUser, std::size_t wantTotal) {
            auto c = counts();
            if (c.path != wantTotal) t.Errorf(fmt::Sprint("{} entries in path, want {}", c.path, wantTotal));
            if (c.wd != wantTotal) t.Errorf(fmt::Sprint("{} entries in wd, want {}", c.wd, wantTotal));
            if (c.byUser != wantUser) t.Errorf(fmt::Sprint("{} entries in byUser, want {}", c.byUser, wantUser));
        };

        check(2, 3);

        // Shouldn't change internal state.
        if (!w->Add("/path-doesnt-exist")) t.Fatalf("no error");
        check(2, 3);

        if (error err = w->Remove(file)) t.Fatalf(str(err));
        check(1, 2);

        if (error err = w->Remove(tmp)) t.Fatalf(str(err));
        check(0, 0);
        if (auto c = counts(); c.byDir != 0 || c.seen != 0) {
            t.Errorf(fmt::Sprint("{} entries in byDir and {} in seen, want none", c.byDir, c.seen));
        }
        w->Close();
    });
}

TEST(GoFsnotify, CloseClearsWatchState) {
    run("CloseClearsWatchState", [](T& t) {
        tempDir tmp(t);
        std::string dir = join({tmp, "dir"});
        std::string file = join({dir, "file"});
        mkdir(t, {dir});
        touch(t, {file});

        auto w = newWatcher(t, {tmp});
        addWatch(t, w, {tmp});
        addWatch(t, w, {file});
        if (error err = w->Close()) t.Fatalf(str(err));

        auto c = fsnotify::kqueueWatchCounts(fsnotify::backendOf(*w));
        if (c.wd != 0 || c.path != 0 || c.byUser != 0 || c.byDir != 0) t.Errorf("watches not drained after Close()");
    });
}

#elif defined(__linux__)

// backend_inotify_test.go

TEST(GoFsnotify, RemoveState) {
    run("RemoveState", [](T& t) {
        tempDir tmp(t);
        std::string dir = join({tmp, "dir"});
        std::string file = join({dir, "file"});
        mkdir(t, {dir});
        touch(t, {file});

        auto w = newWatcher(t, {tmp});
        addWatch(t, w, {tmp});
        addWatch(t, w, {file});

        auto check = [&](std::size_t want) {
            std::size_t have = fsnotify::inotifyWatchCount(fsnotify::backendOf(*w));
            if (have != want) t.Errorf(fmt::Sprint("{} watches, want {}", have, want));
        };

        check(2);

        // Shouldn't change internal state.
        if (!w->Add("/path-doesnt-exist")) t.Fatalf("no error");
        check(2);

        if (error err = w->Remove(file)) t.Fatalf(str(err));
        check(1);

        if (error err = w->Remove(tmp)) t.Fatalf(str(err));
        check(0);
        w->Close();
    });
}

// Ensure that the correct error is returned on overflows.
TEST(GoFsnotify, InotifyOverflow) {
    run("InotifyOverflow", [](T& t) {
        tempDir tmp(t);
        auto w = newWatcher(t);

        // We need to generate many more events than the
        // fs.inotify.max_queued_events sysctl setting.
        constexpr int numDirs = 128, numFiles = 1024;

        // All events need to be in the inotify queue before pulling events
        // off it to trigger this error.
        sync::WaitGroup wg;
        ptr<T> tp(&t);
        std::string root = tmp.path;
        for (int i = 0; i < numDirs; i++) {
            wg.Add(1);
            go([&wg, tp, w, root, i] {
                try {
                    std::string dir = join({root, std::to_string(i)});
                    mkdir(*tp, {dir, noWait});
                    addWatch(*tp, w, {dir});
                    createFiles(*tp, dir, "", numFiles, 10 * time::Second);
                } catch (const fatal&) {
                }
                wg.Done();
            });
        }
        wg.Wait();
        if (t.failed()) {
            w->Close();
            return;
        }

        int creates = 0, overflows = 0;
        while (overflows == 0 && creates < numDirs * numFiles) {
            int what = 0;
            error werr;
            Event ev;
            select(gopp::recv(time::After(10 * time::Second), [&] { what = 1; }),
                   gopp::recv(w->Errors,
                              [&](error e) {
                                  what = 2;
                                  werr = e;
                              }),
                   gopp::recv(w->Events, [&](Event e) {
                       what = 3;
                       ev = std::move(e);
                   }));
            if (what == 1) {
                w->Close();
                t.Fatalf("Not done");
            }
            if (what == 2) {
                if (!errors::Is(werr, fsnotify::ErrEventOverflow)) {
                    w->Close();
                    t.Fatalf("unexpected error from watcher: " + str(werr));
                }
                overflows++;
            }
            if (what == 3) {
                if (!ev.Name.starts_with(root)) {
                    w->Close();
                    t.Fatalf("Event for unknown file: " + str(ev.Name));
                }
                if (ev.Op == Create) creates++;
            }
        }
        w->Close();

        if (creates == numDirs * numFiles) t.Fatalf("could not trigger overflow");
        if (overflows == 0) {
            t.Fatalf(fmt::Sprint("no overflow and not enough CREATE events (expected {}, got {})", numDirs * numFiles,
                                 creates));
        }
    });
}

// Test inotify's "we don't send REMOVE until all file descriptors are
// removed" behaviour.
TEST(GoFsnotify, InotifyDeleteOpenFile) {
    run("InotifyDeleteOpenFile", [](T& t) {
        tempDir tmp(t);
        std::string file = join({tmp, "file"});

        touch(t, {file});
        auto [fp, err] = os::Open(file);
        if (err) t.Fatalf("Create failed: " + str(err));

        auto w = newCollector(t, {file});
        w->collect(t);

        rm(t, {file});
        waitForEvents();
        auto e = w->events(t);
        cmpEvents(t, tmp, e, newEvents(t, "chmod /file"));

        fp->Close();
        e = w->stop(t);
        cmpEvents(t, tmp, e, newEvents(t, "remove /file"));
    });
}

#else

// backend_windows_test.go

TEST(GoFsnotify, RemoveState) {
    run("RemoveState", [](T& t) {
        tempDir tmp(t);
        std::string dir = join({tmp, "dir"});
        std::string file = join({dir, "file"});
        mkdir(t, {dir});
        touch(t, {file});

        auto w = newWatcher(t, {tmp});
        addWatch(t, w, {tmp});
        addWatch(t, w, {file});

        auto check = [&](std::size_t want) {
            std::size_t got = w->WatchList().size();
            if (got != want) t.Errorf(fmt::Sprint("unexpected number of watch entries (have {}, want {})", got, want));
        };

        check(2);

        // Shouldn't change internal state.
        if (!w->Add("/path-doesnt-exist")) t.Fatalf("no error");
        check(2);

        if (error err = w->Remove(file)) t.Fatalf(str(err));
        check(1);

        if (error err = w->Remove(tmp)) t.Fatalf(str(err));
        check(0);
        w->Close();
    });
}

TEST(GoFsnotify, WindowsRemWatch) {
    run("WindowsRemWatch", [](T& t) {
        tempDir tmp(t);
        touch(t, {tmp, "file"});

        auto w = newWatcher(t);
        addWatch(t, w, {tmp});
        if (error err = w->Remove(tmp)) t.Fatalf("Could not remove the watch: " + str(err));
        if (!fsnotify::windowsRemWatch(fsnotify::backendOf(*w), tmp)) t.Errorf("Should be fail with closed handle");
        w->Close();
    });
}

// TestWatchListRace is a regression test for
// https://github.com/fsnotify/fsnotify/issues/709: WatchList() iterating
// watch.names / reading watch.mask raced with the I/O thread mutating the
// same fields from addWatch.
TEST(GoFsnotify, WatchListRace) {
    run("WatchListRace", [](T& t) {
        tempDir root(t);
        auto w = newWatcher(t);
        addWatch(t, w, {root});

        auto stop = make_chan<empty>(), done = make_chan<empty>();
        go([w, stop, done] {
            for (;;) {
                bool s = false;
                select(gopp::recv(stop, [&] { s = true; }), defaultCase([&] { (void)w->WatchList(); }));
                if (s) break;
            }
            done.close();
        });

        for (int i = 0; i < 50; i++) {
            std::string dir = join({root, fmt::Sprint("d{}", i).str()});
            if (error err = os::Mkdir(dir, 0755)) t.Fatalf(str(err));
            if (error err = w->Add(dir)) t.Fatalf(str(err));
        }
        stop.close();
        done.recv();
        w->Close();
    });
}

#endif
