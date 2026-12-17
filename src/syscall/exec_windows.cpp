// Starting processes on Windows, after Go 1.27.3's syscall/exec_windows.go
// (StartProcess, makeCmdLine, createEnvBlock, joinExeDirAndFName) and the
// process calls of syscall_windows.go: CreateProcessW with an extended
// STARTUPINFO whose attribute list names the handles the process inherits
// (PROC_THREAD_ATTRIBUTE_HANDLE_LIST), so that a process started by one
// thread doesn't inherit the handles another is passing to its own.
// go++'s SysProcAttr adds more attributes (ProcThreadAttributes) and a job
// object the process joins before it runs (JobObject).
#if defined(_WIN32)

#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include "../runtime/windows.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gopp::syscall {

namespace {

gopp::error lastErr() {
    DWORD e = ::GetLastError();
    return errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

HANDLE h(Handle x) noexcept { return reinterpret_cast<HANDLE>(x); }

// Go's makeCmdLine: the arguments, each quoted by EscapeArg, joined by
// spaces.
std::string makeCmdLine(std::span<const string> args) {
    std::string b;
    for (const string& v : args) {
        if (!b.empty()) b += ' ';
        b += EscapeArg(v.view()).view();
    }
    return b;
}

// Go's envSorted: the variables sorted by their names in upper case
// (ASCII only, as in Go), as CreateProcess's documentation asks.
std::vector<std::string_view> envSorted(const slice<string>& envv) {
    std::vector<std::string_view> v;
    v.reserve(envv.size());
    for (const string& s : envv) v.push_back(s.view());
    auto upperKey = [](std::string_view kv) {
        std::size_t eq = kv.find('=');
        std::string k(eq == std::string_view::npos ? std::string_view() : kv.substr(0, eq));
        for (char& c : k)
            if ('a' <= c && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
        return k;
    };
    std::stable_sort(v.begin(), v.end(),
                     [&](std::string_view a, std::string_view b) { return upperKey(a) < upperKey(b); });
    return v;
}

// Go's createEnvBlock: the variables in UTF-16, each ended by a NUL, and
// a NUL after them; EINVAL_ if one holds a NUL.
std::pair<std::vector<uint16>, gopp::error> createEnvBlock(const slice<string>& envv) {
    if (envv.empty()) return {{0, 0}, nullptr};
    std::vector<uint16> b;
    for (std::string_view s : envSorted(envv)) {
        if (s.find('\0') != std::string_view::npos) return {{}, EINVAL_};
        auto [w, err] = UTF16FromString(s);
        if (err) return {{}, err};
        b.insert(b.end(), w.begin(), w.end());  // with its NUL
    }
    b.push_back(0);
    return {std::move(b), nullptr};
}

bool isSlash(char c) noexcept { return c == '\\' || c == '/'; }

// Go's normalizeDir.
std::pair<std::string, gopp::error> normalizeDir(std::string_view dir) {
    auto [ndir, err] = FullPath(dir);
    if (err) return {{}, err};
    std::string_view n = ndir.view();
    // dir can't be of the form \\server\share\path.
    if (n.size() > 2 && isSlash(n[0]) && isSlash(n[1])) return {{}, EINVAL_};
    return {std::string(n), nullptr};
}

char volToUpper(char ch) noexcept { return 'a' <= ch && ch <= 'z' ? static_cast<char>(ch + ('A' - 'a')) : ch; }

// Go's joinExeDirAndFName: the program p, relative to dir.
std::pair<std::string, gopp::error> joinExeDirAndFName(std::string_view dir, std::string_view p) {
    if (p.empty()) return {{}, EINVAL_};
    auto full = [](std::string_view s) -> std::pair<std::string, gopp::error> {
        auto [r, err] = FullPath(s);
        return {std::string(r.view()), err};
    };
    if (p.size() > 2 && isSlash(p[0]) && isSlash(p[1])) return {std::string(p), nullptr};  // \\server\share\path
    if (p.size() > 1 && p[1] == ':') {
        // A drive letter.
        if (p.size() == 2) return {{}, EINVAL_};
        if (isSlash(p[2])) return {std::string(p), nullptr};
        auto [d, err] = normalizeDir(dir);
        if (err) return {{}, err};
        if (volToUpper(p[0]) == volToUpper(d[0])) return full(d + "\\" + std::string(p.substr(2)));
        return full(p);
    }
    auto [d, err] = normalizeDir(dir);
    if (err) return {{}, err};
    if (isSlash(p[0])) return full(d.substr(0, 2) + std::string(p));
    return full(d + "\\" + std::string(p));
}

// Go's procThreadAttributeListContainer.
class attributeList {
public:
    explicit attributeList(DWORD count) {
        SIZE_T size = 0;
        ::InitializeProcThreadAttributeList(nullptr, count, 0, &size);
        buf_ = std::make_unique<unsigned char[]>(size);
        list_ = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buf_.get());
        if (!::InitializeProcThreadAttributeList(list_, count, 0, &size)) {
            err_ = lastErr();
            list_ = nullptr;
        }
    }
    ~attributeList() {
        if (list_) ::DeleteProcThreadAttributeList(list_);
    }
    attributeList(const attributeList&) = delete;
    attributeList& operator=(const attributeList&) = delete;

    const gopp::error& err() const noexcept { return err_; }
    LPPROC_THREAD_ATTRIBUTE_LIST list() const noexcept { return list_; }
    gopp::error update(DWORD_PTR attribute, void* value, SIZE_T size) {
        if (!::UpdateProcThreadAttribute(list_, 0, attribute, value, size, nullptr, nullptr)) return lastErr();
        return nullptr;
    }

private:
    std::unique_ptr<unsigned char[]> buf_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
    gopp::error err_;
};

std::vector<uint16> wideOrEmpty(std::string_view s, gopp::error& err) {
    auto [w, e] = UTF16FromString(s);
    if (e) err = e;
    return w;
}

}  // namespace

std::tuple<int, Handle, gopp::error> StartProcess(std::string_view argv0in, std::span<const string> argv,
                                                  const ProcAttr* attr) {
    if (argv0in.empty()) return {0, 0, EWINDOWS_};
    static const ProcAttr zeroProcAttr;
    static const SysProcAttr zeroSysProcAttr;
    if (!attr) attr = &zeroProcAttr;
    const SysProcAttr* sys = attr->Sys ? attr->Sys : &zeroSysProcAttr;

    if (attr->Files.size() > 3) return {0, 0, EWINDOWS_};
    if (attr->Files.size() < 3) return {0, 0, EINVAL_};

    std::string argv0(argv0in);
    if (!attr->Dir.empty()) {
        // StartProcess takes argv0 relative to attr->Dir, as if it did
        // Chdir(attr->Dir) first; CreateProcess looks for it relative to
        // the current directory and changes directory only once the
        // process runs. Make argv0 absolute to make up for that.
        auto [p, err] = joinExeDirAndFName(attr->Dir.view(), argv0);
        if (err) return {0, 0, err};
        argv0 = std::move(p);
    }
    gopp::error err;
    std::vector<uint16> argv0p = wideOrEmpty(argv0, err);
    if (err) return {0, 0, err};

    // Windows takes the command line as one string: attr->Sys->CmdLine,
    // or the arguments quoted and joined.
    std::string cmdline = !sys->CmdLine.empty() ? std::string(sys->CmdLine.view()) : makeCmdLine(argv);
    std::vector<uint16> argvp;
    if (!cmdline.empty()) {
        argvp = wideOrEmpty(cmdline, err);
        if (err) return {0, 0, err};
    }
    std::vector<uint16> dirp;
    if (!attr->Dir.empty()) {
        dirp = wideOrEmpty(attr->Dir.view(), err);
        if (err) return {0, 0, err};
    }

    HANDLE self = ::GetCurrentProcess();
    HANDLE parentProcess = sys->ParentProcess ? h(sys->ParentProcess) : self;
    // The standard handles, duplicated as inheritable in the parent
    // process; the duplicates are closed when the process has started.
    std::vector<HANDLE> fd(attr->Files.size(), nullptr);
    struct closer {
        std::vector<HANDLE>& fd;
        HANDLE parent;
        std::size_t n = 0;
        ~closer() {
            for (std::size_t i = 0; i < n; i++)
                if (fd[i]) ::DuplicateHandle(parent, fd[i], nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
        }
    } closeDups{fd, parentProcess};
    for (std::size_t i = 0; i < attr->Files.size(); i++) {
        uintptr f = attr->Files[i];
        if (f > 0 && f != InvalidHandle) {
            if (!::DuplicateHandle(self, h(f), parentProcess, &fd[i], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
                return {0, 0, lastErr()};
            }
        }
        closeDups.n = i + 1;
    }

    attributeList procAttrList(static_cast<DWORD>(2 + sys->ProcThreadAttributes.size()));
    if (procAttrList.err()) return {0, 0, procAttrList.err()};
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    if (sys->HideWindow) {
        si.StartupInfo.dwFlags |= STARTF_USESHOWWINDOW;
        si.StartupInfo.wShowWindow = SW_HIDE;
    }
    HANDLE parentAttr = h(sys->ParentProcess);
    if (sys->ParentProcess) {
        if (gopp::error e = procAttrList.update(PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &parentAttr, sizeof(parentAttr))) {
            return {0, 0, e};
        }
    }
    si.StartupInfo.hStdInput = fd[0];
    si.StartupInfo.hStdOutput = fd[1];
    si.StartupInfo.hStdError = fd[2];

    // The handles to inherit. A NULL handle in the list makes Windows take
    // the whole list as empty: leave them out.
    std::vector<HANDLE> inherit;
    for (HANDLE x : fd)
        if (x) inherit.push_back(x);
    for (Handle x : sys->AdditionalInheritedHandles)
        if (x) inherit.push_back(h(x));
    bool willInheritHandles = !inherit.empty() && !sys->NoInheritHandles;
    // Inherit these handles and no others.
    if (willInheritHandles) {
        if (gopp::error e = procAttrList.update(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                                inherit.size() * sizeof(HANDLE))) {
            return {0, 0, e};
        }
    }

    // go++'s more attributes (an AppContainer's security capabilities,
    // ...).
    for (const ProcThreadAttribute& a : sys->ProcThreadAttributes) {
        if (gopp::error e = procAttrList.update(a.Attribute, const_cast<void*>(a.Value), a.Size)) return {0, 0, e};
    }

    // A process in a JobObject is resumed by StartProcess, which keeps no
    // handle of its thread: one that should stay suspended would stay so
    // for good.
    if (sys->JobObject && (sys->CreationFlags & CREATE_SUSPENDED)) return {0, 0, EINVAL_};

    auto [envBlock, envErr] = createEnvBlock(attr->Env);
    if (envErr) return {0, 0, envErr};

    si.lpAttributeList = procAttrList.list();
    PROCESS_INFORMATION pi{};
    DWORD flags = sys->CreationFlags | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    // go++'s JobObject: the process starts suspended, joins the job, and
    // only then runs, so that it and its children are in the job from
    // their first instruction.
    if (sys->JobObject) flags |= CREATE_SUSPENDED;
    auto wpOrNull = [](std::vector<uint16>& v) { return v.empty() ? nullptr : reinterpret_cast<wchar_t*>(v.data()); };
    BOOL ok;
    {
        // CreateProcess reads the program's image: it may block.
        runtime::blockingCall b;
        if (sys->Token) {
            ok = ::CreateProcessAsUserW(h(sys->Token), wpOrNull(argv0p), wpOrNull(argvp), nullptr, nullptr,
                                        willInheritHandles, flags, envBlock.data(), wpOrNull(dirp), &si.StartupInfo,
                                        &pi);
        } else {
            ok = ::CreateProcessW(wpOrNull(argv0p), wpOrNull(argvp), nullptr, nullptr, willInheritHandles, flags,
                                  envBlock.data(), wpOrNull(dirp), &si.StartupInfo, &pi);
        }
    }
    if (!ok) return {0, 0, lastErr()};
    if (sys->JobObject) {
        gopp::error e;
        if (!::AssignProcessToJobObject(h(sys->JobObject), pi.hProcess)) {
            e = lastErr();
        } else if (::ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
            e = lastErr();
        }
        if (e) {
            // The process hasn't run: end it.
            ::TerminateProcess(pi.hProcess, 1);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            return {0, 0, e};
        }
    }
    ::CloseHandle(pi.hThread);
    return {static_cast<int>(pi.dwProcessId), reinterpret_cast<Handle>(pi.hProcess), nullptr};
}

std::pair<Handle, gopp::error> OpenProcess(uint32 access, bool inheritHandle, uint32 pid) {
    HANDLE p = ::OpenProcess(access, inheritHandle, pid);
    if (!p) return {0, lastErr()};
    return {reinterpret_cast<Handle>(p), nullptr};
}

gopp::error TerminateProcess(Handle p, uint32 exitCode) {
    if (!::TerminateProcess(h(p), exitCode)) return lastErr();
    return nullptr;
}

gopp::error GetExitCodeProcess(Handle p, uint32* exitCode) {
    DWORD c = 0;
    if (!::GetExitCodeProcess(h(p), &c)) return lastErr();
    *exitCode = c;
    return nullptr;
}

gopp::error GetProcessTimes(Handle p, Filetime* creationTime, Filetime* exitTime, Filetime* kernelTime,
                            Filetime* userTime) {
    FILETIME c, e, k, u;
    if (!::GetProcessTimes(h(p), &c, &e, &k, &u)) return lastErr();
    auto conv = [](const FILETIME& f) { return Filetime{f.dwLowDateTime, f.dwHighDateTime}; };
    *creationTime = conv(c);
    *exitTime = conv(e);
    *kernelTime = conv(k);
    *userTime = conv(u);
    return nullptr;
}

Handle GetCurrentProcess() noexcept { return reinterpret_cast<Handle>(::GetCurrentProcess()); }

gopp::error DuplicateHandle(Handle srcProcess, Handle src, Handle dstProcess, Handle* dst, uint32 access,
                            bool inheritHandle, uint32 options) {
    HANDLE d = nullptr;
    if (!::DuplicateHandle(h(srcProcess), h(src), h(dstProcess), dst ? &d : nullptr, access, inheritHandle, options)) {
        return lastErr();
    }
    if (dst) *dst = reinterpret_cast<Handle>(d);
    return nullptr;
}

std::pair<uint32, gopp::error> WaitForSingleObject(Handle x, uint32 milliseconds) {
    DWORD r;
    {
        runtime::blockingCall b;
        r = ::WaitForSingleObject(h(x), milliseconds);
    }
    if (r == WAIT_FAILED) return {r, lastErr()};
    return {r, nullptr};
}

gopp::error GenerateConsoleCtrlEvent(uint32 event, uint32 pid) {
    if (!::GenerateConsoleCtrlEvent(event, pid)) return lastErr();
    return nullptr;
}

void CloseOnExec(Handle fd) { ::SetHandleInformation(h(fd), HANDLE_FLAG_INHERIT, 0); }

gopp::error SetHandleInformation(Handle x, uint32 mask, uint32 flags) {
    if (!::SetHandleInformation(h(x), mask, flags)) return lastErr();
    return nullptr;
}

std::pair<uint32, gopp::error> GetHandleInformation(Handle x) {
    DWORD f = 0;
    if (!::GetHandleInformation(h(x), &f)) return {0, lastErr()};
    return {f, nullptr};
}

}  // namespace gopp::syscall

#endif  // _WIN32
