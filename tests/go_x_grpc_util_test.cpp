// Ported from google.golang.org/grpc v1.83.2: internal/transport/
// http_util_test.go (TestDecodeTimeout, TestEncodeGrpcMessage,
// TestDecodeGrpcMessage, TestDecodeEncodeGrpcMessage,
// TestEncodeMetadataHeader, TestDecodeMetadataHeader),
// internal/grpcutil/encode_duration_test.go (TestEncodeDuration),
// metadata/metadata_test.go (TestPairsMD, TestCopy, TestJoin, TestGet,
// TestSet, TestAppend, TestDelete) and status/status_test.go (TestError,
// TestErrorOK, TestFromError, TestFromErrorUnknownError,
// TestFromErrorWrapped, TestCode*, TestConvert*, TestFromContextError).
// Left out: the framer and buffered reader tests (x/grpc uses net/http's
// HTTP/2), dial target parsing (no resolvers), error details and proto
// conversion (no google.rpc.Status), and the context tests that need
// AppendToOutgoingContext.
#include "grpc_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/grpc.hpp>

#include <gtest/gtest.h>

#include <climits>
#include <format>
#include <string>

using namespace gopp;
using namespace gopp::grpc;

namespace {

metadata::MD md(std::initializer_list<std::pair<const char*, std::vector<const char*>>> kv) {
    metadata::MD m;
    for (const auto& [k, vs] : kv) {
        std::vector<string> v;
        for (const char* s : vs) v.emplace_back(s);
        m.Append(k, v);
    }
    return m;
}

std::string encodeMetadataHeader(std::string_view k, std::string_view v) {
    metadata::MD m;
    m.Set(k, {string(v)});
    http::Header h;
    internal::mdToHeader(m, h);
    return h.Get(k).str();
}

std::string decodeMetadataHeader(std::string_view k, std::string_view v) {
    http::Header h;
    h.Set(k, string(v));
    auto m = internal::headerToMD(h);
    auto vs = m.Get(k);
    return vs.empty() ? "<none>" : vs[0].str();
}

}  // namespace

TEST(GoGrpcTransport, TestDecodeTimeout) {
    struct test {
        const char* s;
        int64 d;
        bool wantErr;
    };
    const int64 ns = 1, us = 1000, ms = 1000000, sec = 1000000000LL, min = 60 * sec, hour = 60 * min;
    for (auto [s, d, wantErr] : {
             test{"00000001n", ns, false},
             test{"10u", us * 10, false},
             test{"00000010m", ms * 10, false},
             test{"1234S", sec * 1234, false},
             test{"00000001M", min, false},
             test{"09999999S", sec * 9999999, false},
             test{"99999999S", sec * 99999999, false},
             test{"99999999M", min * 99999999, false},
             test{"2562047H", hour * 2562047, false},
             test{"2562048H", INT64_MAX, false},
             test{"99999999H", INT64_MAX, false},
             test{"-1S", 0, true},
             test{"1234x", 0, true},
             test{"1234s", 0, true},
             test{"1234", 0, true},
             test{"1", 0, true},
             test{"", 0, true},
             test{"9a1S", 0, true},
             test{"0S", 0, false},
             test{"00000000S", 0, false},
             test{"000000000S", 0, true},
         }) {
        auto got = internal::decodeTimeout(s);
        EXPECT_EQ(!got, wantErr) << s;
        if (got) {
            EXPECT_EQ(got->Nanoseconds(), d) << s;
        }
    }
}

TEST(GoGrpcTransport, TestEncodeDuration) {
    const int64 ns = 1, us = 1000, ms = 1000000, sec = 1000000000LL, min = 60 * sec;
    struct test {
        int64 in;
        const char* out;
    };
    for (auto [in, out] : {
             test{12345678 * ns, "12345678n"},
             test{123456789 * ns, "123457u"},
             test{12345678 * us, "12345678u"},
             test{123456789 * us, "123457m"},
             test{12345678 * ms, "12345678m"},
             test{123456789 * ms, "123457S"},
             test{12345678 * sec, "12345678S"},
             test{123456789 * sec, "2057614M"},
             test{12345678 * min, "12345678M"},
             test{123456789 * min, "2057614H"},
         }) {
        EXPECT_EQ(internal::encodeTimeout(time::Duration{in}), out) << out;
    }
}

