#include <gopp/proto.hpp>

namespace gopp::proto {

const error Error = errors::detail::forever(errors::New("proto: error"));

std::pair<slice<byte>, error> Marshal(const Message& m) { return MarshalAppend(slice<byte>(), m); }

std::pair<slice<byte>, error> MarshalAppend(slice<byte> b, const Message& m) { return {m.MarshalAppend(std::move(b)), nullptr}; }

error Unmarshal(std::span<const byte> b, Message& m) {
    m.Reset();
    return m.UnmarshalMerge(b);
}

int Size(const Message& m) { return m.Size(); }

}  // namespace gopp::proto
