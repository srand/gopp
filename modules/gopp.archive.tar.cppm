// Module gopp.archive.tar: <gopp/archive/tar.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.archive.tar;

import std.compat;
export import gopp.errors;
export import gopp.io;
export import gopp.io.fs;
export import gopp.ptr;
export import gopp.string;
export import gopp.time;

export extern "C++" {
#include <gopp/archive/tar.hpp>
}
