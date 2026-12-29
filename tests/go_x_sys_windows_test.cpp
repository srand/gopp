// go++ tests of x/sys/windows (<gopp/sys/windows.hpp>): file locks
// between two handles of a file, as cmd/go's lockedfile takes them with
// LockFileEx, the free space of the temporary directory's volume, the
// machine's memory and processors; what Jolt's Windows sandbox uses: SIDs,
// access tokens and restricted ones, ACLs and security descriptors, job
// objects and processes started in them (syscall::SysProcAttr's go++
// field JobObject), AppContainers (SECURITY_CAPABILITIES through
// ProcThreadAttributes), console control events, and file identities.
// x/sys's own tests of these calls are few (zsyscall_windows.go is
// generated); TestJobObjectInfo of syscall_windows_test.go is ported. The
// children are helper commands of go_helper.hpp.
//
// Wine (11) runs everything as one user, and doesn't check access against
// ACLs, tokens, integrity levels or AppContainers: the tests that need an
// access to be denied skip there (whyNoAccessChecks), as do those of what
// wine doesn't implement, with the reason (it says so: never a pass).
#if defined(_WIN32)
#include "go_helper.hpp"

#include <gopp/bufio.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/os/signal.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/sys/windows.hpp>
#include <gopp/sys/windows/svc.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <windows.h>
#undef CreateJobObject
#undef CreateSemaphore
#undef OpenSemaphore
#undef GetNamedSecurityInfo
#undef SetNamedSecurityInfo
#undef ConvertStringSidToSid
#undef ConvertSidToStringSid
#undef GetDiskFreeSpaceEx
#undef CreateFile
#undef CreateNamedPipe

#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace gopp;
namespace exec = gopp::os::exec;
using go_helper::helperCommand;

namespace {

error lock(os::File& f, uint32 flags) {
    windows::Overlapped ol;
    return windows::LockFileEx(windows::Handle(f.Fd()), flags, 0, ~uint32(0), ~uint32(0), &ol);
}

error unlock(os::File& f) {
    windows::Overlapped ol;
    return windows::UnlockFileEx(windows::Handle(f.Fd()), 0, ~uint32(0), ~uint32(0), &ol);
}

}  // namespace

TEST(GoXSysWindows, LockFileExBetweenTwoHandles) {
    auto [a, err] = os::CreateTemp("", "TestLockFileEx");
    ASSERT_FALSE(err) << err;
    auto [b, oerr] = os::OpenFile(a->Name().view(), os::O_RDWR_, 0);
    ASSERT_FALSE(oerr) << oerr;
    const uint32 now = windows::LOCKFILE_FAIL_IMMEDIATELY_;
    // Shared locks share; an exclusive one waits for them.
    EXPECT_FALSE(lock(*a, now));
    EXPECT_FALSE(lock(*b, now));
    EXPECT_EQ(lock(*b, now | windows::LOCKFILE_EXCLUSIVE_LOCK_), windows::ERROR_LOCK_VIOLATION_);
    EXPECT_FALSE(unlock(*a));
    EXPECT_FALSE(unlock(*b));
    // Windows says ERROR_NOT_LOCKED_, wine 11 ERROR_LOCK_VIOLATION_.
    EXPECT_TRUE(unlock(*b));
    // An exclusive lock excludes the other handle until it is released.
    EXPECT_FALSE(lock(*a, now | windows::LOCKFILE_EXCLUSIVE_LOCK_));
    EXPECT_EQ(lock(*b, now), windows::ERROR_LOCK_VIOLATION_);
    EXPECT_FALSE(unlock(*a));
    EXPECT_FALSE(lock(*b, now | windows::LOCKFILE_EXCLUSIVE_LOCK_));
    // Closing the handle releases its locks.
    b->Close();
    EXPECT_FALSE(lock(*a, now | windows::LOCKFILE_EXCLUSIVE_LOCK_));
    a->Close();
    os::Remove(a->Name().view());
}

TEST(GoXSysWindows, GetDiskFreeSpaceEx) {
    uint64 avail = 0, total = 0, free = 0;
    ASSERT_FALSE(windows::GetDiskFreeSpaceEx(os::TempDir().view(), &avail, &total, &free));
    EXPECT_GT(total, 0u);
    EXPECT_LE(free, total);
    EXPECT_LE(avail, total);
    EXPECT_TRUE(windows::GetDiskFreeSpaceEx("Q:\\no\\such\\volume", nullptr, nullptr, nullptr));
}

TEST(GoXSysWindows, GlobalMemoryStatusEx) {
    windows::MemoryStatusEx m;
    ASSERT_FALSE(windows::GlobalMemoryStatusEx(&m));
    EXPECT_EQ(m.Length, sizeof(m));
    EXPECT_GT(m.TotalPhys, 0u);
    EXPECT_LE(m.AvailPhys, m.TotalPhys);
}

TEST(GoXSysWindows, GetActiveProcessorCount) {
    EXPECT_GE(windows::GetActiveProcessorCount(windows::ALL_PROCESSOR_GROUPS_), 1u);
}


// ---------------------------------------------------------------------------
// The sandbox's calls.

namespace {

// Whether the test runs under wine, whose ntdll exports wine_get_version.
bool isWine() {
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll && ::GetProcAddress(ntdll, "wine_get_version");
}

// Why accesses that ACLs, tokens and AppContainers deny can't be tested
// here, or "".
std::string whyNoAccessChecks() {
    if (isWine()) return "wine checks no access against ACLs, restricted tokens, integrity levels or AppContainers";
    return "";
}

std::string str(const slice<byte>& b) { return std::string(reinterpret_cast<const char*>(b.data()), b.size()); }

// The "key=value" lines a helper printed, as a map.
std::map<std::string, std::string> keyValues(const std::string& out) {
    std::map<std::string, std::string> m;
    std::size_t i = 0;
    while (i < out.size()) {
        std::size_t j = out.find('\n', i);
        if (j == std::string::npos) j = out.size();
        std::string line = out.substr(i, j - i);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (auto eq = line.find('='); eq != std::string::npos) m[line.substr(0, eq)] = line.substr(eq + 1);
        i = j + 1;
    }
    return m;
}

const bool helpersRegistered = [] {
    using go_helper::registerHelper;
    registerHelper("xsys-sleep", [](const std::vector<std::string>&) { time::Sleep(time::Minute); });
    // Whether this process is in a job, its affinity, and its token's
    // integrity level, AppContainer and restrictions.
    registerHelper("xsys-whoami", [](const std::vector<std::string>&) {
        bool inJob = false;
        error err = windows::IsProcessInJob(windows::CurrentProcess(), 0, &inJob);
        fmt::Println("injob={}", err ? std::string(err.Error().view()) : inJob ? "true" : "false");
        DWORD_PTR proc = 0, sys = 0;
        ::GetProcessAffinityMask(::GetCurrentProcess(), &proc, &sys);
        fmt::Println("affinity={}", static_cast<uint64>(proc));
        windows::Token t = windows::GetCurrentProcessToken();
        auto [il, ierr] = t.GetIntegrityLevel();
        fmt::Println("integrity={}", ierr ? std::string(ierr.Error().view()) : std::string(il.Label.Sid->String().view()));
        auto [ac, aerr] = t.IsAppContainer();
        fmt::Println("appcontainer={}", aerr ? std::string(aerr.Error().view()) : ac ? "true" : "false");
        if (ac) {
            auto [sid, serr] = t.GetAppContainerSid();
            fmt::Println("appcontainersid={}", serr ? std::string(serr.Error().view()) : std::string(sid->String().view()));
        }
        auto [r, rerr] = t.IsRestricted();
        fmt::Println("restricted={}", rerr ? std::string(rerr.Error().view()) : r ? "true" : "false");
    });
    // Writes the file args[0]: "write=ok", "write=denied" or the error.
    registerHelper("xsys-write", [](const std::vector<std::string>& args) {
        error err = os::WriteFile(args.at(0), as_bytes("x"), 0666);
        if (!err) {
            fmt::Println("write=ok");
        } else if (errors::Is(err, fs::ErrPermission)) {
            fmt::Println("write=denied");
        } else {
            fmt::Println("write={}", err.Error());
        }
    });
    // Starts a sleeping child, prints its pid, and sleeps.
    registerHelper("xsys-spawn", [](const std::vector<std::string>&) {
        auto cmd = helperCommand("xsys-sleep");
        if (error err = cmd->Start()) {
            fmt::Println("error={}", err.Error());
            return;
        }
        fmt::Println("pid={}", cmd->Process->Pid);
        time::Sleep(time::Minute);
    });
    // Waits for os.Interrupt (CTRL_BREAK_EVENT), says so, and goes on
    // sleeping: a job that ignores the event.
    registerHelper("xsys-interrupt", [](const std::vector<std::string>&) {
        auto c = make_chan<os::Signal>(1);
        os::signal::Notify(c, os::Interrupt);
        fmt::Println("ready");
        os::Signal got;
        bool timedOut = false;
        select(recv(c, [&](os::Signal s) { got = s; }), recv(time::After(time::Minute), [&] { timedOut = true; }));
        if (timedOut) return;
        fmt::Println("interrupt={}", got);
        time::Sleep(time::Minute);
    });
    return true;
}();

// A helper command started with sys's attributes; its standard output is
// read through a pipe.
struct started {
    ptr<exec::Cmd> cmd;
    std::unique_ptr<bufio::Reader> out;
    error err;

