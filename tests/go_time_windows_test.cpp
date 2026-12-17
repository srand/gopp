// Go 1.27.3's time/zoneinfo_windows_test.go: Local from Windows'
// description of a zone. Windows only.
#if defined(_WIN32)

#include "time/internal.hpp"

#include <gopp/time.hpp>

#include <gtest/gtest.h>

using namespace gopp;
using namespace gopp::time;
namespace hooks = gopp::time::testing_hooks;

namespace {

void testZoneAbbr() {
    Time t1 = Now();
    // discard nsec
    t1 = Date(t1.Year(), t1.Month(), t1.Day(), t1.Hour(), t1.Minute(), t1.Second(), 0, t1.Location());
    auto [t2, err] = Parse(RFC1123, t1.Format(RFC1123));
    ASSERT_FALSE(err) << "Parse failed: " << err.Error().view();
    // Go's t1 != t2: the same instant, in the same location.
    EXPECT_TRUE(t1.Equal(t2) && t1.Location() == t2.Location())
        << "t1 (" << t1.String().view() << ") is not equal to t2 (" << t2.String().view() << ")";
}

TEST(GoTimeWindows, USPacificZoneAbbr) {
    hooks::ForceUSPacificFromTZIForTesting();
    testZoneAbbr();
    hooks::ForceUSPacificForTesting();
}

TEST(GoTimeWindows, AusZoneAbbr) {
    hooks::ForceAusFromTZIForTesting();
    testZoneAbbr();
    hooks::ForceUSPacificForTesting();
}

// The transitions initLocalFromTZI computes: US Pacific's 2026 changes,
// on the second Sunday of March and the first of November at 2:00 local.
TEST(GoTimeWindows, USPacificTransitions) {
    hooks::ForceUSPacificFromTZIForTesting();
    auto check = [](Time t, std::string_view zone, int offset) {
        auto [name, off] = t.Zone();
        EXPECT_EQ(std::string_view(name), zone) << t.UTC().String().view();
        EXPECT_EQ(off, offset) << t.UTC().String().view();
    };
    check(Date(2026, March, 8, 9, 59, 59, 0, UTC).In(Local), "PST", -8 * 3600);
    check(Date(2026, March, 8, 10, 0, 0, 0, UTC).In(Local), "PDT", -7 * 3600);
    check(Date(2026, November, 1, 8, 59, 59, 0, UTC).In(Local), "PDT", -7 * 3600);
    check(Date(2026, November, 1, 9, 0, 0, 0, UTC).In(Local), "PST", -8 * 3600);
    hooks::ForceUSPacificForTesting();
}

}  // namespace

#endif  // _WIN32
