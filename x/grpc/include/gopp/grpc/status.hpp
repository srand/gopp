// x/grpc's status, after google.golang.org/grpc/status (v1.83.2): a gRPC
// status, a code and a message, and the errors that carry one.
//
//     return status::Errorf(codes::NotFound, "no task {}", name);
//     ...
//     if (status::Code(err) == codes::NotFound) { ... }
//
// Left out: status details (Details, WithDetails, grpc-status-details-bin)
// and Proto, as they need google.rpc.Status and anypb. Errorf formats with
// std::format, as go++'s fmt::Errorf does, where Go's formats with printf
// verbs.
#pragma once

#include <gopp/errors.hpp>
#include <gopp/grpc/codes.hpp>
#include <gopp/ptr.hpp>
#include <gopp/string.hpp>

#include <format>
#include <string_view>
#include <utility>

namespace gopp::grpc::status {

// status.Status
class Status final : public object {
public:
    Status(codes::Code c, string msg) : code_(c), message_(std::move(msg)) {}
    codes::Code Code() const { return code_; }
    string Message() const { return message_; }
    // Nil for codes::OK, otherwise an error that carries the status.
    gopp::error Err() const;
    // "rpc error: code = NotFound desc = no task"
    string String() const;

private:
    codes::Code code_;
    string message_;
};

// status.New
ptr<Status> New(codes::Code c, std::string_view msg);
template <class... Args>
ptr<Status> Newf(codes::Code c, std::format_string<Args...> f, Args&&... args) {
    return New(c, std::format(f, std::forward<Args>(args)...));
}
// status.Error
gopp::error Error(codes::Code c, std::string_view msg);
// status.Errorf
template <class... Args>
gopp::error Errorf(codes::Code c, std::format_string<Args...> f, Args&&... args) {
    return Error(c, std::format(f, std::forward<Args>(args)...));
}

// status.FromError: the status an error carries, directly or wrapped (then
// with the wrapping error's message), and true; or codes::Unknown with the
// error's message, and false. Nil and true for a nil error.
std::pair<ptr<Status>, bool> FromError(const gopp::error& err);
// status.Convert: codes::OK for a nil error, where Go returns a nil
// *Status whose methods say OK.
ptr<Status> Convert(const gopp::error& err);
// status.Code: codes::OK for a nil error, codes::Unknown for one that
// carries no status.
codes::Code Code(const gopp::error& err);
// status.FromContextError: codes::DeadlineExceeded for
// context::DeadlineExceeded, codes::Canceled for context::Canceled,
// otherwise codes::Unknown; codes::OK for a nil error.
ptr<Status> FromContextError(const gopp::error& err);

}  // namespace gopp::grpc::status
