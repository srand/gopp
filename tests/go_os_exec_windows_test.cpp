// Ported from Go 1.27.3's Windows process tests: os/exec's
// exec_windows_test.go and lp_windows_test.go, and os's exec_test.go,
// exec_windows_test.go, os_windows_test.go (TestStartProcessAttr) and the
// process tests of os_test.go, with Go's test names; and go++'s own tests
// of Windows' processes (command-line quoting, ProcessState, many waits).
//
// The tests run no external program (cmd.exe, the go tool): where Go's run
// cmd.exe or the go tool, these run the test program as a helper command
// (go_helper.hpp). Left out: TestLookPathWindows's check of each case
// against cmd.exe (Go skips it in short mode), and
// TestRemoveAllWithExecutedProcess (Go skips it in short mode; it copies
// the test program 100 times). Programs that TestLookPathWindows and
// TestCommand install are stubs, but for the one a test runs, a
// copy of the test program (Go copies it for all of them); .bat files
// print their own path, as in Go.
#if defined(_WIN32)

#include "go_helper.hpp"
#include "go_os_test_util.hpp"
#include "os/exec/internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/path/filepath.hpp>

#include <cstdlib>
#include <format>
#include <optional>

using namespace os_test;
namespace exec = gopp::os::exec;
using go_helper::helperCommand;

