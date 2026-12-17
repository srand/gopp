// Ported from Go 1.27.3's os/os_windows_test.go, path_windows_test.go and
// timeout_windows_test.go: the os package's tests of Windows' own
// behavior, with Go's test names. Left out: the tests that start a
// child (TestStdinOverlappedPipe, TestRootDirAsTemp, TestStartProcessAttr,
// TestNewFileStdinBlocked), those that need junctions, network shares,
// WSL, OneDrive, App Exec links or a pagefile (TestDirectoryJunction,
// TestNetworkSymbolicLink, TestStatLxSymLink, TestOneDrive,
// TestAppExecLinkStat, TestStatPagefile, TestReadlink's junction cases),
// those that replace os's internals (TestReadStdin, TestReadDirNoFileID's
// hook, TestAddExtendedPrefix), TestCmdArgs (it builds a program),
// TestOpenRootSlash (os.Root isn't ported to Windows yet), the allocation
// counts, and TestFileAssociatedWithExternalIOCP and
// TestFileKeepsCompletionNotificationModes (they need the Windows API's
// completion ports of the test's own).
#if defined(_WIN32)

#include "go_os_test_util.hpp"

#include <gopp/path/filepath.hpp>

#include "runtime/windows.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace os_test;
using namespace std::string_view_literals;

namespace {

std::string fjoin(std::string_view a, std::string_view b) { return str(filepath::Join(a, b)); }

// Go's newFileOverlapped: name opened for reading and writing, created if
// needed, for overlapped I/O if overlapped.
ptr<File> newFileOverlapped(const std::string& name, bool overlapped) {
    int flags = os::O_RDWR_ | os::O_CREATE_;
    if (overlapped) flags |= syscall::FILE_FLAG_OVERLAPPED_;
    auto [f, err] = os::OpenFile(name, flags, 0666);
    EXPECT_FALSE(err) << err;
    return f;
}

std::atomic<uint64_t> pipeCounter{0};

std::string pipeName() {
    return "\\\\.\\pipe\\go-os-test-" + std::to_string(os::Getpid()) + "-" + std::to_string(++pipeCounter);
}

// Go's newPipe: the server end of a new named pipe, as a File.
ptr<File> newPipe(const std::string& name, DWORD bufSize, bool message, bool overlapped) {
    auto [wname, err] = syscall::UTF16FromString(name);
    EXPECT_FALSE(err);
    DWORD flags = PIPE_ACCESS_DUPLEX;
    if (overlapped) flags |= FILE_FLAG_OVERLAPPED;
    DWORD typ = message ? PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE : PIPE_TYPE_BYTE | PIPE_READMODE_BYTE;
    HANDLE h = ::CreateNamedPipeW(reinterpret_cast<LPCWSTR>(wname.data()), flags, typ, 1, bufSize, bufSize, 0, nullptr);
    EXPECT_NE(h, INVALID_HANDLE_VALUE) << "CreateNamedPipe: " << ::GetLastError();
    return os::NewFile(reinterpret_cast<uintptr>(h), string(name));
}

ptr<File> newBytePipe(const std::string& name, bool overlapped) { return newPipe(name, 4096, false, overlapped); }
ptr<File> newMessagePipe(const std::string& name, bool overlapped) { return newPipe(name, 4096, true, overlapped); }

// Go's testReadWrite: fdw's writes, one at a time, read back from fdr.
void testReadWrite(File& fdr, File& fdw) {
    auto write = make_chan<std::string>(1);
    auto read = make_chan<bool>(1);
    sync::WaitGroup wg;
    wg.Go([&] {
        for (;;) {
            auto [s, ok] = write.recv2();
            if (!ok) return;
            auto [n, err] = fdw.Write(b(s));
            read.send(true);
            EXPECT_FALSE(err) << err;
            EXPECT_EQ(n, isize(s.size()));
        }
    });
    for (int i = 0; i < 10; i++) {
        std::string s = std::to_string(i);
        write.send(s);
        read.recv();
        std::string buf(s.size(), '\0');
        auto [n, err] = io::ReadFull(fdr, std::span<byte>(reinterpret_cast<byte*>(buf.data()), buf.size()));
        ASSERT_FALSE(err) << "read failed: " << err;
        EXPECT_EQ(buf, s);
    }
    write.close();
    wg.Wait();
}

// Go's testPreadPwrite.
void testPreadPwrite(File& fdr, File& fdw) {
    for (int i = 0; i < 10; i++) {
        int64 off = i % 3;  // exercise some back and forth
        std::string s = std::to_string(i);
        auto [n, err] = fdw.WriteAt(b(s), off);
        ASSERT_FALSE(err) << err;
        EXPECT_EQ(n, isize(s.size()));
        std::string buf(s.size(), '\0');
        auto [m, rerr] = fdr.ReadAt(std::span<byte>(reinterpret_cast<byte*>(buf.data()), buf.size()), off);
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_EQ(m, isize(s.size()));
        EXPECT_EQ(buf, s);
    }
}

// Go's testFileReadEOF.
void testFileReadEOF(File& f) {
    auto [end, err] = f.Seek(0, io::SeekEnd);
    ASSERT_FALSE(err) << err;
    byte buf[1];
    auto [n, rerr] = f.Read(buf);
    EXPECT_TRUE(!rerr || rerr == io::EOF_) << "expected EOF, got " << rerr;
    EXPECT_EQ(n, 0);
    auto [m, aerr] = f.ReadAt(buf, end);
    EXPECT_TRUE(!aerr || aerr == io::EOF_) << "expected EOF, got " << aerr;
    EXPECT_EQ(m, 0);
}

}  // namespace

