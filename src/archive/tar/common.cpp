// archive/tar, ported from Go 1.27.3's archive/tar/common.go, format.go,
// strconv.go and stat_unix.go (not on Windows, as in Go).
#include "internal.hpp"

#include "../../os/internal.hpp"

#include <gopp/bytes.hpp>
#include <gopp/fmt.hpp>
#include <gopp/os.hpp>
#include <gopp/path.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>
#include <gopp/unicode/utf8.hpp>

#include <sys/stat.h>
#if defined(__APPLE__)
#include <grp.h>
#include <pwd.h>
#endif

#include <cerrno>
#include <limits>
#include <unordered_map>
#include <vector>

namespace gopp::tar {

const error ErrHeader = errors::detail::forever(errors::New("archive/tar: invalid tar header"));
const error ErrWriteTooLong = errors::detail::forever(errors::New("archive/tar: write too long"));
const error ErrFieldTooLong = errors::detail::forever(errors::New("archive/tar: header field too long"));
const error ErrWriteAfterClose = errors::detail::forever(errors::New("archive/tar: write after close"));
const error ErrInsecurePath = errors::detail::forever(errors::New("archive/tar: insecure file path"));
const error errMissData = errors::detail::forever(errors::New("archive/tar: sparse file references non-existent data"));
const error errUnrefData = errors::detail::forever(errors::New("archive/tar: sparse file contains unreferenced data"));
const error errWriteHole = errors::detail::forever(errors::New("archive/tar: write non-NUL byte in sparse hole"));
const error errSparseTooLong = errors::detail::forever(errors::New("archive/tar: sparse map too long"));

string headerError::Error() const {
    constexpr std::string_view prefix = "archive/tar: cannot encode header";
    std::vector<string> ss;
    for (auto& s : why_) {
        if (!s.empty()) ss.push_back(s);
    }
    if (ss.empty()) return string(prefix);
    return string::concat(prefix, string::concat(": ", strings::Join(ss, "; and ")));
}

namespace {

// basicKeys: the PAX keys with built-in support. Not "charset" or
// "comment", which are PAX-specific.
bool basicKey(std::string_view k) {
    return k == paxPath || k == paxLinkpath || k == paxSize || k == paxUid || k == paxGid || k == paxUname ||
           k == paxGname || k == paxMtime || k == paxAtime || k == paxCtime;
}

string quote(std::string_view s) { return strconv::Quote(s); }

}  // namespace

// ---------------------------------------------------------------------------
// format.go

string Format::String() const {
    static constexpr std::pair<int, std::string_view> names[] = {
        {1, "V7"}, {2, "USTAR"}, {4, "PAX"}, {8, "GNU"}, {16, "STAR"},
    };
    std::vector<string> ss;
    for (auto [f, name] : names) {
        if (has(Format(f))) ss.push_back(string::fromStatic(name));
    }
    switch (ss.size()) {
    case 0: return "<unknown>"_s;
    case 1: return ss[0];
    default: return "(" + strings::Join(ss, " | ") + ")";
    }
}

Format block::getFormat() {
    // Verify checksum.
    parser p;
    int64 value = p.parseOctal(toV7().chksum());
    auto [chksum1, chksum2] = computeChecksum();
    if (p.err || (value != chksum1 && value != chksum2)) return FormatUnknown;

    // Guess the magic values.
    auto magic = asStringView(toUSTAR().magic());
    auto version = asStringView(toUSTAR().version());
    auto trailer = asStringView(toSTAR().trailer());
    if (magic == magicUSTAR && trailer == trailerSTAR) return formatSTAR;
    if (magic == magicUSTAR) return FormatUSTAR | FormatPAX;
    if (magic == magicGNU && version == versionGNU) return FormatGNU;
    return formatV7;
}

void block::setFormat(Format format) {
    // Set the magic values.
    auto put = [](std::span<byte> dst, std::string_view s) { Copy(dst, as_bytes(s)); };
    if (format.has(formatV7)) {
        // Do nothing.
    } else if (format.has(FormatGNU)) {
        put(toGNU().magic(), magicGNU);
        put(toGNU().version(), versionGNU);
    } else if (format.has(formatSTAR)) {
        put(toSTAR().magic(), magicUSTAR);
        put(toSTAR().version(), versionUSTAR);
        put(toSTAR().trailer(), trailerSTAR);
    } else if (format.has(FormatUSTAR | FormatPAX)) {
        put(toUSTAR().magic(), magicUSTAR);
        put(toUSTAR().version(), versionUSTAR);
    } else {
        panic("invalid format");
    }

    // Update checksum.
    // This field is special in that it is terminated by a NULL then space.
    formatter f;
    auto field = toV7().chksum();
    auto [chksum, _] = computeChecksum();  // possible values are 256..128776
    f.formatOctal(field.first(7), chksum);   // never fails since 128776 < 262143
    field[7] = ' ';
}

// computeChecksum computes the checksum for the header block.
// POSIX specifies a sum of the unsigned byte values, but the Sun tar used
// signed byte values. We compute and return both.
std::pair<int64, int64> block::computeChecksum() const noexcept {
    int64 unsignedSum = 0, signedSum = 0;
    for (int i = 0; i < blockSize; i++) {
        byte c = b[i];
        if (148 <= i && i < 156) c = ' ';  // treat the checksum field itself as all spaces
        unsignedSum += int64(c);
        signedSum += int64(int8(c));
    }
    return {unsignedSum, signedSum};
}

// ---------------------------------------------------------------------------
// strconv.go

// hasNUL reports whether the NUL character exists within s.
bool hasNUL(std::string_view s) noexcept { return s.find('\0') != s.npos; }

// isASCII reports whether the input is an ASCII C-style string.
bool isASCII(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size();) {
        auto [c, n] = utf8::DecodeRuneInString(s.substr(i));
        if (c >= 0x80 || c == 0x00) return false;
        i += std::size_t(n);
    }
    return true;
}

