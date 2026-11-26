// Go's internal/godebug, reduced to reading a setting: the GODEBUG
// environment variable holds comma-separated key=value pairs.
#pragma once

#include <gopp/os.hpp>

#include <string_view>

namespace gopp::godebug {

// The value of key in GODEBUG, "" if it's not set. The last setting of a
// key wins, as in Go. GODEBUG is read on each call, so that tests can
// change it.
inline string value(std::string_view key) {
    string gd = os::Getenv("GODEBUG");
    std::string_view rest = gd.view();
    std::string_view val;
    for (;;) {
        std::size_t c = rest.find(',');
        std::string_view kv = rest.substr(0, c);
        if (auto eq = kv.find('='); eq != kv.npos && kv.substr(0, eq) == key) val = kv.substr(eq + 1);
        if (c == std::string_view::npos) break;
        rest = rest.substr(c + 1);
    }
    return string(val);
}

}  // namespace gopp::godebug
