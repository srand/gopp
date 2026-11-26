// archive/zip, ported from Go 1.27.3's archive/zip/struct.go and
// register.go.
#include "internal.hpp"

#include <gopp/compress/flate.hpp>
#include <gopp/path.hpp>
#include <gopp/unicode/utf8.hpp>

#include <mutex>

namespace gopp::zip {

ptr<fs::FileInfo> FileHeader::FileInfo() const { return make_ptr<headerFileInfo>(*this); }

std::pair<FileHeader, error> FileInfoHeader(const fs::FileInfo& fi) {
    int64 size = fi.Size();
    FileHeader fh{
        .Name = fi.Name(),
        .UncompressedSize64 = uint64(size),
    };
    fh.SetModTime(fi.ModTime());
    fh.SetMode(fi.Mode());
    if (fh.UncompressedSize64 > uint32max) {
        fh.UncompressedSize = uint32(uint32max);
    } else {
        fh.UncompressedSize = uint32(fh.UncompressedSize64);
    }
    return {std::move(fh), nullptr};
}

// timeZone returns a *time.Location based on the provided offset.
// If the offset is non-sensible, then this uses an offset of zero.
const time::Location* timeZone(time::Duration offset) {
    constexpr time::Duration minOffset = -12 * time::Hour;    // E.g., Baker island at -12:00
    constexpr time::Duration maxOffset = +14 * time::Hour;    // E.g., Line island at +14:00
    constexpr time::Duration offsetAlias = 15 * time::Minute; // E.g., Nepal at +5:45
    offset = offset.Round(offsetAlias);
    if (offset < minOffset || maxOffset < offset) offset = time::Duration(0);
    return time::FixedZone("", int(offset / time::Second));
}

// msDosTimeToTime converts an MS-DOS date and time into a time.Time.
// The resolution is 2s.
// See: https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-dosdatetimetofiletime
time::Time msDosTimeToTime(uint16 dosDate, uint16 dosTime) {
    return time::Date(
        // date bits 0-4: day of month; 5-8: month; 9-15: years since 1980
        int((dosDate >> 9) + 1980), time::Month((dosDate >> 5) & 0xf), int(dosDate & 0x1f),
        // time bits 0-4: second/2; 5-10: minute; 11-15: hour
        int(dosTime >> 11), int((dosTime >> 5) & 0x3f), int((dosTime & 0x1f) * 2),
        0,  // nanoseconds
        time::UTC);
}

// timeToMsDosTime converts a time.Time to an MS-DOS date and time.
// The resolution is 2s.
// See: https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-filetimetodosdatetime
std::pair<uint16, uint16> timeToMsDosTime(const time::Time& t) {
    uint16 fDate = uint16(t.Day() + (int(t.Month()) << 5) + ((t.Year() - 1980) << 9));
    uint16 fTime = uint16(t.Second() / 2 + (t.Minute() << 5) + (t.Hour() << 11));
    return {fDate, fTime};
}

time::Time FileHeader::ModTime() const { return msDosTimeToTime(ModifiedDate, ModifiedTime); }

void FileHeader::SetModTime(time::Time t) {
    t = t.UTC();  // convert to UTC for compatibility
    Modified = t;
    std::tie(ModifiedDate, ModifiedTime) = timeToMsDosTime(t);
}

fs::FileMode FileHeader::Mode() const {
    fs::FileMode mode;
    switch (CreatorVersion >> 8) {
    case creatorUnix:
    case creatorMacOSX: mode = unixModeToFileMode(ExternalAttrs >> 16); break;
    case creatorNTFS:
    case creatorVFAT:
    case creatorFAT: mode = msdosModeToFileMode(ExternalAttrs); break;
    }
    if (!Name.empty() && Name[Name.size() - 1] == '/') mode |= fs::ModeDir;
    return mode;
}

void FileHeader::SetMode(fs::FileMode mode) {
    CreatorVersion = uint16((CreatorVersion & 0xff) | creatorUnix << 8);
    ExternalAttrs = fileModeToUnixMode(mode) << 16;

    // set MSDOS attributes too, as the original zip does.
    if (mode & fs::ModeDir) ExternalAttrs |= msdosDir;
    if (!(mode & fs::FileMode(0200))) ExternalAttrs |= msdosReadOnly;
}

fs::FileMode msdosModeToFileMode(uint32 m) {
    fs::FileMode mode;
    if (m & msdosDir) {
        mode = fs::ModeDir | 0777;
    } else {
        mode = 0666;
    }
    if (m & msdosReadOnly) mode &= ~fs::FileMode(0222);
    return mode;
}

uint32 fileModeToUnixMode(fs::FileMode mode) {
    uint32 m;
    auto t = mode & fs::ModeType;
    if (t == fs::ModeDir) {
        m = s_IFDIR;
    } else if (t == fs::ModeSymlink) {
        m = s_IFLNK;
    } else if (t == fs::ModeNamedPipe) {
        m = s_IFIFO;
    } else if (t == fs::ModeSocket) {
        m = s_IFSOCK;
    } else if (t == fs::ModeDevice) {
        m = s_IFBLK;
    } else if (t == (fs::ModeDevice | fs::ModeCharDevice)) {
        m = s_IFCHR;
    } else {
        m = s_IFREG;
    }
    if (mode & fs::ModeSetuid) m |= s_ISUID;
    if (mode & fs::ModeSetgid) m |= s_ISGID;
    if (mode & fs::ModeSticky) m |= s_ISVTX;
    return m | uint32(mode & fs::FileMode(0777));
}

fs::FileMode unixModeToFileMode(uint32 m) {
    fs::FileMode mode = fs::FileMode(m & 0777);
    switch (m & s_IFMT) {
    case s_IFBLK: mode |= fs::ModeDevice; break;
    case s_IFCHR: mode |= fs::ModeDevice | fs::ModeCharDevice; break;
    case s_IFDIR: mode |= fs::ModeDir; break;
    case s_IFIFO: mode |= fs::ModeNamedPipe; break;
    case s_IFLNK: mode |= fs::ModeSymlink; break;
    case s_IFREG: break;  // nothing to do
    case s_IFSOCK: mode |= fs::ModeSocket; break;
    }
    if (m & s_ISGID) mode |= fs::ModeSetgid;
    if (m & s_ISUID) mode |= fs::ModeSetuid;
    if (m & s_ISVTX) mode |= fs::ModeSticky;
    return mode;
}

std::pair<bool, bool> detectUTF8(std::string_view s) {
    bool require = false;
    for (std::size_t i = 0; i < s.size();) {
        auto [r, size] = utf8::DecodeRuneInString(s.substr(i));
        i += std::size_t(size);
        // Officially, ZIP uses CP-437, but many readers use the system's
        // local character encoding. Most encoding are compatible with a large
        // subset of CP-437, which itself is ASCII-like.
        //
        // Forbid 0x7e and 0x5c since EUC-KR and Shift-JIS replace those
        // characters with localized currency and overline characters.
        if (r < 0x20 || r > 0x7d || r == 0x5c) {
            if (!utf8::ValidRune(r) || (r == utf8::RuneError && size == 1)) return {false, false};
            require = true;
        }
    }
    return {true, require};
}

// ---------------------------------------------------------------------------
// register.go

namespace {

// nopCloser: a WriteCloser whose Close does nothing.
struct nopCloser final : io::WriteCloser {
    explicit nopCloser(ptr<io::Writer> w) : w(std::move(w)) {}
    std::pair<isize, error> Write(std::span<const byte> p) override { return w->Write(p); }
    error Close() override { return nullptr; }
    ptr<io::Writer> w;
};

struct registry {
    sync::Mutex mu;
    std::map<uint16, Compressor> compressors;
    std::map<uint16, Decompressor> decompressors;