TEST(GoOsWindows, SameWindowsFile) {
    InTempDir tmp;
    touch("a");
    auto [ia1, err] = os::Stat("a");
    ASSERT_FALSE(err) << err;
    auto [path, aerr] = filepath::Abs("a");
    ASSERT_FALSE(aerr) << aerr;
    auto [ia2, err2] = os::Stat(str(path));
    ASSERT_FALSE(err2) << err2;
    EXPECT_TRUE(os::SameFile(ia1, ia2)) << "files should be same";
    std::string p = str(filepath::VolumeName(str(path))) + str(filepath::Base(str(path)));
    auto [ia3, err3] = os::Stat(p);
    ASSERT_FALSE(err3) << err3;
    EXPECT_TRUE(os::SameFile(ia1, ia3)) << "files should be same";
}

TEST(GoOsWindows, ShareNotExistError) {
    auto [_, err] = os::Stat("\\\\no_such_server\\no_such_share\\no_such_file");
    ASSERT_TRUE(err) << "stat of non-existent file succeeded";
    EXPECT_TRUE(os::IsNotExist(err)) << err;
}

TEST(GoOsWindows, BadNetPathError) {
    EXPECT_TRUE(os::IsNotExist(syscall::errnoError(53))) << "os.IsNotExist(syscall.Errno(53)) is false";
}

TEST(GoOsWindows, StatDir) {
    InTempDir tmp;
    auto [f, err] = os::Open(".");
    ASSERT_FALSE(err) << err;
    auto [fi, serr] = f->Stat();
    ASSERT_FALSE(serr) << serr;
    ASSERT_FALSE(os::Chdir(".."));
    auto [fi2, serr2] = f->Stat();
    ASSERT_FALSE(serr2) << serr2;
    EXPECT_TRUE(os::SameFile(fi, fi2)) << "race condition occurred";
    f->Close();
}

TEST(GoOsWindows, OpenVolumeName) {
    InTempDir tmp;
    std::vector<std::string> want = {"file1", "file2", "file3", "gopher.txt"};
    for (const auto& name : want) ASSERT_FALSE(os::WriteFile(fjoin(tmp.dir.path(), name), ""sv, 0777));
    auto [f, err] = os::Open(str(filepath::VolumeName(tmp.dir.path())));
    ASSERT_FALSE(err) << err;
    auto [have0, rerr] = f->Readdirnames(-1);
    ASSERT_FALSE(rerr) << rerr;
    std::vector<std::string> have;
    for (const auto& h : have0) have.push_back(str(h));
    std::sort(have.begin(), have.end());
    EXPECT_EQ(have, want);
    f->Close();
}

