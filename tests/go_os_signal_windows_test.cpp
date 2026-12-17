// Ported from Go 1.27.3's os/signal/signal_windows_test.go (TestCtrlBreak),
// with go++'s own tests of the console control handler: NotifyContext,
// Stop and Reset with console events. Go builds a program for
// TestCtrlBreak; here the child is a helper command of go_helper.hpp,
// started in a process group of its own, which GenerateConsoleCtrlEvent
// sends CTRL_BREAK_EVENT to. The tests that send events skip without a
// console, and under wine, where the process that gets the event never
// ends (whyNoCtrlEvents).
#if defined(_WIN32)

#include "go_helper.hpp"
#include "go_os_test_util.hpp"

#include <gopp/bufio.hpp>
#include <gopp/context.hpp>
#include <gopp/fmt.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/os/signal.hpp>

using namespace os_test;
namespace exec = gopp::os::exec;
using go_helper::helperCommand;

namespace {

[[noreturn]] void fatal(std::string_view msg) {
    fmt::Print(os::Stderr, "{}\n", msg);
    os::Exit(1);
}

// Waits for a signal on c for up to 3 seconds.
os::Signal waitSignal(const chan<os::Signal>& c) {
    os::Signal got;
    bool timedOut = false;
    select(recv(c, [&](os::Signal s) { got = s; }), recv(time::After(3 * time::Second), [&] { timedOut = true; }));
    if (timedOut) fatal("Timeout waiting for Ctrl+Break");
    return got;
}

const bool helpersRegistered = [] {
    using go_helper::registerHelper;
    // Go's ctrlbreak.go.
    registerHelper("ctrlbreak", [](const std::vector<std::string>&) {
        auto c = make_chan<os::Signal>(10);
        os::signal::Notify(c);
        fmt::Println("ready");
        os::Signal s = waitSignal(c);
        if (s != os::Interrupt) fatal(std::format("Wrong signal received: got {}, want {}", s, os::Interrupt));
    });
    // NotifyContext: the context is canceled by the event.
    registerHelper("ctrlbreakcontext", [](const std::vector<std::string>&) {
        auto [ctx, stop] = os::signal::NotifyContext(context::Background(), os::Interrupt);
        fmt::Println("ready");
        bool timedOut = false;
        select(recv(ctx->Done(), [] {}), recv(time::After(3 * time::Second), [&] { timedOut = true; }));
        if (timedOut) fatal("Timeout waiting for Ctrl+Break");
        fmt::Print(os::Stderr, "{}\n", context::Cause(ctx));
        stop();
    });
    // Stop: a stopped channel gets nothing; the other one gets the event.
    registerHelper("ctrlbreakstop", [](const std::vector<std::string>&) {
        auto c1 = make_chan<os::Signal>(1), c2 = make_chan<os::Signal>(1);
        os::signal::Notify(c1, os::Interrupt);
        os::signal::Notify(c2, os::Interrupt);
        os::signal::Stop(c1);
        fmt::Println("ready");
        waitSignal(c2);
        os::Signal s;
        if (c1.tryRecv(s)) fatal("the stopped channel got a signal");
    });
    // Reset: the event is Windows' again, which ends the process.
    registerHelper("ctrlbreakreset", [](const std::vector<std::string>&) {
        auto c = make_chan<os::Signal>(1);
        os::signal::Notify(c, os::Interrupt);
        os::signal::Reset(os::Interrupt);
        fmt::Println("ready");
        time::Sleep(3 * time::Second);
        fatal("Ctrl+Break didn't end the process");
    });
    return true;
}();

// Starts the helper in a process group of its own, waits for its "ready",
// and sends it CTRL_BREAK_EVENT. Returns Wait's error, and the helper's
// standard error.
std::pair<error, std::string> runCtrlBreak(const std::string& helper) {
    auto cmd = helperCommand(helper);
    auto errb = make_ptr<strings::Builder>();
    cmd->Stderr = errb;
    auto [stdout_, err] = cmd->StdoutPipe();
    if (err) return {err, ""};
    syscall::SysProcAttr sys;
    sys.CreationFlags = syscall::CREATE_NEW_PROCESS_GROUP_;
    cmd->SysProcAttr = sys;
    if (error err = cmd->Start()) return {err, ""};
    bufio::Reader outReader(stdout_);
    auto [line, rerr] = outReader.ReadString('\n');
    if (rerr) {
        cmd->Process->Kill();
        cmd->Wait();
        return {fmt::Errorf("could not read stdout: {}", rerr.Error()), str(errb->String())};
    }
    if (str(strings::TrimSpace(line)) != "ready") {
        cmd->Process->Kill();
        cmd->Wait();
        return {fmt::Errorf("unexpected message: {}", line), str(errb->String())};
    }
    if (error e = syscall::GenerateConsoleCtrlEvent(syscall::CTRL_BREAK_EVENT_, static_cast<uint32>(cmd->Process->Pid))) {
        cmd->Process->Kill();
        cmd->Wait();
        return {fmt::Errorf("GenerateConsoleCtrlEvent: {}", e.Error()), str(errb->String())};
    }
    error werr = cmd->Wait();
    return {werr, str(errb->String())};
}

// The console events need a console.
bool haveConsole() { return ::GetConsoleCP() != 0; }

// Why the tests that send console events can't run here, or "".
std::string whyNoCtrlEvents() {
    if (isWine()) {
        // Wine 11 delivers the event, but the process that gets it from
        // GenerateConsoleCtrlEvent never ends: its threads exit and its
        // handle stays unsignaled (STILL_ACTIVE). A ^C typed in wine's
        // terminal reaches the ctrlbreak helper, which exits 0.
        return "wine: a process sent a console control event by GenerateConsoleCtrlEvent never ends";
    }
    if (!haveConsole()) return "no console to send Ctrl+Break in";
    return "";
}

}  // namespace

