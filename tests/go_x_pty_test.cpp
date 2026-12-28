// Ported from github.com/creack/pty v1.1.24's doc_test.go and io_test.go,
// with their test names, and a go++ test of Start.
//
// Adapted: io_test.go puts the pty in non-blocking mode through Fd(),
// which in go++ (as in Go) takes a File off the poller; here it does so
// through SyscallConn, which leaves it on. The tests don't run in
// parallel (t.Parallel).
#include <gopp/chan.hpp>
#include <gopp/context.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/pty.hpp>
#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace gopp;

namespace {

constexpr byte errMarker = 0xEE;
constexpr time::Duration timeout = time::Second;

// openClose opens a pty/tty pair and stages the closing as part of the cleanup.
struct openClose {
    ptr<os::File> pty, tty;
    openClose() {
        auto [p, t, err] = pty::Open();
        if (err) ADD_FAILURE() << "Unexpected error from Open: " << err;
        pty = p;
        tty = t;
    }
    ~openClose() {
        if (tty) {
            if (error err = tty->Close()) ADD_FAILURE() << "Unexpected error from tty Close: " << err;
        }
        if (pty) {
            if (error err = pty->Close(); err && !errors::Is(err, os::ErrClosed)) {
                ADD_FAILURE() << "Unexpected error from pty Close: " << err;
            }
        }
    }
};

// Read a specific number of bytes from r, assert it didn't fail and return the bytes.
std::string readN(io::Reader& r, std::size_t n, std::string_view msg) {
    std::vector<byte> buf(n);
    auto [got, err] = io::ReadFull(r, buf);
    EXPECT_FALSE(err) << msg << ": " << err;
    return std::string(reinterpret_cast<const char*>(buf.data()), static_cast<std::size_t>(got));
}

}  // namespace

TEST(GoXPty, Open) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);
}

TEST(GoXPty, Name) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);
    // Check name isn't empty. There's variation on what exactly the OS calls these files.
    EXPECT_FALSE(p.pty->Name().empty()) << "Pty name was empty.";
    EXPECT_FALSE(p.tty->Name().empty()) << "Tty name was empty.";
}

// TestOpenByName ensures that the name associated with the tty is valid
// and can be opened and used if passed by file name (rather than passing
// the existing open file descriptor).
TEST(GoXPty, OpenByName) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);

    // Manually open the tty from the exiting name.
    auto [ttyFile, err] = os::OpenFile(p.tty->Name().view(), os::O_RDWR_, 0600);
    ASSERT_FALSE(err) << "Failed to open tty file: " << err;

    // Ensure we can write to the newly opened tty file and read on the pty.
    std::string text = "ping";
    auto [n, werr] = ttyFile->WriteString(text);
    ASSERT_FALSE(werr) << "Unexpected error from Write: " << werr;
    EXPECT_EQ(n, isize(text.size())) << "Unexpected count returned from Write";

    EXPECT_EQ(readN(*p.pty, text.size(), "Unexpected error from pty Read"), text);
    ttyFile->Close();
}

TEST(GoXPty, Getsize) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);

    auto [prows, pcols, err] = pty::Getsize(p.pty);
    ASSERT_FALSE(err) << "Unexpected error from pty Getsize: " << err;

    auto [trows, tcols, terr] = pty::Getsize(p.tty);
    ASSERT_FALSE(terr) << "Unexpected error from tty Getsize: " << terr;

    EXPECT_EQ(prows, trows) << "rows from Getsize on pty and tty should match";
    EXPECT_EQ(pcols, tcols) << "cols from Getsize on pty and tty should match";
}

TEST(GoXPty, GetsizeFull) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);

    auto [psize, err] = pty::GetsizeFull(p.pty);
    ASSERT_FALSE(err) << "Unexpected error from pty GetsizeFull: " << err;

    auto [tsize, terr] = pty::GetsizeFull(p.tty);
    ASSERT_FALSE(terr) << "Unexpected error from tty GetsizeFull: " << terr;

    EXPECT_EQ(psize.X, tsize.X) << "X from GetsizeFull on pty and tty should match";
    EXPECT_EQ(psize.Y, tsize.Y) << "Y from GetsizeFull on pty and tty should match";
    EXPECT_EQ(psize.Rows, tsize.Rows) << "rows from GetsizeFull on pty and tty should match";
    EXPECT_EQ(psize.Cols, tsize.Cols) << "cols from GetsizeFull on pty and tty should match";
}