TEST(GoOsWindows, DeleteReadOnly) {
    TempDir tmp;
    std::string p = fjoin(tmp.path(), "a");
    // This sets FILE_ATTRIBUTE_READONLY.
    auto [f, err] = os::OpenFile(p, os::O_CREATE_, 0400);
    ASSERT_FALSE(err) << err;
    f->Close();
    ASSERT_FALSE(os::Chmod(p, 0400));
    EXPECT_FALSE(os::Remove(p));
}

TEST(GoOsWindows, WindowsDevNullFile) {
    auto [f1, err] = os::Open("NUL");
    ASSERT_FALSE(err) << err;
    auto [fi1, err1] = f1->Stat();
    ASSERT_FALSE(err1) << err1;
    auto [f2, err2] = os::Open("nul");
    ASSERT_FALSE(err2) << err2;
    auto [fi2, err3] = f2->Stat();
    ASSERT_FALSE(err3) << err3;
    EXPECT_TRUE(os::SameFile(fi1, fi2)) << R"("NUL" and "nul" are not the same file)";
    f1->Close();
    f2->Close();
}

TEST(GoOsWindows, FileStatNUL) {
    auto [f, err] = os::Open("NUL");
    ASSERT_FALSE(err) << err;
    auto [fi, serr] = f->Stat();
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(fi->Mode(), os::ModeDevice | os::ModeCharDevice | FileMode(0666));
    f->Close();
}

TEST(GoOsWindows, StatNUL) {
    auto [fi, err] = os::Stat("NUL");
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(fi->Mode(), os::ModeDevice | os::ModeCharDevice | FileMode(0666));
}

TEST(GoOsWindows, SymlinkCreation) {
    TempDir temp;
    std::string dummyFile = fjoin(temp.path(), "file");
    ASSERT_FALSE(os::WriteFile(dummyFile, ""sv, 0644));
    std::string linkFile = fjoin(temp.path(), "link");
    if (error err = os::Symlink(dummyFile, linkFile)) {
        if (errors::Is(err, syscall::ERROR_PRIVILEGE_NOT_HELD_)) GTEST_SKIP() << "no symlink support: " << err;
        FAIL() << err;
    }
    auto [fi, lerr] = os::Lstat(linkFile);
    ASSERT_FALSE(lerr) << lerr;
    EXPECT_TRUE(fi->Mode() & os::ModeSymlink) << fi->Mode();
    auto [target, rerr] = os::Readlink(linkFile);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(str(target), dummyFile);
    auto [fi2, serr] = os::Stat(linkFile);
    ASSERT_FALSE(serr) << serr;
    EXPECT_FALSE(fi2->Mode() & os::ModeSymlink);
}

TEST(GoOsWindows, StatOfInvalidName) {
    auto [_, err] = os::Stat("*.go");
    EXPECT_TRUE(err) << R"(os.Stat("*.go") unexpectedly succeeded)";
}

TEST(GoOsWindows, IllformedUTF16FileName) {
    if (isWine()) GTEST_SKIP() << "wine can't name a file with unpaired surrogates (its names are UTF-8)";
    TempDir tmp;
    std::string dir = tmp.path();
    if (!dir.ends_with('\\')) dir += '\\';

    // This UTF-16 file name is ill-formed as it contains low surrogates
    // that are not preceded by high surrogates ([1:5]).
    const std::vector<uint16> namew = {0x2e, 0xdc6d, 0xdc73, 0xdc79, 0xdc73, 0x30, 0x30, 0x30, 0x31, 0};

    // Create a file whose name contains unpaired surrogates, with
    // CreateFileW, as a program that isn't Go would.
    auto [dirw, uerr] = syscall::UTF16FromString(dir);
    ASSERT_FALSE(uerr) << uerr;
    std::vector<uint16> pathw(dirw.begin(), dirw.end() - 1);
    pathw.insert(pathw.end(), namew.begin(), namew.end());
    HANDLE fd = ::CreateFileW(reinterpret_cast<const wchar_t*>(pathw.data()), GENERIC_ALL, 0, nullptr, CREATE_NEW, 0,
                              nullptr);
    ASSERT_NE(fd, INVALID_HANDLE_VALUE) << syscall::errnoError(static_cast<int>(::GetLastError()));
    ::CloseHandle(fd);

    std::string name = str(syscall::UTF16ToString(namew));
    std::string path = str(filepath::Join(dir, name));
    // Verify that os.Lstat can query the file.
    auto [fi, err] = os::Lstat(path);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(fi->Name()), name);
    // Verify that File.Readdirnames lists the file.
    auto [f, oerr] = os::Open(dir);
    ASSERT_FALSE(oerr) << oerr;
    auto [files, rerr] = f->Readdirnames(0);
    f->Close();
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_TRUE(std::ranges::any_of(files, [&](const string& n) { return str(n) == name; })) << "file not listed";
    // Verify that os.RemoveAll can remove the directory and that it
    // doesn't hang.
    EXPECT_FALSE(os::RemoveAll(dir));
}