// toASCII converts the input to an ASCII C-style string.
// This is a best effort conversion, so invalid characters are dropped.
string toASCII(const string& s) {
    if (isASCII(s)) return s;
    std::string b;
    b.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        auto [c, n] = utf8::DecodeRuneInString(s.view().substr(i));
        if (c < 0x80 && c != 0x00) b.push_back(char(c));
        i += std::size_t(n);
    }
    return string(b);
}

// parseString parses bytes as a NUL-terminated C-style string.
// If a NUL byte is not found then the whole slice is returned as a string.
string parser::parseString(std::span<const byte> b) {
    if (auto i = bytes::IndexByte(b, 0); i >= 0) return String(b.first(std::size_t(i)));
    return String(b);
}

// formatString copies s into b, NUL-terminating if possible.
void formatter::formatString(std::span<byte> b, std::string_view s) {
    if (s.size() > b.size()) err = ErrFieldTooLong;
    Copy(b, as_bytes(s));
    if (s.size() < b.size()) b[s.size()] = 0;

    // Some buggy readers treat regular files with a trailing slash in the
    // V7 path field as a directory even though the full path recorded
    // elsewhere (e.g., via PAX record) contains no trailing slash.
    if (s.size() > b.size() && b[b.size() - 1] == '/') {
        auto t = s.substr(0, b.size() - 1);
        while (!t.empty() && t.back() == '/') t.remove_suffix(1);
        b[t.size()] = 0;  // replace trailing slash with NUL terminator
    }
}

// fitsInBase256 reports whether x can be encoded into n bytes using base-256
// encoding. Unlike octal encoding, base-256 encoding does not require that the
// string ends with a NUL character. Thus, all n bytes are available for output.
//
// If operating in binary mode, this assumes strict GNU binary mode; which means
// that the first byte can only be either 0x80 or 0xff. Thus, the first byte is
// equivalent to the sign bit in two's complement form.
bool fitsInBase256(int n, int64 x) noexcept {
    unsigned binBits = unsigned(n - 1) * 8;
    if (n >= 9) return true;
    return x >= -(int64(1) << binBits) && x < (int64(1) << binBits);
}

// parseNumeric parses the input as being encoded in either base-256 or octal.
// This function may return negative numbers.
// If parsing fails or an integer overflow occurs, err will be set.
int64 parser::parseNumeric(std::span<const byte> b) {
    // Check for base-256 (binary) format first.
    // If the first bit is set, then all following bits constitute a two's
    // complement encoded number in big-endian byte order.
    if (!b.empty() && (b[0] & 0x80) != 0) {
        // Handling negative numbers relies on the following identity:
        //	-a-1 == ^a
        //
        // If the number is negative, we use an inversion mask to invert the
        // data bytes and treat the value as an unsigned number.
        byte inv = 0;  // 0x00 if positive or zero, 0xff if negative
        if ((b[0] & 0x40) != 0) inv = 0xff;

        uint64 x = 0;
        for (std::size_t i = 0; i < b.size(); i++) {
            byte c = b[i] ^ inv;          // inverts c only if inv is 0xff, otherwise does nothing
            if (i == 0) c &= 0x7f;        // ignore signal bit in first byte
            if ((x >> 56) > 0) {
                err = ErrHeader;  // integer overflow
                return 0;
            }
            x = x << 8 | uint64(c);
        }
        if ((x >> 63) > 0) {
            err = ErrHeader;  // integer overflow
            return 0;
        }
        if (inv == 0xff) return ~int64(x);
        return int64(x);
    }

    // Normal case is base-8 (octal) format.
    return parseOctal(b);
}

// formatNumeric encodes x into b using base-8 (octal) encoding if possible.
// Otherwise it will attempt to use base-256 (binary) encoding.
void formatter::formatNumeric(std::span<byte> b, int64 x) {
    if (fitsInOctal(int(b.size()), x)) {
        formatOctal(b, x);
        return;
    }

    if (fitsInBase256(int(b.size()), x)) {
        for (std::size_t i = b.size(); i-- > 0;) {
            b[i] = byte(x);
            x >>= 8;
        }
        b[0] |= 0x80;  // highest bit indicates binary format
        return;
    }

    formatOctal(b, 0);  // last resort, just write zero
    err = ErrFieldTooLong;
}

