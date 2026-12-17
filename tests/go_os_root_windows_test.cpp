// Ported from Go 1.27.3's os/root_windows_test.go: os.Root's tests of
// Windows' own behavior, with Go's test names. Its createJunction is in
// go_os_root_test.cpp, with the tests that create junctions.
// TestRootOpenatFallback runs root_test.go's tests that go_os_root_test.cpp
// exports, without os's TestRemoveAll: go++'s os.RemoveAll on Windows
// doesn't open files relative to a directory, so the fallback doesn't
// change it.
#if defined(_WIN32)

#include "go_os_test_util.hpp"

#include <gopp/path/filepath.hpp>

#include "syscall/internal_windows.hpp"

#include <winioctl.h>
#include <winternl.h>

#include <atomic>
#include <cstring>
#include <format>
#include <string>
#include <vector>

using namespace os_test;
namespace windows = gopp::syscall::windows;

namespace os_root_test {
void testRootOpen_File();
void testRootOpen_Directory();
void testRootCreate();
void testRootStat();
void testRootLstat();
void testRootRemoveAll();
}  // namespace os_root_test

namespace {

std::string fjoin(std::string_view a, std::string_view b) { return str(filepath::Join(a, b)); }

std::string q(std::string_view s) { return str(strconv::Quote(s)); }

// testRootOpenFileDeleteOnClose: the file of an OpenFile with
// O_FILE_FLAG_DELETE_ON_CLOSE is deleted when it's closed.
void testRootOpenFileDeleteOnClose() {
    TempDir dir;
    auto [root, err] = os::OpenRoot(dir.path());
    ASSERT_FALSE(err) << err;
    const std::string name = "test.txt";
    auto [f, oerr] = root->OpenFile(
        name, os::O_RDWR_ | os::O_CREATE_ | int(windows::O_FILE_FLAG_DELETE_ON_CLOSE_), 0666);
    ASSERT_FALSE(oerr) << oerr;
    ASSERT_FALSE(f->Close());
    // The file should be deleted after closing.
    auto [_, serr] = os::Stat(fjoin(dir.path(), name));
    EXPECT_TRUE(errors::Is(serr, os::ErrNotExist)) << "expected file to be deleted, got " << serr;
    root->Close();
}

// Sets a test flag of syscall/windows until the end of the scope, as Go's
// t.Cleanup does. (It restores the flag's value, which is already true
// under wine: see go_os_root_test.cpp.)
struct setFlag {
    bool& flag;
    bool old;
    explicit setFlag(bool& f) : flag(f), old(f) { flag = true; }
    ~setFlag() { flag = old; }
};

// As go_os_windows_test.cpp's: a unique pipe name, and the server end of a
// new byte pipe as a File.
std::atomic<uint64_t> pipeCounter{0};

std::string pipeName() {
    return "\\\\.\\pipe\\go-os-root-test-" + std::to_string(os::Getpid()) + "-" + std::to_string(++pipeCounter);
}

ptr<File> newBytePipe(const std::string& name, bool overlapped) {
    auto [wname, err] = syscall::UTF16FromString(name);
    EXPECT_FALSE(err);
    DWORD flags = PIPE_ACCESS_DUPLEX;
    if (overlapped) flags |= FILE_FLAG_OVERLAPPED;
    HANDLE h = ::CreateNamedPipeW(reinterpret_cast<LPCWSTR>(wname.data()), flags, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE,
                                  1, 4096, 4096, 0, nullptr);
    EXPECT_NE(h, INVALID_HANDLE_VALUE) << "CreateNamedPipe: " << ::GetLastError();
    return os::NewFile(reinterpret_cast<uintptr>(h), string(name));
}

// readSymlinkReparseData: the Flags of name's symbolic link reparse data
// (SymbolicLinkReparseBuffer's, after its four offsets and lengths).
std::pair<uint32, std::string> readSymlinkReparseFlags(const std::string& name) {
    auto [wname, err] = syscall::UTF16FromString(name);
    if (err) return {0, str(err.Error())};
    HANDLE h = ::CreateFileW(reinterpret_cast<LPCWSTR>(wname.data()), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {0, std::format("CreateFile: error {}", ::GetLastError())};
    std::vector<unsigned char> rdbbuf(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD bytesReturned = 0;
    BOOL ok = ::DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, rdbbuf.data(), DWORD(rdbbuf.size()),
                                &bytesReturned, nullptr);
    DWORD e = ::GetLastError();
    ::CloseHandle(h);
    if (!ok) return {0, std::format("DeviceIoControl: error {}", e)};
    uint32 tag, flags;
    std::memcpy(&tag, rdbbuf.data(), 4);
    if (tag != IO_REPARSE_TAG_SYMLINK) return {0, q(name) + ": not a symlink"};
    // The header is 8 bytes; the flags follow the four USHORTs.
    std::memcpy(&flags, rdbbuf.data() + 8 + 8, 4);
    return {flags, ""};
}

}  // namespace

TEST(GoOsRootWindows, RootOpenatFallback) {
    setFlag fallback(windows::TestOpenatFallback);

    // Exercise the existing path traversal and symlink confinement cases
    // with OBJ_DONT_REPARSE unavailable, as on Windows 10 build 10240.
    {
        SCOPED_TRACE("OpenFile");
        os_root_test::testRootOpen_File();
    }
    {
        SCOPED_TRACE("OpenDirectory");
        os_root_test::testRootOpen_Directory();
    }
    {
        SCOPED_TRACE("Create");
        os_root_test::testRootCreate();
    }
    {
        SCOPED_TRACE("Stat");
        os_root_test::testRootStat();
    }
    {
        SCOPED_TRACE("Lstat");
        os_root_test::testRootLstat();
    }
    {
        SCOPED_TRACE("RemoveAll");
        os_root_test::testRootRemoveAll();
    }
    {
        SCOPED_TRACE("DeleteOnClose");
        testRootOpenFileDeleteOnClose();
    }
    {
        SCOPED_TRACE("LegacyDelete");
        setFlag legacy(windows::TestDeleteatFallback);
        SCOPED_TRACE("RemoveAll");
        os_root_test::testRootRemoveAll();
    }
}

// Verify that Root.Open rejects Windows reserved names.
TEST(GoOsRootWindows, RootWindowsDeviceNames) {
    TempDir dir;
    auto [r, err] = os::OpenRoot(dir.path());
    ASSERT_FALSE(err) << err;
    if (auto [f, oerr] = r->Open("NUL"); !oerr) {
        ADD_FAILURE() << "r.Open(\"NUL\") succeeded; want error";
        f->Close();
    }
    r->Close();
}

// Verify that Root.Open is case-insensitive. (The wrong options to
// NtOpenFile could make operations case-sensitive, so this is worth
// checking.)
TEST(GoOsRootWindows, RootWindowsCaseInsensitivity) {
    TempDir dir;
    ASSERT_FALSE(os::WriteFile(fjoin(dir.path(), "file"), "", 0666));
    auto [r, err] = os::OpenRoot(dir.path());
    ASSERT_FALSE(err) << err;
    auto [f, oerr] = r->Open("FILE");
    ASSERT_FALSE(oerr) << oerr;
    f->Close();
    ASSERT_FALSE(r->Remove("FILE"));
    auto [_, serr] = os::Stat(fjoin(dir.path(), "file"));
    EXPECT_TRUE(errors::Is(serr, os::ErrNotExist)) << "os.Stat(file) after deletion: " << serr << ", want ErrNotFound";
    r->Close();
}

// TestRootSymlinkRelativity tests that symlinks created using Root.Symlink
// have the same SYMLINK_FLAG_RELATIVE value as ones creates using
// os.Symlink.
TEST(GoOsRootWindows, RootSymlinkRelativity) {
    TempDir tmp;
    std::string dir = tmp.path();
    auto [root, err] = os::OpenRoot(dir);
    ASSERT_FALSE(err) << err;

    struct {
        std::string name, target;
    } tests[] = {
        {"relative", "foo"},
        {"absolute", "C:\\foo"},
        {"current working directory-relative", "C:foo"},
        {"root-relative", "\\foo"},
        {"question prefix", "\\\\?\\foo"},
        {"relative with dot dot", "a\\..\\b"},  // could be cleaned (but isn't)
    };
    int i = 0;
    for (auto& test : tests) {
        SCOPED_TRACE(test.name);
        std::string name = std::format("symlink_{}", i++);
        if (isWine() && test.name == "root-relative") {
            // Wine's CreateSymbolicLinkW, under os.Symlink, makes \foo
            // absolute (Z:\foo), where Windows keeps it relative to the
            // root of the drive, as Root.Symlink does.
            continue;
        }
        if (error e = os::Symlink(test.target, fjoin(dir, name))) {
            ADD_FAILURE() << e;
            continue;
        }
        if (error e = root->Symlink(test.target, name + "_at")) {
            ADD_FAILURE() << e;
            continue;
        }

        auto [osFlags, oerr] = readSymlinkReparseFlags(fjoin(dir, name));
        ASSERT_EQ(oerr, "");
        auto [rootFlags, rerr] = readSymlinkReparseFlags(fjoin(dir, name + "_at"));
        ASSERT_EQ(rerr, "");
        EXPECT_EQ(osFlags, rootFlags) << "symlink target " << q(test.target) << ": Symlink flags = " << std::hex
                                      << osFlags << ", Root.Symlink flags = " << rootFlags;

        // Compare the link target. os.Symlink converts current working
        // directory-relative links such as c:foo into absolute links.
        auto [osTarget, e1] = os::Readlink(fjoin(dir, name));
        ASSERT_FALSE(e1) << e1;
        auto [rootTarget, e2] = os::Readlink(fjoin(dir, name + "_at"));
        ASSERT_FALSE(e2) << e2;
        EXPECT_EQ(osTarget, rootTarget) << "symlink created with target " << q(test.target);
    }
    root->Close();
}

// TestRootSymlinkToDirectory tests that Root.Symlink creates directory
// links when the target is a directory contained within the root.
TEST(GoOsRootWindows, RootSymlinkToDirectory) {
    TempDir tmp;
    std::string dir = tmp.path();
    auto [root, err] = os::OpenRoot(dir);
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(os::Mkdir(fjoin(dir, "dir"), 0777));
    ASSERT_FALSE(os::WriteFile(fjoin(dir, "file"), "", 0666));

    TempDir dir2;

    struct {
        std::string name, target;
        bool wantDir;
    } tests[] = {
        {"directory outside root", dir2.path(), false},
        {"directory inside root", "dir", true},
        {"file inside root", "file", false},
        {"nonexistent inside root", "nonexistent", false},
    };
    int i = 0;
    for (auto& test : tests) {
        SCOPED_TRACE(test.name);
        std::string name = std::format("symlink_{}", i++);
        if (error e = root->Symlink(test.target, name)) {
            ADD_FAILURE() << e;
            continue;
        }

        // Lstat strips the directory mode bit from reparse points, so we
        // need to use GetFileInformationByHandle directly to determine if
        // this is a directory link.
        auto [wname, werr] = syscall::UTF16FromString(fjoin(dir, name));
        ASSERT_FALSE(werr) << werr;
        HANDLE h = ::CreateFileW(reinterpret_cast<LPCWSTR>(wname.data()), 0, 0, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        ASSERT_NE(h, INVALID_HANDLE_VALUE) << "CreateFile: error " << ::GetLastError();
        BY_HANDLE_FILE_INFORMATION fi;
        BOOL ok = ::GetFileInformationByHandle(h, &fi);
        ::CloseHandle(h);
        ASSERT_TRUE(ok) << "GetFileInformationByHandle: error " << ::GetLastError();
        bool gotDir = fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        EXPECT_EQ(gotDir, test.wantDir) << "link target " << q(test.target) << ": isDir";
    }
    root->Close();
}

TEST(GoOsRootWindows, RootSymlinkNormalization) {
    const std::string content = "dir/target";  // same as file name
    TempDir tmp;
    std::string dir = join(tmp, "ROOT");
    ASSERT_FALSE(os::MkdirAll(dir + "/dir", 0777));
    ASSERT_FALSE(os::WriteFile(dir + "/dir/target", content, 0666));
    auto [root, err] = os::OpenRoot(dir);
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(root->Symlink("dir/target", "link"));
    auto [got, rerr] = os::ReadFile(dir + "/link");
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(asStringView(got), content) << "read link contents";
    root->Close();
}

TEST(GoOsRootWindows, RootOpenFileTruncateNamedPipe) {
    // Under wine the os.Root tests run through Openat's fallback (see
    // go_os_root_test.cpp), whose GetFileInformationByHandle wine doesn't
    // do on a pipe; this test opens no link, so it runs without it.
    struct noFallback {
        bool old = windows::TestOpenatFallback;
        noFallback() { windows::TestOpenatFallback = false; }
        ~noFallback() { windows::TestOpenatFallback = old; }
    } nf;
    std::string name = pipeName();
    ptr<File> pipe = newBytePipe(name, false);
    ASSERT_TRUE(pipe);

    auto [root, err] = os::OpenRoot(str(filepath::Dir(name)));
    ASSERT_FALSE(err) << err;
    auto [f, oerr] = root->OpenFile(str(filepath::Base(name)), os::O_TRUNC_ | os::O_RDWR_ | os::O_CREATE_, 0666);
    ASSERT_FALSE(oerr) << oerr;
    f->Close();
    root->Close();
    pipe->Close();
}

TEST(GoOsRootWindows, RootOpenFileFlags) {
    TempDir dir;
    auto [root, err] = os::OpenRoot(dir.path());
    ASSERT_FALSE(err) << err;

    // The only way to retrieve some of the flags passed in CreateFile is
    // using NtQueryInformationFile, which returns the file flags NT
    // equivalent. Note that FILE_SYNCHRONOUS_IO_NONALERT is always set when
    // FILE_FLAG_OVERLAPPED is not passed. The flags that can't be retrieved
    // using NtQueryInformationFile won't be tested in here, but we at least
    // know that the logic to handle them is correct.
    constexpr uint32 fileWriteThrough = 0x2, fileSequentialOnly = 0x4, fileNoIntermediateBuffering = 0x8,
                     fileSynchronousIoNonalert = 0x20;
    constexpr int fileModeInformation = 16;
    struct {
        uint64 flag;
        uint32 wantMode;
    } tests[] = {
        {0, fileSynchronousIoNonalert},
        {windows::O_FILE_FLAG_OVERLAPPED_, 0},
        {windows::O_FILE_FLAG_NO_BUFFERING_, fileNoIntermediateBuffering | fileSynchronousIoNonalert},
        {windows::O_FILE_FLAG_NO_BUFFERING_ | windows::O_FILE_FLAG_OVERLAPPED_, fileNoIntermediateBuffering},
        {windows::O_FILE_FLAG_SEQUENTIAL_SCAN_, fileSequentialOnly | fileSynchronousIoNonalert},
        {windows::O_FILE_FLAG_WRITE_THROUGH_, fileWriteThrough | fileSynchronousIoNonalert},
    };
    int i = 0;
    for (auto& tt : tests) {
        SCOPED_TRACE(i);
        auto [f, oerr] = root->OpenFile(std::format("{}.txt", i++),
                                        os::O_RDWR_ | os::O_CREATE_ | int(uint32(tt.flag)), 0666);
        ASSERT_FALSE(oerr) << oerr;
        ULONG mode = 0;
        IO_STATUS_BLOCK iosb{};
        NTSTATUS st = ::NtQueryInformationFile(reinterpret_cast<HANDLE>(f->Fd()), &iosb, &mode, sizeof(mode),
                                               FILE_INFORMATION_CLASS(fileModeInformation));
        f->Close();
        ASSERT_EQ(st, 0) << std::format("NtQueryInformationFile: NTSTATUS {:#x}", uint32(st));
        EXPECT_EQ(mode, tt.wantMode) << std::format("file mode = {:#x}; want {:#x}", mode, tt.wantMode);
    }
    root->Close();
}

TEST(GoOsRootWindows, RootOpenFileDeleteOnClose) { testRootOpenFileDeleteOnClose(); }

TEST(GoOsRootWindows, RootOpenFileFlagInvalid) {
    TempDir dir;
    auto [root, err] = os::OpenRoot(dir.path());
    ASSERT_FALSE(err) << err;
    // invalidFileFlag is the only value in the file flag range that is not
    // supported, as it is not defined in the Windows API.
    constexpr int invalidFileFlag = 0x00400000;
    auto [f, oerr] = root->OpenFile("test.txt", os::O_RDWR_ | os::O_CREATE_ | invalidFileFlag, 0666);
    EXPECT_TRUE(errors::Is(oerr, os::ErrInvalid)) << "expected os.ErrInvalid, got " << oerr;
    if (f) f->Close();
    root->Close();
}

#endif  // defined(_WIN32)