TEST(GoOsWindows, NewFileInvalid) {
    EXPECT_EQ(os::NewFile(syscall::InvalidHandle, "invalid"), nullptr);
}

TEST(GoOsWindows, ReadDirPipe) {
    std::string dir = R"(\\.\pipe\)";
    auto [fi, err] = os::Stat(dir);
    if (err || !fi->IsDir()) GTEST_SKIP() << dir << " is not a directory";
    auto [_, rerr] = os::ReadDir(dir);
    EXPECT_FALSE(rerr) << "ReadDir(" << dir << "): " << rerr;
}

TEST(GoOsWindows, ReadDirSameFile) {
    // TestReadDirNoFileID, with the entries the file system gives.
    TempDir dir;
    if (!volumeHasFileIds(dir.path())) GTEST_SKIP() << "the volume has no object ids (wine's)";
    std::string pathA = fjoin(dir.path(), "a"), pathB = fjoin(dir.path(), "b");
    ASSERT_FALSE(os::WriteFile(pathA, ""sv, 0666));
    ASSERT_FALSE(os::WriteFile(pathB, ""sv, 0666));
    auto [files, err] = os::ReadDir(dir.path());
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(files.size(), 2u);
    auto [f1, e1] = files[0]->Info();
    auto [f2, e2] = files[1]->Info();
    ASSERT_FALSE(e1);
    ASSERT_FALSE(e2);
    EXPECT_TRUE(os::SameFile(f1, f1));
    EXPECT_TRUE(os::SameFile(f2, f2));
    EXPECT_FALSE(os::SameFile(f1, f2));
    auto [f1s, s1] = os::Stat(pathA);
    auto [f2s, s2] = os::Stat(pathB);
    ASSERT_FALSE(s1);
    ASSERT_FALSE(s2);
    EXPECT_TRUE(os::SameFile(f1, f1s));
    EXPECT_TRUE(os::SameFile(f2, f2s));
}

TEST(GoOsWindows, ReadWriteFileOverlapped) {
    TempDir dir;
    std::string name = fjoin(dir.path(), "test.txt");
    auto [f, err] = os::OpenFile(name, os::O_RDWR_ | os::O_CREATE_ | syscall::FILE_FLAG_OVERLAPPED_, 0666);
    ASSERT_FALSE(err) << err;
    auto [n, werr] = f->Write(b("test"));
    ASSERT_FALSE(werr) << werr;
    EXPECT_EQ(n, 4);
    ASSERT_FALSE(f->Seek(0, io::SeekStart).second);
    EXPECT_EQ(readAll(*f), "test");
    f->Close();
}

TEST(GoOsWindows, File) {
    struct Test {
        const char* name;
        bool overlappedRead, overlappedWrite;
    };
    for (auto tt : {Test{"overlapped", true, true}, Test{"overlapped-read", true, false},
                    Test{"overlapped-write", false, true}, Test{"sync", false, false}}) {
        SCOPED_TRACE(tt.name);
        TempDir dir;
        std::string name = fjoin(dir.path(), "foo");
        ptr<File> rh = newFileOverlapped(name, tt.overlappedRead);
        ptr<File> wh = newFileOverlapped(name, tt.overlappedWrite);
        ASSERT_TRUE(rh && wh);
        testReadWrite(*rh, *wh);
        testPreadPwrite(*rh, *wh);
        testFileReadEOF(*rh);
        rh->Close();
        wh->Close();
    }
}