int64 parser::parseOctal(std::span<const byte> b) {
    // Because unused fields are filled with NULs, we need
    // to skip leading NULs. Fields may also be padded with
    // spaces or NULs.
    // So we remove leading and trailing NULs and spaces to
    // be sure.
    while (!b.empty() && (b.front() == ' ' || b.front() == 0)) b = b.subspan(1);
    while (!b.empty() && (b.back() == ' ' || b.back() == 0)) b = b.first(b.size() - 1);

    if (b.empty()) return 0;
    auto [x, perr] = strconv::ParseUint(parseString(b), 8, 64);
    if (perr) err = ErrHeader;
    return int64(x);
}

void formatter::formatOctal(std::span<byte> b, int64 x) {
    if (!fitsInOctal(int(b.size()), x)) {
        x = 0;  // last resort, just write zero
        err = ErrFieldTooLong;
    }

    string s = strconv::FormatInt(x, 8);
    // Add leading zeros, but leave room for a NUL.
    if (isize n = isize(b.size()) - isize(s.size()) - 1; n > 0) s = strings::Repeat("0", n) + s;
    formatString(b, s);
}

// fitsInOctal reports whether the integer x fits in a field n-bytes long
// using octal encoding with the appropriate NUL terminator.
bool fitsInOctal(int n, int64 x) noexcept {
    unsigned octBits = unsigned(n - 1) * 3;
    return x >= 0 && (n >= 22 || x < (int64(1) << octBits));
}

// parsePAXTime takes a string of the form %d.%d as described in the PAX
// specification. Note that this implementation allows for negative timestamps,
// which is allowed for by the PAX specification, but not always portable.
std::pair<time::Time, error> parsePAXTime(std::string_view s) {
    constexpr int maxNanoSecondDigits = 9;

    // Split string into seconds and sub-seconds parts.
    auto dot = s.find('.');
    std::string_view ss = s.substr(0, dot), sn = dot == s.npos ? std::string_view() : s.substr(dot + 1);

    // Parse the seconds.
    auto [secs, err] = strconv::ParseInt(ss, 10, 64);
    if (err) return {time::Time(), ErrHeader};
    if (sn.empty()) return {time::Unix(secs, 0), nullptr};  // no sub-second values

    // Parse the nanoseconds.
    char nanoDigits[maxNanoSecondDigits] = {'0', '0', '0', '0', '0', '0', '0', '0', '0'};
    for (std::size_t i = 0; i < sn.size(); i++) {
        char c = sn[i];
        if (c < '0' || c > '9') return {time::Time(), ErrHeader};
        if (i < maxNanoSecondDigits) nanoDigits[i] = c;
    }
    auto [nsecs, _] = strconv::ParseInt(std::string_view(nanoDigits, maxNanoSecondDigits), 10, 64);  // must succeed after validation
    if (!ss.empty() && ss[0] == '-') return {time::Unix(secs, -1 * nsecs), nullptr};  // negative correction
    return {time::Unix(secs, nsecs), nullptr};
}

// formatPAXTime converts ts into a time of the form %d.%d as described in the
// PAX specification. This function is capable of negative timestamps.
string formatPAXTime(const time::Time& ts) {
    int64 secs = ts.Unix();
    int64 nsecs = ts.Nanosecond();
    if (nsecs == 0) return strconv::FormatInt(secs, 10);

    // If seconds is negative, then perform correction.
    std::string_view sign;
    if (secs < 0) {
        sign = "-";               // remember sign
        secs = -(secs + 1);       // add a second to secs
        nsecs = -(nsecs - 1000000000);  // take that second away from nsecs
    }
    return strings::TrimRight(string(std::format("{}{}.{:09}", sign, secs, nsecs)), "0");
}

// parsePAXRecord parses the input PAX record string into a key-value pair.
// If parsing is successful, it will slice off the currently read record and
// return the remainder as r.
std::tuple<string, string, string, error> parsePAXRecord(const string& s) {
    // The size field ends at the first space.
    auto [nStr, rest, ok] = strings::Cut(s, " ");
    if (!ok) return {{}, {}, s, ErrHeader};

    // Parse the first token as a decimal integer.
    auto [n, perr] = strconv::ParseInt(nStr, 10, 0);  // intentionally parse as native int
    if (perr || n < 5 || n > int64(s.size())) return {{}, {}, s, ErrHeader};
    n -= int64(nStr.size() + 1);  // convert from index in s to index in rest
    if (n <= 0) return {{}, {}, s, ErrHeader};

    // Extract everything between the space and the final newline.
    string rec = rest.slice(0, std::size_t(n - 1)), nl = rest.slice(std::size_t(n - 1), std::size_t(n)),
           rem = rest.slice(std::size_t(n));
    if (nl != "\n") return {{}, {}, s, ErrHeader};

    // The first equals separates the key from the value.
    auto [k, v, ok2] = strings::Cut(rec, "=");
    if (!ok2) return {{}, {}, s, ErrHeader};

    if (!validPAXRecord(k, v)) return {{}, {}, s, ErrHeader};
    return {k, v, rem, nullptr};
}

