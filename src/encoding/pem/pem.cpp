// encoding/pem, after Go 1.27.3's pem.go.
#include <gopp/encoding/base64.hpp>
#include <gopp/encoding/pem.hpp>
#include <gopp/bytes.hpp>

#include "encoding/pem/internal.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace gopp::pem {

namespace detail {

std::tuple<std::span<const byte>, std::span<const byte>, size_t> getLine(std::span<const byte> data) {
    std::string_view s = asStringView(data);
    size_t i = s.find('\n');
    size_t j;
    if (i == std::string_view::npos) {
        i = s.size();
        j = i;
    } else {
        j = i + 1;
        if (i > 0 && s[i - 1] == '\r') i--;
    }
    size_t end = i;
    while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t')) end--;
    return {data.subspan(0, end), data.subspan(j), j};
}

std::pair<isize, error> lineBreaker::Write(std::span<const byte> b) {
    size_t total = b.size();
    for (;;) {
        if (used_ + b.size() < pemLineLength) {
            std::copy(b.begin(), b.end(), line_ + used_);
            used_ += b.size();
            return {isize(total), nullptr};
        }
        if (auto [n, err] = out_.Write(std::span<const byte>(line_, used_)); err) return {n, err};
        size_t excess = pemLineLength - used_;
        used_ = 0;
        if (auto [n, err] = out_.Write(b.subspan(0, excess)); err) return {n, err};
        if (auto [n, err] = out_.Write(as_bytes("\n")); err) return {n, err};
        b = b.subspan(excess);
    }
}

error lineBreaker::Close() {
    if (used_ > 0) {
        if (auto [n, err] = out_.Write(std::span<const byte>(line_, used_)); err) return err;
        if (auto [n, err] = out_.Write(as_bytes("\n")); err) return err;
    }
    return nullptr;
}

}  // namespace detail

