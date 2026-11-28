// After google.golang.org/grpc/codes/code_string.go, grpc/status/status.go
// and grpc/internal/status/status.go (v1.83.2).
#include <gopp/context.hpp>
#include <gopp/grpc/codes.hpp>
#include <gopp/grpc/status.hpp>

#include <format>

namespace gopp::grpc {

namespace codes {

string String(Code c) {
    switch (c) {
    case Code::OK: return string::fromStatic("OK");
    case Code::Canceled: return string::fromStatic("Canceled");
    case Code::Unknown: return string::fromStatic("Unknown");
    case Code::InvalidArgument: return string::fromStatic("InvalidArgument");
    case Code::DeadlineExceeded: return string::fromStatic("DeadlineExceeded");
    case Code::NotFound: return string::fromStatic("NotFound");
    case Code::AlreadyExists: return string::fromStatic("AlreadyExists");
    case Code::PermissionDenied: return string::fromStatic("PermissionDenied");
    case Code::ResourceExhausted: return string::fromStatic("ResourceExhausted");
    case Code::FailedPrecondition: return string::fromStatic("FailedPrecondition");
    case Code::Aborted: return string::fromStatic("Aborted");
    case Code::OutOfRange: return string::fromStatic("OutOfRange");
    case Code::Unimplemented: return string::fromStatic("Unimplemented");
    case Code::Internal: return string::fromStatic("Internal");
    case Code::Unavailable: return string::fromStatic("Unavailable");
    case Code::DataLoss: return string::fromStatic("DataLoss");
    case Code::Unauthenticated: return string::fromStatic("Unauthenticated");
    }
    return string(std::format("Code({})", static_cast<uint32>(c)));
}

}  // namespace codes

namespace status {

namespace {

// status.Error of grpc/internal/status: the error a status is.
struct statusError final : errorInterface {
    ptr<const Status> s;
    explicit statusError(ptr<const Status> st) : s(std::move(st)) {}
    string Error() const override { return s->String(); }
};

}  // namespace

gopp::error Status::Err() const {
    if (code_ == codes::OK) return nullptr;
    return make_ptr<statusError>(make_ptr<Status>(*this));
}

string Status::String() const {
    return string(std::format("rpc error: code = {} desc = {}", codes::String(code_).view(), message_.view()));
}

ptr<Status> New(codes::Code c, std::string_view msg) { return make_ptr<Status>(c, string(msg)); }

gopp::error Error(codes::Code c, std::string_view msg) { return New(c, msg)->Err(); }

std::pair<ptr<Status>, bool> FromError(const gopp::error& err) {
    if (!err) return {nullptr, true};
    if (auto* se = dynamic_cast<const statusError*>(err.get())) return {make_ptr<Status>(*se->s), true};
    if (auto* se = errors::As<statusError>(err)) return {New(se->s->Code(), err.Error().view()), true};
    return {New(codes::Unknown, err.Error().view()), false};
}

ptr<Status> Convert(const gopp::error& err) {
    if (!err) return New(codes::OK, "");
    return FromError(err).first;
}

codes::Code Code(const gopp::error& err) {
    if (!err) return codes::OK;
    return Convert(err)->Code();
}

ptr<Status> FromContextError(const gopp::error& err) {
    if (!err) return New(codes::OK, "");
    if (errors::Is(err, context::DeadlineExceeded)) return New(codes::DeadlineExceeded, err.Error().view());
    if (errors::Is(err, context::Canceled)) return New(codes::Canceled, err.Error().view());
    return New(codes::Unknown, err.Error().view());
}

}  // namespace status

}  // namespace gopp::grpc
