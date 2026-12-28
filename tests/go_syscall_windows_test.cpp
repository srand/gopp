// Ported from Go 1.27.3's syscall/syscall_windows_test.go and
// exec_windows_test.go (TestOpen, TestComputerName, TestEscapeArg,
// TestGetwd_DoesNotPanicWhenPathIsLong), with tests of go++'s own for the
// Errno values Go's tables define (zerrors_windows.go), errors::Is's
// mapping of them (syscall_windows.go's Errno.Is), the UTF-16 conversions
// and the environment. Left out: the tests of calls go++'s syscall
// doesn't wrap (Win32finddata, the token and startup info, the stdio
// inheritance, which needs a child) and the allocation counts.
#if defined(_WIN32)

#include "go_os_test_util.hpp"

#include <gopp/path/filepath.hpp>

#include <string>
#include <vector>

using namespace os_test;

// go++'s own: the error of a call made within a blockingCall or inSyscall is
// still GetLastError's after it, also when the fiber goes on on another
// thread, as it does here, where more fibers block than may run.
TEST(GoSyscallWindows, LastErrorAfterABlockingCall) {
    constexpr int fibers = 64, rounds = 50;
    sync::WaitGroup wg;
    std::atomic<int> lost{0};
    wg.Add(fibers);
    for (int k = 1; k <= fibers; k++) {
        go([&, k] {
            for (int i = 0; i < rounds; i++) {
                const DWORD want = static_cast<DWORD>(k * 100 + i);
                {
                    runtime::blockingCall b;
                    ::Sleep(1);
                    ::SetLastError(want);
                }
                if (::GetLastError() != want) lost++;
                {
                    runtime::inSyscall b;
                    ::SetLastError(want + 1);
                }
                if (::GetLastError() != want + 1) lost++;
            }
            wg.Done();
        });
    }
    wg.Wait();
    EXPECT_EQ(lost.load(), 0);
}

TEST(GoSyscallWindows, Open) {
    TempDir dir;
    std::string file = str(filepath::Join(dir.path(), "a"));
    auto [f, err] = os::Create(file);
    ASSERT_FALSE(err) << err;
    f->Close();
    struct Test {
        std::string path;
        int flag;
        error err;
    };
    const std::vector<Test> tests = {
        {dir.path(), syscall::O_RDONLY_, nullptr},
        {dir.path(), syscall::O_CREAT_, nullptr},
        {dir.path(), syscall::O_RDONLY_ | syscall::O_CREAT_, nullptr},
        {file, syscall::O_APPEND_ | syscall::O_WRONLY_ | os::O_CREATE_, nullptr},
        {file, syscall::O_APPEND_ | syscall::O_WRONLY_ | os::O_CREATE_ | os::O_TRUNC_, nullptr},
        {file, syscall::O_WRONLY_ | syscall::O_RDWR_, nullptr},
        {dir.path(), syscall::O_WRONLY_ | syscall::O_RDWR_, nullptr},
        {dir.path(), syscall::O_RDONLY_ | syscall::O_TRUNC_, syscall::ERROR_ACCESS_DENIED_},
        {dir.path(), syscall::O_WRONLY_, syscall::EISDIR_},
        {dir.path(), syscall::O_RDWR_, syscall::EISDIR_},
    };
    for (std::size_t i = 0; i < tests.size(); i++) {
        // Wine truncates a directory with ERROR_INVALID_PARAMETER, Windows
        // refuses it with ERROR_ACCESS_DENIED.
        if (i == 7 && isWine()) continue;
        auto [h, oerr] = syscall::Open(tests[i].path, tests[i].flag, 0660);
        if (!oerr) syscall::Close(h);
        EXPECT_EQ(oerr, tests[i].err) << i << ": Open got " << oerr << ", want " << tests[i].err;
    }
}

TEST(GoSyscallWindows, ComputerName) {
    auto [name, err] = syscall::ComputerName();
    ASSERT_FALSE(err) << "ComputerName failed: " << err;
    EXPECT_FALSE(name.empty()) << "ComputerName returned empty string";
}

TEST(GoSyscallWindows, EscapeArg) {
    struct Test {
        std::string input, output;
    };
    const std::vector<Test> tests = {
        {R"()", R"("")"},
        {R"(a)", R"(a)"},
        {R"( )", R"(" ")"},
        {R"(\)", R"(\)"},
        {R"(")", R"(\")"},
        {R"(\")", R"(\\\")"},
        {R"(\\")", R"(\\\\\")"},
        {R"(\\ )", R"("\\ ")"},
        {R"( \\)", R"(" \\\\")"},
        {R"(a )", R"("a ")"},
        {R"(C:\)", R"(C:\)"},
        {R"(C:\Program Files (x32)\Common\)", R"("C:\Program Files (x32)\Common\\")"},
        {R"(C:\Users\Игорь\)", R"(C:\Users\Игорь\)"},
        {R"(Андрей\file)", R"(Андрей\file)"},
        {R"(C:\Windows\temp)", R"(C:\Windows\temp)"},
        {R"(c:\temp\newfile)", R"(c:\temp\newfile)"},
        {R"(\\?\C:\Windows)", R"(\\?\C:\Windows)"},
        {R"(\\?\)", R"(\\?\)"},
        {R"(\\.\C:\Windows\)", R"(\\.\C:\Windows\)"},
        {R"(\\server\share\file)", R"(\\server\share\file)"},
        {R"(\\newserver\tempshare\really.txt)", R"(\\newserver\tempshare\really.txt)"},
    };
    for (const auto& t : tests) EXPECT_EQ(str(syscall::EscapeArg(t.input)), t.output) << "EscapeArg(" << t.input << ")";
}

