// After google.golang.org/grpc/metadata/metadata.go (v1.83.2).
#include <gopp/grpc/metadata.hpp>
#include <gopp/strings.hpp>

#include <stdexcept>

namespace gopp::grpc::metadata {

namespace {

string lower(std::string_view k) { return strings::ToLower(k); }

struct mdValue final : object {
    MD md;
    explicit mdValue(MD m) : md(std::move(m)) {}
};

const char incomingKey = 0;
const char outgoingKey = 0;

}  // namespace

MD::MD(const std::map<string, string>& m) {
    for (const auto& [k, v] : m) m_[lower(k.view())].push_back(v);
}

std::vector<string> MD::Get(std::string_view k) const {
    auto it = m_.find(lower(k));
    return it == m_.end() ? std::vector<string>() : it->second;
}

void MD::Set(std::string_view k, std::vector<string> vals) {
    if (vals.empty()) return;
    m_[lower(k)] = std::move(vals);
}

void MD::Append(std::string_view k, std::vector<string> vals) {
    if (vals.empty()) return;
    auto& to = m_[lower(k)];
    for (auto& v : vals) to.push_back(std::move(v));
}

void MD::Delete(std::string_view k) { m_.erase(lower(k)); }

MD New(const std::map<string, string>& m) { return MD(m); }

MD Pairs(std::initializer_list<std::string_view> kv) {
    if (kv.size() % 2 == 1) throw std::invalid_argument("metadata: Pairs got an odd number of input pairs for metadata");
    MD md;
    for (auto it = kv.begin(); it != kv.end(); it += 2) md.Append(*it, {string(*(it + 1))});
    return md;
}

MD Join(std::initializer_list<const MD*> mds) {
    MD out;
    for (const MD* md : mds) {
        for (const auto& [k, v] : *md) out.Append(k.view(), v);
    }
    return out;
}

ptr<context::Context> NewIncomingContext(ptr<context::Context> ctx, MD md) {
    return context::WithValue(std::move(ctx), &incomingKey, make_ptr<mdValue>(std::move(md)));
}

ptr<context::Context> NewOutgoingContext(ptr<context::Context> ctx, MD md) {
    return context::WithValue(std::move(ctx), &outgoingKey, make_ptr<mdValue>(std::move(md)));
}

ptr<context::Context> AppendToOutgoingContext(ptr<context::Context> ctx, std::initializer_list<std::string_view> kv) {
    auto [md, ok] = FromOutgoingContext(ctx);
    MD more = Pairs(kv);
    return NewOutgoingContext(std::move(ctx), Join({&md, &more}));
}

std::pair<MD, bool> FromIncomingContext(const ptr<context::Context>& ctx) {
    auto v = dynamic_pointer_cast<mdValue>(ctx ? ctx->Value(&incomingKey) : nullptr);
    if (!v) return {MD(), false};
    return {v->md, true};
}

std::pair<MD, bool> FromOutgoingContext(const ptr<context::Context>& ctx) {
    auto v = dynamic_pointer_cast<mdValue>(ctx ? ctx->Value(&outgoingKey) : nullptr);
    if (!v) return {MD(), false};
    return {v->md, true};
}

std::vector<string> ValueFromIncomingContext(const ptr<context::Context>& ctx, std::string_view key) {
    auto [md, ok] = FromIncomingContext(ctx);
    return md.Get(key);
}

}  // namespace gopp::grpc::metadata