namespace {

const bool helpersRegistered = [] {
    using go_helper::registerHelper;
    // Go's printpath: the path of this program.
    registerHelper("printpath", [](const std::vector<std::string>&) {
        auto [exe, err] = os::Executable();
        fmt::Println("{}", exe);
    });
    // Go's pipehandle: writes args[1] to the handle args[0] (hexadecimal).
    registerHelper("pipehandle", [](const std::vector<std::string>& args) {
        uintptr h = std::strtoull(args.at(0).c_str(), nullptr, 16);
        auto pipe = os::NewFile(h, "");
        if (auto [_, err] = fmt::Print(*pipe, "{}", args.at(1)); err) {
            fmt::Print(os::Stderr, "writing to pipe failed: {}\n", err);
            os::Exit(1);
        }
        pipe->Close();
    });
    // Go's TestMain with GO_OS_TEST_DRAIN_STDIN.
    registerHelper("drainstdin", [](const std::vector<std::string>&) {
        os::Stdout.Close();
        io::Copy(io::Discard(), os::Stdin);
        os::Exit(0);
    });
    // Exits with the unsigned exit code args[0].
    registerHelper("exitu", [](const std::vector<std::string>& args) {
        os::Exit(static_cast<int>(std::strtoul(args.at(0).c_str(), nullptr, 10)));
    });
    registerHelper("getppid", [](const std::vector<std::string>&) { fmt::Print("{}", os::Getppid()); });
    registerHelper("sleepminute", [](const std::vector<std::string>&) { time::Sleep(time::Minute); });
    // The arguments, one per line, quoted.
    registerHelper("args", [](const std::vector<std::string>& args) {
        for (auto& a : args) fmt::Println("{}", strconv::Quote(a));
    });
    return true;
}();

std::string trimSpace(const slice<byte>& b) { return str(strings::TrimSpace(String(b))); }

// The path of name relative to root, if it's absolute.
std::string relTo(const std::string& root, const std::string& got) {
    if (!filepath::IsAbs(got)) return got;
    auto [r, err] = filepath::Rel(root, got);
    EXPECT_FALSE(err) << err;
    return str(r);
}

// Go's makePATH.
std::string makePATH(const std::string& root, const std::vector<std::string>& dirs) {
    std::string path;
    for (std::size_t i = 0; i < dirs.size(); i++) {
        const std::string& d = dirs[i];
        if (i) path += os::PathListSeparator;
        if (d.empty()) continue;
        if (d == "." || (d.size() >= 2 && d[0] == '.' && os::IsPathSeparator(d[1]))) path += str(filepath::Clean(d));
        else path += str(filepath::Join(root, d));
    }
    return path;
}

// Go's installExe: a copy of the test program at dstPath. (Not a hard
// link: Windows doesn't remove a link to a running program's image, and
// LookPath's SameFile check would take two links for one program.)
void installExe(const std::string& dstPath) {
    std::string exe = str(go_helper::executable());
    auto [src, err] = os::Open(exe);
    ASSERT_FALSE(err) << err;
    auto [dst, derr] = os::OpenFile(dstPath, os::O_CREATE_ | os::O_EXCL_ | os::O_WRONLY_, 0777);
    ASSERT_FALSE(derr) << derr;
    auto [_, cerr] = io::Copy(*dst, *src);
    ASSERT_FALSE(cerr) << cerr;
    ASSERT_FALSE(dst->Close());
    src->Close();
}

// A file that LookPath finds but no test runs: the test program is large
// (its debug information), and copying it for every file would take long.
void installDummy(const std::string& dstPath) {
    ASSERT_FALSE(os::WriteFile(dstPath, std::string_view("MZ"), 0777));
}

// Go's installBat: a batch file that prints its own path.
void installBat(const std::string& dstPath) {
    auto [dst, err] = os::OpenFile(dstPath, os::O_CREATE_ | os::O_EXCL_ | os::O_WRONLY_, 0777);
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(fmt::Print(*dst, "@echo {}\r\n", dstPath).second);
    ASSERT_FALSE(dst->Close());
}

// Go's installProgs; of the programs, only run is a copy of the test
// program (Go copies it for all of them).
void installProgs(const std::string& root, const std::vector<std::string>& files, const std::string& run = "") {
    for (const std::string& f : files) {
        std::string dstPath = str(filepath::Join(root, f));
        ASSERT_FALSE(os::MkdirAll(str(filepath::Dir(dstPath)), 0755));
        if (os::IsPathSeparator(f.back())) continue;  // directory and PATH entry only
        if (strings::EqualFold(filepath::Ext(f).view(), ".bat")) installBat(dstPath);
        else if (f == run) installExe(dstPath);
        else installDummy(dstPath);
    }
}

struct lookPathTest {
    std::string name{};
    std::string PATHEXT{};  // empty to use default
    std::vector<std::string> files{};
    std::optional<std::vector<std::string>> PATH{};  // if none, all parent directories of files
    std::string searchFor{};
    std::string want{};
    error wantErr{};
};

const std::vector<lookPathTest>& lookPathTests() {
    static const std::vector<lookPathTest> tests = {
        {.name = "first match", .files = {R"(p1\a.exe)", R"(p2\a.exe)", R"(p2\a)"}, .searchFor = "a", .want = R"(p1\a.exe)"},
        {.name = "dirs with extensions", .files = {R"(p1.dir\a)", R"(p2.dir\a.exe)"}, .searchFor = "a", .want = R"(p2.dir\a.exe)"},
        {.name = "first with extension", .files = {R"(p1\a.exe)", R"(p2\a.exe)"}, .searchFor = "a.exe", .want = R"(p1\a.exe)"},
        {.name = "specific name", .files = {R"(p1\a.exe)", R"(p2\b.exe)"}, .searchFor = "b", .want = R"(p2\b.exe)"},
        {.name = "no extension", .files = {R"(p1\b)", R"(p2\a)"}, .searchFor = "a", .wantErr = exec::ErrNotFound},
        {.name = "directory, no extension", .files = {R"(p1\a.exe)", R"(p2\a.exe)"}, .searchFor = R"(p2\a)", .want = R"(p2\a.exe)"},
        {.name = "no match", .files = {R"(p1\a.exe)", R"(p2\a.exe)"}, .searchFor = "b", .wantErr = exec::ErrNotFound},
        {.name = "no match with dir", .files = {R"(p1\b.exe)", R"(p2\a.exe)"}, .searchFor = R"(p2\b)", .wantErr = exec::ErrNotFound},
        {.name = "extensionless file in CWD ignored", .files = {"a", R"(p1\a.exe)", R"(p2\a.exe)"}, .searchFor = "a", .want = R"(p1\a.exe)"},
        {.name = "extensionless file in PATH ignored", .files = {R"(p1\a)", R"(p2\a.exe)"}, .searchFor = "a", .want = R"(p2\a.exe)"},
        {.name = "specific extension", .files = {R"(p1\a.exe)", R"(p2\a.bat)"}, .searchFor = "a.bat", .want = R"(p2\a.bat)"},
        {.name = "mismatched extension", .files = {R"(p1\a.exe)", R"(p2\a.exe)"}, .searchFor = "a.com", .wantErr = exec::ErrNotFound},
        {.name = "doubled extension", .files = {R"(p1\a.exe.exe)"}, .searchFor = "a.exe", .want = R"(p1\a.exe.exe)"},
        {.name = "extension not in PATHEXT", .PATHEXT = ".COM;.BAT", .files = {R"(p1\a.exe)", R"(p2\a.exe)"}, .searchFor = "a.exe", .want = R"(p1\a.exe)"},
        {.name = "first allowed by PATHEXT", .PATHEXT = ".COM;.EXE", .files = {R"(p1\a.bat)", R"(p2\a.exe)"}, .searchFor = "a", .want = R"(p2\a.exe)"},
        {.name = "first directory containing a PATHEXT match", .PATHEXT = ".COM;.EXE;.BAT", .files = {R"(p1\a.bat)", R"(p2\a.exe)"}, .searchFor = "a", .want = R"(p1\a.bat)"},
        {.name = "first PATHEXT entry", .PATHEXT = ".COM;.EXE;.BAT", .files = {R"(p1\a.bat)", R"(p1\a.exe)", R"(p2\a.bat)", R"(p2\a.exe)"}, .searchFor = "a", .want = R"(p1\a.exe)"},
        {.name = "ignore dir with PATHEXT extension", .files = {R"(a.exe\)"}, .searchFor = "a", .wantErr = exec::ErrNotFound},
        {.name = "ignore empty PATH entry", .files = {"a.bat", R"(p\a.bat)"}, .PATH = std::vector<std::string>{"p"}, .searchFor = "a", .want = R"(p\a.bat)"},
        {.name = "return ErrDot if found by a different absolute path", .files = {R"(p1\a.bat)", R"(p2\a.bat)"}, .PATH = std::vector<std::string>{R"(.\p1)", "p2"}, .searchFor = "a", .want = R"(p1\a.bat)", .wantErr = exec::ErrDot},
        {.name = "suppress ErrDot if also found in absolute path", .files = {R"(p1\a.bat)", R"(p2\a.bat)"}, .PATH = std::vector<std::string>{R"(.\p1)", "p1", "p2"}, .searchFor = "a", .want = R"(p1\a.bat)"},
    };
    return tests;
}

struct commandTest {
    std::string name{};
    std::vector<std::string> PATH{};
    std::vector<std::string> files{};
    std::string dir{};
    std::string arg0{};
    std::string want{};
    std::string wantPath{};  // the resolved c.Path, if different from want
    bool wantErrDot = false;
    error wantRunErr{};
};

const std::vector<commandTest>& commandTests() {
    static const std::vector<commandTest> tests = {
        // Commands with no slash, like `a.exe`.
        {.name = "current directory", .PATH = {"."}, .files = {"a.exe"}, .arg0 = "a.exe", .want = "a.exe", .wantErrDot = true},
        {.name = "with extra PATH", .PATH = {".", "p2", "p"}, .files = {"a.exe", R"(p\a.exe)", R"(p2\a.exe)"}, .arg0 = "a.exe", .want = "a.exe", .wantErrDot = true},
        {.name = "with extra PATH and no extension", .PATH = {".", "p2", "p"}, .files = {"a.exe", R"(p\a.exe)", R"(p2\a.exe)"}, .arg0 = "a", .want = "a.exe", .wantErrDot = true},
        // Commands with a slash, like `.\a.exe`.
        {.name = "with dir", .PATH = {"."}, .files = {R"(p\a.exe)"}, .arg0 = R"(p\a.exe)", .want = R"(p\a.exe)"},
        {.name = "with explicit dot", .PATH = {"."}, .files = {R"(p\a.exe)"}, .arg0 = R"(.\p\a.exe)", .want = R"(p\a.exe)"},
        {.name = "with irrelevant PATH", .PATH = {".", "p2"}, .files = {R"(p\a.exe)", R"(p2\a.exe)"}, .arg0 = R"(p\a.exe)", .want = R"(p\a.exe)"},
        {.name = "with slash and no extension", .PATH = {".", "p2"}, .files = {R"(p\a.exe)", R"(p2\a.exe)"}, .arg0 = R"(p\a)", .want = R"(p\a.exe)"},
        // Commands like `a.exe` with c.Dir set.
        {.name = "not found before Dir", .PATH = {"."}, .files = {R"(p\a.exe)"}, .dir = "p", .arg0 = "a.exe", .want = R"(p\a.exe)", .wantRunErr = exec::ErrNotFound},
        {.name = "resolved before Dir", .PATH = {"."}, .files = {"a.exe", R"(p\not_important_file)"}, .dir = "p", .arg0 = "a.exe", .want = "a.exe", .wantErrDot = true, .wantRunErr = fs::ErrNotExist},
        {.name = "relative to Dir", .PATH = {"."}, .files = {"a.exe", R"(p\a.exe)"}, .dir = "p", .arg0 = "a.exe", .want = R"(p\a.exe)", .wantErrDot = true},
        {.name = "relative to Dir with extra PATH", .PATH = {".", "p2", "p"}, .files = {"a.exe", R"(p\a.exe)", R"(p2\a.exe)"}, .dir = "p", .arg0 = "a.exe", .want = R"(p\a.exe)", .wantErrDot = true},
        {.name = "relative to Dir with extra PATH and no extension", .PATH = {".", "p2", "p"}, .files = {"a.exe", R"(p\a.exe)", R"(p2\a.exe)"}, .dir = "p", .arg0 = "a", .want = R"(p\a.exe)", .wantErrDot = true},
        {.name = "from PATH with no match in Dir", .PATH = {".", "p2", "p"}, .files = {R"(p\a.exe)", R"(p2\a.exe)"}, .dir = "p", .arg0 = "a.exe", .want = R"(p2\a.exe)"},
        // Commands like `.\a.exe` with c.Dir set.
        {.name = "relative to Dir with explicit dot", .PATH = {"."}, .files = {R"(p\a.exe)"}, .dir = "p", .arg0 = R"(.\a.exe)", .want = R"(p\a.exe)"},
        {.name = "relative to Dir with dot and extra PATH", .PATH = {".", "p2"}, .files = {R"(p\a.exe)", R"(p2\a.exe)"}, .dir = "p", .arg0 = R"(.\a.exe)", .want = R"(p\a.exe)"},
        {.name = "relative to Dir with dot and extra PATH and no extension", .PATH = {".", "p2"}, .files = {R"(p\a.exe)", R"(p2\a.exe)"}, .dir = "p", .arg0 = R"(.\a)", .want = R"(p\a.exe)"},
        {.name = "relative to Dir with different extension", .PATH = {"."}, .files = {"a.exe", R"(p\a.bat)"}, .dir = "p", .arg0 = R"(.\a)", .want = R"(p\a.bat)"},
    };
    return tests;
}

}  // namespace

