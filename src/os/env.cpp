// Getenv and Expand, after Go's os/env.go; env_unix.cpp and
// env_windows.cpp have the environment itself.
#include <gopp/os.hpp>

#include <string>

namespace gopp::os {

string Getenv(std::string_view key) { return LookupEnv(key).first; }

namespace {

bool isShellSpecialVar(char c) {
    switch (c) {
    case '*': case '#': case '$': case '@': case '!': case '?': case '-':
    case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
        return true;
    }
    return false;
}

bool isAlphaNum(char c) {
    return c == '_' || ('0' <= c && c <= '9') || ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z');
}

// Go's getShellName: the name of the variable that s starts with (after
// the $), and how many bytes it takes. A bad ${...} gives "" and the bytes
// to eat.
std::pair<std::string_view, std::size_t> getShellName(std::string_view s) {
    if (s[0] == '{') {
        if (s.size() > 2 && isShellSpecialVar(s[1]) && s[2] == '}') return {s.substr(1, 1), 3};
        for (std::size_t i = 1; i < s.size(); i++) {
            if (s[i] == '}') {
                if (i == 1) return {{}, 2};  // bad syntax; eat "${}"
                return {s.substr(1, i - 1), i + 1};
            }
        }
        return {{}, 1};  // bad syntax; eat "${"
    }
    if (isShellSpecialVar(s[0])) return {s.substr(0, 1), 1};
    std::size_t i = 0;
    while (i < s.size() && isAlphaNum(s[i])) i++;
    return {s.substr(0, i), i};
}

}  // namespace

string Expand(std::string_view s, const std::function<string(std::string_view)>& mapping) {
    std::string buf;
    bool any = false;
    std::size_t i = 0;
    for (std::size_t j = 0; j < s.size(); j++) {
        if (s[j] == '$' && j + 1 < s.size()) {
            if (!any) {
                buf.reserve(2 * s.size());
                any = true;
            }
            buf.append(s.substr(i, j - i));
            auto [name, w] = getShellName(s.substr(j + 1));
            if (name.empty() && w > 0) {
                // Bad syntax: eat the characters.
            } else if (name.empty()) {
                // A $ followed by something that isn't a name.
                buf.push_back(s[j]);
            } else {
                buf.append(mapping(name).view());
            }
            j += w;
            i = j + 1;
        }
    }
    if (!any) return string(s);
    buf.append(s.substr(i));
    return string(buf);
}

string ExpandEnv(std::string_view s) {
    return Expand(s, [](std::string_view k) { return Getenv(k); });
}

}  // namespace gopp::os
