// Windows services, after golang.org/x/sys/windows/svc: whether this
// process is a service that the service control manager (SCM) started,
// and connecting it to the SCM, so that a service stop reaches the
// program.
//
//     auto [isService, err] = svc::IsWindowsService();
//     if (isService) {
//         if (auto err = svc::Start()) return err;  // the SCM now sees it running
//     }
//     ... os::signal::Notify(c, syscall::SIGTERM_) ...  // a stop is SIGTERM
//     svc::Stopped(0);                                  // the SCM sees it stopped
//
// Where go++ differs from x/sys: Go's svc.Run hands the program's work to
// a Handler, whose Execute gets the SCM's change requests on a channel and
// reports its status on another, until it returns. go++ connects to the
// SCM without taking over the program: Start runs the SCM's dispatcher on
// a thread of its own, reports the service running, and turns its stop and
// shutdown requests into SIGTERM for os/signal, as a console's
// CTRL_CLOSE_EVENT is (runtime/signal_windows.cpp), so that a program
// stops on a service stop as it does on SIGTERM; Stopped reports the
// service stopped, with the program's exit code. Only own-process services
// (SERVICE_WIN32_OWN_PROCESS), the kind sc.exe creates by default, are
// supported; pause, continue and the other controls aren't accepted.
#pragma once

#if defined(_WIN32)

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>

#include <utility>
#endif

namespace gopp::svc {

// svc.IsWindowsService: whether the process runs as a Windows service:
// its parent is the SCM (services.exe) and it runs in session 0, as Go's
// checks (and .NET's).
std::pair<bool, gopp::error> IsWindowsService();

// Connects the process to the SCM, as the own-process service it was
// started as (StartServiceCtrlDispatcherW, on a thread of its own), and
// reports it running, accepting stop and shutdown. Returns once the SCM has
// that status, or the error: ERROR_FAILED_SERVICE_CONTROLLER_CONNECT (1063)
// when the process isn't a service. A stop or shutdown request is reported
// as stop pending and sent to os/signal as SIGTERM (syscall::SIGTERM_),
// which ends the process unless Notify asked for it. Only once per
// process.
gopp::error Start();

// Reports the service stopped, with exitCode as its Win32 exit code (0
// for a clean stop), and waits for the SCM to have it (at most 5 s).
// Nothing if Start didn't succeed. The program should exit soon after.
void Stopped(uint32 exitCode);

}  // namespace gopp::svc

#endif  // _WIN32