    std::string line() {
        auto [l, err] = out->ReadString('\n');
        std::string s(l.view());
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        return s;
    }

    // The next line, or nullopt if none comes within d (the reading fiber
    // then ends when the process does).
    std::optional<std::string> lineWithin(time::Duration d) {
        auto c = make_chan<std::string>(1);
        go([this, c] { c.send(line()); });
        std::optional<std::string> got;
        select(recv(c, [&](std::string l) { got = std::move(l); }), recv(time::After(d), [] {}));
        return got;
    }
};

started start(const std::string& helper, const syscall::SysProcAttr& sys, std::vector<std::string> args = {}) {
    started s;
    s.cmd = helperCommand(helper, args);
    s.cmd->SysProcAttr = sys;
    auto [stdout_, err] = s.cmd->StdoutPipe();
    if (err) {
        s.err = err;
        return s;
    }
    s.out = std::make_unique<bufio::Reader>(stdout_);
    s.err = s.cmd->Start();
    return s;
}

// A job object, closed at the end of the test.
struct job {
    windows::Handle h = 0;
    error err;
    job() { std::tie(h, err) = windows::CreateJobObject(nullptr, ""); }
    ~job() {
        if (h) windows::CloseHandle(h);
    }
    job(const job&) = delete;
    job& operator=(const job&) = delete;

    error setLimits(const windows::JOBOBJECT_EXTENDED_LIMIT_INFORMATION& info) {
        return windows::SetInformationJobObject(h, windows::JobObjectExtendedLimitInformation, &info, sizeof(info))
            .second;
    }
};

// Whether the process pid has ended, waiting up to d for it.
bool ended(int pid, time::Duration d) {
    auto [p, err] = windows::OpenProcess(windows::SYNCHRONIZE_, false, static_cast<uint32>(pid));
    if (err) return true;  // gone
    auto [r, werr] = windows::WaitForSingleObject(p, static_cast<uint32>(d / time::Millisecond));
    windows::CloseHandle(p);
    return !werr && r == windows::WAIT_OBJECT_0_;
}

// A temporary directory, removed at the end of the test.
struct tempDir {
    std::string path;
    explicit tempDir(const char* pattern) {
        auto [d, err] = os::MkdirTemp("", pattern);
        EXPECT_FALSE(err) << err;
        path = std::string(d.view());
    }
    ~tempDir() {
        if (!path.empty()) os::RemoveAll(path);
    }
    std::string join(std::string_view name) const { return std::string(filepath::Join(path, name).view()); }
};

// The ACE of acl for sid, or null.
const windows::ACCESS_ALLOWED_ACE* findAce(const ptr<windows::ACL>& acl, const ptr<windows::SID>& sid) {
    if (!acl) return nullptr;
    for (uint32 i = 0; i < acl->AceCount(); i++) {
        auto [ace, err] = windows::GetAce(acl, i);
        if (err) return nullptr;
        if (ace->Sid()->Equals(sid)) return ace;
    }
    return nullptr;
}

// Grants sid access to the file or directory name, inherited by what is
// below a directory, in addition to its DACL (as Jolt's sandbox grants
// the AppContainer its directories).
error grant(std::string_view name, const ptr<windows::SID>& sid, windows::ACCESS_MASK access, uint32 inheritance) {
    auto [sd, err] = windows::GetNamedSecurityInfo(name, windows::SE_FILE_OBJECT_, windows::DACL_SECURITY_INFORMATION_);
    if (err) return err;
    auto [dacl, defaulted, derr] = sd->DACL();
    if (derr) return derr;
    windows::EXPLICIT_ACCESS_ ea;
    ea.AccessPermissions = access;
    ea.AccessMode = windows::GRANT_ACCESS_;
    ea.Inheritance = inheritance;
    ea.Trustee.TrusteeForm = windows::TRUSTEE_IS_SID_;
    ea.Trustee.TrusteeType = windows::TRUSTEE_IS_WELL_KNOWN_GROUP_;
    ea.Trustee.TrusteeValue = windows::TrusteeValueFromSID(sid);
    auto [acl, aerr] = windows::ACLFromEntries(std::span(&ea, 1), dacl);
    if (aerr) return aerr;
    return windows::SetNamedSecurityInfo(name, windows::SE_FILE_OBJECT_, windows::DACL_SECURITY_INFORMATION_, nullptr,
                                         nullptr, acl, nullptr);
}

// Removes sid's entries from the DACL of name.
error revoke(std::string_view name, const ptr<windows::SID>& sid) {
    auto [sd, err] = windows::GetNamedSecurityInfo(name, windows::SE_FILE_OBJECT_, windows::DACL_SECURITY_INFORMATION_);
    if (err) return err;
    auto [dacl, defaulted, derr] = sd->DACL();
    if (derr) return derr;
    windows::EXPLICIT_ACCESS_ ea;
    ea.AccessMode = windows::REVOKE_ACCESS_;
    ea.Trustee.TrusteeForm = windows::TRUSTEE_IS_SID_;
    ea.Trustee.TrusteeValue = windows::TrusteeValueFromSID(sid);
    auto [acl, aerr] = windows::ACLFromEntries(std::span(&ea, 1), dacl);
    if (aerr) return aerr;
    return windows::SetNamedSecurityInfo(name, windows::SE_FILE_OBJECT_, windows::DACL_SECURITY_INFORMATION_, nullptr,
                                         nullptr, acl, nullptr);
}

}  // namespace

// SIDs: string forms, SDDL aliases, well-known SIDs.
TEST(GoXSysWindows, StringToSid) {
    auto [sid, err] = windows::StringToSid("S-1-5-32-544");
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(sid->IsValid());
    EXPECT_EQ(sid->String(), "S-1-5-32-544");
    EXPECT_EQ(sid->SubAuthorityCount(), 2);
    EXPECT_EQ(sid->SubAuthority(0), 32u);
    EXPECT_EQ(sid->SubAuthority(1), 544u);
    EXPECT_TRUE(sid->IsWellKnown(windows::WinBuiltinAdministratorsSid));
    EXPECT_FALSE(sid->IsWellKnown(windows::WinBuiltinUsersSid));
    // An SDDL alias.
    auto [ba, berr] = windows::ConvertStringSidToSid("BA");
    ASSERT_FALSE(berr) << berr;
    EXPECT_TRUE(ba->Equals(sid));
    auto [s, serr] = windows::ConvertSidToStringSid(ba);
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(s, "S-1-5-32-544");
    auto [c, cerr] = sid->Copy();
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_TRUE(c->Equals(sid));
    EXPECT_EQ(c->Len(), sid->Len());
    auto [bad, badErr] = windows::StringToSid("S-1-x");
    EXPECT_TRUE(badErr);
    EXPECT_FALSE(bad);
}

TEST(GoXSysWindows, WellKnownSids) {
    const struct {
        windows::WELL_KNOWN_SID_TYPE type;
        const char* want;
    } tests[] = {
        {windows::WinWorldSid, "S-1-1-0"},
        {windows::WinLocalSystemSid, "S-1-5-18"},
        {windows::WinBuiltinUsersSid, "S-1-5-32-545"},
        {windows::WinRestrictedCodeSid, "S-1-5-12"},
        {windows::WinLowLabelSid, "S-1-16-4096"},
        {windows::WinMediumLabelSid, "S-1-16-8192"},
        {windows::WinBuiltinAnyPackageSid, "S-1-15-2-1"},  // ALL APPLICATION PACKAGES
    };
    for (const auto& tt : tests) {
        auto [sid, err] = windows::CreateWellKnownSid(tt.type);
        ASSERT_FALSE(err) << tt.want << ": " << err;
        EXPECT_EQ(sid->String(), tt.want);
        EXPECT_TRUE(sid->IsWellKnown(tt.type)) << tt.want;
    }
}