// ---------------------------------------------------------------------------
// os/exec: lp_windows_test.go

TEST(GoOsExecWindows, LookPathWindows) {
    for (const lookPathTest& tt : lookPathTests()) {
        SCOPED_TRACE(tt.name);
        TempDir root;
        installProgs(root.path(), tt.files);
        std::optional<Setenv> pathext;
        if (!tt.PATHEXT.empty()) pathext.emplace("PATHEXT", tt.PATHEXT);
        std::string pathVar;
        if (!tt.PATH) {
            std::vector<std::string> paths;
            for (const std::string& f : tt.files) {
                std::string dir = str(filepath::Join(root.path(), str(filepath::Dir(f))));
                if (std::find(paths.begin(), paths.end(), dir) == paths.end()) paths.push_back(dir);
            }
            for (std::size_t i = 0; i < paths.size(); i++) pathVar += (i ? ";" : "") + paths[i];
        } else {
            pathVar = makePATH(root.path(), *tt.PATH);
        }
        Setenv path("PATH", pathVar);
        Chdir cd(root.path());

        auto [gotS, err] = exec::LookPath(tt.searchFor);
        std::string got = relTo(root.path(), str(gotS));
        EXPECT_EQ(got, tt.want) << "LookPath(" << tt.searchFor << ")";
        if (tt.wantErr) EXPECT_TRUE(errors::Is(err, tt.wantErr)) << "LookPath(" << tt.searchFor << "): " << err << "; want " << tt.wantErr;
        else EXPECT_FALSE(err) << "LookPath(" << tt.searchFor << "): " << err;
    }
}

