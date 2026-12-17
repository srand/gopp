// A handle of the os package or a socket of net, after Go's
// internal/poll.FD on Windows (fd_windows.go).
//
// A handle opened for overlapped I/O (FILE_FLAG_OVERLAPPED; sockets) is
// pollable: it's associated with the runtime's I/O completion port, an
// operation that doesn't complete at once parks its fiber until its
// completion packet comes in, and deadlines and Close cancel it with
// CancelIoEx. Any other handle (files opened by os::OpenFile, os::Pipe's
// pipes, the console) is used synchronously, and its calls are blocking
// calls: their thread hands its processor to another meanwhile, as Go's
// system calls do.
#pragma once

#if !defined(_WIN32)
#error "fd_windows.hpp is for Windows builds only"
#endif

#include "../../runtime/netpoll.hpp"

#include <gopp/errors.hpp>
#include <gopp/slice.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include <atomic>
#include <functional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace gopp::poll {

// The error of operations on a closed file: "use of closed file". The os
// package reports it as fs::ErrClosed.
extern const error ErrFileClosing;
// The error of operations on a closed network connection: "use of closed
// network connection" (net's ErrClosed).
extern const error ErrNetClosing;

// Go's fileKind.
enum class fileKind : uint8 { net, file, console, pipe };

// Go's InitWSA: starts Winsock once; the error of its start, if it failed.
error InitWSA();

// An I/O operation in flight (Go's operation): the OVERLAPPED the call is
// given, followed by what the poller needs to wake the fiber.
struct operation {
    runtime::pollOperation op{};
    // The OVERLAPPED of the call.
    void* overlapped() noexcept { return op.overlapped; }
    void setOffset(int64 off) noexcept;
};

class FD {
public:
    explicit FD(syscall::Handle h) noexcept : sysfd_(h) {}
    // A handle of kind, which Init will confirm (a socket is closed with
    // closesocket even if Init isn't called).
    FD(syscall::Handle h, fileKind kind) noexcept : sysfd_(h), kind_(kind) {}
    // Closes the handle if Close wasn't called, as Go's finalizer does.
    ~FD();
    FD(const FD&) = delete;
    FD& operator=(const FD&) = delete;

    // Go's Init: kind is what the handle is; a pollable one, opened for
    // overlapped I/O, is associated with the completion port. Unless
    // keepCompletionModes (set for handles given to os::NewFile, whose
    // file object others may share), it also asks Windows to skip the
    // completion packet of operations that complete at once
    // (FILE_SKIP_COMPLETION_PORT_ON_SUCCESS).
    error Init(fileKind kind, bool pollable, bool keepCompletionModes = false);

    // Closes the handle once no operation uses it; first wakes the
    // operations parked on it, which fail with ErrFileClosing, and cancels
    // a pipe's I/O. For a pollable handle, waits until it's closed.
    error Close();

    // ReadFile and friends. Read returns 0 and io::EOF_ at the end of a
    // file or pipe. A console is read and written in UTF-16 (ReadConsoleW,
    // WriteConsoleW) and converted from and to UTF-8, as in Go.
    std::pair<isize, error> Read(std::span<byte> p);
    std::pair<isize, error> Pread(std::span<byte> p, int64 off);
    std::pair<isize, error> Write(std::span<const byte> p);
    std::pair<isize, error> Pwrite(std::span<const byte> p, int64 off);
    std::pair<int64, error> Seek(int64 offset, int whence);

    // The calls on the handle that os's File needs.
    error Fchmod(uint32 mode);
    error Fchown(int uid, int gid);
    error Ftruncate(int64 size);
    error Fsync();
    error Fchdir();
    std::pair<uint32, error> GetFileType();
    error GetFileInformationByHandle(syscall::ByHandleFileInformation* data);
    // GetFileInformationByHandleEx(class, buf), for directories' entries.
    error GetFileInformationByHandleEx(int infoClass, std::span<byte> buf);

    // Deadlines; ErrNoDeadline for a handle that isn't pollable.
    error SetDeadline(time::Time t, int mode);

    // Go's RawRead, RawWrite and RawControl: call f with the handle, which
    // stays open meanwhile. RawRead and RawWrite call it once for a
    // handle that isn't a socket, and fail with EWINDOWS_ if it returns
    // false.
    error RawRead(const std::function<bool(uintptr)>& f);
    error RawWrite(const std::function<bool(uintptr)>& f);
    error RawControl(const std::function<void(uintptr)>& f);

