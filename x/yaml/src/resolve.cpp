// After go.yaml.in/yaml/v3 v3.0.5's resolve.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Apache License 2.0 (x/yaml/LICENSE).
#include "internal.hpp"

#include <gopp/encoding/base64.hpp>
#include <gopp/strings.hpp>

#include <cmath>
#include <limits>
#include <unordered_map>

namespace gopp::yaml::detail {

namespace {

struct resolveMapItem {
    Value value;
    std::string_view tag;
};

struct resolveTables {
    unsigned char table[256]{};
    std::unordered_map<std::string_view, resolveMapItem> map;
    std::unordered_map<std::string_view, std::string_view> longTags, shortTags;

    resolveTables() {
        auto& t = table;
        t[int('+')] = 'S';  // Sign
        t[int('-')] = 'S';
        for (char c : std::string_view("0123456789")) t[int(c)] = 'D';  // Digit
        for (char c : std::string_view("yYnNtTfFoO~")) t[int(c)] = 'M';  // In map
        t[int('.')] = '.';  // Float (potentially in map)

        struct item {
            Value v;
            std::string_view tag;
            std::vector<std::string_view> l;
        };
        const double inf = std::numeric_limits<double>::infinity();
        item resolveMapList[] = {
            {true, boolTag, {"true", "True", "TRUE"}},
            {false, boolTag, {"false", "False", "FALSE"}},
            {nullptr, nullTag, {"", "~", "null", "Null", "NULL"}},
            {std::numeric_limits<double>::quiet_NaN(), floatTag, {".nan", ".NaN", ".NAN"}},
            {inf, floatTag, {".inf", ".Inf", ".INF"}},
            {inf, floatTag, {"+.inf", "+.Inf", "+.INF"}},
            {-inf, floatTag, {"-.inf", "-.Inf", "-.INF"}},
            {"<<", mergeTag, {"<<"}},
        };
        for (auto& it : resolveMapList) {
            for (std::string_view s : it.l) map[s] = resolveMapItem{it.v, it.tag};
        }

        static constexpr std::string_view stags[] = {nullTag, boolTag,      strTag, intTag,    floatTag,
                                                     timestampTag, seqTag, mapTag, binaryTag, mergeTag};
        static constexpr std::string_view ltags[] = {
            "tag:yaml.org,2002:null",      "tag:yaml.org,2002:bool", "tag:yaml.org,2002:str",
            "tag:yaml.org,2002:int",       "tag:yaml.org,2002:float", "tag:yaml.org,2002:timestamp",
            "tag:yaml.org,2002:seq",       "tag:yaml.org,2002:map",  "tag:yaml.org,2002:binary",
            "tag:yaml.org,2002:merge",
        };
        for (std::size_t i = 0; i < std::size(stags); i++) {
            longTags[stags[i]] = ltags[i];
            shortTags[ltags[i]] = stags[i];
        }
    }
};

// Only allocates: safe as a function-local static.
const resolveTables& tables() {
    static const resolveTables t;
    return t;
}

constexpr std::string_view longTagPrefix = "tag:yaml.org,2002:";

bool resolvableTag(std::string_view tag) {
    return tag == "" || tag == strTag || tag == boolTag || tag == intTag || tag == floatTag || tag == nullTag ||
           tag == timestampTag;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// ^[-+]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][-+]?[0-9]+)?$
bool yamlStyleFloat(std::string_view s) {
    std::size_t i = 0, n = s.size();
    if (i < n && (s[i] == '-' || s[i] == '+')) i++;
    if (i < n && s[i] == '.') {
        i++;
        std::size_t j = i;
        while (i < n && isDigit(s[i])) i++;
        if (i == j) return false;
    } else {
        std::size_t j = i;
        while (i < n && isDigit(s[i])) i++;
        if (i == j) return false;
        if (i < n && s[i] == '.') {
            i++;
            while (i < n && isDigit(s[i])) i++;
        }
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '-' || s[i] == '+')) i++;
        std::size_t j = i;
        while (i < n && isDigit(s[i])) i++;
        if (i == j) return false;
    }
    return i == n;
}

std::string removeUnderscores(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        if (c != '_') out.push_back(c);
    return out;
}

// This is a subset of the formats allowed by the regular expression
// defined at http://yaml.org/type/timestamp.html.
constexpr std::string_view allowedTimestampFormats[] = {
    "2006-1-2T15:4:5.999999999Z07:00",  // RCF3339Nano with short date fields.
    "2006-1-2t15:4:5.999999999Z07:00",  // RFC3339Nano with short date fields and lower-case "t".
    "2006-1-2 15:4:5.999999999",        // space separated with no time zone
    "2006-1-2",                         // date only
    // Notable exception: time.Parse cannot handle: "2001-12-14 21:59:43.10 -5"
    // from the set of examples.
};

}  // namespace

string shortTag(std::string_view tag) {
    if (tag.starts_with(longTagPrefix)) {
        const auto& m = tables().shortTags;
        if (auto it = m.find(tag); it != m.end()) return string::fromStatic(it->second);
        return "!!" + string(tag.substr(longTagPrefix.size()));
    }
    return string(tag);
}

string longTag(std::string_view tag) {
    if (tag.starts_with("!!")) {
        const auto& m = tables().longTags;
        if (auto it = m.find(tag); it != m.end()) return string::fromStatic(it->second);
        return string::concat(longTagPrefix, tag.substr(2));
    }
    return string(tag);
}