TEST(GoOsExecWindows, Command) {
    for (const commandTest& tt : commandTests()) {
        SCOPED_TRACE(tt.name);
        TempDir root;
        installProgs(root.path(), tt.files, tt.want);
        Setenv path("PATH", makePATH(root.path(), tt.PATH));
        Chdir cd(root.path());

        auto cmd = exec::Command(tt.arg0, "printpath");
        cmd->Dir = filepath::Join(root.path(), tt.dir);
        if (tt.wantErrDot) {
            ASSERT_TRUE(errors::Is(cmd->Err, exec::ErrDot)) << "cmd.Err = " << cmd->Err << "; want ErrDot";
            cmd->Err = nullptr;
        }
        auto [out, err] = cmd->Output();
        if (err) {
            if (tt.wantRunErr) EXPECT_TRUE(errors::Is(err, tt.wantRunErr)) << err << "; want " << tt.wantRunErr;
            else ADD_FAILURE() << cmd->String() << ": " << err;
            continue;
        }
        EXPECT_FALSE(tt.wantRunErr) << "ran successfully; want " << tt.wantRunErr;
        EXPECT_EQ(relTo(root.path(), trimSpace(out)), tt.want);

        std::string wantPath = tt.wantPath;
        if (wantPath.empty()) {
            if (tt.arg0.find('\\') != std::string::npos) wantPath = tt.arg0;
            else if (tt.wantErrDot) wantPath = str(strings::TrimPrefix(tt.want, tt.dir + "\\"));
            else wantPath = str(filepath::Join(root.path(), tt.want));
        }
        EXPECT_EQ(str(cmd->Path), wantPath);
    }
}

