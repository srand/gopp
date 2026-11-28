// After google.golang.org/grpc internal/transport/http_util.go,
// internal/grpcutil/encode_duration.go and rpc_util.go (v1.83.2).
#include "grpc_internal.hpp"

#include <gopp/encoding/base64.hpp>
#include <gopp/strings.hpp>
#include <gopp/unicode/utf8.hpp>

#include <array>
#include <charconv>
#include <climits>
#include <format>

namespace gopp::grpc::internal {

bool isGrpcContentType(std::string_view ct) {
    if (!ct.starts_with(contentType)) return false;
    if (ct.size() == contentType.size()) return true;
    char c = ct[contentType.size()];
    return c == '+' || c == ';';
}

namespace {

constexpr int64 maxTimeoutValue = 100000000 - 1;

int64 div(int64 d, int64 r) { return d % r > 0 ? d / r + 1 : d / r; }

}  // namespace

string encodeTimeout(time::Duration t) {
    int64 ns = t.Nanoseconds();
    if (ns <= 0) return string::fromStatic("0n");
    struct unit {
        int64 r;
        char c;
    };
    for (auto [r, c] : {unit{1, 'n'}, unit{1000, 'u'}, unit{1000000, 'm'}, unit{1000000000LL, 'S'}, unit{60 * 1000000000LL, 'M'}}) {
        if (int64 d = div(ns, r); d <= maxTimeoutValue) return string(std::format("{}{}", d, c));
    }
    return string(std::format("{}H", div(ns, 3600 * 1000000000LL)));
}

std::optional<time::Duration> decodeTimeout(std::string_view s) {
    if (s.size() < 2 || s.size() > 9) return std::nullopt;
    int64 unit = 0;
    switch (s.back()) {
    case 'H': unit = time::Hour.Nanoseconds(); break;
    case 'M': unit = time::Minute.Nanoseconds(); break;
    case 'S': unit = time::Second.Nanoseconds(); break;
    case 'm': unit = time::Millisecond.Nanoseconds(); break;
    case 'u': unit = time::Microsecond.Nanoseconds(); break;
    case 'n': unit = time::Nanosecond.Nanoseconds(); break;
    default: return std::nullopt;
    }
    uint64 t = 0;
    auto digits = s.substr(0, s.size() - 1);
    auto [p, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), t);
    if (ec != std::errc() || p != digits.data() + digits.size()) return std::nullopt;
    if (t > static_cast<uint64>(INT64_MAX / unit)) return time::Duration{INT64_MAX};
    return time::Duration{static_cast<int64>(t) * unit};
}

string encodeGrpcMessage(std::string_view msg) {
    std::string out;
    // By rune, as Go does: invalid UTF-8 is sent as U+FFFD.
    while (!msg.empty()) {
        auto [r, size] = utf8::DecodeRuneInString(msg);
        std::array<byte, utf8::UTFMax> buf{};
        int n = utf8::EncodeRune(buf, r);
        for (int i = 0; i < n; ++i) {
            byte b = buf[static_cast<std::size_t>(i)];
            if (n == 1 && b >= ' ' && b <= '~' && b != '%') out += static_cast<char>(b);
            else out += std::format("%{:02X}", b);
        }
        msg.remove_prefix(static_cast<std::size_t>(size));
    }
    return string(out);
}

string decodeGrpcMessage(std::string_view msg) {
    std::string out;
    for (std::size_t i = 0; i < msg.size(); ++i) {
        char c = msg[i];
        if (c == '%' && i + 2 < msg.size()) {
            unsigned v = 0;
            auto [p, ec] = std::from_chars(msg.data() + i + 1, msg.data() + i + 3, v, 16);
            if (ec == std::errc() && p == msg.data() + i + 3) {
                out += static_cast<char>(v);
                i += 2;
                continue;
            }
        }
        out += c;
    }
    return string(out);
}

slice<byte> frame(const proto::Message& m) {
    int n = m.Size();
    slice<byte> b;
    b = append(std::move(b), byte{0});
    for (int k = 3; k >= 0; --k) b = append(std::move(b), static_cast<byte>(static_cast<uint32>(n) >> (8 * k)));
    return m.MarshalAppend(std::move(b));
}