TEST(GoSyscallWindows, Getwd_DoesNotPanicWhenPathIsLong) {
    InTempDir tmp;
    std::string a200(200, 'a');
    std::string dirname = str(filepath::Join(tmp.dir.path(), a200, a200));
    if (error err = os::MkdirAll(dirname, 0700)) GTEST_SKIP() << "MkdirAll failed: " << err;
    if (error err = os::Chdir(dirname)) GTEST_SKIP() << "Chdir failed: " << err;
    auto [wd, err] = syscall::Getwd();
    EXPECT_FALSE(err) << err;
    EXPECT_TRUE(str(wd).ends_with(a200)) << wd;
}

// Errno: Windows' codes, Go's invented values and their texts.
TEST(GoSyscallWindows, Errno) {
    // Go's texts for its invented values (zerrors_windows.go).
    EXPECT_EQ(str(syscall::EINVAL_->Error()), "invalid argument");
    EXPECT_EQ(str(syscall::EWINDOWS_->Error()), "not supported by windows");
    EXPECT_EQ(str(syscall::EEXIST_->Error()), "file exists");
    // ENOENT and ENOTDIR are Windows' codes.
    EXPECT_EQ(syscall::ENOENT_, syscall::ERROR_FILE_NOT_FOUND_);
    EXPECT_EQ(syscall::ENOTDIR_, syscall::ERROR_PATH_NOT_FOUND_);
    auto* e = errors::As<syscall::Errno>(syscall::ERROR_FILE_NOT_FOUND_);
    ASSERT_TRUE(e);
    EXPECT_EQ(e->Code, 2);
    EXPECT_FALSE(syscall::ERROR_FILE_NOT_FOUND_->Error().empty());
    // A code Windows has no message for.
    EXPECT_EQ(str(syscall::errnoError(0x7ffffff0)->Error()), "winapi error #2147483632");
    // The same code is the same error.
    EXPECT_EQ(syscall::errnoError(5), syscall::ERROR_ACCESS_DENIED_);
}

TEST(GoSyscallWindows, ErrnoIs) {
    EXPECT_TRUE(errors::Is(syscall::ERROR_ACCESS_DENIED_, fs::ErrPermission));
    EXPECT_TRUE(errors::Is(syscall::EACCES_, fs::ErrPermission));
    EXPECT_TRUE(errors::Is(syscall::EPERM_, fs::ErrPermission));
    EXPECT_TRUE(errors::Is(syscall::ERROR_ALREADY_EXISTS_, fs::ErrExist));
    EXPECT_TRUE(errors::Is(syscall::ERROR_FILE_EXISTS_, fs::ErrExist));
    EXPECT_TRUE(errors::Is(syscall::ERROR_DIR_NOT_EMPTY_, fs::ErrExist));
    EXPECT_TRUE(errors::Is(syscall::EEXIST_, fs::ErrExist));
    EXPECT_TRUE(errors::Is(syscall::ERROR_FILE_NOT_FOUND_, fs::ErrNotExist));
    EXPECT_TRUE(errors::Is(syscall::ERROR_PATH_NOT_FOUND_, fs::ErrNotExist));
    EXPECT_TRUE(errors::Is(syscall::errnoError(53), fs::ErrNotExist));  // ERROR_BAD_NETPATH
    EXPECT_FALSE(errors::Is(syscall::ERROR_ACCESS_DENIED_, fs::ErrNotExist));
    EXPECT_TRUE(syscall::ETIMEDOUT_->Timeout());
    EXPECT_FALSE(syscall::EINVAL_->Timeout());
}

TEST(GoSyscallWindows, UTF16) {
    auto [u, err] = syscall::UTF16FromString("a\u00e9\U0001F600");
    ASSERT_FALSE(err);
    const std::vector<uint16> want = {'a', 0xE9, 0xD83D, 0xDE00, 0};
    EXPECT_EQ(u, want);
    EXPECT_EQ(str(syscall::UTF16ToString(u)), "a\u00e9\U0001F600");
    // A NUL can't be in a Windows string.
    auto [_, nerr] = syscall::UTF16FromString(std::string_view("a\0b", 3));
    EXPECT_EQ(nerr, syscall::EINVAL_);
    // An unpaired surrogate goes through WTF-8 and back.
    const uint16 lone[] = {'x', 0xDC00};
    std::string s = str(syscall::UTF16ToString(lone));
    EXPECT_EQ(s, "x\xED\xB0\x80");
    auto [back, berr] = syscall::UTF16FromString(s);
    ASSERT_FALSE(berr);
    EXPECT_EQ(back, (std::vector<uint16>{'x', 0xDC00, 0}));
}

TEST(GoSyscallWindows, Environment) {
    ASSERT_FALSE(syscall::Setenv("GOPP_SYSCALL_TEST", "v\u00e4lue"));
    auto [v, ok] = syscall::Getenv("GOPP_SYSCALL_TEST");
    EXPECT_TRUE(ok);
    EXPECT_EQ(str(v), "v\u00e4lue");
    ASSERT_FALSE(syscall::Setenv("GOPP_SYSCALL_TEST", ""));
    std::tie(v, ok) = syscall::Getenv("GOPP_SYSCALL_TEST");
    EXPECT_TRUE(ok) << "an empty value is still set";
    EXPECT_EQ(str(v), "");
    bool found = false;
    for (const auto& kv : syscall::Environ()) found = found || kv == "GOPP_SYSCALL_TEST=";
    EXPECT_TRUE(found);
    ASSERT_FALSE(syscall::Unsetenv("GOPP_SYSCALL_TEST"));
    std::tie(v, ok) = syscall::Getenv("GOPP_SYSCALL_TEST");
    EXPECT_FALSE(ok);
}

#endif  // _WIN32