TEST(GoOsWindows, FileOverlappedSeek) {
    TempDir dir;
    ptr<File> f = newFileOverlapped(fjoin(dir.path(), "foo"), true);
    ASSERT_TRUE(f);
    ASSERT_FALSE(f->Write(b("foo")).second);
    // The file pointer is at the expected offset.
    auto [n, err] = f->Seek(0, io::SeekCurrent);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 3);
    ASSERT_FALSE(f->Seek(0, io::SeekStart).second);
    byte buf[1];
    ASSERT_FALSE(f->Read(buf).second);
    EXPECT_EQ(char(buf[0]), 'f');
    std::tie(n, err) = f->Seek(0, io::SeekCurrent);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 1);
    std::tie(n, err) = f->Seek(1, io::SeekStart);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 1);
    std::tie(n, err) = f->Seek(-1, io::SeekEnd);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 2);
    std::tie(n, err) = f->Seek(-1, io::SeekStart);
    EXPECT_TRUE(errors::Is(err, syscall::errnoError(ERROR_NEGATIVE_SEEK))) << "expected ERROR_NEGATIVE_SEEK, got " << err;
    std::tie(n, err) = f->Seek(0, -1);
    EXPECT_TRUE(errors::Is(err, syscall::errnoError(ERROR_INVALID_PARAMETER)))
        << "expected ERROR_INVALID_PARAMETER, got " << err;
    f->Close();
}

TEST(GoOsWindows, Pipe) {
    auto [r, w, err] = os::Pipe();
    ASSERT_FALSE(err) << err;
    testReadWrite(*r, *w);
    EXPECT_FALSE(r->Close());
    EXPECT_FALSE(w->Close());
}

TEST(GoOsWindows, NamedPipe) {
    struct Test {
        const char* name;
        bool overlappedRead, overlappedWrite;
    };
    for (auto tt : {Test{"overlapped", true, true}, Test{"overlapped-write", false, true},
                    Test{"overlapped-read", true, false}, Test{"sync", false, false}}) {
        SCOPED_TRACE(tt.name);
        std::string name = pipeName();
        ptr<File> pipe = newBytePipe(name, tt.overlappedWrite);
        ptr<File> file = newFileOverlapped(name, tt.overlappedRead);
        ASSERT_TRUE(pipe && file);
        testReadWrite(*pipe, *file);
        pipe->Close();
        file->Close();
    }
}

TEST(GoOsWindows, PipeMessageReadEOF) {
    std::string name = pipeName();
    ptr<File> pipe = newMessagePipe(name, true);
    ptr<File> file = newFileOverlapped(name, true);
    ASSERT_TRUE(pipe && file);
    EXPECT_FALSE(pipe->Write({}).second);
    byte buf[10];
    auto [n, err] = file->Read(buf);
    EXPECT_EQ(err, io::EOF_) << "expected EOF, got " << err;
    EXPECT_EQ(n, 0);
    pipe->Close();
    file->Close();
}

TEST(GoOsWindows, PipeClosedEOF) {
    std::string name = pipeName();
    ptr<File> pipe = newBytePipe(name, true);
    ptr<File> file = newFileOverlapped(name, true);
    ASSERT_TRUE(pipe && file);
    pipe->Close();
    byte buf[10];
    auto [n, err] = file->Read(buf);
    EXPECT_EQ(err, io::EOF_) << "expected EOF, got " << err;
    EXPECT_EQ(n, 0);
    file->Close();
}