TEST(GoOsExecWindows, AbsCommandWithDoubledExtension) {
    // ".com" is in PATHEXT, but may be the end of a Go package's import
    // path, as in "example.com.exe". exec.Command runs the name as it is;
    // LookPath tries harder.
    TempDir tmp;
    std::string comPath = str(filepath::Join(tmp.path(), "example.com"));
    std::string batPath = comPath + ".bat";
    installBat(batPath);

    auto cmd = exec::Command(comPath);
    auto [out, err] = cmd->CombinedOutput();
    EXPECT_TRUE(errors::Is(err, fs::ErrNotExist)) << "Command(" << comPath << ").Run: " << err << "; want fs.ErrNotExist";

    auto [resolved, lerr] = exec::LookPath(comPath);
    EXPECT_TRUE(!lerr && resolved == batPath) << "LookPath = " << resolved << ", " << lerr << "; want " << batPath;
}

// ---------------------------------------------------------------------------
// os/exec: exec_windows_test.go

TEST(GoOsExecWindows, PipePassing) {
    auto [r, w, err] = os::Pipe();
    ASSERT_FALSE(err) << err;
    const std::string marker = "arrakis, dune, desert planet";
    auto childProc = helperCommand("pipehandle", {std::format("{:x}", w->Fd()), marker});
    syscall::SysProcAttr sys;
    sys.AdditionalInheritedHandles = {static_cast<syscall::Handle>(w->Fd())};
    childProc->SysProcAttr = sys;
    ASSERT_FALSE(childProc->Start());
    w->Close();
    auto [response, rerr] = io::ReadAll(*r);
    EXPECT_FALSE(rerr) << rerr;
    r->Close();
    EXPECT_EQ(asStringView(response), marker);
    EXPECT_FALSE(childProc->Wait());
}

