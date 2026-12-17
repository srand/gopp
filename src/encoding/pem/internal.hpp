// Internal to go++'s encoding/pem: the helpers that Go's pem_test.go tests.
#pragma once

#include <gopp/io.hpp>
#include <gopp/slice.hpp>

#include <span>
#include <tuple>

namespace gopp::pem::detail {

// getLine: the first \r\n or \n delimited line of data, without trailing
// spaces and tabs or the line ending; what follows it; and the bytes
// consumed.
std::tuple<std::span<const byte>, std::span<const byte>, size_t> getLine(std::span<const byte> data);

inline constexpr size_t pemLineLength = 64;

// lineBreaker: breaks what is written into lines of 64 bytes.
class lineBreaker {
public:
    explicit lineBreaker(io::Writer& out) : out_(out) {}
    std::pair<isize, error> Write(std::span<const byte> b);
    error Close();

private:
    byte line_[pemLineLength]{};
    size_t used_ = 0;
    io::Writer& out_;
};

}  // namespace gopp::pem::detail
