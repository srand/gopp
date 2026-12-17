// FileConn, FileListener and FilePacketConn on Windows. Go 1.25 and later
// duplicate the File's socket (WSADuplicateSocket, file_windows.go); go++
// doesn't port it yet, as its os::File can't hold a socket (Go's hidden
// newWindowsFile, which closes with closesocket): they fail with
// syscall.EWINDOWS, as Go's did before 1.25.
#if defined(_WIN32)

#include "dial.hpp"

namespace gopp::net {

namespace {

// Go's fileAddr: the name of the File in errors.
struct fileAddr final : Addr {
    string name;
    explicit fileAddr(string n) : name(std::move(n)) {}
    string Network() const override { return string::fromStatic("file+net"); }
    string String() const override { return name; }
};

error fileError(const ptr<os::File>& f) {
    return opError("file", string::fromStatic("file+net"), nullptr, make_ptr<fileAddr>(f->Name()), syscall::EWINDOWS_);
}

}  // namespace

std::pair<ptr<Conn>, error> FileConn(const ptr<os::File>& f) { return {nullptr, fileError(f)}; }

std::pair<ptr<Listener>, error> FileListener(const ptr<os::File>& f) { return {nullptr, fileError(f)}; }

std::pair<ptr<PacketConn>, error> FilePacketConn(const ptr<os::File>& f) { return {nullptr, fileError(f)}; }

}  // namespace gopp::net

#endif  // _WIN32