// x/sys's TestLookupAccountSid, for well-known SIDs every machine names
// the same (in English).
TEST(GoXSysWindows, LookupAccount) {
    auto [users, err] = windows::StringToSid("S-1-5-32-545");
    ASSERT_FALSE(err) << err;
    auto [name, domain, use, lerr] = users->LookupAccount("");
    ASSERT_FALSE(lerr) << lerr;
    EXPECT_EQ(name, "Users");
    EXPECT_EQ(domain, "BUILTIN");
    EXPECT_EQ(use, 4u);  // SidTypeAlias
    auto [system, serr] = windows::CreateWellKnownSid(windows::WinLocalSystemSid);
    ASSERT_FALSE(serr) << serr;
    auto [sname, sdomain, suse, slerr] = system->LookupAccount("");
    ASSERT_FALSE(slerr) << slerr;
    EXPECT_EQ(sname, "SYSTEM");
    EXPECT_EQ(sdomain, "NT AUTHORITY");
    (void)suse;
    // The process's own user: a name, whatever it is.
    auto [tu, terr] = windows::GetCurrentProcessToken().GetTokenUser();
    ASSERT_FALSE(terr) << terr;
    auto [uname, udomain, uuse, uerr] = tu.User.Sid->LookupAccount("");
    ASSERT_FALSE(uerr) << uerr;
    EXPECT_FALSE(uname.empty());
    (void)udomain;
    (void)uuse;
}

// The capabilities' SIDs, which an AppContainer may be given.
TEST(GoXSysWindows, WellKnownCapabilitySids) {
    auto [sid, err] = windows::CreateWellKnownSid(windows::WinCapabilityInternetClientSid);
    if (err && isWine()) GTEST_SKIP() << "wine's CreateWellKnownSid has no capability SIDs: " << err;
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(sid->String(), "S-1-15-3-1");
    EXPECT_TRUE(sid->IsWellKnown(windows::WinCapabilityInternetClientSid));
}

// Token::IsRestricted's answer, or "" where wine can't tell
// (TokenRestrictedSids isn't implemented: STATUS_NOT_IMPLEMENTED).
#define EXPECT_RESTRICTED(t, want)                                                    \
    do {                                                                              \
        auto [r_, rerr_] = (t).IsRestricted();                                        \
        if (rerr_ && isWine()) break; /* wine: TokenRestrictedSids not implemented */ \
        ASSERT_FALSE(rerr_) << rerr_;                                                 \
        EXPECT_EQ(r_, want);                                                          \
    } while (0)

// This process's token: its user, groups and integrity level.
TEST(GoXSysWindows, ProcessToken) {
    windows::Token t;
    ASSERT_FALSE(windows::OpenProcessToken(windows::CurrentProcess(), windows::TOKEN_QUERY_, &t));
    auto [u, uerr] = t.GetTokenUser();
    ASSERT_FALSE(uerr) << uerr;
    ASSERT_TRUE(u.User.Sid);
    EXPECT_TRUE(u.User.Sid->IsValid());
    EXPECT_TRUE(strings::HasPrefix(u.User.Sid->String(), "S-1-5-")) << u.User.Sid->String();
    auto [g, gerr] = t.GetTokenGroups();
    ASSERT_FALSE(gerr) << gerr;
    EXPECT_FALSE(g.AllGroups().empty());
    auto [il, ierr] = t.GetIntegrityLevel();
    ASSERT_FALSE(ierr) << ierr;
    EXPECT_TRUE(strings::HasPrefix(il.Label.Sid->String(), "S-1-16-")) << il.Label.Sid->String();
    EXPECT_TRUE(il.Label.Attributes & windows::SE_GROUP_INTEGRITY_);
    auto [ac, aerr] = t.IsAppContainer();
    ASSERT_FALSE(aerr) << aerr;
    EXPECT_FALSE(ac);
    EXPECT_RESTRICTED(t, false);
    // The pseudo-token reads the same.
    auto [u2, u2err] = windows::GetCurrentProcessToken().GetTokenUser();
    ASSERT_FALSE(u2err) << u2err;
    EXPECT_TRUE(u2.User.Sid->Equals(u.User.Sid));
    EXPECT_FALSE(t.Close());
}

// A restricted token at low integrity, as a sandbox makes one, and a child
// that runs with it.
TEST(GoXSysWindows, RestrictedToken) {
    windows::Token self;
    ASSERT_FALSE(windows::OpenProcessToken(
        windows::CurrentProcess(),
        windows::TOKEN_DUPLICATE_ | windows::TOKEN_QUERY_ | windows::TOKEN_ASSIGN_PRIMARY_ | windows::TOKEN_ADJUST_DEFAULT_,
        &self));
    auto [restrictedSid, rserr] = windows::CreateWellKnownSid(windows::WinRestrictedCodeSid);
    ASSERT_FALSE(rserr) << rserr;
    windows::SIDAndAttributes restrictTo[] = {{restrictedSid, 0}};
    windows::Token t;
    ASSERT_FALSE(windows::CreateRestrictedToken(self, windows::DISABLE_MAX_PRIVILEGE_ | windows::WRITE_RESTRICTED_, {},
                                                {}, restrictTo, &t));
    EXPECT_RESTRICTED(t, true);
    auto [low, lerr] = windows::CreateWellKnownSid(windows::WinLowLabelSid);
    ASSERT_FALSE(lerr) << lerr;
    ASSERT_FALSE(t.SetIntegrityLevel(low));
    auto [il, ierr] = t.GetIntegrityLevel();
    ASSERT_FALSE(ierr) << ierr;
    // Wine accepts the new level and keeps the old one.
    const bool wineKeepsLevel = isWine() && il.Label.Sid->String() != "S-1-16-4096";
    if (!wineKeepsLevel) {
        EXPECT_EQ(il.Label.Sid->String(), "S-1-16-4096");
    }

    // A child with the token (CreateProcessAsUserW).
    syscall::SysProcAttr sys;
    sys.Token = t;
    auto cmd = helperCommand("xsys-whoami");
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    auto kv = keyValues(str(out));
    if (!wineKeepsLevel) {
        EXPECT_EQ(kv["integrity"], "S-1-16-4096") << str(out);
    }
    EXPECT_TRUE(strings::HasPrefix(kv["integrity"], "S-1-16-")) << str(out);
    if (!isWine()) {  // wine can't tell
        EXPECT_EQ(kv["restricted"], "true") << str(out);
    }
    EXPECT_FALSE(t.Close());
    EXPECT_FALSE(self.Close());
    if (wineKeepsLevel) GTEST_SKIP() << "wine doesn't change a token's integrity level (SetTokenInformation succeeds)";
}

// What the restricted, low-integrity token denies: writes where neither
// RESTRICTED nor Low may write.
TEST(GoXSysWindows, RestrictedTokenDeniesWrites) {
    if (auto why = whyNoAccessChecks(); !why.empty()) GTEST_SKIP() << why;
    windows::Token self;
    ASSERT_FALSE(windows::OpenProcessToken(
        windows::CurrentProcess(),
        windows::TOKEN_DUPLICATE_ | windows::TOKEN_QUERY_ | windows::TOKEN_ASSIGN_PRIMARY_ | windows::TOKEN_ADJUST_DEFAULT_,
        &self));
    auto [restrictedSid, rserr] = windows::CreateWellKnownSid(windows::WinRestrictedCodeSid);
    ASSERT_FALSE(rserr) << rserr;
    windows::SIDAndAttributes restrictTo[] = {{restrictedSid, 0}};
    windows::Token t;
    ASSERT_FALSE(windows::CreateRestrictedToken(self, windows::DISABLE_MAX_PRIVILEGE_ | windows::WRITE_RESTRICTED_, {},
                                                {}, restrictTo, &t));
    tempDir dir("TestRestrictedTokenDeniesWrites");
    syscall::SysProcAttr sys;
    sys.Token = t;
    auto cmd = helperCommand("xsys-write", {dir.join("denied")});
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(keyValues(str(out))["write"], "denied") << str(out);
    // RESTRICTED granted write access: the write passes both checks.
    ASSERT_FALSE(grant(dir.path, restrictedSid, windows::FILE_ALL_ACCESS_, windows::SUB_CONTAINERS_AND_OBJECTS_INHERIT_));
    auto cmd2 = helperCommand("xsys-write", {dir.join("granted")});
    cmd2->SysProcAttr = sys;
    auto [out2, err2] = cmd2->Output();
    ASSERT_FALSE(err2) << err2;
    EXPECT_EQ(keyValues(str(out2))["write"], "ok") << str(out2);
    t.Close();
    self.Close();
}

