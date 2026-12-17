// Ported from golang.org/x/term v0.41.0's term_test.go
// (TestIsTerminalTempFile) and terminal_test.go's TestMakeRawState, with
// their test names, for Windows; plus go++ tests of the console's modes
// on CONIN$ and CONOUT$, which skip where the process can't open a
// console. term_test.go's TestIsTerminalTerm opens /dev/ptmx, which is
// Unix's; go_x_term_test.cpp's pseudo-terminal tests are Linux's (x/pty).
#if defined(_WIN32)
#include <gopp/os.hpp>
#include <gopp/term.hpp>

#include <gtest/gtest.h>

#include "runtime/windows.hpp"

using namespace gopp;

TEST(GoXTerm, IsTerminalTempFile) {
    auto [file, err] = os::CreateTemp("", "TestIsTerminalTempFile");
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(term::IsTerminal(int(file->Fd())))
        << "IsTerminal unexpectedly returned true for temporary file " << file->Name();
    file->Close();
    os::Remove(file->Name().view());
}

TEST(GoXTerm, MakeRawState) {
    int fd = int(os::Stdout.Fd());
    if (!term::IsTerminal(fd)) GTEST_SKIP() << "stdout is not a terminal; skipping test";

    auto [st, err] = term::GetState(fd);
    ASSERT_FALSE(err) << "failed to get terminal state from GetState: " << err;

    auto [raw, rerr] = term::MakeRaw(fd);
    term::Restore(fd, st);
    ASSERT_FALSE(rerr) << "failed to get terminal state from MakeRaw: " << rerr;

    EXPECT_EQ(st->mode, raw->mode) << "states do not match";
}

namespace {

// A handle of the console's input (CONIN$) or screen buffer (CONOUT$), or
// nullptr where the process has no console.
struct consoleHandle {
    HANDLE h;
    explicit consoleHandle(const wchar_t* name)
        : h(::CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                          nullptr)) {
        if (h == INVALID_HANDLE_VALUE) h = nullptr;
    }
    ~consoleHandle() {
        if (h) ::CloseHandle(h);
    }
    int fd() const { return int(reinterpret_cast<intptr_t>(h)); }
};

}  // namespace

// go++: a pipe isn't a terminal, and GetState, MakeRaw and GetSize fail on
// it.
TEST(XTerm, PipeIsNotTerminal) {
    auto [r, w, err] = os::Pipe();
    ASSERT_FALSE(err) << err;
    int fd = int(r->Fd());
    EXPECT_FALSE(term::IsTerminal(fd));
    EXPECT_TRUE(term::GetState(fd).second);
    EXPECT_TRUE(term::MakeRaw(fd).second);
    EXPECT_TRUE(std::get<2>(term::GetSize(fd)));
    r->Close();
    w->Close();
}

// go++: MakeRaw turns off echo, line input and processed input on the
// console's input, and turns on virtual terminal input; Restore brings
// the mode back.
TEST(XTerm, MakeRawRestoreConsole) {
    consoleHandle in(L"CONIN$");
    if (!in.h) GTEST_SKIP() << "no console";
    int fd = in.fd();
    ASSERT_TRUE(term::IsTerminal(fd));

    auto [old, err] = term::MakeRaw(fd);
    ASSERT_FALSE(err) << err;
    auto [now, gerr] = term::GetState(fd);
    ASSERT_FALSE(gerr) << gerr;
    EXPECT_EQ(now->mode & (ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT), 0u);
    EXPECT_NE(now->mode & ENABLE_VIRTUAL_TERMINAL_INPUT, 0u);

    ASSERT_FALSE(term::Restore(fd, old));
    auto [back, berr] = term::GetState(fd);
    ASSERT_FALSE(berr) << berr;
    EXPECT_EQ(back->mode, old->mode);
}

// go++: GetSize is the console window's size, in characters.
TEST(XTerm, GetSizeConsole) {
    consoleHandle out(L"CONOUT$");
    if (!out.h) GTEST_SKIP() << "no console";
    auto [width, height, err] = term::GetSize(out.fd());
    ASSERT_FALSE(err) << err;
    EXPECT_GT(width, 0);
    EXPECT_GT(height, 0);
}

#endif  // _WIN32