namespace {

constexpr std::string_view pemStart = "\n-----BEGIN ";
constexpr std::string_view pemEnd = "\n-----END ";
constexpr std::string_view pemEndOfLine = "-----";

std::string_view trimSpace(std::string_view s) {
    auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

}  // namespace

std::pair<std::optional<Block>, slice<byte>> Decode(slice<byte> data) {
    using detail::getLine;
    // Offsets into data: rest is data[restOff:].
    std::string_view all = asStringView(data);
    size_t restOff = 0;
    // Go's endTrailerIndex, which may go negative.
    long endTrailerIndex = 0;
    for (;;) {
        std::string_view rest = all.substr(restOff);
        if (endTrailerIndex < 0 || endTrailerIndex > long(rest.size())) return {std::nullopt, data};
        restOff += size_t(endTrailerIndex);
        rest = all.substr(restOff);

        // The first END line, and the last BEGIN line before it, which
        // skips repeated BEGIN lines without a matching END.
        size_t endIdx = rest.find(pemEnd);
        if (endIdx == std::string_view::npos) return {std::nullopt, data};
        long endIndex = long(endIdx);
        endTrailerIndex = endIndex + long(pemEnd.size());
        size_t beginIdx = rest.substr(0, endIdx).rfind(pemStart.substr(1));
        if (beginIdx == std::string_view::npos || (beginIdx > 0 && rest[beginIdx - 1] != '\n')) continue;
        long skip = long(beginIdx + pemStart.size() - 1);
        restOff += size_t(skip);
        endIndex -= skip;
        endTrailerIndex -= skip;
        rest = all.substr(restOff);

        auto [typeLineB, afterType, consumed] = getLine(as_bytes(rest));
        std::string_view typeLine = asStringView(typeLineB);
        restOff += consumed;
        rest = all.substr(restOff);
        endIndex -= long(consumed);
        endTrailerIndex -= long(consumed);
        if (!typeLine.ends_with(pemEndOfLine)) continue;
        typeLine = typeLine.substr(0, typeLine.size() - pemEndOfLine.size());

        Block p;
        p.Type = string(typeLine);

        bool incomplete = false;
        for (;;) {
            // This terminates: getLine's rest is always shorter.
            if (rest.empty()) {
                incomplete = true;
                break;
            }
            auto [line, next, used] = getLine(as_bytes(rest));
            std::string_view l = asStringView(line);
            size_t colon = l.find(':');
            if (colon == std::string_view::npos) break;
            // TODO(agl) in Go: values that spread across lines.
            std::string_view key = trimSpace(l.substr(0, colon));
            std::string_view val = trimSpace(l.substr(colon + 1));
            p.Headers.insert_or_assign(string(key), string(val));
            restOff += used;
            rest = all.substr(restOff);
            endIndex -= long(used);
            endTrailerIndex -= long(used);
        }
        if (incomplete) return {std::nullopt, data};

        // With headers, there must be a newline between them and the END
        // line, so endIndex is >= 0.
        if (!p.Headers.empty() && endIndex < 0) continue;

        // After the "-----" of the ending line, the same type and a final
        // five dashes.
        if (endTrailerIndex < 0 || size_t(endTrailerIndex) > rest.size()) continue;
        std::string_view endTrailer = rest.substr(size_t(endTrailerIndex));
        size_t endTrailerLen = typeLine.size() + pemEndOfLine.size();
        if (endTrailer.size() < endTrailerLen) continue;
        std::string_view restOfEndLine = endTrailer.substr(endTrailerLen);
        endTrailer = endTrailer.substr(0, endTrailerLen);
        if (!endTrailer.starts_with(typeLine) || !endTrailer.ends_with(pemEndOfLine)) continue;

        // The line must end with only whitespace.
        if (auto [s, r, c] = getLine(as_bytes(restOfEndLine)); !s.empty()) continue;

        p.Bytes = slice<byte>::make(0);
        if (endIndex > 0) {
            std::string base64Data;
            base64Data.reserve(size_t(endIndex));
            for (char c : rest.substr(0, size_t(endIndex)))
                if (c != ' ' && c != '\t') base64Data += c;
            auto buf = slice<byte>::make(size_t(base64::StdEncoding.DecodedLen(isize(base64Data.size()))));
            auto [n, err] = base64::StdEncoding.Decode(buf, as_bytes(base64Data));
            if (err) continue;
            p.Bytes = buf.Sub(0, size_t(n));
        }

        // The -1: pemEnd may have matched without its leading newline if the
        // block was empty.
        size_t after = restOff + size_t(endIndex) + pemEnd.size() - 1;
        auto [l2, rest2, c2] = getLine(as_bytes(all.substr(after)));
        size_t restStart = all.size() - rest2.size();
        return {std::move(p), data.Sub(restStart)};
    }
}

std::pair<std::optional<Block>, slice<byte>> Decode(std::string_view data) { return Decode(toBytes(data)); }

namespace {

error writeString(io::Writer& out, std::string_view s) {
    auto [n, err] = out.Write(as_bytes(s));
    return err;
}

error writeHeader(io::Writer& out, std::string_view k, std::string_view v) {
    std::string line;
    line.append(k).append(": ").append(v).append("\n");
    return writeString(out, line);
}

}  // namespace

error Encode(io::Writer& out, const Block& b) {
    // Check for an invalid block before writing anything.
    for (const auto& [k, v] : b.Headers) {
        if (k.find(':') != std::string_view::npos)
            return errors::New("pem: cannot encode a header key that contains a colon");
    }
    // The errors below are the io::Writer's.
    if (error err = writeString(out, pemStart.substr(1))) return err;
    if (error err = writeString(out, std::string(b.Type.view()) + "-----\n")) return err;

    if (!b.Headers.empty()) {
        constexpr std::string_view procType = "Proc-Type";
        // Proc-Type first (RFC 1421, section 4.6.1.1), then the others in
        // key order, which the map keeps.
        if (auto it = b.Headers.find(procType); it != b.Headers.end()) {
            if (error err = writeHeader(out, procType, it->second)) return err;
        }
        for (const auto& [k, v] : b.Headers) {
            if (k == procType) continue;
            if (error err = writeHeader(out, k, v)) return err;
        }
        if (error err = writeString(out, "\n")) return err;
    }

    detail::lineBreaker breaker(out);
    string b64 = base64::StdEncoding.EncodeToString(b.Bytes);
    if (auto [n, err] = breaker.Write(as_bytes(b64.view())); err) return err;
    if (error err = breaker.Close()) return err;

    if (error err = writeString(out, pemEnd.substr(1))) return err;
    return writeString(out, std::string(b.Type.view()) + "-----\n");
}

slice<byte> EncodeToMemory(const Block& b) {
    auto buf = make_ptr<bytes::Buffer>();
    if (Encode(*buf, b)) return slice<byte>();
    return buf->Bytes();
}

}  // namespace gopp::pem
