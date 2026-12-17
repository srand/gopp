// Module gopp.crypto.x509: <gopp/crypto/x509.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.crypto.x509;

import std.compat;
export import gopp.base;
export import gopp.crypto;
export import gopp.crypto.ecdsa;
export import gopp.crypto.rsa;
export import gopp.crypto.x509.pkix;
export import gopp.errors;
export import gopp.io;
export import gopp.math.big;
export import gopp.net;
export import gopp.net.url;
export import gopp.ptr;
export import gopp.slice;
export import gopp.string;
export import gopp.time;

export extern "C++" {
#include <gopp/crypto/x509.hpp>
}