TEST(GoOsExecWindows, NoInheritHandles) {
    // Go runs `cmd /c exit 88`; the helper does the same without cmd.exe.
    auto cmd = helperCommand("exit", {"88"});
    syscall::SysProcAttr sys;
    sys.NoInheritHandles = true;
    cmd->SysProcAttr = sys;
    error err = cmd->Run();
    auto* exitError = dynamic_cast<const exec::ExitError*>(err.get());
    ASSERT_TRUE(exitError) << "got error " << err << "; want ExitError";
    EXPECT_EQ(exitError->ExitCode(), 88);
}

// A child started without SYSTEMROOT in its environment still gets the
// parent's (Go's issue 25210).
TEST(GoOsExecWindows, ChildCriticalEnv) {
    auto cmd = helperCommand("echoenv", {"SYSTEMROOT"});
    slice<string> env = slice<string>::make(0);
    for (const string& kv : cmd->Environ()) {
        auto [k, _, ok] = strings::Cut(kv, "=");
        if (!ok || !strings::EqualFold(k.view(), "SYSTEMROOT")) env = append(env, kv);
    }
    cmd->Env = env;
    auto [out, err] = cmd->CombinedOutput();
    ASSERT_FALSE(err) << err;
    EXPECT_NE(trimSpace(out), "") << "no SYSTEMROOT found";
}

// go++'s own: arguments reach the child as they were, through
// makeCmdLine's quoting and the child's commandLineToArgv.
TEST(GoOsExecWindows, ArgumentQuoting) {
    const std::vector<std::string> args = {
        "plain", "", " ", "with space", "tab\there", "quote\"inside", "\"quoted\"", "back\\slash",
        "trailing\\", "trailing space\\", "\\\\server\\share", "a\\\"b", "a\\\\\"b", "x\\\\", "ünïcödé ☃", "%PATH%",
    };
    auto [out, err] = helperCommand("args", args)->Output();
    ASSERT_FALSE(err) << err;
    std::string want;
    for (auto& a : args) want += str(strconv::Quote(a)) + "\n";
    EXPECT_EQ(asStringView(out), want);
}

// go++'s own: SysProcAttr.CmdLine replaces the command line made from
// the arguments.
TEST(GoOsExecWindows, SysProcAttrCmdLine) {
    auto cmd = helperCommand("args");
    syscall::SysProcAttr sys;
    sys.CmdLine = string("\"" + str(go_helper::executable()) + "\" args \"a b\" c\\\\\"d e\"");
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(asStringView(out), "\"a b\"\n\"c\\\\d e\"\n");
}

// go++'s own: the environment block is sorted and case-insensitive keys
// are deduplicated, the last one winning, as in Go.
TEST(GoOsExecWindows, EnvCaseInsensitive) {
    auto cmd = helperCommand("echoenv", {"GOPP_TEST_VAR", "ZZZ"});
    cmd->Env = append(cmd->Environ(), string("gopp_test_var=one"), string("ZZZ=z"), string("Gopp_Test_Var=two"));
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(asStringView(out), "two\nz\n");
}

// ---------------------------------------------------------------------------
// os: exec_test.go, exec_windows_test.go, os_windows_test.go, os_test.go

