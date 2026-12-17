// Module gopp.net.smtp: <gopp/net/smtp.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.net.smtp;

import std.compat;
export import gopp.crypto.tls;
export import gopp.errors;
export import gopp.io;
export import gopp.net;
export import gopp.net.textproto;
export import gopp.ptr;
export import gopp.slice;
export import gopp.string;

export extern "C++" {
#include <gopp/net/smtp.hpp>
}