TEST(GoXPty, Setsize) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);

    auto [psize, err] = pty::GetsizeFull(p.pty);
    ASSERT_FALSE(err) << "Unexpected error from pty GetsizeFull: " << err;

    psize.X++;
    psize.Y++;
    psize.Rows++;
    psize.Cols++;

    ASSERT_FALSE(pty::Setsize(p.tty, &psize)) << "Unexpected error from Setsize";

    auto [tsize, terr] = pty::GetsizeFull(p.tty);
    ASSERT_FALSE(terr) << "Unexpected error from tty GetsizeFull: " << terr;

    EXPECT_EQ(psize.X, tsize.X) << "Unexpected Getsize X result after Setsize";
    EXPECT_EQ(psize.Y, tsize.Y) << "Unexpected Getsize Y result after Setsize";
    EXPECT_EQ(psize.Rows, tsize.Rows) << "Unexpected Getsize Rows result after Setsize";
    EXPECT_EQ(psize.Cols, tsize.Cols) << "Unexpected Getsize Cols result after Setsize";
}

TEST(GoXPty, ReadWriteText) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);

    // Write to tty, read from pty.
    {
        std::string text = "ping";
        auto [n, err] = p.tty->WriteString(text);
        ASSERT_FALSE(err) << "Unexpected error from tty Write: " << err;
        EXPECT_EQ(n, isize(text.size())) << "Unexpected count returned from tty Write";
        EXPECT_EQ(readN(*p.pty, text.size(), "Unexpected error from pty Read"), text)
            << "Unexpected result returned from pty Read";
    }

    // Write to pty, read from tty.
    // We need to send a \n otherwise this will block in the terminal driver.
    {
        std::string text = "pong\n";
        auto [n, err] = p.pty->WriteString(text);
        ASSERT_FALSE(err) << "Unexpected error from pty Write: " << err;
        EXPECT_EQ(n, isize(text.size())) << "Unexpected count returned from pty Write";

        // Expect the raw text back when reading from tty.
        EXPECT_EQ(readN(*p.tty, text.size(), "Unexpected error from tty Read"), text)
            << "Unexpected result returned from tty Read";

        // Read the echo back from pty. Expect LF to be CRLF.
        std::string expect = "pong\r\n";
        EXPECT_EQ(readN(*p.pty, expect.size(), "Unexpected error from pty Read"), expect)
            << "Unexpected result returned from pty Read";
    }
}

TEST(GoXPty, ReadWriteControls) {
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);

    // Write the start of a line to pty.
    auto [n, err] = p.pty->WriteString("pind");  // Intentional typo.
    ASSERT_FALSE(err) << "Unexpected error from Write initial text";
    EXPECT_EQ(4, n) << "Unexpected count returned from Write initial text";

    // Backspace that last char.
    std::tie(n, err) = p.pty->WriteString("\b");  // "Remove" the typo.
    ASSERT_FALSE(err) << "Unexpected error from Write backspace";
    EXPECT_EQ(1, n) << "Unexpected count returned from Write backspace";

    // Write the correct char and a LF.
    std::tie(n, err) = p.pty->WriteString("g\n");  // Fix the typo.
    ASSERT_FALSE(err) << "Unexpected error from Write fixed text";
    EXPECT_EQ(2, n) << "Unexpected count returned from Write fixed text";

    // Read the line.
    EXPECT_EQ(readN(*p.tty, 7, "Unexpected error from tty Read"), "pind\bg\n")
        << "Unexpected result returned from tty Read";

    // Read the echo back from pty.
    EXPECT_EQ(readN(*p.pty, 9, "Unexpected error from pty Read"), "pind^Hg\r\n")
        << "Unexpected result returned from pty Read";
}