TEST(GoOsWindows, PipeReadTimeout) {
    std::string name = pipeName();
    ptr<File> pipe = newBytePipe(name, true);
    ptr<File> file = newFileOverlapped(name, true);
    ASSERT_TRUE(pipe && file);
    ASSERT_FALSE(file->SetReadDeadline(time::Now().Add(time::Millisecond)));
    byte buf[10];
    auto [_, err] = file->Read(buf);
    EXPECT_TRUE(errors::Is(err, os::ErrDeadlineExceeded)) << "expected deadline exceeded, got " << err;
    pipe->Close();
    file->Close();
}

TEST(GoOsWindows, PipeCanceled) {
    std::string name = pipeName();
    ptr<File> pipe = newBytePipe(name, true);
    ptr<File> file = newFileOverlapped(name, true);
    ASSERT_TRUE(pipe && file);
    auto ch = make_chan<bool>(1);
    sync::WaitGroup wg;
    wg.Go([&] {
        for (;;) {
            bool stop = false;
            if (ch.tryRecv(stop)) return;
            auto [sc, err] = file->SyscallConn();
            if (err) {
                ADD_FAILURE() << err;
                return;
            }
            if (error cerr = sc->Control([](uintptr fd) { ::CancelIoEx(reinterpret_cast<HANDLE>(fd), nullptr); })) {
                ADD_FAILURE() << cerr;
                return;
            }
            time::Sleep(100 * time::Millisecond);
        }
    });
    byte tmp[1];
    // Read blocks until the cancel is complete.
    auto [_, err] = file->Read(tmp);
    ch.send(true);
    wg.Wait();
    EXPECT_TRUE(errors::Is(err, syscall::ERROR_OPERATION_ABORTED_)) << "expected ERROR_OPERATION_ABORTED, got " << err;
    pipe->Close();
    file->Close();
}

TEST(GoOsWindows, SplitPath) {
    struct Test {
        std::string path, wantDir, wantBase;
    };
    const std::vector<Test> tests = {
        {R"(a)", R"(.)", R"(a)"},          {R"(a\)", R"(.)", R"(a)"},
        {R"(a\\)", R"(.)", R"(a)"},        {R"(a\b)", R"(a)", R"(b)"},
        {R"(a\\b)", R"(a)", R"(b)"},       {R"(a\b\)", R"(a)", R"(b)"},
        {R"(a\b\c)", R"(a\b)", R"(c)"},    {R"(\a)", R"(\)", R"(a)"},
        {R"(\a\)", R"(\)", R"(a)"},        {R"(\a\b)", R"(\a)", R"(b)"},
        {R"(\a\b\)", R"(\a)", R"(b)"},     {R"(\a\b\c)", R"(\a\b)", R"(c)"},
        {R"(\\a)", R"(\\a)", R"(.)"},      {R"(\\a\)", R"(\\a\)", R"(.)"},
        {R"(\\\a)", R"(\\\a)", R"(.)"},    {R"(\\\a\)", R"(\\\a)", R"(.)"},
        {R"(\\a\b\c)", R"(\\a\b)", R"(c)"}, {R"(c:)", R"(c:)", R"(.)"},
        {R"(c:\)", R"(c:\)", R"(.)"},      {R"(c:\a)", R"(c:\)", R"(a)"},
        {R"(c:a)", R"(c:)", R"(a)"},       {R"(c:a\b\)", R"(c:a)", R"(b)"},
        {R"(c:base)", R"(c:)", R"(base)"}, {R"(a/b/c)", R"(a/b)", R"(c)"},
        {R"(a/b/c/)", R"(a/b)", R"(c)"},   {R"(\\?\c:\a)", R"(\\?\c:\)", R"(a)"},
    };
    for (const auto& tt : tests) {
        auto [dir, base] = os::detail::splitPath(tt.path);
        EXPECT_EQ(dir, tt.wantDir) << "splitPath(" << tt.path << ")";
        EXPECT_EQ(base, tt.wantBase) << "splitPath(" << tt.path << ")";
    }
}

TEST(GoOsWindows, OpenFileDeleteOnClose) {
    TempDir dir;
    std::string name = fjoin(dir.path(), "test.txt");
    auto [f, err] = os::OpenFile(name, os::O_RDWR_ | os::O_CREATE_ | FILE_FLAG_DELETE_ON_CLOSE, 0666);
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(f->Close());
    auto [_, serr] = os::Stat(name);
    EXPECT_TRUE(errors::Is(serr, os::ErrNotExist)) << "expected file to be deleted, got " << serr;
}

