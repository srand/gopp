// File.ReadFrom, WriteTo and SyscallConn on macOS, after Go 1.27.3's
// os/file.go, zero_copy_stub.go and rawconn.go: macOS has no
// copy_file_range or splice, so io::Copy's loop does the work (Go's
// genericReadFrom and genericWriteTo). A file goes to a TCP connection with
// sendfile(2) all the same, from net's TCPConn.ReadFrom.
#if defined(__APPLE__)

#include "internal.hpp"

namespace gopp::os {

namespace {

// Go's rawConn of a File.
class rawConn final : public syscall::RawConn {
public:
    rawConn(ptr<File> f, poll::FD& pfd) : f_(std::move(f)), pfd_(pfd) {}

    error Control(std::function<void(uintptr)> fn) override {
        return wrap("control", pfd_.RawControl([&](int fd) { fn(uintptr(fd)); }));
    }
    error Read(std::function<bool(uintptr)> fn) override {
        return wrap("read", pfd_.RawRead([&](int fd) { return fn(uintptr(fd)); }));
    }
    error Write(std::function<bool(uintptr)> fn) override {
        return wrap("write", pfd_.RawWrite([&](int fd) { return fn(uintptr(fd)); }));
    }

private:
    error wrap(std::string_view op, error err) {
        if (!err) return nullptr;
        if (err == poll::ErrFileClosing) err = ErrClosed;
        return detail::pathError(op, f_->Name().view(), err);
    }
    ptr<File> f_;  // keeps the file, and so pfd_, alive
    poll::FD& pfd_;
};

// Go's fileWithoutReadFrom and fileWithoutWriteTo.
struct writerOnly final : io::Writer {
    File& f;
    explicit writerOnly(File& f_) : f(f_) {}
    std::pair<isize, error> Write(std::span<const byte> p) override { return f.Write(p); }
};

struct readerOnly final : io::Reader {
    File& f;
    explicit readerOnly(File& f_) : f(f_) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return f.Read(p); }
};

}  // namespace

std::pair<ptr<syscall::RawConn>, error> File::SyscallConn() {
    f_->ready();
    return {make_ptr<rawConn>(ptr<File>(this), f_->pfd), nullptr};
}

std::pair<int64, error> File::ReadFrom(io::Reader& r) {
    writerOnly w(*this);
    return io::Copy(w, r);
}

std::pair<int64, error> File::WriteTo(io::Writer& w) {
    readerOnly r(*this);
    return io::Copy(w, r);
}

}  // namespace gopp::os

#endif  // __APPLE__