// formatPAXRecord formats a single PAX record, prefixing it with the
// appropriate length.
std::pair<string, error> formatPAXRecord(std::string_view k, std::string_view v) {
    if (!validPAXRecord(k, v)) return {{}, ErrHeader};

    constexpr std::size_t padding = 3;  // extra padding for ' ', '=', and '\n'
    std::size_t size = k.size() + v.size() + padding;
    size += strconv::Itoa(int64(size)).size();
    auto record = [&] { return std::string(strconv::Itoa(int64(size)).view()) + " " + std::string(k) + "=" + std::string(v) + "\n"; };
    std::string r = record();

    // Final adjustment if adding size field increased the record size.
    if (r.size() != size) {
        size = r.size();
        r = record();
    }
    return {string(r), nullptr};
}

// validPAXRecord reports whether the key-value pair is valid where each
// record is formatted as:
//
//	"%d %s=%s\n" % (size, key, value)
//
// Keys and values should be UTF-8, but the number of bad writers out there
// forces us to be a more liberal.
// Thus, we only reject all keys with NUL, and only reject NULs in values
// for the PAX version of the USTAR string fields.
// The key must not contain an '=' character.
bool validPAXRecord(std::string_view k, std::string_view v) noexcept {
    if (k.empty() || k.find('=') != k.npos) return false;
    if (k == paxPath || k == paxLinkpath || k == paxUname || k == paxGname) return !hasNUL(v);
    return !hasNUL(k);
}

// ---------------------------------------------------------------------------
// common.go

// validateSparseEntries reports whether sp is a valid sparse map.
// It does not matter whether sp represents data fragments or hole fragments.
bool validateSparseEntries(const slice<sparseEntry>& sp, int64 size) {
    // Validate all sparse entries. These are the same checks as performed by
    // the BSD tar utility.
    if (size < 0) return false;
    sparseEntry pre;
    for (auto& cur : sp) {
        if (cur.Offset < 0 || cur.Length < 0) return false;                             // negative values are never okay
        if (cur.Offset > std::numeric_limits<int64>::max() - cur.Length) return false;  // integer overflow with large length
        if (cur.endOffset() > size) return false;                                        // region extends beyond the actual size
        if (pre.endOffset() > cur.Offset) return false;                                  // regions cannot overlap and must be in order
        pre = cur;
    }
    return true;
}

// alignSparseEntries mutates src and returns dst where each fragment's
// starting offset is aligned up to the nearest block edge, and each
// ending offset is aligned down to the nearest block edge.
//
// Even though the Go tar Reader and the BSD tar utility can handle entries
// with arbitrary offsets and lengths, the GNU tar utility can only handle
// offsets and lengths that are multiples of blockSize.
slice<sparseEntry> alignSparseEntries(slice<sparseEntry> src, int64 size) {
    auto dst = src.Sub(0, 0);
    for (std::size_t i = 0; i < src.len(); i++) {
        auto s = src[i];
        int64 pos = s.Offset, end = s.endOffset();
        pos += blockPadding(+pos);  // round-up to nearest blockSize
        if (end != size) end -= blockPadding(-end);  // round-down to nearest blockSize
        if (pos < end) dst = append(dst, sparseEntry{pos, end - pos});
    }
    return dst;
}

// invertSparseEntries converts a sparse map from one form to the other.
// If the input is sparseHoles, then it will output sparseDatas and vice-versa.
// The input must have been already validated.
//
// This function mutates src and returns a normalized map where:
//   - adjacent fragments are coalesced together
//   - only the last fragment may be empty
//   - the endOffset of the last fragment is the total size
slice<sparseEntry> invertSparseEntries(slice<sparseEntry> src, int64 size) {
    auto dst = src.Sub(0, 0);
    sparseEntry pre;
    for (std::size_t i = 0; i < src.len(); i++) {
        auto cur = src[i];
        if (cur.Length == 0) continue;  // skip empty fragments
        pre.Length = cur.Offset - pre.Offset;
        if (pre.Length > 0) dst = append(dst, pre);  // only add non-empty fragments
        pre.Offset = cur.endOffset();
    }
    pre.Length = size - pre.Offset;  // possibly the only empty fragment
    return append(dst, pre);
}

bool equalHeaders(const Header& a, const Header& b) {
    auto eqTime = [](const time::Time& x, const time::Time& y) { return x.Equal(y) && x.Location() == y.Location(); };
    return a.Typeflag == b.Typeflag && a.Name == b.Name && a.Linkname == b.Linkname && a.Size == b.Size &&
           a.Mode == b.Mode && a.Uid == b.Uid && a.Gid == b.Gid && a.Uname == b.Uname && a.Gname == b.Gname &&
           eqTime(a.ModTime, b.ModTime) && eqTime(a.AccessTime, b.AccessTime) && eqTime(a.ChangeTime, b.ChangeTime) &&
           a.Devmajor == b.Devmajor && a.Devminor == b.Devminor && a.Xattrs == b.Xattrs &&
           a.PAXRecords == b.PAXRecords && a.Format == b.Format;
}