    registry() {
        compressors[Store] = [](ptr<io::Writer> w) -> std::pair<ptr<io::WriteCloser>, error> {
            return {make_ptr<nopCloser>(std::move(w)), nullptr};
        };
        compressors[Deflate] = [](ptr<io::Writer> w) -> std::pair<ptr<io::WriteCloser>, error> {
            auto [fw, err] = flate::NewWriter(std::move(w), 5);
            return {fw, err};
        };
        decompressors[Store] = [](ptr<io::Reader> r) { return io::NopCloser(std::move(r)); };
        decompressors[Deflate] = [](ptr<io::Reader> r) { return flate::NewReader(std::move(r)); };
    }
};

// Only allocates; nothing parks while it's made.
registry& reg() {
    static registry r;
    return r;
}

}  // namespace

void RegisterDecompressor(uint16 method, Decompressor dcomp) {
    auto& r = reg();
    std::lock_guard lock(r.mu);
    if (!r.decompressors.emplace(method, std::move(dcomp)).second) panic("decompressor already registered");
}

void RegisterCompressor(uint16 method, Compressor comp) {
    auto& r = reg();
    std::lock_guard lock(r.mu);
    if (!r.compressors.emplace(method, std::move(comp)).second) panic("compressor already registered");
}

Compressor compressor(uint16 method) {
    auto& r = reg();
    std::lock_guard lock(r.mu);
    auto it = r.compressors.find(method);
    return it == r.compressors.end() ? Compressor() : it->second;
}

Decompressor decompressor(uint16 method) {
    auto& r = reg();
    std::lock_guard lock(r.mu);
    auto it = r.decompressors.find(method);
    return it == r.decompressors.end() ? Decompressor() : it->second;
}

Decompressor decompressorTable::get(uint16 method) {
    {
        std::lock_guard lock(mu);
        if (auto it = m.find(method); it != m.end() && it->second) return it->second;
    }
    return decompressor(method);
}

}  // namespace gopp::zip
