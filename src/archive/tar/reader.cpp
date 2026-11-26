// archive/tar's Reader, ported from Go 1.27.3's archive/tar/reader.go.
#include "internal.hpp"

#include "../../internal/godebug.hpp"

#include <gopp/bytes.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>

#include <algorithm>
#include <cstring>

namespace gopp::tar {

namespace {

// zeroReader reads NULs.
struct zeroReader final : io::Reader {
    std::pair<isize, error> Read(std::span<byte> b) override {
        std::fill(b.begin(), b.end(), 0);
        return {isize(b.size()), nullptr};
    }
};

// readSpecialFile is like io.ReadAll except it returns
// ErrFieldTooLong if more than maxSpecialFileSize is read.
std::pair<slice<byte>, error> readSpecialFile(io::Reader& r) {
    auto buf = slice<byte>::make(0, 512);
    for (;;) {
        if (buf.len() == buf.cap()) buf = append(buf, byte(0)).Sub(0, buf.len());
        std::size_t room = std::min<std::size_t>(buf.cap() - buf.len(), std::size_t(maxSpecialFileSize) + 1 - buf.len());
        auto [n, err] = r.Read(std::span<byte>(buf.data() + buf.len(), room));
        buf = buf.Sub(0, buf.len() + std::size_t(n));
        if (buf.len() > std::size_t(maxSpecialFileSize)) return {{}, ErrFieldTooLong};
        if (err == io::EOF_) return {buf, nullptr};
        if (err) return {buf, err};
    }
}

// discard skips n bytes in r, reporting an error if unable to do so.
error discard(io::Reader& r, int64 n) {
    // If possible, Seek to the last byte before the end of the data section.
    // Do this because Seek is often lazy about reporting errors; this will mask
    // the fact that the stream may be truncated. We can rely on the
    // io.CopyN done shortly afterwards to trigger any IO errors.
    int64 seekSkipped = 0;  // number of bytes skipped via Seek
    if (auto* sr = dynamic_cast<io::Seeker*>(&r); sr && n > 1) {
        // Not all io.Seeker can actually Seek. For example, os.Stdin implements
        // io.Seeker, but calling Seek always returns an error and performs
        // no action. Thus, we try an innocent seek to the current position
        // to see if Seek is really supported.
        auto [pos1, err] = sr->Seek(0, io::SeekCurrent);
        if (pos1 >= 0 && !err) {
            // Seek seems supported, so perform the real Seek.
            auto [pos2, err2] = sr->Seek(n - 1, io::SeekCurrent);
            if (pos2 < 0 || err2) return err2;
            seekSkipped = pos2 - pos1;
        }
    }

    auto [copySkipped, err] = io::CopyN(io::Discard(), r, n - seekSkipped);
    if (err == io::EOF_ && seekSkipped + copySkipped < n) err = io::ErrUnexpectedEOF;
    return err;
}

std::pair<sparseDatas, error> appendSparseEntry(sparseDatas spd, sparseEntry ent) {
    if (spd.len() >= std::size_t(maxSparseFileEntries)) return {{}, errSparseTooLong};
    return {append(std::move(spd), ent), nullptr};
}

// Go's reading of a missing map key: the empty string.
string get(const paxMap& m, std::string_view k) {
    auto it = m.find(k);
    return it == m.end() ? string() : it->second;
}

// GODEBUG=tarinsecurepath.
bool tarInsecurePathOff() { return godebug::value("tarinsecurepath") == "0"; }

}  // namespace

Reader::Reader(ptr<io::Reader> r) : r_(r), curr_(make_ptr<regFileReader>(std::move(r), 0)) {}

Reader::~Reader() = default;

ptr<Reader> NewReader(ptr<io::Reader> r) { return make_ptr<Reader>(std::move(r)); }

std::pair<Header, error> Reader::Next() {
    if (err_) return {Header(), err_};
    auto [hdr, err] = next();
    err_ = err;
    if (!err && !filepath::IsLocal(hdr.Name)) {
        if (tarInsecurePathOff()) err = ErrInsecurePath;
    }
    return {std::move(hdr), err};
}

std::pair<Header, error> Reader::next() {
    paxMap paxHdrs;
    string gnuLongName, gnuLongLink;

    // Externally, Next iterates through the tar archive as if it is a series of
    // files. Internally, the tar format often uses fake "files" to add meta
    // data that describes the next file. These meta data "files" should not
    // normally be visible to the outside. As such, this loop iterates through
    // one or more "header files" until it finds a "normal file".
    Format format = FormatUSTAR | FormatPAX | FormatGNU;
    for (;;) {
        // Discard the remainder of the file and any padding.
        if (auto err = discard(*r_, curr_->physicalRemaining())) return {Header(), err};
        if (auto [_, err] = tryReadFull(*r_, std::span<byte>(blk_, std::size_t(pad_))); err) return {Header(), err};
        pad_ = 0;

        auto [hdr, err] = readHeader();
        if (err) return {Header(), err};
        if (auto err = handleRegularFile(hdr)) return {Header(), err};
        format.mayOnlyBe(hdr.Format);

        // Check for PAX/GNU special headers and files.
        switch (hdr.Typeflag) {
        case TypeXHeader:
        case TypeXGlobalHeader: {
            format.mayOnlyBe(FormatPAX);
            std::tie(paxHdrs, err) = parsePAX(*this);
            if (err) return {Header(), err};
            if (hdr.Typeflag == TypeXGlobalHeader) {
                mergePAX(hdr, paxHdrs);
                return {Header{.Typeflag = hdr.Typeflag,
                               .Name = hdr.Name,
                               .Xattrs = hdr.Xattrs,
                               .PAXRecords = hdr.PAXRecords,
                               .Format = format},
                        nullptr};
            }
            continue;  // this is a meta header affecting the next header
        }
        case TypeGNULongName:
        case TypeGNULongLink: {
            format.mayOnlyBe(FormatGNU);
            auto [realname, err] = readSpecialFile(*this);
            if (err) return {Header(), err};

            parser p;
            if (hdr.Typeflag == TypeGNULongName) {
                gnuLongName = p.parseString(realname);
            } else {
                gnuLongLink = p.parseString(realname);
            }
            continue;  // this is a meta header affecting the next header
        }
        default: {
            // The old GNU sparse format is handled here since it is technically
            // just a regular file with additional attributes.

            if (auto err = mergePAX(hdr, paxHdrs)) return {Header(), err};
            if (!gnuLongName.empty()) hdr.Name = gnuLongName;
            if (!gnuLongLink.empty()) hdr.Linkname = gnuLongLink;
            if (hdr.Typeflag == TypeRegA) {
                // Legacy archives use trailing slash for directories.
                hdr.Typeflag = hdr.Name.ends_with("/") ? TypeDir : TypeReg;
            }

            // The extended headers may have updated the size.
            // Thus, setup the regFileReader again after merging PAX headers.
            if (auto err = handleRegularFile(hdr)) return {Header(), err};

            // Sparse formats rely on being able to read from the logical data
            // section; there must be a preceding call to handleRegularFile.
            if (auto err = handleSparseFile(hdr)) return {Header(), err};

            // Set the final guess at the format.
            if (format.has(FormatUSTAR) && format.has(FormatPAX)) format.mayOnlyBe(FormatUSTAR);
            hdr.Format = format;
            return {std::move(hdr), nullptr};  // this is a file, so stop
        }
        }
    }
}

// handleRegularFile sets up the current file reader and padding such that it
// can only read the following logical data section. It will properly handle
// special headers that contain no data section.
error Reader::handleRegularFile(const Header& hdr) {
    int64 nb = hdr.Size;
    if (isHeaderOnlyType(hdr.Typeflag)) nb = 0;
    if (nb < 0) return ErrHeader;

    pad_ = blockPadding(nb);
    curr_ = make_ptr<regFileReader>(r_, nb);
    return nullptr;
}

// handleSparseFile checks if the current file is a sparse format of any type
// and sets the curr reader appropriately.
error Reader::handleSparseFile(Header& hdr) {
    sparseDatas spd;
    error err;
    if (hdr.Typeflag == TypeGNUSparse) {
        std::tie(spd, err) = readOldGNUSparseMap(*r_, hdr, asBlock(blk_));
    } else {
        std::tie(spd, err) = readGNUSparsePAXHeaders(*curr_, hdr);
    }

    // If sp is non-nil, then this is a sparse file.
    // Note that it is possible for len(sp) == 0.
    if (!err && !spd.isNil()) {
        if (isHeaderOnlyType(hdr.Typeflag) || !validateSparseEntries(spd, hdr.Size)) return ErrHeader;
        auto sph = invertSparseEntries(spd, hdr.Size);
        curr_ = make_ptr<sparseFileReader>(curr_, std::move(sph), 0);
    }
    return err;
}

// readGNUSparsePAXHeaders checks the PAX headers for GNU sparse headers.
// If they are found, then this function reads the sparse map and returns it.
// This assumes that 0.0 headers have already been converted to 0.1 headers
// by the PAX header parsing logic.
std::pair<sparseDatas, error> readGNUSparsePAXHeaders(fileReader& curr, Header& hdr) {
    // Identify the version of GNU headers.
    bool is1x0 = false;
    string major = get(hdr.PAXRecords, paxGNUSparseMajor), minor = get(hdr.PAXRecords, paxGNUSparseMinor);
    if (major == "0" && (minor == "0" || minor == "1")) {
        is1x0 = false;
    } else if (major == "1" && minor == "0") {
        is1x0 = true;
    } else if (!major.empty() || !minor.empty()) {
        return {{}, nullptr};  // unknown GNU sparse PAX version
    } else if (!get(hdr.PAXRecords, paxGNUSparseMap).empty()) {
        is1x0 = false;  // 0.0 and 0.1 did not have explicit version records, so guess
    } else {
        return {{}, nullptr};  // not a PAX format GNU sparse file
    }
    hdr.Format.mayOnlyBe(FormatPAX);

    // Update hdr from GNU sparse PAX headers.
    if (auto name = get(hdr.PAXRecords, paxGNUSparseName); !name.empty()) hdr.Name = name;
    string size = get(hdr.PAXRecords, paxGNUSparseSize);
    if (size.empty()) size = get(hdr.PAXRecords, paxGNUSparseRealSize);
    if (!size.empty()) {
        auto [n, err] = strconv::ParseInt(size, 10, 64);
        if (err) return {{}, ErrHeader};
        hdr.Size = n;
    }

    // Read the sparse map according to the appropriate format.
    if (is1x0) return readGNUSparseMap1x0(curr);
    return readGNUSparseMap0x1(hdr.PAXRecords);
}

// mergePAX merges paxHdrs into hdr for all relevant fields of Header.
error mergePAX(Header& hdr, const paxMap& paxHdrs) {
    for (auto& [k, v] : paxHdrs) {
        if (v.empty()) continue;  // keep the original USTAR value
        error err;
        if (k == paxPath) {
            hdr.Name = v;
        } else if (k == paxLinkpath) {
            hdr.Linkname = v;
        } else if (k == paxUname) {
            hdr.Uname = v;
        } else if (k == paxGname) {
            hdr.Gname = v;
        } else if (k == paxUid) {
            int64 id64;
            std::tie(id64, err) = strconv::ParseInt(v, 10, 64);
            hdr.Uid = isize(id64);  // integer overflow possible
        } else if (k == paxGid) {
            int64 id64;
            std::tie(id64, err) = strconv::ParseInt(v, 10, 64);
            hdr.Gid = isize(id64);  // integer overflow possible
        } else if (k == paxAtime) {
            std::tie(hdr.AccessTime, err) = parsePAXTime(v);
        } else if (k == paxMtime) {
            std::tie(hdr.ModTime, err) = parsePAXTime(v);
        } else if (k == paxCtime) {
            std::tie(hdr.ChangeTime, err) = parsePAXTime(v);
        } else if (k == paxSize) {
            std::tie(hdr.Size, err) = strconv::ParseInt(v, 10, 64);
        } else if (k.starts_with(paxSchilyXattr)) {
            hdr.Xattrs[k.slice(paxSchilyXattr.size())] = v;
        }
        if (err) return ErrHeader;
    }
    hdr.PAXRecords = paxHdrs;
    return nullptr;
}

// parsePAX parses PAX headers.
// If an extended header (type 'x') is invalid, ErrHeader is returned.
std::pair<paxMap, error> parsePAX(io::Reader& r) {
    auto [buf, err] = readSpecialFile(r);
    if (err) return {{}, err};
    string sbuf = String(buf);

    // For GNU PAX sparse format 0.0 support.
    // This function transforms the sparse format 0.0 headers into format 0.1
    // headers since 0.0 headers were not PAX compliant.
    std::vector<string> sparseMap;

    paxMap paxHdrs;
    while (!sbuf.empty()) {
        auto [key, value, residual, err] = parsePAXRecord(sbuf);
        if (err) return {{}, ErrHeader};
        sbuf = residual;

        if (key == paxGNUSparseOffset || key == paxGNUSparseNumBytes) {
            // Validate sparse header order and value.
            if ((sparseMap.size() % 2 == 0 && key != paxGNUSparseOffset) ||
                (sparseMap.size() % 2 == 1 && key != paxGNUSparseNumBytes) || strings::Contains(value, ",")) {
                return {{}, ErrHeader};
            }
            sparseMap.push_back(value);
        } else {
            paxHdrs[key] = value;
        }
    }
    if (!sparseMap.empty()) paxHdrs[string(paxGNUSparseMap)] = strings::Join(sparseMap, ",");
    return {std::move(paxHdrs), nullptr};
}

// readHeader reads the next block header and assumes that the underlying reader
// is already aligned to a block boundary. It returns the raw block of the
// header in case further processing is required.
//
// The err will be set to io.EOF only when one of the following occurs:
//   - Exactly 0 bytes are read and EOF is hit.
//   - Exactly 1 block of zeros is read and EOF is hit.
//   - At least 2 blocks of zeros are read.
std::pair<Header, error> Reader::readHeader() {
    static constexpr byte zeroBlock[blockSize] = {};
    block& blk = asBlock(blk_);

    // Two blocks of zero bytes marks the end of the archive.
    if (auto [_, err] = io::ReadFull(*r_, blk.bytes()); err) return {Header(), err};  // EOF is okay here; exactly 0 bytes read
    if (std::memcmp(blk.b, zeroBlock, blockSize) == 0) {
        if (auto [_, err] = io::ReadFull(*r_, blk.bytes()); err) return {Header(), err};  // EOF is okay here; exactly 1 block of zeros read
        if (std::memcmp(blk.b, zeroBlock, blockSize) == 0) return {Header(), io::EOF_};  // normal EOF; exactly 2 block of zeros read
        return {Header(), ErrHeader};  // zero block and then non-zero block
    }

    // Verify the header matches a known format.
    Format format = blk.getFormat();
    if (format == FormatUnknown) return {Header(), ErrHeader};

    parser p;
    Header hdr;

    // Unpack the V7 header.
    auto v7 = blk.toV7();
    hdr.Typeflag = v7.typeFlag()[0];
    hdr.Name = p.parseString(v7.name());
    hdr.Linkname = p.parseString(v7.linkName());
    hdr.Size = p.parseNumeric(v7.size());
    hdr.Mode = p.parseNumeric(v7.mode());
    hdr.Uid = isize(p.parseNumeric(v7.uid()));
    hdr.Gid = isize(p.parseNumeric(v7.gid()));
    hdr.ModTime = time::Unix(p.parseNumeric(v7.modTime()), 0);

    // Unpack format specific fields.
    if (format > formatV7) {
        auto ustar = blk.toUSTAR();
        hdr.Uname = p.parseString(ustar.userName());
        hdr.Gname = p.parseString(ustar.groupName());
        hdr.Devmajor = p.parseNumeric(ustar.devMajor());
        hdr.Devminor = p.parseNumeric(ustar.devMinor());

        string prefix;
        if (format.has(FormatUSTAR | FormatPAX)) {
            hdr.Format = format;
            prefix = p.parseString(ustar.prefix());

            // For Format detection, check if block is properly formatted since
            // the parser is more liberal than what USTAR actually permits.
            auto notASCII = [](rune r) { return r >= 0x80; };
            if (bytes::IndexFunc(blk.bytes(), notASCII) >= 0) hdr.Format = FormatUnknown;  // non-ASCII characters in block
            auto nul = [](std::span<const byte> b) { return b[b.size() - 1] == 0; };
            if (!(nul(v7.size()) && nul(v7.mode()) && nul(v7.uid()) && nul(v7.gid()) && nul(v7.modTime()) &&
                  nul(ustar.devMajor()) && nul(ustar.devMinor()))) {
                hdr.Format = FormatUnknown;  // numeric fields must end in NUL
            }
        } else if (format.has(formatSTAR)) {
            auto star = blk.toSTAR();
            prefix = p.parseString(star.prefix());
            hdr.AccessTime = time::Unix(p.parseNumeric(star.accessTime()), 0);
            hdr.ChangeTime = time::Unix(p.parseNumeric(star.changeTime()), 0);
        } else if (format.has(FormatGNU)) {
            hdr.Format = format;
            parser p2;
            auto gnu = blk.toGNU();
            if (auto b = gnu.accessTime(); b[0] != 0) hdr.AccessTime = time::Unix(p2.parseNumeric(b), 0);
            if (auto b = gnu.changeTime(); b[0] != 0) hdr.ChangeTime = time::Unix(p2.parseNumeric(b), 0);

            // Prior to Go1.8, the Writer had a bug where it would output
            // an invalid tar file in certain rare situations because the logic
            // incorrectly believed that the old GNU format had a prefix field.
            // This is wrong and leads to an output file that mangles the
            // atime and ctime fields, which are often left unused.
            //
            // In order to continue reading tar files created by former, buggy
            // versions of Go, we skeptically parse the atime and ctime fields.
            // If we are unable to parse them and the prefix field looks like
            // an ASCII string, then we fallback on the pre-Go1.8 behavior
            // of treating these fields as the USTAR prefix field.
            //
            // Note that this will not use the fallback logic for all possible
            // files generated by a pre-Go1.8 toolchain. If the generated file
            // happened to have a prefix field that parses as valid
            // atime and ctime fields (e.g., when they are valid octal strings),
            // then it is impossible to distinguish between a valid GNU file
            // and an invalid pre-Go1.8 file.
            //
            // See https://golang.org/issues/12594
            // See https://golang.org/issues/21005
            if (p2.err) {
                hdr.AccessTime = time::Time();
                hdr.ChangeTime = time::Time();
                if (auto s = p.parseString(ustar.prefix()); isASCII(s)) prefix = s;
                hdr.Format = FormatUnknown;  // buggy file is not GNU
            }
        }
        if (!prefix.empty()) hdr.Name = prefix + "/" + hdr.Name;
    }
    return {std::move(hdr), p.err};
}

// readOldGNUSparseMap reads the sparse map from the old GNU sparse format.
// The sparse map is stored in the tar header if it's small enough.
// If it's larger than four entries, then one or more extension headers are used
// to store the rest of the sparse map.
//
// The Header.Size does not reflect the size of any extended headers used.
// Thus, this function will read from the raw io.Reader to fetch extra headers.
// This method mutates blk in the process.
std::pair<sparseDatas, error> readOldGNUSparseMap(io::Reader& r, Header& hdr, block& blk) {
    // Make sure that the input format is GNU.
    // Unfortunately, the STAR format also has a sparse header format that uses
    // the same type flag but has a completely different layout.
    if (blk.getFormat() != FormatGNU) return {{}, ErrHeader};
    hdr.Format.mayOnlyBe(FormatGNU);

    parser p;
    hdr.Size = p.parseNumeric(blk.toGNU().realSize());
    if (p.err) return {{}, p.err};
    auto s = blk.toGNU().sparse();
    auto spd = sparseDatas::make(0, std::size_t(s.maxEntries()));
    std::size_t totalSize = s.s.size();
    while (totalSize < std::size_t(maxSpecialFileSize)) {
        for (int i = 0; i < s.maxEntries(); i++) {
            // This termination condition is identical to GNU and BSD tar.
            if (sparseOffset(s.entry(i))[0] == 0x00) break;  // don't return, need to process extended headers (even if empty)
            int64 offset = p.parseNumeric(sparseOffset(s.entry(i)));
            int64 length = p.parseNumeric(sparseLength(s.entry(i)));
            if (p.err) return {{}, p.err};
            error err;
            std::tie(spd, err) = appendSparseEntry(std::move(spd), sparseEntry{offset, length});
            if (err) return {{}, err};
        }

        if (s.isExtended()[0] > 0) {
            // There are more entries. Read an extension header and parse its entries.
            if (auto [_, err] = mustReadFull(r, blk.bytes()); err) return {{}, err};
            s = blk.toSparse();
            totalSize += s.s.size();
            continue;
        }
        return {spd, nullptr};  // done
    }
    return {{}, errSparseTooLong};
}

// readGNUSparseMap1x0 reads the sparse map as stored in GNU's PAX sparse format
// version 1.0. The format of the sparse map consists of a series of
// newline-terminated numeric fields. The first field is the number of entries
// and is always present. Following this are the entries, consisting of two
// fields (offset, length). This function must stop reading at the end
// boundary of the block containing the last newline.
//
// Note that the GNU manual says that numeric values should be encoded in octal
// format. However, the GNU tar utility itself outputs these values in decimal.
// As such, this library treats values as being encoded in decimal.
std::pair<sparseDatas, error> readGNUSparseMap1x0(io::Reader& r) {
    int64 cntNewline = 0;
    bytes::Buffer buf;
    block blk;
    std::size_t totalSize = 0;

    // feedTokens copies data in blocks from r into buf until there are
    // at least cnt newlines in buf. It will not read more blocks than needed.
    auto feedTokens = [&](int64 n) -> error {
        while (cntNewline < n) {
            totalSize += sizeof blk.b;
            if (totalSize > std::size_t(maxSpecialFileSize)) return errSparseTooLong;
            if (auto [_, err] = mustReadFull(r, blk.bytes()); err) return err;
            buf.Write(blk.bytes());
            for (byte c : blk.b) {
                if (c == '\n') cntNewline++;
            }
        }
        return nullptr;
    };

    // nextToken gets the next token delimited by a newline. This assumes that
    // at least one newline exists in the buffer.
    auto nextToken = [&]() -> string {
        cntNewline--;
        auto [tok, _] = buf.ReadString('\n');
        return strings::TrimRight(tok, "\n");
    };

    // Parse for the number of entries.
    // Use integer overflow resistant math to check this.
    if (auto err = feedTokens(1)) return {{}, err};
    auto [numEntries, err] = strconv::ParseInt(nextToken(), 10, 0);  // intentionally parse as native int
    if (err || numEntries < 0 || isize(uint64(2) * uint64(numEntries)) < isize(numEntries)) return {{}, ErrHeader};

    // Parse for all member entries.
    // numEntries is trusted after this since feedTokens limits the number of
    // tokens based on maxSpecialFileSize.
    if (auto err = feedTokens(2 * numEntries)) return {{}, err};
    auto spd = sparseDatas::make(0, std::size_t(numEntries));
    for (int64 i = 0; i < numEntries; i++) {
        auto [offset, err1] = strconv::ParseInt(nextToken(), 10, 64);
        auto [length, err2] = strconv::ParseInt(nextToken(), 10, 64);
        if (err1 || err2) return {{}, ErrHeader};
        std::tie(spd, err) = appendSparseEntry(std::move(spd), sparseEntry{offset, length});
        if (err) return {{}, err};
    }
    return {spd, nullptr};
}

// readGNUSparseMap0x1 reads the sparse map as stored in GNU's PAX sparse format
// version 0.1. The sparse map is stored in the PAX headers.
std::pair<sparseDatas, error> readGNUSparseMap0x1(const paxMap& paxHdrs) {
    // Get number of entries.
    // Use integer overflow resistant math to check this.
    string numEntriesStr = get(paxHdrs, paxGNUSparseNumBlocks);
    auto [numEntries, err] = strconv::ParseInt(numEntriesStr, 10, 0);  // intentionally parse as native int
    if (err || numEntries < 0 || isize(uint64(2) * uint64(numEntries)) < isize(numEntries)) return {{}, ErrHeader};

    // There should be two numbers in sparseMap for each entry.
    auto sparseMap = strings::Split(get(paxHdrs, paxGNUSparseMap), ",");
    if (sparseMap.len() == 1 && sparseMap[0].empty()) sparseMap = sparseMap.Sub(0, 0);
    if (int64(sparseMap.len()) != 2 * numEntries) return {{}, ErrHeader};

    // Loop through the entries in the sparse map.
    // numEntries is trusted now.
    auto spd = sparseDatas::make(0, std::size_t(numEntries));
    while (sparseMap.len() >= 2) {
        auto [offset, err1] = strconv::ParseInt(sparseMap[0], 10, 64);
        auto [length, err2] = strconv::ParseInt(sparseMap[1], 10, 64);
        if (err1 || err2) return {{}, ErrHeader};
        std::tie(spd, err) = appendSparseEntry(std::move(spd), sparseEntry{offset, length});
        if (err) return {{}, err};
        sparseMap = sparseMap.Sub(2);
    }
    return {spd, nullptr};
}

std::pair<isize, error> Reader::Read(std::span<byte> b) {
    if (err_) return {0, err_};
    auto [n, err] = curr_->Read(b);
    if (err && err != io::EOF_) err_ = err;
    return {n, err};
}

std::pair<int64, error> Reader::writeTo(io::Writer& w) {
    if (err_) return {0, err_};
    auto [n, err] = curr_->WriteTo(w);
    if (err) err_ = err;
    return {n, err};
}

std::pair<isize, error> regFileReader::Read(std::span<byte> b) {
    if (int64(b.size()) > nb) b = b.first(std::size_t(nb));
    isize n = 0;
    error err;
    if (!b.empty()) {
        std::tie(n, err) = r->Read(b);
        nb -= int64(n);
    }
    if (err == io::EOF_ && nb > 0) return {n, io::ErrUnexpectedEOF};
    if (!err && nb == 0) return {n, io::EOF_};
    return {n, err};
}

std::pair<int64, error> regFileReader::WriteTo(io::Writer& w) { return io::Copy(w, *this); }

std::pair<isize, error> sparseFileReader::Read(std::span<byte> b) {
    bool finished = int64(b.size()) >= logicalRemaining();
    if (finished) b = b.first(std::size_t(logicalRemaining()));

    auto b0 = b;
    int64 endPos = pos + int64(b.size());
    error err;
    while (endPos > pos && !err) {
        isize nf = 0;  // bytes read in fragment
        int64 holeStart = sp[0].Offset, holeEnd = sp[0].endOffset();
        if (pos < holeStart) {  // in a data fragment
            auto bf = b.first(std::size_t(std::min(int64(b.size()), holeStart - pos)));
            std::tie(nf, err) = tryReadFull(*fr, bf);
        } else {  // in a hole fragment
            auto bf = b.first(std::size_t(std::min(int64(b.size()), holeEnd - pos)));
            zeroReader z;
            std::tie(nf, err) = tryReadFull(z, bf);
        }
        b = b.subspan(std::size_t(nf));
        pos += int64(nf);
        if (pos >= holeEnd && sp.len() > 1) sp = sp.Sub(1);  // ensure last fragment always remains
    }

    isize n = isize(b0.size() - b.size());
    if (err == io::EOF_) return {n, errMissData};  // less data in dense file than sparse file
    if (err) return {n, err};
    if (logicalRemaining() == 0 && physicalRemaining() > 0) return {n, errUnrefData};  // more data in dense file than sparse file
    if (finished) return {n, io::EOF_};
    return {n, nullptr};
}

std::pair<int64, error> sparseFileReader::WriteTo(io::Writer& w) {
    auto* ws = dynamic_cast<io::Seeker*>(&w);
    if (ws) {
        if (auto [_, err] = ws->Seek(0, io::SeekCurrent); err) ws = nullptr;  // not all io.Seeker can really seek
    }
    if (!ws) return io::Copy(w, *this);

    bool writeLastByte = false;
    int64 pos0 = pos;
    error err;
    while (logicalRemaining() > 0 && !writeLastByte && !err) {
        int64 nf;  // size of fragment
        int64 holeStart = sp[0].Offset, holeEnd = sp[0].endOffset();
        if (pos < holeStart) {  // in a data fragment
            nf = holeStart - pos;
            std::tie(nf, err) = io::CopyN(w, *fr, nf);
        } else {  // in a hole fragment
            nf = holeEnd - pos;
            if (physicalRemaining() == 0) {
                writeLastByte = true;
                nf--;
            }
            std::tie(std::ignore, err) = ws->Seek(nf, io::SeekCurrent);
        }
        pos += nf;
        if (pos >= holeEnd && sp.len() > 1) sp = sp.Sub(1);  // ensure last fragment always remains
    }

    // If the last fragment is a hole, then seek to 1-byte before EOF, and
    // write a single byte to ensure the file is the right size.
    if (writeLastByte && !err) {
        byte zero[1] = {0};
        std::tie(std::ignore, err) = w.Write(zero);
        pos++;
    }

    int64 n = pos - pos0;
    if (err == io::EOF_) return {n, errMissData};  // less data in dense file than sparse file
    if (err) return {n, err};
    if (logicalRemaining() == 0 && physicalRemaining() > 0) return {n, errUnrefData};  // more data in dense file than sparse file
    return {n, nullptr};
}

std::pair<isize, error> mustReadFull(io::Reader& r, std::span<byte> b) {
    auto [n, err] = tryReadFull(r, b);
    if (err == io::EOF_) err = io::ErrUnexpectedEOF;
    return {n, err};
}

std::pair<isize, error> tryReadFull(io::Reader& r, std::span<byte> b) {
    isize n = 0;
    error err;
    while (isize(b.size()) > n && !err) {
        auto [nn, e] = r.Read(b.subspan(std::size_t(n)));
        n += nn;
        err = e;
    }
    if (isize(b.size()) == n && err == io::EOF_) err = nullptr;
    return {n, err};
}

}  // namespace gopp::tar
