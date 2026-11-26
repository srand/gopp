// Module gopp.archive.zip: <gopp/archive/zip.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.archive.zip;

import std.compat;
export import gopp.errors;
export import gopp.io;
export import gopp.io.fs;
export import gopp.ptr;
export import gopp.slice;
export import gopp.string;
export import gopp.sync;
export import gopp.time;

export extern "C++" {
#include <gopp/archive/zip.hpp>
}