// allowedFormats determines which formats can be used.
// The value returned is the logical OR of multiple possible formats.
// If the value is FormatUnknown, then the input Header cannot be encoded
// and an error is returned explaining why.
//
// As a by-product of checking the fields, this function returns paxHdrs, which
// contain all fields that could not be directly encoded.
std::tuple<Format, paxMap, error> allowedFormats(const Header& h) {
    Format format = FormatUSTAR | FormatPAX | FormatGNU;
    paxMap paxHdrs;

    string whyNoUSTAR, whyNoPAX, whyNoGNU;
    bool preferPAX = false;  // prefer PAX over USTAR
    auto paxRecord = [&](std::string_view key) -> const string* {
        auto it = h.PAXRecords.find(key);
        return it == h.PAXRecords.end() ? nullptr : &it->second;
    };
    auto verifyString = [&](const string& s, std::size_t size, std::string_view name, std::string_view paxKey) {
        // NUL-terminator is optional for path and linkpath.
        // Technically, it is required for uname and gname,
        // but neither GNU nor BSD tar checks for it.
        bool tooLong = s.size() > size;
        bool allowLongGNU = paxKey == paxPath || paxKey == paxLinkpath;
        if (hasNUL(s) || (tooLong && !allowLongGNU)) {
            whyNoGNU = fmt::Sprint("GNU cannot encode {}={}", name, quote(s));
            format.mustNotBe(FormatGNU);
        }
        if (!isASCII(s) || tooLong) {
            bool canSplitUSTAR = paxKey == paxPath;
            if (auto [_, __, ok] = splitUSTARPath(s); !canSplitUSTAR || !ok) {
                whyNoUSTAR = fmt::Sprint("USTAR cannot encode {}={}", name, quote(s));
                format.mustNotBe(FormatUSTAR);
            }
            if (paxKey == paxNone) {
                whyNoPAX = fmt::Sprint("PAX cannot encode {}={}", name, quote(s));
                format.mustNotBe(FormatPAX);
            } else {
                paxHdrs[string(paxKey)] = s;
            }
        }
        if (auto v = paxRecord(paxKey); v && *v == s) paxHdrs[string(paxKey)] = *v;
    };
    auto verifyNumeric = [&](int64 n, std::size_t size, std::string_view name, std::string_view paxKey) {
        if (!fitsInBase256(int(size), n)) {
            whyNoGNU = fmt::Sprint("GNU cannot encode {}={}", name, n);
            format.mustNotBe(FormatGNU);
        }
        if (!fitsInOctal(int(size), n)) {
            whyNoUSTAR = fmt::Sprint("USTAR cannot encode {}={}", name, n);
            format.mustNotBe(FormatUSTAR);
            if (paxKey == paxNone) {
                whyNoPAX = fmt::Sprint("PAX cannot encode {}={}", name, n);
                format.mustNotBe(FormatPAX);
            } else {
                paxHdrs[string(paxKey)] = strconv::FormatInt(n, 10);
            }
        }
        if (auto v = paxRecord(paxKey); v && *v == strconv::FormatInt(n, 10)) paxHdrs[string(paxKey)] = *v;
    };
    auto verifyTime = [&](const time::Time& ts, std::size_t size, std::string_view name, std::string_view paxKey) {
        if (ts.IsZero()) return;  // always okay
        if (!fitsInBase256(int(size), ts.Unix())) {
            whyNoGNU = fmt::Sprint("GNU cannot encode {}={}", name, ts);
            format.mustNotBe(FormatGNU);
        }
        bool isMtime = paxKey == paxMtime;
        bool fitsOctal = fitsInOctal(int(size), ts.Unix());
        if ((isMtime && !fitsOctal) || !isMtime) {
            whyNoUSTAR = fmt::Sprint("USTAR cannot encode {}={}", name, ts);
            format.mustNotBe(FormatUSTAR);
        }
        bool needsNano = ts.Nanosecond() != 0;
        if (!isMtime || !fitsOctal || needsNano) {
            preferPAX = true;  // USTAR may truncate sub-second measurements
            if (paxKey == paxNone) {
                whyNoPAX = fmt::Sprint("PAX cannot encode {}={}", name, ts);
                format.mustNotBe(FormatPAX);
            } else {
                paxHdrs[string(paxKey)] = formatPAXTime(ts);
            }
        }
        if (auto v = paxRecord(paxKey); v && *v == formatPAXTime(ts)) paxHdrs[string(paxKey)] = *v;
    };

    // Check basic fields.
    block blk;
    auto v7 = blk.toV7();
    auto ustar = blk.toUSTAR();
    auto gnu = blk.toGNU();
    verifyString(h.Name, v7.name().size(), "Name", paxPath);
    verifyString(h.Linkname, v7.linkName().size(), "Linkname", paxLinkpath);
    verifyString(h.Uname, ustar.userName().size(), "Uname", paxUname);
    verifyString(h.Gname, ustar.groupName().size(), "Gname", paxGname);
    verifyNumeric(h.Mode, v7.mode().size(), "Mode", paxNone);
    verifyNumeric(int64(h.Uid), v7.uid().size(), "Uid", paxUid);
    verifyNumeric(int64(h.Gid), v7.gid().size(), "Gid", paxGid);
    verifyNumeric(h.Size, v7.size().size(), "Size", paxSize);
    verifyNumeric(h.Devmajor, ustar.devMajor().size(), "Devmajor", paxNone);
    verifyNumeric(h.Devminor, ustar.devMinor().size(), "Devminor", paxNone);
    verifyTime(h.ModTime, v7.modTime().size(), "ModTime", paxMtime);
    verifyTime(h.AccessTime, gnu.accessTime().size(), "AccessTime", paxAtime);
    verifyTime(h.ChangeTime, gnu.changeTime().size(), "ChangeTime", paxCtime);

    // Check for header-only types.
    string whyOnlyPAX, whyOnlyGNU;
    switch (h.Typeflag) {
    case TypeReg:
    case TypeChar:
    case TypeBlock:
    case TypeFifo:
    case TypeGNUSparse:
        // Exclude TypeLink and TypeSymlink, since they may reference directories.
        if (h.Name.ends_with("/")) {
            return {FormatUnknown, {}, make_ptr<headerError>(std::vector<string>{"filename may not have trailing slash"})};
        }
        break;
    case TypeXHeader:
    case TypeGNULongName:
    case TypeGNULongLink:
        return {FormatUnknown, {},
                make_ptr<headerError>(std::vector<string>{
                    "cannot manually encode TypeXHeader, TypeGNULongName, or TypeGNULongLink headers"})};
    case TypeXGlobalHeader: {
        Header h2{.Typeflag = h.Typeflag, .Name = h.Name, .Xattrs = h.Xattrs, .PAXRecords = h.PAXRecords, .Format = h.Format};
        if (!equalHeaders(h, h2)) {
            return {FormatUnknown, {},
                    make_ptr<headerError>(std::vector<string>{"only PAXRecords should be set for TypeXGlobalHeader"})};
        }
        whyOnlyPAX = "only PAX supports TypeXGlobalHeader";
        format.mayOnlyBe(FormatPAX);
        break;
    }
    }
    if (!isHeaderOnlyType(h.Typeflag) && h.Size < 0) {
        return {FormatUnknown, {}, make_ptr<headerError>(std::vector<string>{"negative size on header-only type"})};
    }

    // Check PAX records.
    if (!h.Xattrs.empty()) {
        for (auto& [k, v] : h.Xattrs) paxHdrs[string::concat(paxSchilyXattr, k)] = v;
        whyOnlyPAX = "only PAX supports Xattrs";
        format.mayOnlyBe(FormatPAX);
    }
    if (!h.PAXRecords.empty()) {
        for (auto& [k, v] : h.PAXRecords) {
            if (paxHdrs.contains(k)) continue;  // do not overwrite existing records
            if (h.Typeflag == TypeXGlobalHeader) {
                paxHdrs[k] = v;  // copy all records
            } else if (!basicKey(k) && !k.starts_with(paxGNUSparse)) {
                paxHdrs[k] = v;  // ignore local records that may conflict
            }
        }
        whyOnlyPAX = "only PAX supports PAXRecords";
        format.mayOnlyBe(FormatPAX);
    }
    for (auto& [k, v] : paxHdrs) {
        if (!validPAXRecord(k, v)) {
            return {FormatUnknown, {},
                    make_ptr<headerError>(std::vector<string>{fmt::Sprint("invalid PAX record: {}", quote(k + " = " + v))})};
        }
    }

    // Check desired format.
    if (Format wantFormat = h.Format; wantFormat != FormatUnknown) {
        if (wantFormat.has(FormatPAX) && !preferPAX) wantFormat.mayBe(FormatUSTAR);  // PAX implies USTAR allowed too
        format.mayOnlyBe(wantFormat);  // set union of formats allowed and format wanted
    }
    error err;
    if (format == FormatUnknown) {
        std::vector<string> why;
        if (h.Format == FormatUSTAR) {
            why = {"Format specifies USTAR", whyNoUSTAR, whyOnlyPAX, whyOnlyGNU};
        } else if (h.Format == FormatPAX) {
            why = {"Format specifies PAX", whyNoPAX, whyOnlyGNU};
        } else if (h.Format == FormatGNU) {
            why = {"Format specifies GNU", whyNoGNU, whyOnlyPAX};
        } else {
            why = {whyNoUSTAR, whyNoPAX, whyNoGNU, whyOnlyPAX, whyOnlyGNU};
        }
        err = make_ptr<headerError>(std::move(why));
    }
    return {format, std::move(paxHdrs), err};
}