    // The calls of sockets (Go's ReadFrom, WriteTo, ReadMsg, WriteMsg,
    // Writev, Accept, ConnectEx and WSAIoctl). Read and Write use WSARecv
    // and WSASend for a socket. from gets the sender's address (a
    // SOCKADDR_STORAGE) and *fromlen its length; to is the receiver's (or
    // null, for a connected socket).
    std::pair<isize, error> ReadFrom(std::span<byte> p, void* from, int* fromlen);
    std::pair<isize, error> WriteTo(std::span<const byte> p, const void* to, int tolen);
    // WSARecvMsg and WSASendMsg, for control messages; without them, the
    // same as ReadFrom and WriteTo. ReadMsg returns n, oobn and flags.
    std::tuple<isize, isize, int, error> ReadMsg(std::span<byte> p, std::span<byte> oob, int flags, void* from,
                                                 int* fromlen);
    std::tuple<isize, isize, error> WriteMsg(std::span<const byte> p, std::span<const byte> oob, const void* to,
                                             int tolen);
    // One WSASend of the buffers, consuming what was written.
    std::pair<int64, error> Writev(std::vector<slice<byte>>& bufs);
    // AcceptEx into a socket from sysSocket, made anew after a connection
    // reset before it was accepted, as Go does; the socket and the
    // AcceptEx buffer of addresses (two of addrlen bytes each), or the
    // name of the failed call and its error.
    static constexpr uint32 acceptAddrLen = 128 + 16;
    std::tuple<syscall::Handle, std::string_view, error> Accept(
        const std::function<std::pair<syscall::Handle, error>()>& sysSocket, std::span<byte, 2 * acceptAddrLen> addrs);
    // ConnectEx to the address of a bound, unconnected socket.
    error ConnectEx(const syscall::Sockaddr& ra);
    // WSAIoctl, synchronously; the bytes written to out.
    std::pair<uint32, error> WSAIoctl(uint32 code, std::span<const byte> in, std::span<byte> out);

    // Go's IsStream and ZeroReadIsEOF: a stream socket; a read of no bytes
    // is the end of the stream (not for datagrams).
    bool IsStream = false;
    bool ZeroReadIsEOF = false;

    // Go's DisassociateIOCP: takes the handle off the completion port, for
    // use outside the FD (os::File::Fd). Fails while I/O is in flight.
    error DisassociateIOCP();

    // Go's execIO: runs an I/O call, submit(o, &qty), which returns the
    // call's Windows error (0 on success, ERROR_IO_PENDING if it goes on)
    // and gets the operation's OVERLAPPED (or not, for a synchronous
    // handle; see overlapped). If it goes on, parks until it completes, a
    // deadline passes or the handle is closed, then cancels it and waits
    // for its completion. Returns the bytes transferred and the error.
    // The caller holds the read or write lock of mode ('r' or 'w').
    std::pair<uint32, error> execIO(int mode, const std::function<uint32(operation&, uint32*)>& submit);
    // The OVERLAPPED to give a call: o's for an overlapped handle, null for
    // a synchronous one, which then uses the file's own offset.
    void* overlapped(operation& o) noexcept { return blocking_ ? nullptr : o.overlapped(); }

    syscall::Handle Sysfd() const noexcept { return sysfd_; }
    bool pollable() const noexcept { return pd_ != nullptr; }
    bool isBlocking() const noexcept { return blocking_; }
    fileKind kind() const noexcept { return kind_; }

private:
    // Reference counting of operations against Close (Go's fdMutex,
    // without its per-direction queues: rmu_ and wmu_ serialize reads and
    // writes).
    error incref() noexcept;
    error decref() noexcept;
    error destroy() noexcept;
    error closingError() const;
    error pollError(int pe) const;
    error waitIO(operation& o, void* event);
    std::pair<isize, error> readConsole(std::span<byte> p);
    std::pair<isize, error> writeConsole(std::span<const byte> p);
    std::pair<isize, error> eofError(isize n, error err) const;

    syscall::Handle sysfd_;
    runtime::pollDesc* pd_ = nullptr;
    fileKind kind_ = fileKind::file;
    bool blocking_ = true;
    bool associated_ = false;     // on the completion port
    bool waitOnSuccess_ = false;  // a call that completes at once still queues a packet
    int64 offset_ = 0;            // the offset of an overlapped file's next Read or Write
    std::atomic<uint64_t> state_{1};  // bit 63: closed; low bits: references
    std::atomic<uint32_t> csema_{0};  // released when the handle is closed
    sync::Mutex rmu_;
    sync::Mutex wmu_;

    // The console's state (Go's lastbits, readuint16, readbyte).
    std::string lastbits_;       // the start of the last incomplete rune written
    std::vector<uint16> readu16_;  // a lone high surrogate kept for the next read
    std::string readbyte_;       // UTF-8 read but not returned yet
    std::size_t readbyteOffset_ = 0;
};

}  // namespace gopp::poll