// Security descriptors from and to SDDL.
TEST(GoXSysWindows, SecurityDescriptorFromString) {
    const std::string sddl = "O:BAG:SYD:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;AC)";
    auto [sd, err] = windows::SecurityDescriptorFromString(sddl);
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(sd->IsValid());
    auto [ctl, rev, cerr] = sd->Control();
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_TRUE(ctl & windows::SE_DACL_PRESENT_);
    EXPECT_TRUE(ctl & windows::SE_DACL_PROTECTED_);
    EXPECT_TRUE(ctl & windows::SE_SELF_RELATIVE_);
    EXPECT_EQ(rev, 1u);
    auto [owner, od, oerr] = sd->Owner();
    ASSERT_FALSE(oerr) << oerr;
    EXPECT_EQ(owner->String(), "S-1-5-32-544");
    auto [group, gd, gerr] = sd->Group();
    ASSERT_FALSE(gerr) << gerr;
    EXPECT_EQ(group->String(), "S-1-5-18");
    auto [dacl, dd, derr] = sd->DACL();
    ASSERT_FALSE(derr) << derr;
    ASSERT_TRUE(dacl);
    EXPECT_EQ(dacl->AceCount(), 3);
    auto [aapSid, aerr] = windows::CreateWellKnownSid(windows::WinBuiltinAnyPackageSid);
    ASSERT_FALSE(aerr) << aerr;
    const windows::ACCESS_ALLOWED_ACE* ace = findAce(dacl, aapSid);
    ASSERT_TRUE(ace);
    EXPECT_EQ(ace->Header.AceType, windows::ACCESS_ALLOWED_ACE_TYPE_);
    EXPECT_EQ(ace->Mask, 0x1200a9u);
    EXPECT_EQ(ace->Header.AceFlags & windows::VALID_INHERIT_FLAGS_,
              windows::OBJECT_INHERIT_ACE_ | windows::CONTAINER_INHERIT_ACE_);
    // No SACL.
    auto [sacl, sd2, serr] = sd->SACL();
    EXPECT_EQ(serr, windows::ERROR_OBJECT_NOT_FOUND_);
    // And back to SDDL, which round-trips.
    auto [sd3, err3] = windows::SecurityDescriptorFromString(std::string(sd->String().view()));
    ASSERT_FALSE(err3) << err3;
    EXPECT_EQ(sd3->String(), sd->String());
    auto [bad, badErr] = windows::SecurityDescriptorFromString("D:(X;;;)");
    EXPECT_TRUE(badErr);
}

// A directory's DACL: an inheritable entry for ALL APPLICATION PACKAGES
// added to it, which its files inherit, and a protected DACL.
TEST(GoXSysWindows, NamedSecurityInfo) {
    tempDir dir("TestNamedSecurityInfo");
    auto [aapSid, aerr] = windows::CreateWellKnownSid(windows::WinBuiltinAnyPackageSid);
    ASSERT_FALSE(aerr) << aerr;
    auto [sd, err] = windows::GetNamedSecurityInfo(dir.path, windows::SE_FILE_OBJECT_,
                                                   windows::DACL_SECURITY_INFORMATION_ |
                                                       windows::OWNER_SECURITY_INFORMATION_);
    ASSERT_FALSE(err) << err;
    auto [owner, od, oerr] = sd->Owner();
    ASSERT_FALSE(oerr) << oerr;
    EXPECT_TRUE(owner && owner->IsValid());
    auto [dacl, dd, derr] = sd->DACL();
    ASSERT_FALSE(derr) << derr;
    EXPECT_FALSE(findAce(dacl, aapSid));

    ASSERT_FALSE(grant(dir.path, aapSid, windows::FILE_GENERIC_READ_ | windows::FILE_GENERIC_EXECUTE_,
                       windows::SUB_CONTAINERS_AND_OBJECTS_INHERIT_));
    auto [sd2, err2] = windows::GetNamedSecurityInfo(dir.path, windows::SE_FILE_OBJECT_,
                                                     windows::DACL_SECURITY_INFORMATION_);
    ASSERT_FALSE(err2) << err2;
    auto [dacl2, dd2, derr2] = sd2->DACL();
    ASSERT_FALSE(derr2) << derr2;
    const windows::ACCESS_ALLOWED_ACE* ace = findAce(dacl2, aapSid);
    if (!ace && isWine()) {
        GTEST_SKIP() << "wine keeps no file DACL but what its Unix mode bits say (the ACL set was "
                        "accepted; read back: "
                     << sd2->String() << ")";
    }
    ASSERT_TRUE(ace) << sd2->String();
    EXPECT_EQ(ace->Mask, windows::FILE_GENERIC_READ_ | windows::FILE_GENERIC_EXECUTE_);
    EXPECT_EQ(ace->Header.AceFlags & (windows::OBJECT_INHERIT_ACE_ | windows::CONTAINER_INHERIT_ACE_),
              windows::OBJECT_INHERIT_ACE_ | windows::CONTAINER_INHERIT_ACE_);

    // A file made in the directory inherits the entry.
    std::string file = dir.join("f");
    ASSERT_FALSE(os::WriteFile(file, as_bytes("x"), 0666));
    auto [fsd, ferr] = windows::GetNamedSecurityInfo(file, windows::SE_FILE_OBJECT_, windows::DACL_SECURITY_INFORMATION_);
    ASSERT_FALSE(ferr) << ferr;
    auto [fdacl, fdd, fderr] = fsd->DACL();
    ASSERT_FALSE(fderr) << fderr;
    const windows::ACCESS_ALLOWED_ACE* face = findAce(fdacl, aapSid);
    ASSERT_TRUE(face) << fsd->String();
    EXPECT_TRUE(face->Header.AceFlags & windows::INHERITED_ACE_) << fsd->String();

    // Revoked, it's gone.
    ASSERT_FALSE(revoke(dir.path, aapSid));
    auto [sd3, err3] = windows::GetNamedSecurityInfo(dir.path, windows::SE_FILE_OBJECT_,
                                                     windows::DACL_SECURITY_INFORMATION_);
    ASSERT_FALSE(err3) << err3;
    auto [dacl3, dd3, derr3] = sd3->DACL();
    ASSERT_FALSE(derr3) << derr3;
    EXPECT_FALSE(findAce(dacl3, aapSid)) << sd3->String();

    // A protected DACL of its own: SYSTEM only.
    auto [system, serr] = windows::CreateWellKnownSid(windows::WinLocalSystemSid);
    ASSERT_FALSE(serr) << serr;
    windows::EXPLICIT_ACCESS_ ea;
    ea.AccessPermissions = windows::FILE_ALL_ACCESS_;
    ea.AccessMode = windows::SET_ACCESS_;
    ea.Inheritance = windows::NO_INHERITANCE_;
    ea.Trustee.TrusteeForm = windows::TRUSTEE_IS_SID_;
    ea.Trustee.TrusteeType = windows::TRUSTEE_IS_USER_;
    ea.Trustee.TrusteeValue = windows::TrusteeValueFromSID(system);
    auto [acl, aclErr] = windows::ACLFromEntries(std::span(&ea, 1), nullptr);
    ASSERT_FALSE(aclErr) << aclErr;
    EXPECT_EQ(acl->AceCount(), 1);
    ASSERT_FALSE(windows::SetNamedSecurityInfo(
        file, windows::SE_FILE_OBJECT_,
        windows::DACL_SECURITY_INFORMATION_ | windows::PROTECTED_DACL_SECURITY_INFORMATION_, nullptr, nullptr, acl,
        nullptr));
    auto [psd, perr] = windows::GetNamedSecurityInfo(file, windows::SE_FILE_OBJECT_, windows::DACL_SECURITY_INFORMATION_);
    ASSERT_FALSE(perr) << perr;
    auto [ctl, rev, cerr] = psd->Control();
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_TRUE(ctl & windows::SE_DACL_PROTECTED_) << psd->String();
    auto [pdacl, pdd, pderr] = psd->DACL();
    ASSERT_FALSE(pderr) << pderr;
    ASSERT_TRUE(pdacl);
    EXPECT_EQ(pdacl->AceCount(), 1) << psd->String();
    EXPECT_TRUE(findAce(pdacl, system));
    // Restore access for the cleanup: the user's own.
    auto [u, uerr] = windows::GetCurrentProcessToken().GetTokenUser();
    ASSERT_FALSE(uerr) << uerr;
    ea.Trustee.TrusteeValue = windows::TrusteeValueFromSID(u.User.Sid);
    auto [acl2, acl2Err] = windows::ACLFromEntries(std::span(&ea, 1), nullptr);
    ASSERT_FALSE(acl2Err) << acl2Err;
    EXPECT_FALSE(windows::SetNamedSecurityInfo(file, windows::SE_FILE_OBJECT_,
                                               windows::DACL_SECURITY_INFORMATION_ |
                                                   windows::UNPROTECTED_DACL_SECURITY_INFORMATION_,
                                               nullptr, nullptr, acl2, nullptr));

    auto [nsd, nerr] = windows::GetNamedSecurityInfo(dir.join("missing"), windows::SE_FILE_OBJECT_,
                                                     windows::DACL_SECURITY_INFORMATION_);
    EXPECT_TRUE(errors::Is(nerr, fs::ErrNotExist)) << nerr;
}