namespace {

// Go's testStartProcess.
void testStartProcess(const std::string& dir, const std::string& cmd, std::vector<string> args,
                      const std::string& expect) {
    auto [r, w, err] = os::Pipe();
    ASSERT_FALSE(err) << "Pipe: " << err;
    auto [in, ierr] = os::Open(os::DevNull);
    ASSERT_FALSE(ierr) << ierr;
    os::ProcAttr attr{.Dir = string(dir), .Env = append(os::Environ(), string("GO_EXEC_TEST_PID=1")),
                      .Files = {in, w, ptr<File>(&os::Stderr)}};
    auto [p, serr] = os::StartProcess(cmd, args, attr);
    ASSERT_FALSE(serr) << "StartProcess: " << serr;
    w->Close();
    in->Close();
    std::string output = readAll(*r);
    r->Close();
    auto [ps, werr] = p->Wait();
    ASSERT_FALSE(werr) << werr;
    EXPECT_TRUE(ps->Success());
    output = str(strings::TrimSpace(output));
    EXPECT_TRUE(strings::EqualFold(output, expect)) << "StartProcess: " << output << "; want " << expect;
}

// Go's testKillProcess.
void testKillProcess(const std::function<void(const ptr<os::Process>&)>& processKiller) {
    auto cmd = helperCommand("drainstdin");
    auto [stdout_, err] = cmd->StdoutPipe();
    ASSERT_FALSE(err) << err;
    auto [stdin_, ierr] = cmd->StdinPipe();
    ASSERT_FALSE(ierr) << ierr;
    ASSERT_FALSE(cmd->Start());
    // Wait for the process to be started: it closes its stdout.
    io::Copy(io::Discard(), *stdout_);
    processKiller(cmd->Process);
    EXPECT_TRUE(cmd->Wait()) << "Test process succeeded, but expected to fail";
    stdin_->Close();
}

}  // namespace

TEST(GoOs, StartProcess) {
    // Go runs %COMSPEC% /c cd in %SystemRoot%; the helper pwd prints the
    // working directory without cmd.exe.
    std::string exe = str(go_helper::executable());
    auto [cmddir, cmdbase] = filepath::Split(exe);
    std::string dir = str(os::Getenv("SystemRoot"));
    {
        SCOPED_TRACE("absolute");
        testStartProcess(dir, exe, {cmdbase, "pwd"}, dir);
    }
    {
        // A program name relative to Dir.
        SCOPED_TRACE("relative");
        std::string d = str(cmddir);
        testStartProcess(d, str(cmdbase), {cmdbase, "pwd"}, str(filepath::Clean(d)));
    }
}

TEST(GoOs, StartProcessAttr) {
    // Without three Files, StartProcess fails.
    auto [p, err] = os::StartProcess(str(go_helper::executable()), std::vector<string>{"x", "pwd"}, os::ProcAttr{});
    if (err) return;
    p->Wait();
    FAIL() << "StartProcess expected to fail, but succeeded.";
}

TEST(GoOs, KillStartProcess) {
    testKillProcess([](const ptr<os::Process>& p) { EXPECT_FALSE(p->Kill()) << "Failed to kill test process"; });
}

TEST(GoOs, KillFindProcess) {
    testKillProcess([](const ptr<os::Process>& p) {
        auto [p2, err] = os::FindProcess(p->Pid);
        ASSERT_FALSE(err) << "Failed to find test process: " << err;
        EXPECT_FALSE(p2->Kill()) << "Failed to kill test process";
    });
}

TEST(GoOs, Getppid) {
    auto [output, err] = helperCommand("getppid")->CombinedOutput();
    ASSERT_FALSE(err) << "Failed to spawn child process: " << err << " " << asStringView(output);
    EXPECT_EQ(asStringView(output), std::to_string(os::Getpid()));
}

TEST(GoOs, ProcessReleaseTwice) {
    // Go runs the go tool; the helper sleepminute is killed below.
    auto [r, w, err] = os::Pipe();
    ASSERT_FALSE(err) << err;
    os::ProcAttr attr{.Env = append(os::Environ(), string("GO_EXEC_TEST_PID=1")), .Files = {r, w, w}};
    auto [p, serr] = os::StartProcess(str(go_helper::executable()), std::vector<string>{"x", "sleepminute"}, attr);
    ASSERT_FALSE(serr) << serr;
    // Kill it through another Process, before this one is released.
    auto [p2, ferr] = os::FindProcess(p->Pid);
    ASSERT_FALSE(ferr) << ferr;
    EXPECT_FALSE(p->Release()) << "first Release";
    // On Windows, a second Release is EINVAL.
    EXPECT_EQ(p->Release(), syscall::EINVAL_);
    // Pid stays on Windows.
    EXPECT_EQ(p->Pid, p2->Pid);
    EXPECT_FALSE(p2->Kill());
    p2->Wait();
    r->Close();
    w->Close();
}

