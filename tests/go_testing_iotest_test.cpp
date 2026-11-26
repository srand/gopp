// Ported from Go 1.27.3's testing/iotest/writer_test.go, with Go's test
// names and table. The tests of iotest's other Readers and Writers (logger,
// reader) are left out: go++ doesn't port those yet.
#include <gopp/strings.hpp>
#include <gopp/testing/iotest.hpp>

#include <gtest/gtest.h>

#include <string_view>
#include <vector>

using namespace gopp;

TEST(GoIotest, TruncateWriter) {
    struct test {
        std::string_view in;
        std::string_view want;
        int64 trunc;
        isize n;
    };
    std::vector<test> truncateWriterTests = {
        {"hello", "", -1, 5},
        {"world", "", 0, 5},
        {"abcde", "abc", 3, 5},
        {"edcba", "edcba", 7, 5},
    };

    for (auto& tt : truncateWriterTests) {
        auto buf = make_ptr<strings::Builder>();
        auto tw = iotest::TruncateWriter(buf, tt.trunc);
        auto [n, err] = tw->Write(as_bytes(tt.in));
        EXPECT_FALSE(err) << "Unexpected error " << err << " for " << tt.in;
        EXPECT_EQ(buf->String(), tt.want);
        EXPECT_EQ(n, tt.n) << "for " << tt.in;
    }
}