// Go's TestJobObjectInfo (x/sys/windows/syscall_windows_test.go).
TEST(GoXSysWindows, JobObjectInfo) {
    job jo;
    ASSERT_FALSE(jo.err) << "CreateJobObject failed: " << jo.err;
    windows::JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectExtendedLimitInformation, &info,
                                                    sizeof(info), nullptr))
        << "QueryInformationJobObject failed";
    const uintptr wantMemLimit = 4 * 1024;
    info.BasicLimitInformation.LimitFlags |= windows::JOB_OBJECT_LIMIT_PROCESS_MEMORY_;
    info.ProcessMemoryLimit = wantMemLimit;
    ASSERT_FALSE(jo.setLimits(info)) << "SetInformationJobObject failed";
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectExtendedLimitInformation, &info,
                                                    sizeof(info), nullptr))
        << "QueryInformationJobObject failed";
    if (info.ProcessMemoryLimit != wantMemLimit && isWine()) {
        GTEST_SKIP() << "wine keeps no process memory limit of a job (it reads back "
                     << info.ProcessMemoryLimit << ")";
    }
    EXPECT_EQ(info.ProcessMemoryLimit, wantMemLimit);
}

// A process started with SysProcAttr.JobObject is in the job when its
// first instruction runs; closing the job's last handle with
// KILL_ON_JOB_CLOSE ends it and its children.
TEST(GoXSysWindows, JobObjectKillOnJobClose) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    windows::JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    info.BasicLimitInformation.LimitFlags = windows::JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE_;
    ASSERT_FALSE(jo.setLimits(info));
    syscall::SysProcAttr sys;
    sys.JobObject = jo.h;
    started p = start("xsys-spawn", sys);
    ASSERT_FALSE(p.err) << p.err;
    auto kv = keyValues(p.line());
    ASSERT_TRUE(kv.contains("pid")) << kv["error"];
    int child = std::stoi(kv["pid"]);
    bool in = false;
    auto [ph, oerr] = windows::OpenProcess(syscall::PROCESS_QUERY_INFORMATION_, false,
                                           static_cast<uint32>(p.cmd->Process->Pid));
    ASSERT_FALSE(oerr) << oerr;
    error jerr = windows::IsProcessInJob(ph, jo.h, &in);
    ASSERT_FALSE(jerr) << jerr;
    EXPECT_TRUE(in);
    windows::CloseHandle(ph);
    windows::JOBOBJECT_BASIC_ACCOUNTING_INFORMATION acct;
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectBasicAccountingInformation, &acct,
                                                    sizeof(acct), nullptr));
    EXPECT_EQ(acct.ActiveProcesses, 2u);  // the helper and its child
    EXPECT_EQ(acct.TotalProcesses, 2u);

    // The helper would sleep for a minute: it ends at once. (Its exit code
    // isn't checked: Windows doesn't document it for KILL_ON_JOB_CLOSE,
    // wine's is 0.)
    auto t0 = time::Now();
    ASSERT_FALSE(windows::CloseHandle(jo.h));
    jo.h = 0;
    p.cmd->Wait();
    EXPECT_LT(time::Since(t0), 30 * time::Second) << "the job's process should have been killed";
    EXPECT_TRUE(ended(child, 10 * time::Second)) << "the child of the job's process is still running";
}

// TerminateJobObject ends the job's processes with its exit code.
TEST(GoXSysWindows, TerminateJobObject) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    syscall::SysProcAttr sys;
    sys.JobObject = jo.h;
    started p = start("xsys-spawn", sys);
    ASSERT_FALSE(p.err) << p.err;
    auto kv = keyValues(p.line());
    ASSERT_TRUE(kv.contains("pid")) << kv["error"];
    int child = std::stoi(kv["pid"]);
    ASSERT_FALSE(windows::TerminateJobObject(jo.h, 7));
    error werr = p.cmd->Wait();
    ASSERT_TRUE(werr);
    ASSERT_TRUE(p.cmd->ProcessState);
    EXPECT_EQ(p.cmd->ProcessState->ExitCode(), 7);
    EXPECT_TRUE(ended(child, 10 * time::Second));
}

// The helper sees itself in a job from its start.
TEST(GoXSysWindows, StartProcessInJob) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    syscall::SysProcAttr sys;
    sys.JobObject = jo.h;
    auto cmd = helperCommand("xsys-whoami");
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(keyValues(str(out))["injob"], "true") << str(out);
    // Without a job, it isn't in this one.
    auto cmd2 = helperCommand("xsys-whoami");
    auto [out2, err2] = cmd2->Output();
    ASSERT_FALSE(err2) << err2;
    windows::JOBOBJECT_BASIC_ACCOUNTING_INFORMATION acct;
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectBasicAccountingInformation, &acct,
                                                    sizeof(acct), nullptr));
    EXPECT_EQ(acct.TotalProcesses, 1u);
    EXPECT_EQ(acct.ActiveProcesses, 0u);
    // A job handle that isn't one: StartProcess fails, and the process,
    // which never ran, is gone.
    syscall::SysProcAttr bad;
    bad.JobObject = windows::GetCurrentProcessToken().Value;
    auto cmd3 = helperCommand("xsys-whoami");
    cmd3->SysProcAttr = bad;
    EXPECT_TRUE(cmd3->Start());
    // JobObject with CREATE_SUSPENDED_: refused, as the process could never
    // be resumed.
    syscall::SysProcAttr suspended;
    suspended.JobObject = jo.h;
    suspended.CreationFlags = windows::CREATE_SUSPENDED_;
    auto cmd4 = helperCommand("xsys-whoami");
    cmd4->SysProcAttr = suspended;
    error startErr = cmd4->Start();
    EXPECT_TRUE(errors::Is(startErr, syscall::EINVAL_)) << startErr;
}

// JOB_OBJECT_LIMIT_ACTIVE_PROCESS_: a process beyond the limit can't join.
TEST(GoXSysWindows, JobObjectActiveProcessLimit) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    windows::JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    info.BasicLimitInformation.LimitFlags =
        windows::JOB_OBJECT_LIMIT_ACTIVE_PROCESS_ | windows::JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE_;
    info.BasicLimitInformation.ActiveProcessLimit = 1;
    ASSERT_FALSE(jo.setLimits(info));
    windows::JOBOBJECT_EXTENDED_LIMIT_INFORMATION got;
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectExtendedLimitInformation, &got,
                                                    sizeof(got), nullptr));
    if (got.BasicLimitInformation.ActiveProcessLimit != 1 && isWine()) {
        GTEST_SKIP() << "wine keeps no active process limit of a job";
    }
    EXPECT_EQ(got.BasicLimitInformation.ActiveProcessLimit, 1u);
    syscall::SysProcAttr sys;
    sys.JobObject = jo.h;
    started p = start("xsys-sleep", sys);
    ASSERT_FALSE(p.err) << p.err;
    auto cmd = helperCommand("xsys-whoami");
    cmd->SysProcAttr = sys;
    error err = cmd->Start();
    if (!err && isWine()) {
        cmd->Wait();
        p.cmd->Process->Kill();
        p.cmd->Wait();
        GTEST_SKIP() << "wine doesn't enforce a job's active process limit";
    }
    EXPECT_TRUE(err) << "a second process joined a job limited to one";
    p.cmd->Process->Kill();
    p.cmd->Wait();
}