gopp::error readMsg(io::Reader& r, proto::Message& m, int maxSize) {
    std::array<byte, 5> prefix{};
    auto [n, err] = io::ReadFull(r, prefix);
    if (err) {
        if (n == 0 && err == io::EOF_) return io::EOF_;
        if (err == io::EOF_) return io::ErrUnexpectedEOF;
        return err;
    }
    uint32 length = static_cast<uint32>(prefix[1]) << 24 | static_cast<uint32>(prefix[2]) << 16 | static_cast<uint32>(prefix[3]) << 8 | prefix[4];
    if (length > static_cast<uint32>(maxSize)) {
        return status::Errorf(codes::ResourceExhausted, "grpc: received message larger than max ({} vs. {})", length, maxSize);
    }
    if (prefix[0] != 0) return status::Error(codes::Internal, "grpc: compressed messages aren't supported");
    slice<byte> body = slice<byte>::make(length);
    auto [m2, err2] = io::ReadFull(r, std::span<byte>(body.data(), body.size()));
    if (err2) return err2 == io::EOF_ ? io::ErrUnexpectedEOF : err2;
    m.Reset();
    if (auto e = m.UnmarshalMerge(body)) return status::Errorf(codes::Internal, "grpc: failed to unmarshal the received message: {}", e.Error().view());
    return nullptr;
}

bool isReservedHeader(std::string_view k) {
    if (k.starts_with(":")) return true;
    return k == "content-type" || k == "te" || k == "grpc-message-type" || k == "grpc-encoding" || k == "grpc-message" || k == "grpc-status" ||
           k == "grpc-timeout" || k == "grpc-status-details-bin" || k == "grpc-accept-encoding" || k == "trailer" || k == "content-length" ||
           k == "connection" || k == "transfer-encoding";
}

void mdToHeader(const metadata::MD& md, http::Header& h) {
    for (const auto& [k, vs] : md) {
        if (isReservedHeader(k.view())) continue;
        for (const auto& v : vs) {
            if (k.view().ends_with("-bin")) {
                h.Add(k.view(), base64::StdEncoding.WithPadding(base64::NoPadding).EncodeToString(
                                    std::span<const byte>(reinterpret_cast<const byte*>(v.view().data()), v.view().size())));
            } else {
                h.Add(k.view(), v);
            }
        }
    }
}

metadata::MD headerToMD(const http::Header& h) {
    metadata::MD md;
    for (const auto& e : h) {
        string k = strings::ToLower(e.key.view());
        if (isReservedHeader(k.view())) continue;
        if (k.view().ends_with("-bin")) {
            std::string_view v = e.value.view();
            auto enc = v.size() % 4 == 0 ? base64::StdEncoding : base64::StdEncoding.WithPadding(base64::NoPadding);
            auto [b, err] = enc.DecodeString(v);
            if (err) continue;
            md.Append(k.view(), {string(std::string_view(reinterpret_cast<const char*>(b.data()), b.size()))});
        } else {
            md.Append(k.view(), {e.value});
        }
    }
    return md;
}

std::optional<ptr<status::Status>> statusOf(const http::Header& h) {
    if (!h.Has("Grpc-Status")) return std::nullopt;
    std::string_view s = h.Get("Grpc-Status").view();
    uint32 code = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), code);
    if (ec != std::errc() || p != s.data() + s.size()) {
        return status::New(codes::Internal, std::format("transport: malformed grpc-status: {}", s));
    }
    return status::New(static_cast<codes::Code>(code), decodeGrpcMessage(h.Get("Grpc-Message").view()).view());
}

gopp::error toRPCErr(const gopp::error& err) {
    if (!err) return nullptr;
    if (auto [s, ok] = status::FromError(err); ok) return err;
    if (errors::Is(err, context::DeadlineExceeded) || errors::Is(err, context::Canceled)) return status::FromContextError(err)->Err();
    return status::Error(codes::Unavailable, err.Error().view());
}

}  // namespace gopp::grpc::internal
