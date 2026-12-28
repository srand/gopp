// Helper commands: see go_helper.hpp.
#include "go_helper.hpp"

#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/strings.hpp>

#include <gtest/gtest.h>

#if !defined(_WIN32)
#include <fcntl.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#endif
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>

using namespace gopp;

namespace go_helper {

namespace {

std::map<std::string, helperFn>& helpers() {
    static auto* m = new std::map<std::string, helperFn>();
    return *m;
}

#if defined(_WIN32)

// On Windows the test program has a main of its own, which runs a helper
// before googletest starts (whose gtest_main would print to the helper's
// standard output): the linker then leaves gtest_main's out.
std::vector<std::string> cmdline() {
    std::vector<std::string> args;
    for (const string& a : os::Args()) args.emplace_back(a.view());
    return args;
}

#else

// This program's arguments: main hasn't run yet when they're needed.
#if defined(__APPLE__)

std::vector<std::string> cmdline() {
    char** argv = *_NSGetArgv();
    return std::vector<std::string>(argv, argv + *_NSGetArgc());
}

#else

// The arguments, as glibc passes them to the functions of .init_array:
// this one runs before the static initializers (priority 101), and works
// where /proc isn't mounted (a child in a chroot).
int initArgc = 0;
char** initArgv = nullptr;
[[gnu::constructor(101)]] void captureArgs(int argc, char** argv, char**) {
    initArgc = argc;
    initArgv = argv;
}

std::vector<std::string> cmdline() {
    if (initArgv) return std::vector<std::string>(initArgv, initArgv + initArgc);
    std::ifstream f("/proc/self/cmdline", std::ios::binary);
    std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<std::string> args;
    std::size_t i = 0;
    while (i < all.size()) {
        std::size_t j = all.find('\0', i);
        if (j == std::string::npos) j = all.size();
        args.push_back(all.substr(i, j - i));
        i = j + 1;
    }
    return args;
}

#endif

int savedStdout = -1;

// Runs the helper before the tests, and exits.
class helperEnvironment final : public testing::Environment {
public:
    explicit helperEnvironment(std::vector<std::string> args) : args_(std::move(args)) {}

    void SetUp() override {
        // googletest's output so far went to /dev/null: standard output is
        // the helper's from here on.
        std::fflush(stdout);
        ::dup2(savedStdout, 1);
        ::close(savedStdout);
        auto it = helpers().find(args_[1]);
        if (it == helpers().end()) {
            std::fprintf(stderr, "Unknown command \"%s\"\n", args_[1].c_str());
            os::Exit(2);
        }
        it->second(std::vector<std::string>(args_.begin() + 2, args_.end()));
        os::Exit(0);
    }

private:
    std::vector<std::string> args_;
};

// A child started by helperCommand: GO_EXEC_TEST_PID is set and the first
// argument is a command, not a flag (googletest's, as other tests' children
// get).
const bool helperMode = [] {
    if (!std::getenv("GO_EXEC_TEST_PID")) return false;
    std::vector<std::string> args = cmdline();
    if (args.size() < 2 || args[1].empty() || args[1][0] == '-') return false;
    savedStdout = ::fcntl(1, F_DUPFD_CLOEXEC, 100);
    int dn = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
#if defined(__linux__)
    // Without /dev/null (in a chroot), a file in memory.
    if (dn < 0) dn = ::memfd_create("null", MFD_CLOEXEC);
#endif
    ::dup2(dn, 1);
    ::close(dn);
    testing::AddGlobalTestEnvironment(new helperEnvironment(std::move(args)));
    return true;
}();

#endif  // _WIN32

}  // namespace

bool registerHelper(const std::string& name, helperFn f) {
    if (helpers().count(name)) {
        std::fprintf(stderr, "duplicate command registered: %s\n", name.c_str());
        std::abort();
    }
    helpers()[name] = std::move(f);
    return true;
}

string executable() {
    auto [exe, err] = os::Executable();
    if (err) ADD_FAILURE() << "Executable: " << err;
    return exe;
}

ptr<os::exec::Cmd> helperCommandContext(ptr<context::Context> ctx, const std::string& name,
                                          const std::vector<std::string>& args) {
    // Go's TestMain sets GO_EXEC_TEST_PID for the children.
    static std::once_flag once;
    std::call_once(once, [] { os::Setenv("GO_EXEC_TEST_PID", std::to_string(os::Getpid())); });
    std::vector<string> cs{string(name)};
    for (auto& a : args) cs.emplace_back(a);
    if (ctx) return os::exec::CommandContext(ctx, executable(), std::span<const string>(cs));
    return os::exec::Command(executable(), std::span<const string>(cs));
}

}  // namespace go_helper

#if defined(_WIN32)
// The test program's main on Windows: a child started by helperCommand
// (GO_EXEC_TEST_PID is set and the first argument is a command, not a
// flag) runs the helper and exits; otherwise the tests run, as with
// gtest_main. As Go's TestMain does on Windows, the tests run with
// NoDefaultCurrentDirectoryInExePath set, so that LookPath behaves the same
// whatever the machine's environment.
int main(int argc, char** argv) {
    std::vector<std::string> args = go_helper::cmdline();
    if (std::getenv("GO_EXEC_TEST_PID") && args.size() >= 2 && !args[1].empty() && args[1][0] != '-') {
        auto it = go_helper::helpers().find(args[1]);
        if (it == go_helper::helpers().end()) {
            std::fprintf(stderr, "Unknown command \"%s\"\n", args[1].c_str());
            os::Exit(2);
        }
        it->second(std::vector<std::string>(args.begin() + 2, args.end()));
        os::Exit(0);
    }
    if (!std::getenv("GO_EXEC_TEST_PID")) os::Setenv("NoDefaultCurrentDirectoryInExePath", "TRUE");
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
#endif