namespace {

// headerFileInfo implements fs.FileInfo, over a copy of the Header.
class headerFileInfo final : public fs::FileInfo {
public:
    explicit headerFileInfo(Header h) : h(std::move(h)) {}

    int64 Size() const override { return h.Size; }
    bool IsDir() const override { return Mode().IsDir(); }
    time::Time ModTime() const override { return h.ModTime; }
    const void* Sys() const override { return &h; }

    // Name returns the base name of the file.
    string Name() const override {
        if (IsDir()) return path::Base(path::Clean(h.Name));
        return path::Base(h.Name);
    }

    // Mode returns the permission and mode bits for the headerFileInfo.
    fs::FileMode Mode() const override {
        // Set file permission bits.
        fs::FileMode mode = fs::FileMode(uint32(h.Mode)).Perm();

        // Set setuid, setgid and sticky bits.
        if (h.Mode & c_ISUID) mode |= fs::ModeSetuid;
        if (h.Mode & c_ISGID) mode |= fs::ModeSetgid;
        if (h.Mode & c_ISVTX) mode |= fs::ModeSticky;

        // Set file mode bits; clear perm, setuid, setgid, and sticky bits.
        switch (int64(uint32(h.Mode)) & ~int64(07777)) {
        case c_ISDIR: mode |= fs::ModeDir; break;
        case c_ISFIFO: mode |= fs::ModeNamedPipe; break;
        case c_ISLNK: mode |= fs::ModeSymlink; break;
        case c_ISBLK: mode |= fs::ModeDevice; break;
        case c_ISCHR: mode |= fs::ModeDevice | fs::ModeCharDevice; break;
        case c_ISSOCK: mode |= fs::ModeSocket; break;
        }

        switch (h.Typeflag) {
        case TypeSymlink: mode |= fs::ModeSymlink; break;
        case TypeChar: mode |= fs::ModeDevice | fs::ModeCharDevice; break;
        case TypeBlock: mode |= fs::ModeDevice; break;
        case TypeDir: mode |= fs::ModeDir; break;
        case TypeFifo: mode |= fs::ModeNamedPipe; break;
        }
        return mode;
    }