TEST(GoGrpcTransport, TestEncodeGrpcMessage) {
    struct test {
        std::string input, expected;
    };
    for (const auto& [input, expected] : {
             test{"", ""},
             test{"Hello", "Hello"},
             test{std::string(1, '\0'), "%00"},
             test{"%", "%25"},
             test{"系统", "%E7%B3%BB%E7%BB%9F"},
             test{"\xff\xfe\xfd", "%EF%BF%BD%EF%BF%BD%EF%BF%BD"},
         }) {
        EXPECT_EQ(internal::encodeGrpcMessage(input), expected) << input;
    }
    // The visible ASCII characters but '%' aren't percent-encoded.
    for (char i = ' '; i <= '~'; ++i) {
        if (i == '%') continue;
        EXPECT_EQ(internal::encodeGrpcMessage(std::string(1, i)), std::string(1, i));
    }
    // The invisible ones and '%' are.
    for (int i = 0; i <= 127; ++i) {
        if (i != '%' && i >= ' ' && i <= '~') continue;
        EXPECT_EQ(internal::encodeGrpcMessage(std::string(1, static_cast<char>(i))), std::format("%{:02X}", i));
    }
}

TEST(GoGrpcTransport, TestDecodeGrpcMessage) {
    struct test {
        std::string input, expected;
    };
    for (const auto& [input, expected] : {
             test{"", ""},
             test{"Hello", "Hello"},
             test{"H%61o", "Hao"},
             test{"H%6", "H%6"},
             test{"%G0", "%G0"},
             test{"%E7%B3%BB%E7%BB%9F", "系统"},
             test{"%EF%BF%BD", "�"},
         }) {
        EXPECT_EQ(internal::decodeGrpcMessage(input), expected) << input;
    }
    for (char i = ' '; i <= '~'; ++i) {
        if (i == '%') continue;
        EXPECT_EQ(internal::decodeGrpcMessage(std::string(1, i)), std::string(1, i));
    }
    for (int i = 0; i <= 127; ++i) {
        if (i != '%' && i >= ' ' && i <= '~') continue;
        EXPECT_EQ(internal::decodeGrpcMessage(std::format("%{:02X}", i)), std::string(1, static_cast<char>(i)));
    }
}

TEST(GoGrpcTransport, TestDecodeEncodeGrpcMessage) {
    struct test {
        std::string orig, want;
    };
    for (const auto& [orig, want] : {
             test{"", ""},
             test{"hello", "hello"},
             test{"h%6", "h%6"},
             test{"%G0", "%G0"},
             test{"系统", "系统"},
             test{"Hello, 世界", "Hello, 世界"},
             test{"\xff\xfe\xfd", "���"},
             test{"\xffHello\xfe世界\xfd", "�Hello�世界�"},
         }) {
        EXPECT_EQ(internal::decodeGrpcMessage(internal::encodeGrpcMessage(orig).view()), want) << orig;
    }
}

TEST(GoGrpcTransport, TestEncodeMetadataHeader) {
    const std::string binaryValue = "\u0080";
    EXPECT_EQ(encodeMetadataHeader("key", "abc"), "abc");
    EXPECT_EQ(encodeMetadataHeader("KEY", "abc"), "abc");
    EXPECT_EQ(encodeMetadataHeader("key-bin", "abc"), "YWJj");
    EXPECT_EQ(encodeMetadataHeader("key-bin", binaryValue), "woA");
}