// JOB_OBJECT_LIMIT_AFFINITY_: the job's processes run on its processors.
TEST(GoXSysWindows, JobObjectAffinity) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    windows::JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    info.BasicLimitInformation.LimitFlags = windows::JOB_OBJECT_LIMIT_AFFINITY_;
    info.BasicLimitInformation.Affinity = 1;  // the first processor
    ASSERT_FALSE(jo.setLimits(info));
    syscall::SysProcAttr sys;
    sys.JobObject = jo.h;
    auto cmd = helperCommand("xsys-whoami");
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    std::string got = keyValues(str(out))["affinity"];
    if (got != "1" && isWine()) GTEST_SKIP() << "wine doesn't apply a job's affinity to its processes (got " << got << ")";
    EXPECT_EQ(got, "1") << str(out);
}

// The CPU rate of a job (JobObjectCpuRateControlInformation), Windows 8
// and later.
TEST(GoXSysWindows, JobObjectCpuRate) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    windows::JOBOBJECT_CPU_RATE_CONTROL_INFORMATION rate;
    rate.ControlFlags = windows::JOB_OBJECT_CPU_RATE_CONTROL_ENABLE_ | windows::JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP_;
    rate.Value = 5000;  // 50%
    auto [ok, err] = windows::SetInformationJobObject(jo.h, windows::JobObjectCpuRateControlInformation, &rate,
                                                      sizeof(rate));
    if (err && isWine()) GTEST_SKIP() << "wine has no CPU rate control of jobs: " << err;
    ASSERT_FALSE(err) << err;
    windows::JOBOBJECT_CPU_RATE_CONTROL_INFORMATION got;
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectCpuRateControlInformation, &got,
                                                    sizeof(got), nullptr));
    EXPECT_EQ(got.ControlFlags, rate.ControlFlags);
    EXPECT_EQ(got.Value, 5000u);
}

// A job's processor groups and their processors
// (JobObjectGroupInformationEx), Windows 10 and later.
TEST(GoXSysWindows, JobObjectGroupAffinity) {
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    windows::GROUP_AFFINITY ga;
    ga.Group = 0;
    ga.Mask = 1;
    auto [ok, err] = windows::SetInformationJobObject(jo.h, windows::JobObjectGroupInformationEx, &ga, sizeof(ga));
    if (err && isWine()) GTEST_SKIP() << "wine has no processor groups of jobs: " << err;
    ASSERT_FALSE(err) << err;
    windows::GROUP_AFFINITY got;
    uint32 n = 0;
    ASSERT_FALSE(windows::QueryInformationJobObject(jo.h, windows::JobObjectGroupInformationEx, &got, sizeof(got), &n));
    EXPECT_EQ(n, sizeof(got));
    EXPECT_EQ(got.Mask, 1u);
}

// CTRL_BREAK_EVENT to a process group in a job, then the job terminated:
// how a sandbox ends a job that ran out of time.
TEST(GoXSysWindows, CtrlBreakThenTerminateJob) {
    if (::GetConsoleCP() == 0) GTEST_SKIP() << "no console to send Ctrl+Break in";
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    syscall::SysProcAttr sys;
    sys.JobObject = jo.h;
    sys.CreationFlags = windows::CREATE_NEW_PROCESS_GROUP_;
    started p = start("xsys-interrupt", sys);
    ASSERT_FALSE(p.err) << p.err;
    auto ready = p.lineWithin(30 * time::Second);
    if (!ready) windows::TerminateJobObject(jo.h, 1);
    ASSERT_EQ(ready.value_or("(nothing)"), "ready");
    ASSERT_FALSE(windows::GenerateConsoleCtrlEvent(windows::CTRL_BREAK_EVENT_, static_cast<uint32>(p.cmd->Process->Pid)));
    auto got = p.lineWithin(10 * time::Second);
    // It ignores the event, or never got it: the job ends it.
    ASSERT_FALSE(windows::TerminateJobObject(jo.h, 1));
    error werr = p.cmd->Wait();
    ASSERT_TRUE(werr);
    EXPECT_EQ(p.cmd->ProcessState->ExitCode(), 1);
    if (!got && isWine()) GTEST_SKIP() << "wine didn't deliver CTRL_BREAK_EVENT to the process group in 10 s";
    EXPECT_EQ(got.value_or("(nothing)"), "interrupt=interrupt");
}

// A console's modes: GetConsoleMode fails on what isn't a console (how
// x/term tells one), and SetConsoleMode changes them, virtual terminal
// processing on a screen buffer and echo alone on an input handle, which
// GetConsoleMode reads back.
TEST(GoXSysWindows, ConsoleMode) {
    auto [r, w, perr] = os::Pipe();
    ASSERT_FALSE(perr) << perr;
    uint32 mode = 0;
    EXPECT_TRUE(windows::GetConsoleMode(windows::Handle(w->Fd()), &mode)) << "a pipe isn't a console";
    r->Close();
    w->Close();

    auto [out, oerr] = os::OpenFile("CONOUT$", os::O_RDWR_, 0);
    if (oerr) GTEST_SKIP() << "no console: CONOUT$ can't be opened: " << oerr;
    uint32 saved = 0;
    ASSERT_FALSE(windows::GetConsoleMode(windows::Handle(out->Fd()), &saved));
    error verr = windows::SetConsoleMode(windows::Handle(out->Fd()), saved | windows::ENABLE_VIRTUAL_TERMINAL_PROCESSING_);
    if (verr) {
        EXPECT_TRUE(errors::Is(verr, windows::ERROR_INVALID_PARAMETER_)) << verr;
    } else {
        uint32 now = 0;
        ASSERT_FALSE(windows::GetConsoleMode(windows::Handle(out->Fd()), &now));
        EXPECT_TRUE(now & windows::ENABLE_VIRTUAL_TERMINAL_PROCESSING_) << now;
    }
    ASSERT_FALSE(windows::SetConsoleMode(windows::Handle(out->Fd()), saved));
    uint32 back = 0;
    ASSERT_FALSE(windows::GetConsoleMode(windows::Handle(out->Fd()), &back));
    EXPECT_EQ(back, saved);
    out->Close();

    auto [in, ierr] = os::OpenFile("CONIN$", os::O_RDWR_, 0);
    if (ierr) GTEST_SKIP() << "CONIN$ can't be opened: " << ierr;
    ASSERT_FALSE(windows::GetConsoleMode(windows::Handle(in->Fd()), &saved));
    ASSERT_FALSE(windows::SetConsoleMode(windows::Handle(in->Fd()), saved & ~windows::ENABLE_ECHO_INPUT_));
    ASSERT_FALSE(windows::GetConsoleMode(windows::Handle(in->Fd()), &back));
    EXPECT_FALSE(back & windows::ENABLE_ECHO_INPUT_) << back;
    EXPECT_EQ(back & windows::ENABLE_LINE_INPUT_, saved & windows::ENABLE_LINE_INPUT_) << "line input stays as it was";
    ASSERT_FALSE(windows::SetConsoleMode(windows::Handle(in->Fd()), saved));
    ASSERT_FALSE(windows::GetConsoleMode(windows::Handle(in->Fd()), &back));
    EXPECT_EQ(back, saved);
    in->Close();
}

// svc: the test program isn't a service (its parent isn't services.exe),
// and connecting it to the SCM fails as StartServiceCtrlDispatcher does
// for a process that the SCM didn't start
// (ERROR_FAILED_SERVICE_CONTROLLER_CONNECT); Stopped then does nothing.
// Running as a service is tested in Jolt (tests/cli/service_test.cpp),
// with sc.exe, which needs an administrator.
TEST(GoXSysWindows, SvcOutsideAService) {
    auto [is, err] = svc::IsWindowsService();
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(is);
    error serr = svc::Start();
    ASSERT_TRUE(serr);
    auto* en = errors::As<syscall::Errno>(serr);
    ASSERT_TRUE(en) << serr;
    EXPECT_EQ(en->Code, 1063) << serr;  // ERROR_FAILED_SERVICE_CONTROLLER_CONNECT
    svc::Stopped(0);
    EXPECT_TRUE(svc::Start()) << "once per process";
}