    Header h;
};

#if !defined(_WIN32)
#if defined(__APPLE__)
// The user or group name of id, from the system (getpwuid and getgrgid):
// macOS has its users in a directory service, not in /etc/passwd. The names
// found are kept.
string lookupName(bool group, isize id) {
    struct cache {
        sync::Mutex mu;
        std::unordered_map<isize, string> names;
    };
    static cache users, groups;  // only allocates: the lookup is below
    auto& c = group ? groups : users;
    {
        std::lock_guard lock(c.mu);
        if (auto it = c.names.find(id); it != c.names.end()) return it->second;
    }
    string name;
    for (std::vector<char> buf(1024); buf.size() <= std::size_t(1) << 20; buf.resize(buf.size() * 2)) {
        int e;
        {
            runtime::blockingCall b;
            if (group) {
                struct group g, *res = nullptr;
                e = ::getgrgid_r(gid_t(id), &g, buf.data(), buf.size(), &res);
                if (!e && res) name = string(std::string_view(res->gr_name));
            } else {
                struct passwd p, *res = nullptr;
                e = ::getpwuid_r(uid_t(id), &p, buf.data(), buf.size(), &res);
                if (!e && res) name = string(std::string_view(res->pw_name));
            }
        }
        if (e != ERANGE) break;
    }
    if (!name.empty()) {
        std::lock_guard lock(c.mu);
        c.names[id] = name;
    }
    return name;
}
#else
// The user or group name of id, from /etc/passwd or /etc/group (whose
// third field is the id), as Go's pure-Go os/user looks them up; the
// names found are kept.
string lookupName(const char* file, isize id) {
    struct cache {
        sync::Mutex mu;
        std::unordered_map<isize, string> names;
    };
    static cache users, groups;  // only allocates: the loading is below
    auto& c = std::string_view(file) == "/etc/passwd" ? users : groups;
    {
        std::lock_guard lock(c.mu);
        if (auto it = c.names.find(id); it != c.names.end()) return it->second;
    }
    auto [data, err] = os::ReadFile(file);
    if (err) return {};
    string want = strconv::Itoa(int64(id));
    for (auto line : strings::Lines(String(data))) {
        auto fields = strings::Split(strings::TrimRight(line, "\n"), ":");
        if (fields.len() >= 3 && fields[2] == want && !fields[0].empty() && fields[0][0] != '#') {
            std::lock_guard lock(c.mu);
            c.names[id] = fields[0];
            return fields[0];
        }
    }
    return {};
}
#endif

// statUnix fills h from the struct stat of an os FileInfo (stat_unix.go).
void statUnix(const fs::FileInfo& fi, Header& h, bool doNameLookups) {
    auto* osfi = dynamic_cast<const os::detail::fileStat*>(&fi);
    if (!osfi) return;
    const syscall::Stat_t& sys = osfi->sys;
    h.Uid = isize(sys.Uid);
    h.Gid = isize(sys.Gid);
#if defined(__APPLE__)
    if (doNameLookups) {
        h.Uname = lookupName(false, h.Uid);
        h.Gname = lookupName(true, h.Gid);
    }
    h.AccessTime = time::Unix(sys.Atimespec.Sec, sys.Atimespec.Nsec);
    h.ChangeTime = time::Unix(sys.Ctimespec.Sec, sys.Ctimespec.Nsec);
#else
    if (doNameLookups) {
        h.Uname = lookupName("/etc/passwd", h.Uid);
        h.Gname = lookupName("/etc/group", h.Gid);
    }
    h.AccessTime = time::Unix(sys.Atim.Sec, sys.Atim.Nsec);
    h.ChangeTime = time::Unix(sys.Ctim.Sec, sys.Ctim.Nsec);
#endif

    // Best effort at populating Devmajor and Devminor.
    if (h.Typeflag == TypeChar || h.Typeflag == TypeBlock) {
#if defined(__APPLE__)
        uint32 dev = uint32(sys.Rdev);
        uint32 major = (dev >> 24) & 0xff;
        uint32 minor = dev & 0xffffff;
#else
        uint64 dev = sys.Rdev;
        uint32 major = uint32((dev & 0x00000000000fff00) >> 8);
        major |= uint32((dev & 0xfffff00000000000) >> 32);
        uint32 minor = uint32((dev & 0x00000000000000ff) >> 0);
        minor |= uint32((dev & 0x00000ffffff00000) >> 12);
#endif
        h.Devmajor = int64(major);
        h.Devminor = int64(minor);
    }
}
#endif

}  // namespace