TEST(GoGrpcTransport, TestDecodeMetadataHeader) {
    const std::string binaryValue = "\u0080";
    EXPECT_EQ(decodeMetadataHeader("a", "abc"), "abc");
    EXPECT_EQ(decodeMetadataHeader("key-bin", "Zm9vAGJhcg=="), std::string("foo\0bar", 7));
    EXPECT_EQ(decodeMetadataHeader("key-bin", "Zm9vAGJhcg"), std::string("foo\0bar", 7));
    EXPECT_EQ(decodeMetadataHeader("key-bin", "woA="), binaryValue);
    EXPECT_EQ(decodeMetadataHeader("a", "abc,efg"), "abc,efg");
}

TEST(GoGrpcMetadata, TestPairsMD) {
    EXPECT_EQ(metadata::Pairs({}).map(), metadata::MD().map());
    EXPECT_EQ(metadata::Pairs({"k1", "v1", "k1", "v2"}).map(), md({{"k1", {"v1", "v2"}}}).map());
    EXPECT_THROW(metadata::Pairs({"k1"}), std::invalid_argument);
}

TEST(GoGrpcMetadata, TestCopy) {
    auto orig = metadata::Pairs({"key", "val"});
    auto cpy = orig.Copy();
    EXPECT_EQ(orig.map(), cpy.map());
    orig.Set("key", {string("foo")});
    EXPECT_EQ(cpy.Get("key")[0], "val");
}

TEST(GoGrpcMetadata, TestJoin) {
    auto a = metadata::Pairs({"foo", "bar"});
    auto b = metadata::Pairs({"foo", "baz"});
    auto c = metadata::Pairs({"zip", "zap"});
    EXPECT_EQ(metadata::Join({}).map(), metadata::MD().map());
    EXPECT_EQ(metadata::Join({&a}).map(), a.map());
    EXPECT_EQ(metadata::Join({&a, &b}).map(), metadata::Pairs({"foo", "bar", "foo", "baz"}).map());
    EXPECT_EQ(metadata::Join({&a, &b, &c}).map(), metadata::Pairs({"foo", "bar", "foo", "baz", "zip", "zap"}).map());
}

TEST(GoGrpcMetadata, TestGet) {
    auto strs = [](const std::vector<string>& v) {
        std::vector<std::string> out;
        for (const auto& s : v) out.push_back(s.str());
        return out;
    };
    EXPECT_EQ(strs(metadata::Pairs({"My-Optional-Header", "42"}).Get("My-Optional-Header")), std::vector<std::string>{"42"});
    EXPECT_EQ(strs(metadata::Pairs({"Header", "42", "Header", "43", "Header", "44", "other", "1"}).Get("HEADER")),
              (std::vector<std::string>{"42", "43", "44"}));
    EXPECT_EQ(strs(metadata::Pairs({"HEADER", "10"}).Get("HEADER")), std::vector<std::string>{"10"});
}

TEST(GoGrpcMetadata, TestSet) {
    auto m = metadata::Pairs({"My-Optional-Header", "42", "other-key", "999"});
    m.Set("Other-Key", {string("1")});
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42", "other-key", "1"}).map());
    m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Set("Other-Key", {string("1"), string("2"), string("3")});
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42", "other-key", "1", "other-key", "2", "other-key", "3"}).map());
    m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Set("Other-Key", {});
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42"}).map());
}

TEST(GoGrpcMetadata, TestAppend) {
    auto m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Append("Other-Key", {string("1")});
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42", "other-key", "1"}).map());
    m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Append("my-OptIoNal-HeAder", {string("1"), string("2"), string("3")});
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42", "my-optional-header", "1", "my-optional-header", "2", "my-optional-header", "3"})
                           .map());
    m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Append("my-OptIoNal-HeAder", {});
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42"}).map());
}

