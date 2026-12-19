// Module gopp.net.http.httpproxy: <gopp/net/http/httpproxy.hpp>. Written by generate.py.
module;
#define GOPP_MODULE
export module gopp.net.http.httpproxy;

import std.compat;
export import gopp.errors;
export import gopp.net.url;
export import gopp.string;

export extern "C++" {
#include <gopp/net/http/httpproxy.hpp>
}