ptr<fs::FileInfo> Header::FileInfo() const { return make_ptr<headerFileInfo>(*this); }

std::pair<Header, error> FileInfoHeader(const fs::FileInfo& fi, std::string_view link) {
    fs::FileMode fm = fi.Mode();
    Header h{
        .Name = fi.Name(),
        .Mode = int64(uint32(fm.Perm())),  // or'd with c_IS* constants later
        .ModTime = fi.ModTime(),
    };
    if (fm.IsRegular()) {
        h.Typeflag = TypeReg;
        h.Size = fi.Size();
    } else if (fi.IsDir()) {
        h.Typeflag = TypeDir;
        h.Name = h.Name + "/";
    } else if (fm & fs::ModeSymlink) {
        h.Typeflag = TypeSymlink;
        h.Linkname = string(link);
    } else if (fm & fs::ModeDevice) {
        h.Typeflag = (fm & fs::ModeCharDevice) ? TypeChar : TypeBlock;
    } else if (fm & fs::ModeNamedPipe) {
        h.Typeflag = TypeFifo;
    } else if (fm & fs::ModeSocket) {
        return {Header(), errors::New("archive/tar: sockets not supported")};
    } else {
        return {Header(), fmt::Errorf("archive/tar: unknown file mode {}", fm)};
    }
    if (fm & fs::ModeSetuid) h.Mode |= c_ISUID;
    if (fm & fs::ModeSetgid) h.Mode |= c_ISGID;
    if (fm & fs::ModeSticky) h.Mode |= c_ISVTX;
    // If possible, populate additional fields from OS-specific
    // FileInfo fields.
    if (auto* hfi = dynamic_cast<const headerFileInfo*>(&fi)) {
        // This FileInfo came from a Header (not the OS). Use the
        // original Header to populate all remaining fields.
        const Header& sys = hfi->h;
        h.Uid = sys.Uid;
        h.Gid = sys.Gid;
        h.Uname = sys.Uname;
        h.Gname = sys.Gname;
        h.AccessTime = sys.AccessTime;
        h.ChangeTime = sys.ChangeTime;
        h.Xattrs = sys.Xattrs;
        if (sys.Typeflag == TypeLink) {
            // hard link
            h.Typeflag = TypeLink;
            h.Size = 0;
            h.Linkname = sys.Linkname;
        }
        h.PAXRecords = sys.PAXRecords;
    }
    bool doNameLookups = true;
    if (auto* iface = dynamic_cast<const FileInfoNames*>(&fi)) {
        doNameLookups = false;
        error err;
        std::tie(h.Gname, err) = iface->Gname();
        if (err) return {Header(), err};
        std::tie(h.Uname, err) = iface->Uname();
        if (err) return {Header(), err};
    }
#if defined(_WIN32)
    // As Go's: stat_unix.go is Unix's alone, so a Windows FileInfo adds
    // nothing more.
    (void)doNameLookups;
#else
    statUnix(fi, h, doNameLookups);
#endif
    return {std::move(h), nullptr};
}

// isHeaderOnlyType checks if the given type flag is of the type that has no
// data section even if a size is specified.
bool isHeaderOnlyType(byte flag) noexcept {
    switch (flag) {
    case TypeLink:
    case TypeSymlink:
    case TypeChar:
    case TypeBlock:
    case TypeDir:
    case TypeFifo: return true;
    default: return false;
    }
}

// splitUSTARPath splits a path according to USTAR prefix and suffix rules.
// If the path is not splittable, then it will return ("", "", false).
std::tuple<string, string, bool> splitUSTARPath(const string& name) {
    std::size_t length = name.size();
    if (length <= std::size_t(nameSize) || !isASCII(name)) {
        return {{}, {}, false};
    } else if (length > std::size_t(prefixSize) + 1) {
        length = std::size_t(prefixSize) + 1;
    } else if (name[length - 1] == '/') {
        length--;
    }

    isize i = strings::LastIndex(name.view().substr(0, length), "/");
    isize nlen = isize(name.size()) - i - 1;  // nlen is length of suffix
    isize plen = i;                           // plen is length of prefix
    if (i <= 0 || nlen > nameSize || nlen == 0 || plen > prefixSize) return {{}, {}, false};
    return {name.slice(0, std::size_t(i)), name.slice(std::size_t(i) + 1), true};
}

}  // namespace gopp::tar
