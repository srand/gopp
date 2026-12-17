// Module gopp.encoding.pem: <gopp/encoding/pem.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.encoding.pem;

import std.compat;
export import gopp.base;
export import gopp.errors;
export import gopp.io;
export import gopp.slice;
export import gopp.string;

export extern "C++" {
#include <gopp/encoding/pem.hpp>
}