TEST(GoOs, ProcessWithHandleWindows) {
    auto cmd = helperCommand("sleepminute");
    ASSERT_FALSE(cmd->Start());
    bool called = false;
    error err = cmd->Process->WithHandle([&](uintptr handle) {
        called = true;
        syscall::Rusage u;
        if (error e = syscall::GetProcessTimes(handle, &u.CreationTime, &u.ExitTime, &u.KernelTime, &u.UserTime)) {
            ADD_FAILURE() << "Using process handle failed: " << os::NewSyscallError("GetProcessTimes", e);
        }
    });
    EXPECT_FALSE(err) << "WithHandle: got error " << err << ", want nil";
    EXPECT_TRUE(called) << "WithHandle did not call the callback function";
    cmd->Process->Kill();
    cmd->Wait();
}

// go++'s own: Windows' Signal supports Kill only; Wait releases the
// Process, after which Signal and Wait are EINVAL, as in Go.
TEST(GoOs, ProcessSignalWindows) {
    auto cmd = helperCommand("sleepminute");
    ASSERT_FALSE(cmd->Start());
    EXPECT_EQ(cmd->Process->Signal(os::Interrupt), syscall::EWINDOWS_);
    EXPECT_TRUE(errors::Is(cmd->Process->Signal(os::Interrupt), errors::ErrUnsupported));
    EXPECT_FALSE(cmd->Process->Signal(os::Kill));
    error err = cmd->Wait();
    auto* ee = dynamic_cast<const exec::ExitError*>(err.get());
    ASSERT_TRUE(ee) << err;
    // TerminateProcess's exit code.
    EXPECT_EQ(ee->ExitCode(), 1);
    EXPECT_EQ(cmd->Process->Signal(os::Kill), syscall::EINVAL_);
    EXPECT_EQ(cmd->Process->Wait().second, syscall::EINVAL_);
}

// go++'s own: ProcessState on Windows: large exit codes print in
// hexadecimal, as in Go, and the times come from GetProcessTimes.
TEST(GoOs, ProcessStateWindows) {
    auto cmd = helperCommand("exitu", {"3221225477"});  // 0xC0000005
    error err = cmd->Run();
    auto* ee = dynamic_cast<const exec::ExitError*>(err.get());
    ASSERT_TRUE(ee) << err;
    EXPECT_EQ(err.Error(), "exit status 0xc0000005");
    EXPECT_EQ(static_cast<uint32>(ee->ExitCode()), 0xC0000005u);
    EXPECT_EQ(cmd->ProcessState->Pid(), cmd->Process->Pid);
    EXPECT_GE(cmd->ProcessState->UserTime().ns, 0);
    EXPECT_GE(cmd->ProcessState->SystemTime().ns, 0);
    const syscall::Rusage* u = cmd->ProcessState->SysUsage();
    EXPECT_GE(u->ExitTime.Nanoseconds(), u->CreationTime.Nanoseconds());

    cmd = helperCommand("exit", {"7"});
    EXPECT_EQ(cmd->Run().Error(), "exit status 7");
    EXPECT_EQ(cmd->ProcessState->Sys().ExitCode, 7u);
}

// go++'s own: many children waited for at once, each by its own fiber,
// through the thread pool's waits and the completion port.
TEST(GoOs, WaitManyFromFibers) {
    constexpr int n = 20;
    sync::WaitGroup wg;
    std::atomic<int> ok{0};
    for (int i = 0; i < n; i++) {
        wg.Add(1);
        go([&] {
            auto cmd = helperCommand("exit", {"0"});
            if (!cmd->Run() && cmd->ProcessState->Success()) ok++;
            wg.Done();
        });
    }
    wg.Wait();
    EXPECT_EQ(ok.load(), n);
}

#endif  // _WIN32
