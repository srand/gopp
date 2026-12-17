// The encoding/pem package: the PEM data encoding (RFC 1421) of TLS keys and
// certificates, ported from Go 1.27.3.
//
//     auto [block, rest] = pem::Decode(data);
//     if (block && block->Type == "CERTIFICATE") use(block->Bytes);
//
//     slice<byte> out = pem::EncodeToMemory({.Type = "CERTIFICATE", .Bytes = der});
//
// Decode returns the block as a std::optional (Go's *Block): empty where Go's
// is nil. Headers is a sorted map, which Encode writes in key order, as Go
// does, after Proc-Type.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <functional>
#include <map>
#include <optional>
#include <span>
#include <utility>
#endif

namespace gopp::pem {

// pem.Block: a PEM encoded structure.
//
//     -----BEGIN Type-----
//     Headers
//     base64-encoded Bytes
//     -----END Type-----
struct Block {
    string Type;                                   // the type of the preamble ("RSA PRIVATE KEY")
    std::map<string, string, std::less<>> Headers;  // optional headers
    slice<byte> Bytes;                             // the decoded contents, typically DER
};

// pem.Decode: the next PEM block in data, and the rest of data after it. If
// there is none, the block is empty and rest is all of data. A block must
// start at the beginning of a line and end at the end of one.
std::pair<std::optional<Block>, slice<byte>> Decode(slice<byte> data);
// Decode on text.
std::pair<std::optional<Block>, slice<byte>> Decode(std::string_view data);

// pem.Encode: writes the PEM encoding of b to out. An error for a header key
// that holds a colon, before anything is written, or from out.
error Encode(io::Writer& out, const Block& b);
// pem.EncodeToMemory: the PEM encoding of b; nil if it has invalid headers.
slice<byte> EncodeToMemory(const Block& b);

}  // namespace gopp::pem
