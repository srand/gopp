// Module gopp.crypto.x509.pkix: <gopp/crypto/x509/pkix.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.crypto.x509.pkix;

import std.compat;
export import gopp.base;
export import gopp.slice;
export import gopp.string;

export extern "C++" {
#include <gopp/crypto/x509/pkix.hpp>
}