TEST(GoGrpcMetadata, TestDelete) {
    auto m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Delete("My-Optional-Header");
    EXPECT_EQ(m.map(), metadata::Pairs({}).map());
    m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Delete("Other-Key");
    EXPECT_EQ(m.map(), metadata::Pairs({"my-optional-header", "42"}).map());
    m = metadata::Pairs({"My-Optional-Header", "42"});
    m.Delete("my-OptIoNal-HeAder");
    EXPECT_EQ(m.map(), metadata::Pairs({}).map());
}

TEST(GoGrpcStatus, TestError) {
    auto err = status::Error(codes::Internal, "test description");
    EXPECT_EQ(err.Error(), "rpc error: code = Internal desc = test description");
    auto s = status::Convert(err);
    EXPECT_EQ(s->Code(), codes::Internal);
    EXPECT_EQ(s->Message(), "test description");
}

TEST(GoGrpcStatus, TestErrorOK) {
    EXPECT_FALSE(status::Error(codes::OK, "foo"));
}

TEST(GoGrpcStatus, TestFromError) {
    auto err = status::Error(codes::Unknown, "test error");
    auto [s, ok] = status::FromError(err);
    ASSERT_TRUE(ok);
    EXPECT_EQ(s->Code(), codes::Unknown);
    EXPECT_EQ(s->Message(), "test error");
}

TEST(GoGrpcStatus, TestFromErrorUnknownError) {
    auto [s, ok] = status::FromError(errors::New("unknown error"));
    EXPECT_FALSE(ok);
    EXPECT_EQ(s->Code(), codes::Unknown);
    EXPECT_EQ(s->Message(), "unknown error");
}

TEST(GoGrpcStatus, TestFromErrorWrapped) {
    auto err = fmt::Errorf("wrapped error: {}", fmt::W(status::Error(codes::Unavailable, "test description")));
    auto [s, ok] = status::FromError(err);
    ASSERT_TRUE(ok);
    EXPECT_EQ(s->Code(), codes::Unavailable);
    EXPECT_EQ(s->Message(), "wrapped error: rpc error: code = Unavailable desc = test description");
}

TEST(GoGrpcStatus, TestCode) {
    EXPECT_EQ(status::Code(status::Error(codes::Internal, "")), codes::Internal);
    EXPECT_EQ(status::Code(nullptr), codes::OK);
    EXPECT_EQ(status::Code(errors::New("unknown")), codes::Unknown);
    EXPECT_EQ(status::Code(fmt::Errorf("wrapped: {}", fmt::W(status::Error(codes::Canceled, "")))), codes::Canceled);
}

TEST(GoGrpcStatus, TestConvertKnownError) {
    auto s = status::Convert(status::Error(codes::Internal, "test description"));
    EXPECT_EQ(s->Code(), codes::Internal);
    EXPECT_EQ(s->Message(), "test description");
}

TEST(GoGrpcStatus, TestConvertUnknownError) {
    auto s = status::Convert(errors::New("unknown error"));
    EXPECT_EQ(s->Code(), codes::Unknown);
    EXPECT_EQ(s->Message(), "unknown error");
}

TEST(GoGrpcStatus, TestFromContextError) {
    struct test {
        gopp::error in;
        codes::Code code;
        std::string msg;
    };
    std::string dl = context::DeadlineExceeded.Error().str(), cn = context::Canceled.Error().str();
    for (const auto& [in, code, msg] : {
             test{nullptr, codes::OK, ""},
             test{context::DeadlineExceeded, codes::DeadlineExceeded, dl},
             test{context::Canceled, codes::Canceled, cn},
             test{errors::New("other"), codes::Unknown, "other"},
             test{fmt::Errorf("wrapped: {}", fmt::W(context::DeadlineExceeded)), codes::DeadlineExceeded, "wrapped: " + dl},
             test{fmt::Errorf("wrapped: {}", fmt::W(context::Canceled)), codes::Canceled, "wrapped: " + cn},
         }) {
        auto got = status::FromContextError(in);
        EXPECT_EQ(got->Code(), code) << msg;
        EXPECT_EQ(got->Message(), msg);
    }
}