// AppContainer SIDs are derived from the name, profile or not.
TEST(GoXSysWindows, DeriveAppContainerSid) {
    auto [sid, err] = windows::DeriveAppContainerSidFromAppContainerName("gopp.test.derive");
    if (err && isWine()) GTEST_SKIP() << "wine has no AppContainers: " << err;
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(strings::HasPrefix(sid->String(), "S-1-15-2-")) << sid->String();
    EXPECT_EQ(sid->SubAuthorityCount(), 8);
    auto [sid2, err2] = windows::DeriveAppContainerSidFromAppContainerName("gopp.test.derive");
    ASSERT_FALSE(err2) << err2;
    EXPECT_TRUE(sid2->Equals(sid));
    auto [sid3, err3] = windows::DeriveAppContainerSidFromAppContainerName("gopp.test.other");
    ASSERT_FALSE(err3) << err3;
    EXPECT_FALSE(sid3->Equals(sid));
}

namespace {

// A new AppContainer profile, deleted at the end of the test.
struct appContainer {
    std::string name;
    ptr<windows::SID> sid;
    error err;
    explicit appContainer(std::string_view prefix) {
        name = std::format("{}.{}.{}", prefix, windows::GetCurrentProcessId(), time::Now().UnixNano());
        std::tie(sid, err) = windows::CreateAppContainerProfile(name, name, "go++ test", {});
    }
    ~appContainer() {
        if (!err) windows::DeleteAppContainerProfile(name);
    }
};

}  // namespace

TEST(GoXSysWindows, AppContainerProfile) {
    appContainer ac("gopp.test.profile");
    if (ac.err && isWine()) GTEST_SKIP() << "wine has no AppContainer profiles: " << ac.err;
    // Deleting a profile that doesn't exist succeeds.
    EXPECT_FALSE(windows::DeleteAppContainerProfile(ac.name + ".none"));
    ASSERT_FALSE(ac.err) << ac.err;
    auto [derived, derr] = windows::DeriveAppContainerSidFromAppContainerName(ac.name);
    ASSERT_FALSE(derr) << derr;
    EXPECT_TRUE(derived->Equals(ac.sid));
    auto [again, aerr] = windows::CreateAppContainerProfile(ac.name, ac.name, "go++ test", {});
    EXPECT_EQ(aerr, windows::ERROR_ALREADY_EXISTS_);
    EXPECT_TRUE(errors::Is(aerr, fs::ErrExist));
    EXPECT_FALSE(again);
}

// A process in an AppContainer (SECURITY_CAPABILITIES through
// SysProcAttr's ProcThreadAttributes) and a job: its token says so.
TEST(GoXSysWindows, AppContainerProcess) {
    appContainer ac("gopp.test.process");
    if (ac.err && isWine()) GTEST_SKIP() << "wine has no AppContainer profiles: " << ac.err;
    ASSERT_FALSE(ac.err) << ac.err;
    // The AppContainer must be able to read and run the test program.
    std::string exe(go_helper::executable().view());
    ASSERT_FALSE(grant(exe, ac.sid, windows::FILE_GENERIC_READ_ | windows::FILE_GENERIC_EXECUTE_,
                       windows::NO_INHERITANCE_));
    struct revoker {
        std::string exe;
        ptr<windows::SID> sid;
        ~revoker() { revoke(exe, sid); }
    } rev{exe, ac.sid};
    tempDir dir("TestAppContainerProcess");
    ASSERT_FALSE(grant(dir.path, ac.sid, windows::FILE_ALL_ACCESS_, windows::SUB_CONTAINERS_AND_OBJECTS_INHERIT_));

    windows::SECURITY_CAPABILITIES caps;
    caps.AppContainerSid = ac.sid;
    job jo;
    ASSERT_FALSE(jo.err) << jo.err;
    syscall::SysProcAttr sys;
    sys.ProcThreadAttributes = {caps.ProcThreadAttribute()};
    sys.JobObject = jo.h;
    auto cmd = helperCommand("xsys-whoami");
    cmd->SysProcAttr = sys;
    cmd->Dir = dir.path;
    auto [out, err] = cmd->Output();
    ASSERT_FALSE(err) << err;
    auto kv = keyValues(str(out));
    EXPECT_EQ(kv["appcontainer"], "true") << str(out);
    EXPECT_EQ(kv["appcontainersid"], std::string(ac.sid->String().view())) << str(out);
    EXPECT_EQ(kv["injob"], "true") << str(out);
    // Low integrity, as every AppContainer.
    EXPECT_EQ(kv["integrity"], "S-1-16-4096") << str(out);

    // It writes where its SID is granted, not elsewhere.
    auto cmd2 = helperCommand("xsys-write", {dir.join("granted")});
    cmd2->SysProcAttr = sys;
    auto [out2, err2] = cmd2->Output();
    ASSERT_FALSE(err2) << err2;
    EXPECT_EQ(keyValues(str(out2))["write"], "ok") << str(out2);
    tempDir other("TestAppContainerProcessOther");
    auto cmd3 = helperCommand("xsys-write", {other.join("denied")});
    cmd3->SysProcAttr = sys;
    auto [out3, err3] = cmd3->Output();
    ASSERT_FALSE(err3) << err3;
    EXPECT_EQ(keyValues(str(out3))["write"], "denied") << str(out3);
}

// File identities: Stat, Lstat and File.Stat of one file are the same
// file (os.SameFile), and so is a hard link; the 128-bit file id agrees.
TEST(GoXSysWindows, FileIdentity) {
    tempDir dir("TestFileIdentity");
    std::string a = dir.join("a"), b = dir.join("b"), link = dir.join("link");
    ASSERT_FALSE(os::WriteFile(a, as_bytes("a"), 0666));
    ASSERT_FALSE(os::WriteFile(b, as_bytes("b"), 0666));
    ASSERT_FALSE(os::Link(a, link));
    auto [sa, e1] = os::Stat(a);
    ASSERT_FALSE(e1) << e1;
    auto [la, e2] = os::Lstat(a);
    ASSERT_FALSE(e2) << e2;
    auto [sl, e3] = os::Stat(link);
    ASSERT_FALSE(e3) << e3;
    auto [sb, e4] = os::Stat(b);
    ASSERT_FALSE(e4) << e4;
    auto [f, e5] = os::Open(a);
    ASSERT_FALSE(e5) << e5;
    auto [fa, e6] = f->Stat();
    ASSERT_FALSE(e6) << e6;
    EXPECT_TRUE(os::SameFile(sa, la));
    EXPECT_TRUE(os::SameFile(sa, fa));
    EXPECT_TRUE(os::SameFile(la, sl));
    EXPECT_FALSE(os::SameFile(sa, sb));

    windows::ByHandleFileInformation d;
    ASSERT_FALSE(windows::GetFileInformationByHandle(f->Fd(), &d));
    EXPECT_EQ(d.NumberOfLinks, 2u);
    auto [g, e7] = os::Open(link);
    ASSERT_FALSE(e7) << e7;
    windows::ByHandleFileInformation dl;
    ASSERT_FALSE(windows::GetFileInformationByHandle(g->Fd(), &dl));
    EXPECT_EQ(d.VolumeSerialNumber, dl.VolumeSerialNumber);
    EXPECT_EQ(d.FileIndexHigh, dl.FileIndexHigh);
    EXPECT_EQ(d.FileIndexLow, dl.FileIndexLow);
    windows::FILE_ID_INFO ia, il;
    error ierr = windows::GetFileInformationByHandleEx(f->Fd(), windows::FileIdInfo, &ia, sizeof(ia));
    if (!ierr) {
        ASSERT_FALSE(windows::GetFileInformationByHandleEx(g->Fd(), windows::FileIdInfo, &il, sizeof(il)));
        EXPECT_EQ(ia.VolumeSerialNumber, il.VolumeSerialNumber);
        EXPECT_EQ(std::memcmp(ia.FileId, il.FileId, sizeof(ia.FileId)), 0);
    }
    f->Close();
    g->Close();
    if (ierr && isWine()) GTEST_SKIP() << "wine has no FileIdInfo: " << ierr;
    EXPECT_FALSE(ierr) << ierr;
}

