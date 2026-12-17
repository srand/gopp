// golang.org/x/sys/windows/svc for go++ (<gopp/sys/windows/svc.hpp>):
// IsWindowsService as Go's security.go, and the SCM's dispatcher on a
// thread of its own (go++'s Start and Stopped, in place of Go's Run).
#if defined(_WIN32)
#include <gopp/sys/windows/svc.hpp>

#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cwchar>
#include <string>

namespace gopp::svc {

namespace {

gopp::error errorOf(DWORD e) { return syscall::errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION)); }

enum class phase { idle, starting, running, failed, stopped };

// The service's state, shared by the program's threads, the dispatcher's
// and the SCM's handler and ServiceMain threads (all the OS's): guarded by
// an SRW lock, waited on with a condition variable, not by go++'s sync,
// which only fibers and the threads that run them can use.
struct state {
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
    phase now = phase::idle;
    DWORD err = 0;
    SERVICE_STATUS_HANDLE handle = nullptr;
    SERVICE_STATUS status{};
    HANDLE stop = nullptr;  // set by Stopped: ServiceMain reports stopped
    DWORD exitCode = 0;
};

state st;

class locked {
public:
    locked() noexcept { ::AcquireSRWLockExclusive(&st.lock); }
    ~locked() { ::ReleaseSRWLockExclusive(&st.lock); }
    locked(const locked&) = delete;
    locked& operator=(const locked&) = delete;
};

// Sets the status, under the lock.
void report(DWORD current, DWORD exitCode = NO_ERROR) noexcept {
    st.status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    st.status.dwCurrentState = current;
    st.status.dwControlsAccepted = current == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    st.status.dwWin32ExitCode = exitCode;
    st.status.dwServiceSpecificExitCode = 0;
    st.status.dwCheckPoint = 0;
    st.status.dwWaitHint = current == SERVICE_STOP_PENDING ? 30000 : 0;
    if (st.handle) ::SetServiceStatus(st.handle, &st.status);
}

void move(phase p, DWORD err = 0) noexcept {
    st.now = p;
    st.err = err;
    ::WakeAllConditionVariable(&st.changed);
}

// The control handler (HandlerEx), on a thread of the dispatcher's.
DWORD WINAPI handler(DWORD control, DWORD, LPVOID, LPVOID) {
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN: {
        {
            locked l;
            if (st.status.dwCurrentState == SERVICE_RUNNING) report(SERVICE_STOP_PENDING);
        }
        // As a console's CTRL_CLOSE_EVENT: SIGTERM for os/signal.
        runtime::QueueSignal(uint32(syscall::SIGTERM_.value));
        return NO_ERROR;
    }
    case SERVICE_CONTROL_INTERROGATE: {
        locked l;
        if (st.handle) ::SetServiceStatus(st.handle, &st.status);
        return NO_ERROR;
    }
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

// ServiceMain, on a thread the dispatcher starts: running until Stopped.
void WINAPI serviceMain(DWORD argc, LPWSTR* argv) {
    static wchar_t empty[] = L"";
    SERVICE_STATUS_HANDLE h = ::RegisterServiceCtrlHandlerExW(argc > 0 && argv ? argv[0] : empty, handler, nullptr);
    if (!h) {
        DWORD e = ::GetLastError();
        locked l;
        move(phase::failed, e);
        return;
    }
    {
        locked l;
        st.handle = h;
        report(SERVICE_RUNNING);
        move(phase::running);
    }
    ::WaitForSingleObject(st.stop, INFINITE);
    locked l;
    report(SERVICE_STOPPED, st.exitCode);
    move(phase::stopped);
}

DWORD WINAPI dispatcher(LPVOID) {
    static wchar_t name[] = L"";  // ignored for an own-process service
    SERVICE_TABLE_ENTRYW table[] = {{name, serviceMain}, {nullptr, nullptr}};
    BOOL ok = ::StartServiceCtrlDispatcherW(table);
    DWORD e = ok ? 0 : ::GetLastError();
    locked l;
    if (st.now == phase::starting) move(phase::failed, e ? e : ERROR_SERVICE_NOT_ACTIVE);
    else if (st.now == phase::running) move(phase::stopped);
    return 0;
}

// The parent of process pid and its executable's name, from a snapshot.
bool parentOf(DWORD pid, DWORD& parent, std::wstring& parentExe) {
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    bool found = false;
    for (BOOL more = ::Process32FirstW(snap, &e); more; more = ::Process32NextW(snap, &e)) {
        if (e.th32ProcessID == pid) {
            parent = e.th32ParentProcessID;
            found = true;
            break;
        }
    }
    if (found) {
        found = false;
        e.dwSize = sizeof e;
        for (BOOL more = ::Process32FirstW(snap, &e); more; more = ::Process32NextW(snap, &e)) {
            if (e.th32ProcessID == parent) {
                parentExe = e.szExeFile;
                found = true;
                break;
            }
        }
    }
    ::CloseHandle(snap);
    return found;
}

}  // namespace

std::pair<bool, gopp::error> IsWindowsService() {
    runtime::blockingCall b;
    DWORD session = 0;
    if (!::ProcessIdToSessionId(::GetCurrentProcessId(), &session)) return {false, errorOf(::GetLastError())};
    if (session != 0) return {false, nullptr};
    DWORD parent = 0;
    std::wstring exe;
    if (!parentOf(::GetCurrentProcessId(), parent, exe)) return {false, nullptr};
    // Its base name: Process32 gives the file name alone, wine a path.
    if (auto slash = exe.find_last_of(L"\\/"); slash != std::wstring::npos) exe.erase(0, slash + 1);
    return {::_wcsicmp(exe.c_str(), L"services.exe") == 0, nullptr};
}

gopp::error Start() {
    {
        locked l;
        if (st.now != phase::idle) return errors::New("svc: Start was called already");
        st.stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!st.stop) return errorOf(::GetLastError());
        st.now = phase::starting;
    }
    HANDLE t = ::CreateThread(nullptr, 0, dispatcher, nullptr, 0, nullptr);
    if (!t) {
        DWORD e = ::GetLastError();
        locked l;
        move(phase::failed, e);
        return errorOf(e);
    }
    ::CloseHandle(t);
    runtime::blockingCall b;
    locked l;
    while (st.now == phase::starting) ::SleepConditionVariableSRW(&st.changed, &st.lock, INFINITE, 0);
    if (st.now == phase::running) return nullptr;
    return errorOf(st.err);
}

void Stopped(uint32 exitCode) {
    {
        locked l;
        if (st.now != phase::running) return;
        st.exitCode = exitCode;
    }
    ::SetEvent(st.stop);
    runtime::blockingCall b;
    const ULONGLONG until = ::GetTickCount64() + 5000;
    locked l;
    while (st.now == phase::running) {
        const ULONGLONG now = ::GetTickCount64();
        if (now >= until) break;
        ::SleepConditionVariableSRW(&st.changed, &st.lock, static_cast<DWORD>(until - now), 0);
    }
}

}  // namespace gopp::svc

#endif  // _WIN32
