// github.com/fsnotify/fsnotify v1.10.1: fsnotify.go and shared.go.
#include "fsnotify_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/strings.hpp>

#include <mutex>
#include <string>

namespace gopp::fsnotify {

const error ErrNonExistentWatch = errors::detail::forever(errors::New("fsnotify: can't remove non-existent watch"));
const error ErrClosed = errors::detail::forever(errors::New("fsnotify: watcher already closed"));
const error ErrEventOverflow = errors::detail::forever(errors::New("fsnotify: queue or buffer overflow"));

string Op::String() const {
    std::string b;
    if (Has(Create)) b += "|CREATE";
    if (Has(Remove)) b += "|REMOVE";
    if (Has(Write)) b += "|WRITE";
    if (Has(Rename)) b += "|RENAME";
    if (Has(Chmod)) b += "|CHMOD";
    if (b.empty()) return "[no events]";
    return string(std::string_view(b).substr(1));
}

string Event::String() const {
    if (!renamedFrom.empty()) {
        return fmt::Sprint("{:<13} {} ← {}", Op.String(), strconv::Quote(Name), strconv::Quote(renamedFrom));
    }
    return fmt::Sprint("{:<13} {}", Op.String(), strconv::Quote(Name));
}

addOpt WithBufferSize(int bytes) {
    return [bytes](withOpts* opt) { opt->bufsize = bytes; };
}

addOpt withOps(Op op) {
    return [op](withOpts* opt) { opt->op = op; };
}

withOpts getOptions(std::span<const addOpt> opts) {
    withOpts with;
    for (const auto& o : opts) {
        if (o) o(&with);
    }
    return with;
}

Watcher::Watcher(ptr<backend> b, chan<Event> ev, chan<error> errs)
    : Events(std::move(ev)), Errors(std::move(errs)), b_(std::move(b)) {}

Watcher::~Watcher() = default;

ptr<backend> backendOf(const Watcher& w) { return w.b_; }

error Watcher::Add(std::string_view path) { return b_->AddWith(path, {}); }

error Watcher::addWith(std::string_view path, std::span<const addOpt> opts) { return b_->AddWith(path, opts); }

error Watcher::Remove(std::string_view path) { return b_->Remove(path); }

error Watcher::Close() { return b_->Close(); }

std::vector<string> Watcher::WatchList() { return b_->WatchList(); }

std::pair<ptr<Watcher>, error> NewWatcher() { return NewBufferedWatcher(defaultBufferSize); }

std::pair<ptr<Watcher>, error> NewBufferedWatcher(std::size_t sz) {
    auto ev = make_chan<Event>(sz);
    auto errs = make_chan<error>();
    auto [b, err] = newBackend(ev, errs);
    if (err) return {nullptr, err};
    return {make_ptr<Watcher>(std::move(b), std::move(ev), std::move(errs)), nullptr};
}

// shared.go

bool shared::sendEvent(Event e) {
    if (e.Op == fsnotify::Op()) return true;
    bool sent = false;
    select(gopp::recv(done, [] {}), gopp::send(Events, std::move(e), [&] { sent = true; }));
    return sent;
}

bool shared::sendError(error err) {
    if (!err) return true;
    bool sent = false;
    select(gopp::recv(done, [] {}), gopp::send(Errors, std::move(err), [&] { sent = true; }));
    return sent;
}

bool shared::isClosed() {
    bool closed = false;
    select(gopp::recv(done, [&] { closed = true; }), defaultCase([] {}));
    return closed;
}

bool shared::close() {
    std::lock_guard l(mu);
    if (isClosed()) return true;
    done.close();
    return false;
}

}  // namespace gopp::fsnotify
