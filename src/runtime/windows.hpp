// <windows.h> for go++'s Windows backends (*_windows.cpp), with what they
// need declared: Windows 10's API, without the macros min and max. Include
// it after go++'s headers: it defines macros (ERROR, DELETE, CreateFile,
// ...) that collide with Go's names.
#pragma once

#if !defined(_WIN32)
#error "windows.hpp is for Windows builds only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

#include <synchapi.h>
