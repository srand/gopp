// What x/grpc's server and client share: the framing of messages, the
// grpc-timeout and grpc-message encodings and metadata in HTTP headers,
// after grpc-go's internal/transport/http_util.go and rpc_util.go
// (v1.83.2).
#pragma once

#include <gopp/grpc.hpp>
#include <gopp/io.hpp>
#include <gopp/net/http.hpp>
#include <gopp/time.hpp>

#include <mutex>
#include <optional>
#include <string_view>

namespace gopp::grpc::internal {

// "application/grpc", and whether a content-type is gRPC's: application/grpc,
// or application/grpc+<codec> or ;<params>.
inline constexpr std::string_view contentType = "application/grpc";
bool isGrpcContentType(std::string_view ct);

// grpc-timeout: at most 8 digits and a unit (H, M, S, m, u, n), rounded up.
string encodeTimeout(time::Duration d);
std::optional<time::Duration> decodeTimeout(std::string_view s);

// grpc-message: percent-encoded outside printable ASCII, and '%'.
string encodeGrpcMessage(std::string_view msg);
string decodeGrpcMessage(std::string_view msg);

// A length-prefixed message: a compressed flag byte, the length as 4 bytes
// big-endian, the encoded message.
slice<byte> frame(const proto::Message& m);
// Reads one frame into m: io::EOF_ at the end before a frame starts; a
// status error for a frame too large (codes::ResourceExhausted), compressed
// (codes::Internal) or that doesn't decode (codes::Internal).
gopp::error readMsg(io::Reader& r, proto::Message& m, int maxSize);

// Metadata as header fields: "-bin" values base64-encoded. Reserved keys
// (grpc-*, content-type, te, and ":" pseudo-headers) are left out.
void mdToHeader(const metadata::MD& md, http::Header& h);
// Header fields as metadata: reserved keys left out, "-bin" values decoded.
metadata::MD headerToMD(const http::Header& h);
bool isReservedHeader(std::string_view lowerKey);

// The status of grpc-status and grpc-message fields, if h has them.
std::optional<ptr<status::Status>> statusOf(const http::Header& h);

// A context error as a status error (codes::Canceled or DeadlineExceeded),
// other errors as codes::Unavailable (a transport failure) unless they
// already carry a status.
gopp::error toRPCErr(const gopp::error& err);

}  // namespace gopp::grpc::internal