TEST(GoOsSignalWindows, CtrlBreak) {
    if (std::string why = whyNoCtrlEvents(); !why.empty()) GTEST_SKIP() << why;
    auto [err, errOut] = runCtrlBreak("ctrlbreak");
    EXPECT_FALSE(err) << "Program exited with error: " << err << "\n" << errOut;
}

TEST(GoOsSignalWindows, CtrlBreakNotifyContext) {
    if (std::string why = whyNoCtrlEvents(); !why.empty()) GTEST_SKIP() << why;
    auto [err, errOut] = runCtrlBreak("ctrlbreakcontext");
    EXPECT_FALSE(err) << "Program exited with error: " << err << "\n" << errOut;
    EXPECT_EQ(errOut, "interrupt signal received\n");
}

TEST(GoOsSignalWindows, CtrlBreakStop) {
    if (std::string why = whyNoCtrlEvents(); !why.empty()) GTEST_SKIP() << why;
    auto [err, errOut] = runCtrlBreak("ctrlbreakstop");
    EXPECT_FALSE(err) << "Program exited with error: " << err << "\n" << errOut;
}

TEST(GoOsSignalWindows, CtrlBreakReset) {
    if (std::string why = whyNoCtrlEvents(); !why.empty()) GTEST_SKIP() << why;
    auto [err, errOut] = runCtrlBreak("ctrlbreakreset");
    auto* ee = errors::As<exec::ExitError>(err);
    ASSERT_TRUE(ee) << "Wait: " << err << "; want an ExitError\n" << errOut;
    // Windows' default handler: ExitProcess(STATUS_CONTROL_C_EXIT).
    EXPECT_EQ(static_cast<uint32>(ee->ExitCode()), 0xC000013Au) << errOut;
}

// go++'s own: Ignore and Ignored, and Notify undoing Ignore, without
// events.
TEST(GoOsSignalWindows, Ignored) {
    EXPECT_FALSE(os::signal::Ignored(syscall::SIGHUP_));
    os::signal::Ignore(syscall::SIGHUP_);
    EXPECT_TRUE(os::signal::Ignored(syscall::SIGHUP_));
    auto c = make_chan<os::Signal>(1);
    os::signal::Notify(c, syscall::SIGHUP_);
    EXPECT_FALSE(os::signal::Ignored(syscall::SIGHUP_));
    os::signal::Stop(c);
    os::signal::Reset(syscall::SIGHUP_);
    EXPECT_FALSE(os::signal::Ignored(syscall::SIGHUP_));
}

#endif  // _WIN32
