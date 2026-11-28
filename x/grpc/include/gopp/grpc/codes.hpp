// x/grpc's codes, after google.golang.org/grpc/codes (v1.83.2): the status
// codes of gRPC.
#pragma once

#include <gopp/base.hpp>
#include <gopp/string.hpp>

namespace gopp::grpc::codes {

// codes.Code
enum class Code : uint32 {
    OK = 0,
    Canceled = 1,
    Unknown = 2,
    InvalidArgument = 3,
    DeadlineExceeded = 4,
    NotFound = 5,
    AlreadyExists = 6,
    PermissionDenied = 7,
    ResourceExhausted = 8,
    FailedPrecondition = 9,
    Aborted = 10,
    OutOfRange = 11,
    Unimplemented = 12,
    Internal = 13,
    Unavailable = 14,
    DataLoss = 15,
    Unauthenticated = 16,
};

inline constexpr Code OK = Code::OK;
inline constexpr Code Canceled = Code::Canceled;
inline constexpr Code Unknown = Code::Unknown;
inline constexpr Code InvalidArgument = Code::InvalidArgument;
inline constexpr Code DeadlineExceeded = Code::DeadlineExceeded;
inline constexpr Code NotFound = Code::NotFound;
inline constexpr Code AlreadyExists = Code::AlreadyExists;
inline constexpr Code PermissionDenied = Code::PermissionDenied;
inline constexpr Code ResourceExhausted = Code::ResourceExhausted;
inline constexpr Code FailedPrecondition = Code::FailedPrecondition;
inline constexpr Code Aborted = Code::Aborted;
inline constexpr Code OutOfRange = Code::OutOfRange;
inline constexpr Code Unimplemented = Code::Unimplemented;
inline constexpr Code Internal = Code::Internal;
inline constexpr Code Unavailable = Code::Unavailable;
inline constexpr Code DataLoss = Code::DataLoss;
inline constexpr Code Unauthenticated = Code::Unauthenticated;

// Code.String: "NotFound", or "Code(17)" for a code outside the list.
string String(Code c);

}  // namespace gopp::grpc::codes