// Semaphores: make's jobserver on Windows, one count per free slot, taken
// by waiting and given back by releasing.
TEST(GoXSysWindows, NamedSemaphore) {
    using namespace gopp::windows;
    const std::string name = "gopp_test_semaphore_" + std::to_string(gopp::windows::GetCurrentProcessId());
    auto [s, err] = CreateSemaphore(nullptr, 2, 8, name);
    ASSERT_FALSE(err) << err;
    auto [o, oerr] = OpenSemaphore(SYNCHRONIZE_ | SEMAPHORE_MODIFY_STATE_, false, name);
    ASSERT_FALSE(oerr) << oerr;
    // Two counts are free: two waits take them, a third times out.
    EXPECT_EQ(WaitForSingleObject(o, 0).first, WAIT_OBJECT_0_);
    EXPECT_EQ(WaitForSingleObject(o, 0).first, WAIT_OBJECT_0_);
    EXPECT_EQ(WaitForSingleObject(o, 10).first, WAIT_TIMEOUT_);
    int32 prev = -1;
    ASSERT_FALSE(ReleaseSemaphore(o, 1, &prev));
    EXPECT_EQ(prev, 0);
    ASSERT_FALSE(ReleaseSemaphore(s, 1, &prev));
    EXPECT_EQ(prev, 1);
    // More than its maximum: ERROR_TOO_MANY_POSTS_.
    EXPECT_TRUE(gopp::errors::Is(ReleaseSemaphore(s, 7, nullptr), ERROR_TOO_MANY_POSTS_));
    EXPECT_FALSE(CloseHandle(o));
    EXPECT_FALSE(CloseHandle(s));
    // Once closed, the name finds nothing.
    auto [g, gerr] = OpenSemaphore(SYNCHRONIZE_, false, name);
    EXPECT_TRUE(gopp::errors::Is(gerr, ERROR_FILE_NOT_FOUND_)) << gerr;
    if (!gerr) CloseHandle(g);
}

// A named pipe served through a completion port: the client's connection, its
// message, and the server's empty message, which the client reads as the end.
TEST(GoXSysWindows, NamedPipeOnACompletionPort) {
    using namespace gopp::windows;
    const std::string name = "\\\\.\\pipe\\gopp-test-" + std::to_string(gopp::windows::GetCurrentProcessId());
    auto [server, err] = CreateNamedPipe(name, PIPE_ACCESS_DUPLEX_ | FILE_FLAG_OVERLAPPED_ | FILE_FLAG_FIRST_PIPE_INSTANCE_,
                                         PIPE_TYPE_MESSAGE_, PIPE_UNLIMITED_INSTANCES_, 4096, 4096, 0, nullptr);
    ASSERT_FALSE(err) << err;
    auto [port, perr] = CreateIoCompletionPort(server, 0, 7, 1);
    ASSERT_FALSE(perr) << perr;
    Overlapped connect, read, write;
    ASSERT_TRUE(gopp::errors::Is(ConnectNamedPipe(server, &connect), ERROR_IO_PENDING_));
    auto [client, cerr] = CreateFile(name, GENERIC_READ_ | GENERIC_WRITE_, 0, nullptr, OPEN_EXISTING_, 0, 0);
    ASSERT_FALSE(cerr) << cerr;
    uint32 n = 0;
    uintptr key = 0;
    Overlapped* o = nullptr;
    ASSERT_FALSE(GetQueuedCompletionStatus(port, &n, &key, &o, 10000));
    EXPECT_EQ(o, &connect);
    EXPECT_EQ(key, 7u);
    byte in[16], out[16];
    EXPECT_TRUE(gopp::errors::Is(ReadFile(server, in, nullptr, &read), ERROR_IO_PENDING_));
    const byte hi[] = {'h', 'i'};
    ASSERT_FALSE(WriteFile(client, hi, &n, nullptr));
    EXPECT_EQ(n, 2u);
    ASSERT_FALSE(GetQueuedCompletionStatus(port, &n, &key, &o, 10000));
    EXPECT_EQ(o, &read);
    EXPECT_EQ(n, 2u);
    EXPECT_EQ(in[1], 'i');
    ASSERT_FALSE(WriteFile(server, {}, nullptr, &write));
    n = 1;
    EXPECT_FALSE(ReadFile(client, out, &n, nullptr));
    EXPECT_EQ(n, 0u);
    // What the client hasn't read lowers what the server can write.
    ASSERT_FALSE(WriteFile(server, hi, &n, nullptr));
    auto [info, ierr] = NtQueryPipeLocalInformation(server);
    ASSERT_FALSE(ierr) << ierr;
    EXPECT_EQ(info.OutboundQuota, 4096u);
    if (!isWine()) {  // wine reports no change
        EXPECT_LT(info.WriteQuotaAvailable, info.OutboundQuota);
    }
    EXPECT_FALSE(CloseHandle(client));
    EXPECT_FALSE(CloseHandle(server));
    EXPECT_FALSE(CloseHandle(port));
}

// An instance serves one client after another, and I/O that is done at once
// queues no completion when asked not to.
TEST(GoXSysWindows, NamedPipeServesAnotherClient) {
    using namespace gopp::windows;
    const std::string name = "\\\\.\\pipe\\gopp-again-" + std::to_string(gopp::windows::GetCurrentProcessId());
    auto [server, err] = CreateNamedPipe(name, PIPE_ACCESS_DUPLEX_ | FILE_FLAG_OVERLAPPED_, PIPE_TYPE_MESSAGE_, 1, 4096, 4096, 0, nullptr);
    ASSERT_FALSE(err) << err;
    auto [port, perr] = CreateIoCompletionPort(server, 0, 7, 1);
    ASSERT_FALSE(perr) << perr;
    ASSERT_FALSE(SetFileCompletionNotificationModes(server, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS_));
    for (int k = 0; k < 2; ++k) {
        Overlapped connect, write;
        uint32 n = 0;
        uintptr key = 0;
        Overlapped* o = nullptr;
        ASSERT_TRUE(gopp::errors::Is(ConnectNamedPipe(server, &connect), ERROR_IO_PENDING_));
        auto [client, cerr] = CreateFile(name, GENERIC_READ_, 0, nullptr, OPEN_EXISTING_, 0, 0);
        ASSERT_FALSE(cerr) << cerr;
        ASSERT_FALSE(GetQueuedCompletionStatus(port, &n, &key, &o, 10000));
        EXPECT_EQ(o, &connect);
        const byte hi[] = {'h', 'i'};
        ASSERT_FALSE(WriteFile(server, hi, nullptr, &write));
        EXPECT_TRUE(GetQueuedCompletionStatus(port, &n, &key, &o, 0));
        EXPECT_EQ(o, nullptr);
        EXPECT_FALSE(CloseHandle(client));
        EXPECT_FALSE(DisconnectNamedPipe(server));
    }
    EXPECT_FALSE(CloseHandle(server));
    EXPECT_FALSE(CloseHandle(port));
}

// A junction leads to its directory, is removed alone, and is nothing where
// it can't be made.
TEST(GoXSysWindows, GetCommandLine) {
    const std::string line = str(windows::GetCommandLine());
    EXPECT_NE(line.find("gopp"), std::string::npos) << line;
}

TEST(GoXSysWindows, Junction) {
    using namespace gopp::windows;
    namespace os = gopp::os;
    auto [dir, derr] = os::MkdirTemp("", "gopp-junction");
    ASSERT_FALSE(derr) << derr;
    const std::string d = dir.str();
    ASSERT_FALSE(os::Mkdir(d + "\\to", 0777));
    ASSERT_FALSE(os::WriteFile(d + "\\to\\f", std::string("x"), 0644));
    ASSERT_FALSE(CreateJunction(d + "\\link", d + "/to"));
    auto [text, rerr] = os::ReadFile(d + "\\link\\f");
    EXPECT_FALSE(rerr) << rerr;
    EXPECT_EQ(text.size(), 1u);
    EXPECT_TRUE(CreateJunction(d + "\\link", d + "\\to"));  // it exists
    EXPECT_TRUE(CreateJunction(d + "\\none\\link", d + "\\to"));
    EXPECT_FALSE(os::Remove(d + "\\link"));
    EXPECT_FALSE(os::Stat(d + "\\to\\f").second);
    EXPECT_FALSE(os::RemoveAll(d));
}

// This logon session's own directory of device names.
TEST(GoXSysWindows, SessionDirectoryObject) {
    using namespace gopp::windows;
    auto [d, err] = NtOpenDirectoryObject("\\??", DIRECTORY_QUERY_ | DIRECTORY_TRAVERSE_);
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(CloseHandle(d));
    auto [none, nerr] = NtOpenDirectoryObject("\\gopp-no-such-directory", DIRECTORY_QUERY_);
    EXPECT_TRUE(nerr);
    if (!nerr) CloseHandle(none);
}

#endif  // _WIN32
