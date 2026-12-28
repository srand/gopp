// Ported from golang.org/x/term v0.41.0's term_test.go, and
// terminal_test.go's TestMakeRawState, with their test names; plus go++
// tests of MakeRaw, GetSize and ReadPassword on a pseudo-terminal (x/pty).
// terminal_test.go's other tests are of the line editor (Terminal), which
// isn't ported.
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/pty.hpp>
#include <gopp/runtime.hpp>
#include <gopp/sys/unix.hpp>
#include <gopp/term.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <string>

using namespace gopp;

TEST(GoXTerm, IsTerminalTempFile) {
    auto [file, err] = os::CreateTemp("", "TestIsTerminalTempFile");
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(term::IsTerminal(int(file->Fd())))
        << "IsTerminal unexpectedly returned true for temporary file " << file->Name();
    file->Close();
    os::Remove(file->Name().view());
}

TEST(GoXTerm, IsTerminalTerm) {
#if !defined(__linux__)
    GTEST_SKIP() << "unknown terminal path";  // as x/term's, for all but Linux
#endif
    auto [file, err] = os::OpenFile("/dev/ptmx", os::O_RDWR_, 0);
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(term::IsTerminal(int(file->Fd())))
        << "IsTerminal unexpectedly returned false for terminal file " << file->Name();
    file->Close();
}

TEST(GoXTerm, MakeRawState) {
    int fd = int(os::Stdout.Fd());
    if (!term::IsTerminal(fd)) GTEST_SKIP() << "stdout is not a terminal; skipping test";

    auto [st, err] = term::GetState(fd);
    ASSERT_FALSE(err) << "failed to get terminal state from GetState: " << err;

    auto [raw, rerr] = term::MakeRaw(fd);
    term::Restore(fd, st);
    ASSERT_FALSE(rerr) << "failed to get terminal state from MakeRaw: " << rerr;

    EXPECT_TRUE(st->termios == raw->termios) << "states do not match";
}

namespace {

struct ptyPair {
    ptr<os::File> pty, tty;
    ptyPair() {
        auto [p, t, err] = pty::Open();
        if (err) ADD_FAILURE() << "pty::Open: " << err;
        pty = p;
        tty = t;
    }
    ~ptyPair() {
        if (tty) tty->Close();
        if (pty) pty->Close();
    }
};

}  // namespace

// go++: MakeRaw turns off echo and canonical mode, Restore brings them back.
TEST(XTerm, MakeRawRestore) {
    ptyPair p;
    ASSERT_TRUE(p.tty);
    int fd = int(p.tty->Fd());
    ASSERT_TRUE(term::IsTerminal(fd));

    auto [old, err] = term::MakeRaw(fd);
    ASSERT_FALSE(err) << err;
    EXPECT_NE(old->termios.Lflag & unix::ECHO_, 0u) << "a new terminal echoes";

    auto [now, gerr] = term::GetState(fd);
    ASSERT_FALSE(gerr) << gerr;
    EXPECT_EQ(now->termios.Lflag & (unix::ECHO_ | unix::ICANON_ | unix::ISIG_), 0u);
    EXPECT_EQ(now->termios.Cflag & unix::CSIZE_, unix::CS8_);
    EXPECT_EQ(now->termios.Cc[unix::VMIN_], 1);

    ASSERT_FALSE(term::Restore(fd, old));
    auto [back, berr] = term::GetState(fd);
    ASSERT_FALSE(berr) << berr;
    EXPECT_TRUE(back->termios == old->termios);
}

// go++: GetSize is the terminal's width and height.
TEST(XTerm, GetSize) {
    ptyPair p;
    ASSERT_TRUE(p.tty);
    pty::Winsize ws{.Rows = 24, .Cols = 80};
    ASSERT_FALSE(pty::Setsize(p.tty, &ws));
    auto [w, h, err] = term::GetSize(int(p.tty->Fd()));
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(w, 80);
    EXPECT_EQ(h, 24);

    auto [w2, h2, ferr] = term::GetSize(-1);
    EXPECT_TRUE(ferr);
}

// go++: ReadPassword reads a line without echoing it, then restores echo.
TEST(XTerm, ReadPassword) {
    ptyPair p;
    ASSERT_TRUE(p.tty);
    int fd = int(p.tty->Fd());

    auto pw = make_chan<std::string>(1);
    go([fd, pw] {
        auto [b, err] = term::ReadPassword(fd);
        if (err) ADD_FAILURE() << "ReadPassword: " << err;
        pw.send(std::string(asStringView(b)));
    });
    // Wait until echo is off, which ReadPassword does before it reads.
    for (int i = 0; i < 500; ++i) {
        auto [st, err] = term::GetState(fd);
        if (!err && !(st->termios.Lflag & unix::ECHO_)) break;
        time::Sleep(time::Millisecond * 2);
    }
    ASSERT_FALSE(p.pty->WriteString("sec\bcret\n").second);
    EXPECT_EQ(pw.recv(), "secret");

    auto [st, err] = term::GetState(fd);
    ASSERT_FALSE(err) << err;
    EXPECT_NE(st->termios.Lflag & unix::ECHO_, 0u) << "echo wasn't restored";

    // With echo off, the terminal sent nothing back to the pty: what is
    // written next is the first that it reads. (macOS' ptys have no
    // deadlines.)
    ASSERT_FALSE(p.tty->WriteString("x").second);
    byte buf[64];
    auto [n, rerr] = p.pty->Read(buf);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(buf), std::size_t(n)), "x");
}