TEST(GoOsWindows, OpenFileFlagInvalid) {
    // The only value in the file flag range that isn't defined in the
    // Windows API.
    constexpr int invalidFileFlag = 0x00400000;
    TempDir dir;
    auto [f, err] = os::OpenFile(fjoin(dir.path(), "test.txt"), os::O_RDWR_ | os::O_CREATE_ | invalidFileFlag, 0666);
    EXPECT_TRUE(errors::Is(err, os::ErrInvalid)) << "expected os.ErrInvalid, got " << err;
    if (f) f->Close();
}

TEST(GoOsWindows, OpenFileTruncateNamedPipe) {
    std::string name = pipeName();
    ptr<File> pipe = newBytePipe(name, false);
    ASSERT_TRUE(pipe);
    auto [f, err] = os::OpenFile(name, os::O_TRUNC_ | os::O_RDWR_ | os::O_CREATE_, 0666);
    ASSERT_FALSE(err) << err;
    f->Close();
    pipe->Close();
}

// path_windows_test.go

TEST(GoOsWindows, MkdirAllLongPath) {
    TempDir tmpDir;
    std::string path = tmpDir.path();
    for (int i = 0; i < 100; i++) path += "\\another-path-component";
    ASSERT_FALSE(os::MkdirAll(path, 0777)) << "MkdirAll(\"" << path << "\") failed";
    EXPECT_FALSE(os::RemoveAll(tmpDir.path() + "\\another-path-component"));
}

TEST(GoOsWindows, MkdirAllExtendedLength) {
    TempDir tmpDir;
    std::string path = "\\\\?\\" + tmpDir.path() + "\\dir\\";
    ASSERT_FALSE(os::MkdirAll(path, 0777)) << "MkdirAll(" << path << ")";
    path = "\\\\?\\c:\\foo\\bar\\..\\..\\..\\";
    EXPECT_TRUE(os::MkdirAll(path, 0777)) << "MkdirAll(" << path << ") should have failed";
}

TEST(GoOsWindows, MkdirAllVolumeNameAtRoot) {
    // Issue 72252: MkdirAll of the volume's root.
    auto [vol, err] = os::Getwd();
    ASSERT_FALSE(err);
    std::string root = str(filepath::VolumeName(str(vol))) + "\\";
    EXPECT_FALSE(os::MkdirAll(root, 0777)) << "MkdirAll(" << root << ")";
}

TEST(GoOsWindows, RemoveAllLongPathRelative) {
    // Test that RemoveAll doesn't hang with long relative paths. See
    // go.dev/issue/36375.
    InTempDir tmp;
    ASSERT_FALSE(os::MkdirAll(std::string(250, 'a') + "\\" + std::string(250, 'b'), 0777));
    EXPECT_FALSE(os::RemoveAll(std::string(250, 'a')));
}

namespace {

void testLongPathAbs(const std::string& target) {
    ASSERT_FALSE(os::MkdirAll(target, 0777));
    // Test that Walk doesn't fail with long paths. See go.dev/issue/21782.
    filepath::Walk(target, [](std::string_view, const ptr<fs::FileInfo>&, error err) -> error {
        EXPECT_FALSE(err) << err;
        return err;
    });
    // Test that RemoveAll doesn't hang with long paths. See
    // go.dev/issue/36375.
    EXPECT_FALSE(os::RemoveAll(target));
}

std::string repeat(std::string_view s, int n) {
    std::string r;
    for (int i = 0; i < n; i++) r += s;
    return r;
}

}  // namespace

TEST(GoOsWindows, LongPathAbs) {
    TempDir tmp;
    testLongPathAbs(tmp.path() + "\\" + repeat("a\\", 300));
}

TEST(GoOsWindows, LongPathRel) {
    TempDir tmp;
    Chdir cd(tmp.path());
    testLongPathAbs(repeat("b\\", 300));
}

#endif  // _WIN32