namespace {

// prepare's watchdog: writes errMarker to the tty after timeout, which
// unblocks a pty Read that its deadline or Close didn't.
struct watchdog {
    ptr<context::Context> ctx;
    context::CancelFunc done;
    explicit watchdog(const ptr<os::File>& pts) {
        std::tie(ctx, done) = context::WithCancel(context::Background());
        go([ctx = ctx, done = done, pts] {
            select(recv(ctx->Done(), [] {}),
                   recv(time::After(timeout), [&] {
                       pts->Write(std::span<const byte>(&errMarker, 1));  // Unblock ptmx.Read().
                       ADD_FAILURE() << "ptmx.Read() was not unblocked.";
                       done();
                   }));
        });
    }
    ~watchdog() { done(); }
};

error setNonblock(const ptr<os::File>& f) {
    auto [sc, err] = f->SyscallConn();
    if (err) return err;
    error serr;
    if (error cerr = sc->Control([&](uintptr fd) { serr = syscall::SetNonblock(int(fd), true); })) return cerr;
    return serr;
}

}  // namespace

// Check that SetDeadline() works for ptmx.
// Outstanding Read() calls must be interrupted by deadline.
//
// https://github.com/creack/pty/issues/162
TEST(GoXPty, ReadDeadline) {
#if defined(__APPLE__)
    // As creack/pty's: https://github.com/creack/pty/issues/52
    GTEST_SKIP() << "the pty is in blocking mode on macOS";
#endif
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);
    watchdog w(p.tty);
    ASSERT_FALSE(setNonblock(p.pty)) << "Error: set non block";

    if (error err = p.pty->SetDeadline(time::Now().Add(timeout / 10))) {
        if (errors::Is(err, os::ErrNoDeadline)) GTEST_SKIP() << "Deadline is not supported";
        FAIL() << "Error: set deadline: " << err;
    }

    byte buf[1]{};
    auto [n, err] = p.pty->Read(buf);
    w.done();
    if (err && !errors::Is(err, os::ErrDeadlineExceeded)) FAIL() << "Unexpected read error: " << err;
    if (n != 0 && buf[0] != errMarker) ADD_FAILURE() << "Received unexpected data from pmtx: " << int(buf[0]);
}

// Check that ptmx.Close() interrupts outstanding ptmx.Read() calls.
//
// https://github.com/creack/pty/issues/114
// https://github.com/creack/pty/issues/88
TEST(GoXPty, ReadClose) {
#if defined(__APPLE__)
    // As creack/pty's: https://github.com/creack/pty/issues/52
    GTEST_SKIP() << "the pty is in blocking mode on macOS";
#endif
    openClose p;
    ASSERT_TRUE(p.pty && p.tty);
    watchdog w(p.tty);
    ASSERT_FALSE(setNonblock(p.pty)) << "Error: set non block";

    auto ptmx = p.pty;
    go([ptmx] {
        time::Sleep(timeout / 10);
        if (error err = ptmx->Close()) ADD_FAILURE() << "Failed to close ptmx: " << err;
    });

    byte buf[1]{};
    auto [n, err] = p.pty->Read(buf);
    w.done();
    if (err && !errors::Is(err, os::ErrClosed)) FAIL() << "Unexpected read error: " << err;
    if (n != 0 && buf[0] != errMarker) ADD_FAILURE() << "Received unexpected data from pmtx: " << int(buf[0]);
}

// go++: Start runs a command on the pty's terminal, as its controlling
// terminal.
TEST(XPty, Start) {
    auto [sh, lerr] = os::exec::LookPath("sh");
    if (lerr) GTEST_SKIP() << "no sh";
    auto cmd = os::exec::Command(sh.view(), "-c", "test -t 0 && echo tty-ok");
    pty::Winsize ws{.Rows = 30, .Cols = 100};
    auto [ptmx, err] = pty::StartWithSize(cmd, &ws);
    ASSERT_FALSE(err) << err;
    std::string got = readN(*ptmx, 8, "read from the pty");
    EXPECT_EQ(got, "tty-ok\r\n");
    EXPECT_FALSE(cmd->Wait());
    ptmx->Close();
}