// parseTimestamp parses s as a timestamp string and reports whether it
// succeeded. Timestamp formats are defined at
// http://yaml.org/type/timestamp.html
std::optional<time::Time> parseTimestamp(std::string_view s) {
    // TODO write code to check all the formats supported by
    // http://yaml.org/type/timestamp.html instead of using time.Parse.

    // Quick check: all date formats start with YYYY-.
    std::size_t i = 0;
    for (; i < s.size(); i++) {
        if (char c = s[i]; c < '0' || c > '9') break;
    }
    if (i != 4 || i == s.size() || s[i] != '-') return std::nullopt;
    for (std::string_view format : allowedTimestampFormats) {
        if (auto [t, err] = time::Parse(format, s); !err) return t;
    }
    return std::nullopt;
}

static std::pair<string, Value> resolveUnchecked(std::string_view tag, std::string_view in) {
    // Any data is accepted as a !!str or !!binary.
    // Otherwise, the prefix is enough of a hint about what it might be.
    unsigned char hint = 'N';
    if (!in.empty()) hint = tables().table[static_cast<unsigned char>(in[0])];
    if (hint != 0 && tag != strTag && tag != binaryTag) {
        // Handle things we can lookup in a map.
        const auto& m = tables().map;
        if (auto it = m.find(in); it != m.end()) return {string::fromStatic(it->second.tag), it->second.value};

        // Base 60 floats are a bad idea, were dropped in YAML 1.2, and
        // are purposefully unsupported here. They're still quoted on
        // the way out for compatibility with other parser, though.

        switch (hint) {
        case 'M':
            // We've already checked the map above.
            break;

        case '.': {
            // Not in the map, so maybe a normal float.
            auto [floatv, err] = strconv::ParseFloat(in, 64);
            if (!err) return {string::fromStatic(floatTag), floatv};
            break;
        }

        case 'D':
        case 'S': {
            // Int, float, or timestamp.
            // Only try values as a timestamp if the value is unquoted or there's an explicit
            // !!timestamp tag.
            if (tag == "" || tag == timestampTag) {
                if (auto t = parseTimestamp(in)) return {string::fromStatic(timestampTag), *t};
            }

            std::string plain = removeUnderscores(in);
            if (auto [intv, err] = strconv::ParseInt(plain, 0, 64); !err) return {string::fromStatic(intTag), intv};
            if (auto [uintv, err] = strconv::ParseUint(plain, 0, 64); !err) return {string::fromStatic(intTag), uintv};
            if (yamlStyleFloat(plain)) {
                if (auto [floatv, err] = strconv::ParseFloat(plain, 64); !err) return {string::fromStatic(floatTag), floatv};
            }
            std::string_view p = plain;
            if (p.starts_with("0b")) {
                if (auto [intv, err] = strconv::ParseInt(p.substr(2), 2, 64); !err) return {string::fromStatic(intTag), intv};
                if (auto [uintv, err] = strconv::ParseUint(p.substr(2), 2, 64); !err)
                    return {string::fromStatic(intTag), uintv};
            } else if (p.starts_with("-0b")) {
                if (auto [intv, err] = strconv::ParseInt("-" + std::string(p.substr(3)), 2, 64); !err)
                    return {string::fromStatic(intTag), intv};
            }
            // Octals as introduced in version 1.2 of the spec.
            // Octals from the 1.1 spec, spelled as 0777, are still
            // decoded by default in v3 as well for compatibility.
            // May be dropped in v4 depending on how usage evolves.
            if (p.starts_with("0o")) {
                if (auto [intv, err] = strconv::ParseInt(p.substr(2), 8, 64); !err) return {string::fromStatic(intTag), intv};
                if (auto [uintv, err] = strconv::ParseUint(p.substr(2), 8, 64); !err)
                    return {string::fromStatic(intTag), uintv};
            } else if (p.starts_with("-0o")) {
                if (auto [intv, err] = strconv::ParseInt("-" + std::string(p.substr(3)), 8, 64); !err)
                    return {string::fromStatic(intTag), intv};
            }
            break;
        }
        default:
            panic("internal error: missing handler for resolver table: " + std::string(1, char(hint)) + " (with " +
                  std::string(in) + ")");
        }
    }
    return {string::fromStatic(strTag), Value(in)};
}

std::pair<string, Value> resolve(std::string_view tagIn, std::string_view in) {
    string stag = shortTag(tagIn);
    std::string_view tag = stag.view();
    if (!resolvableTag(tag)) return {stag, Value(in)};

    auto [rtag, out] = resolveUnchecked(tag, in);
    // Go's deferred check of the resolved tag against the requested one.
    if (tag == "" || tag == rtag || tag == strTag || tag == binaryTag) return {rtag, out};
    if (tag == floatTag && rtag == intTag && out.IsInt()) return {string::fromStatic(floatTag), double(out.AsInt())};
    failf(std::format("cannot decode {} `{}` as a {}", shortTag(rtag).view(), in, shortTag(tag).view()));
}

// encodeBase64 encodes s as base64 that is broken up into multiple lines
// as appropriate for the resulting length.
string encodeBase64(std::string_view s) {
    constexpr std::size_t lineLen = 70;
    string enc = base64::StdEncoding.EncodeToString(as_bytes(s));
    std::size_t encLen = enc.size();
    std::size_t lines = encLen / lineLen + 1;
    std::string out;
    out.reserve(encLen + lines);
    for (std::size_t i = 0; i < encLen; i += lineLen) {
        std::size_t j = std::min(i + lineLen, encLen);
        out.append(enc.view().substr(i, j - i));
        if (lines > 1) out.push_back('\n');
    }
    return string(out);
}

}  // namespace gopp::yaml::detail
