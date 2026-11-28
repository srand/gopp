// x/grpc's metadata, after google.golang.org/grpc/metadata (v1.83.2): the
// header and trailer fields of a call. Keys are lower-case; keys ending in
// "-bin" hold binary values, sent base64-encoded.
//
//     ctx = metadata::NewOutgoingContext(ctx, metadata::Pairs("authorization", "Bearer x"));
//     auto [md, ok] = metadata::FromIncomingContext(ctx);   // in the handler
//     auto values = md.Get("authorization");
//
// Go's MD is a map type; go++'s wraps a std::map, with Go's methods.
#pragma once

#include <gopp/context.hpp>
#include <gopp/ptr.hpp>
#include <gopp/string.hpp>

#include <initializer_list>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

namespace gopp::grpc::metadata {

// metadata.MD
class MD {
public:
    using Map = std::map<string, std::vector<string>>;

    MD() = default;
    // metadata.New: from a map of single values; keys are lower-cased.
    explicit MD(const std::map<string, string>& m);

    // The values of a key, lower-cased first.
    std::vector<string> Get(std::string_view k) const;
    // Replaces the values of a key.
    void Set(std::string_view k, std::vector<string> vals);
    // Appends values to a key.
    void Append(std::string_view k, std::vector<string> vals);
    void Delete(std::string_view k);
    std::size_t Len() const { return m_.size(); }
    MD Copy() const { return *this; }

    Map::const_iterator begin() const { return m_.begin(); }
    Map::const_iterator end() const { return m_.end(); }
    const Map& map() const { return m_; }

private:
    Map m_;
};

// metadata.New
MD New(const std::map<string, string>& m);
// metadata.Pairs: from key, value, key, value, ...; an odd count panics in
// Go and throws std::invalid_argument here.
MD Pairs(std::initializer_list<std::string_view> kv);
// metadata.Join: the values of all of them, in order.
MD Join(std::initializer_list<const MD*> mds);

// metadata.NewIncomingContext: what a server handler's context carries.
ptr<context::Context> NewIncomingContext(ptr<context::Context> ctx, MD md);
// metadata.NewOutgoingContext: what a client call sends, replacing what ctx
// had.
ptr<context::Context> NewOutgoingContext(ptr<context::Context> ctx, MD md);
// metadata.AppendToOutgoingContext
ptr<context::Context> AppendToOutgoingContext(ptr<context::Context> ctx, std::initializer_list<std::string_view> kv);
// metadata.FromIncomingContext: a copy of the incoming metadata, and
// whether there is any.
std::pair<MD, bool> FromIncomingContext(const ptr<context::Context>& ctx);
// metadata.FromOutgoingContext
std::pair<MD, bool> FromOutgoingContext(const ptr<context::Context>& ctx);
// metadata.ValueFromIncomingContext
std::vector<string> ValueFromIncomingContext(const ptr<context::Context>& ctx, std::string_view key);

}  // namespace gopp::grpc::metadata
