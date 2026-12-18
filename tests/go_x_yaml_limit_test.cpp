// Ported from go.yaml.in/yaml/v3 v3.0.5's limit_test.go, with Go's test
// names and table.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Licensed under the Apache License, Version 2.0 (x/yaml/LICENSE).
//
// Left out: the Benchmark functions and their benchmark helper (go++'s
// tests are googletest, which has no benchmarks), and Go's testing.Short()
// skip (googletest has no short mode; the cases run in well under a
// second each).
#include <gopp/yaml.hpp>

#include <gtest/gtest.h>

#include <regex>
#include <string>

using namespace gopp;

namespace {

std::string repeat(std::string_view s, std::size_t n) {
    std::string r;
    r.reserve(s.size() * n);
    for (std::size_t i = 0; i < n; i++) r += s;
    return r;
}

struct limitTest {
    std::string name;
    std::string data;
    std::string error;
};

std::vector<limitTest> limitTests() {
    return {
        {
            "1000kb of maps with 100 aliases",
            "{a: &a [{a}" + repeat(",{a}", 1000 * 1024 / 4 - 100) + "], b: &b [*a" + repeat(",*a", 99) + "]}",
            "yaml: document contains excessive aliasing",
        },
        {
            "1000kb of deeply nested slices",
            repeat("[", 1000 * 1024),
            "yaml: exceeded max depth of 10000",
        },
        {
            "1000kb of deeply nested maps",
            "x: " + repeat("{", 1000 * 1024),
            "yaml: exceeded max depth of 10000",
        },
        {
            "1000kb of deeply nested indents",
            repeat("- ", 1000 * 1024),
            "yaml: exceeded max depth of 10000",
        },
        {
            "1000kb of 1000-indent lines",
            repeat(repeat("- ", 1000) + "\n", 1024 / 2),
            "",
        },
        {"1kb of maps", "a: &a [{a}" + repeat(",{a}", 1 * 1024 / 4 - 1) + "]", ""},
        {"10kb of maps", "a: &a [{a}" + repeat(",{a}", 10 * 1024 / 4 - 1) + "]", ""},
        {"100kb of maps", "a: &a [{a}" + repeat(",{a}", 100 * 1024 / 4 - 1) + "]", ""},
        {"1000kb of maps", "a: &a [{a}" + repeat(",{a}", 1000 * 1024 / 4 - 1) + "]", ""},
        {"1000kb slice nested at max-depth",
         repeat("[", 10000) + "1" + repeat(",1", 1000 * 1024 / 2 - 20000 - 1) + repeat("]", 10000), ""},
        {"1000kb slice nested in maps at max-depth",
         "{a,b:\n" + repeat(" {a,b:", 10000 - 2) + " [1" + repeat(",1", 1000 * 1024 / 2 - 6 * 10000 - 1) + "]" +
             repeat("}", 10000 - 1),
         ""},
        {"1000kb of 10000-nested lines", repeat("- " + repeat("[", 10000) + repeat("]", 10000) + "\n", 1000 * 1024 / 20000),
         ""},
    };
}

}  // namespace

TEST(GoYaml, Limits) {
    for (const auto& tc : limitTests()) {
        yaml::Value v;
        error err = yaml::Unmarshal(tc.data, &v);
        if (!tc.error.empty()) {
            ASSERT_TRUE(err && std::regex_search(std::string(err.Error().view()), std::regex(tc.error)))
                << "testcase: " << tc.name << ". Expected error matching " << tc.error << ", got " << err;
        } else {
            ASSERT_FALSE(err) << "testcase: " << tc.name << ". Unmarshal() got error " << err;
        }
    }
}
