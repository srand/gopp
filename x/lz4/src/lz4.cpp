// The lz4 package, after github.com/pierrec/lz4/v4 v4.1.34 (lz4.go,
// options.go, reader.go, writer.go and internal/lz4errors), over liblz4's
// frame (lz4frame.h) and block (lz4.h, lz4hc.h) functions.
#include <gopp/lz4.hpp>

#include <gopp/fmt.hpp>

#include <lz4.h>
#include <lz4frame.h>
#include <lz4hc.h>

#include <algorithm>
#include <bit>
#include <climits>
#include <cstring>

namespace gopp::lz4 {

const error ErrInvalidSourceShortBuffer = errors::detail::forever(errors::New("lz4: invalid source or destination buffer too short"));
const error ErrInvalidFrame = errors::detail::forever(errors::New("lz4: bad magic number"));
const error ErrInvalidHeaderChecksum = errors::detail::forever(errors::New("lz4: invalid header checksum"));
const error ErrInvalidBlockChecksum = errors::detail::forever(errors::New("lz4: invalid block checksum"));
const error ErrInvalidFrameChecksum = errors::detail::forever(errors::New("lz4: invalid frame checksum"));
const error ErrOptionInvalidCompressionLevel = errors::detail::forever(errors::New("lz4: invalid compression level"));
const error ErrOptionClosedOrError = errors::detail::forever(errors::New("lz4: cannot apply options on closed or in error object"));
const error ErrOptionInvalidBlockSize = errors::detail::forever(errors::New("lz4: invalid block size"));
const error ErrOptionNotApplicable = errors::detail::forever(errors::New("lz4: option not applicable"));
const error ErrWriterClosed = errors::detail::forever(errors::New("lz4: writer closed"));
const error ErrInvalidContentSize = errors::detail::forever(errors::New("lz4: content size mismatch"));
const error ErrInvalidFrameDescriptor = errors::detail::forever(errors::New("lz4: invalid or unsupported frame descriptor"));

namespace {

LZ4F_cctx* cctx(void* p) { return static_cast<LZ4F_cctx*>(p); }
LZ4F_dctx* dctx(void* p) { return static_cast<LZ4F_dctx*>(p); }

// liblz4's level of a CompressionLevel: Level1 to Level9 are its HC levels
// 3 to 11. -1 if l isn't a level.
int lz4Level(CompressionLevel l) {
    auto v = uint32(l);
    if (v == 0) return 0;
    for (int i = 1; i <= 9; i++) {
        if (v == uint32(1) << (8 + i)) return i + 2;
    }
    return -1;
}

LZ4F_blockSizeID_t blockSizeID(BlockSize b) {
    switch (b) {
    case Block64Kb: return LZ4F_max64KB;
    case Block256Kb: return LZ4F_max256KB;
    case Block1Mb: return LZ4F_max1MB;
    case Block4Mb: return LZ4F_max4MB;
    }
    return LZ4F_default;
}

// The error of a liblz4 frame result code, from the decoder. liblz4's
// error codes are in its static-only API, so its names tell them apart.
error decodeError(std::size_t code) {
    std::string_view name = LZ4F_getErrorName(code);
    if (name == "ERROR_frameType_unknown") return ErrInvalidFrame;
    if (name == "ERROR_headerChecksum_invalid") return ErrInvalidHeaderChecksum;
    if (name == "ERROR_blockChecksum_invalid") return ErrInvalidBlockChecksum;
    if (name == "ERROR_contentChecksum_invalid") return ErrInvalidFrameChecksum;
    if (name == "ERROR_frameSize_wrong") return ErrInvalidContentSize;
    if (name == "ERROR_headerVersion_wrong" || name == "ERROR_reservedFlag_set") return ErrInvalidFrameDescriptor;
    if (name == "ERROR_maxBlockSize_invalid") return ErrOptionInvalidBlockSize;
    if (name == "ERROR_decompressionFailed") return ErrInvalidSourceShortBuffer;
    if (name == "ERROR_allocation_failed") panic("lz4: out of memory");
    return fmt::Errorf("lz4: corrupt input: {}", name);
}

error encodeError(std::size_t code) {
    std::string_view name = LZ4F_getErrorName(code);
    if (name == "ERROR_allocation_failed") panic("lz4: out of memory");
    return fmt::Errorf("lz4: {}", name);
}

error truncated() { return fmt::Errorf("lz4: truncated frame: {}", fmt::W(io::ErrUnexpectedEOF)); }

// liblz4 takes ints: the most a block call takes at once.
constexpr std::size_t maxInt = INT_MAX;

}  // namespace

string String(BlockSize b) {
    switch (b) {
    case Block64Kb: return "Block64Kb";
    case Block256Kb: return "Block256Kb";
    case Block1Mb: return "Block1Mb";
    case Block4Mb: return "Block4Mb";
    }
    return fmt::Sprint("BlockSize({})", uint32(b));
}

string String(CompressionLevel l) {
    int n = lz4Level(l);
    if (n == 0) return "Fast";
    if (n > 0) return fmt::Sprint("Level{}", n - 2);
    return fmt::Sprint("CompressionLevel({})", uint32(l));
}

// ---------------------------------------------------------------------------
// Options

// The Options' access to a Writer's options.
struct optionAccess {
    // The options of a, if it's a Writer that may still take them.
    static std::pair<writerOptions*, error> of(applier& a) {
        auto* w = dynamic_cast<Writer*>(&a);
        if (!w) return {nullptr, ErrOptionNotApplicable};
        if (w->err_) return {nullptr, w->err_};
        if (w->begun_ || w->closed_) return {nullptr, ErrOptionClosedOrError};
        return {&w->options_, nullptr};
    }
};

Option BlockSizeOption(BlockSize size) {
    return {[size](applier& a) -> error {
        auto [o, err] = optionAccess::of(a);
        if (err) return err;
        if (blockSizeID(size) == LZ4F_default) return fmt::Errorf("{}: {}", fmt::W(ErrOptionInvalidBlockSize), uint32(size));
        o->blockSize = size;
        return nullptr;
    }};
}

Option BlockChecksumOption(bool flag) {
    return {[flag](applier& a) -> error {
        auto [o, err] = optionAccess::of(a);
        if (err) return err;
        o->blockChecksum = flag;
        return nullptr;
    }};
}

Option ChecksumOption(bool flag) {
    return {[flag](applier& a) -> error {
        auto [o, err] = optionAccess::of(a);
        if (err) return err;
        o->checksum = flag;
        return nullptr;
    }};
}

Option SizeOption(uint64 size) {
    return {[size](applier& a) -> error {
        auto [o, err] = optionAccess::of(a);
        if (err) return err;
        o->size = size;
        return nullptr;
    }};
}

Option CompressionLevelOption(CompressionLevel level) {
    return {[level](applier& a) -> error {
        auto [o, err] = optionAccess::of(a);
        if (err) return err;
        if (lz4Level(level) < 0) return fmt::Errorf("{}: {}", fmt::W(ErrOptionInvalidCompressionLevel), uint32(level));
        o->level = level;
        return nullptr;
    }};
}

// ---------------------------------------------------------------------------
// Writer

ptr<Writer> NewWriter(ptr<io::Writer> w) { return make_ptr<Writer>(std::move(w)); }

Writer::Writer(ptr<io::Writer> w) : w_(std::move(w)) {
    LZ4F_cctx* c = nullptr;
    if (LZ4F_isError(LZ4F_createCompressionContext(&c, LZ4F_VERSION))) panic("lz4: out of memory");
    cctx_ = c;
}

Writer::~Writer() { LZ4F_freeCompressionContext(cctx(cctx_)); }

error Writer::Apply(std::initializer_list<Option> options) {
    for (auto& o : options) {
        if (auto err = o.apply(*this)) return err;
    }
    return nullptr;
}

void Writer::Reset(ptr<io::Writer> w) {
    w_ = std::move(w);
    // A frame left unfinished leaves the context mid-frame: start over.
    if (begun_ && !closed_) {
        LZ4F_freeCompressionContext(cctx(cctx_));
        LZ4F_cctx* c = nullptr;
        if (LZ4F_isError(LZ4F_createCompressionContext(&c, LZ4F_VERSION))) panic("lz4: out of memory");
        cctx_ = c;
    }
    err_ = nullptr;
    written_ = 0;
    begun_ = closed_ = false;
}

namespace {

LZ4F_preferences_t preferences(const writerOptions& o) {
    LZ4F_preferences_t p;
    std::memset(&p, 0, sizeof p);
    p.frameInfo.blockSizeID = blockSizeID(o.blockSize);
    p.frameInfo.blockMode = LZ4F_blockLinked;
    p.frameInfo.contentChecksumFlag = o.checksum ? LZ4F_contentChecksumEnabled : LZ4F_noContentChecksum;
    p.frameInfo.blockChecksumFlag = o.blockChecksum ? LZ4F_blockChecksumEnabled : LZ4F_noBlockChecksum;
    p.frameInfo.contentSize = o.size;
    p.compressionLevel = lz4Level(o.level);
    return p;
}

}  // namespace

error Writer::writeOut(std::size_t n) {
    if (n == 0) return nullptr;
    if (auto [_, err] = w_->Write(std::span<const byte>(out_.data(), n)); err) err_ = err;
    return err_;
}

// Writes the frame header.
error Writer::begin() {
    auto prefs = preferences(options_);
    std::size_t need = std::max<std::size_t>(LZ4F_compressBound(std::size_t(options_.blockSize), &prefs), LZ4F_HEADER_SIZE_MAX);
    if (out_.size() < need) out_ = slice<byte>::make(need);
    std::size_t n = LZ4F_compressBegin(cctx(cctx_), out_.data(), out_.size(), &prefs);
    if (LZ4F_isError(n)) return err_ = encodeError(n);
    begun_ = true;
    return writeOut(n);
}

std::pair<isize, error> Writer::Write(std::span<const byte> p) {
    if (closed_) return {0, ErrWriterClosed};
    if (err_) return {0, err_};
    if (!begun_) {
        if (auto err = begin()) return {0, err};
    }
    if (options_.size > 0 && written_ + p.size() > options_.size) {
        err_ = fmt::Errorf("{}: {} bytes written, the frame's content size is {}", fmt::W(ErrInvalidContentSize),
                           written_ + p.size(), options_.size);
        return {0, err_};
    }
    written_ += p.size();
    std::size_t done = 0;
    const std::size_t chunk = std::size_t(options_.blockSize);
    while (done < p.size()) {
        std::size_t k = std::min(chunk, p.size() - done);
        std::size_t n = LZ4F_compressUpdate(cctx(cctx_), out_.data(), out_.size(), p.data() + done, k, nullptr);
        if (LZ4F_isError(n)) {
            err_ = encodeError(n);
            return {isize(done), err_};
        }
        done += k;
        if (auto err = writeOut(n)) return {isize(done), err};
    }
    return {isize(done), nullptr};
}

std::pair<int64, error> Writer::ReadFrom(io::Reader& r) {
    if (closed_) return {0, ErrWriterClosed};
    if (err_) return {0, err_};
    auto buf = slice<byte>::make(std::size_t(options_.blockSize));
    int64 total = 0;
    for (;;) {
        auto [n, rerr] = r.Read(buf);
        if (n > 0) {
            total += n;
            if (auto [_, err] = Write(std::span<const byte>(buf.data(), std::size_t(n))); err) return {total, err};
        }
        if (rerr == io::EOF_) return {total, nullptr};
        if (rerr) return {total, rerr};
    }
}

error Writer::Flush() {
    if (closed_) return nullptr;
    if (err_) return err_;
    if (!begun_) return nullptr;
    std::size_t n = LZ4F_flush(cctx(cctx_), out_.data(), out_.size(), nullptr);
    if (LZ4F_isError(n)) return err_ = encodeError(n);
    return writeOut(n);
}

error Writer::Close() {
    if (closed_) return err_;
    if (err_) {
        closed_ = true;
        return err_;
    }
    // An empty frame for empty input, as the lz4 tool writes.
    if (!begun_) {
        if (auto err = begin()) {
            closed_ = true;
            return err;
        }
    }
    closed_ = true;
    if (options_.size > 0 && written_ != options_.size) {
        err_ = fmt::Errorf("{}: {} bytes written, the frame's content size is {}", fmt::W(ErrInvalidContentSize), written_,
                           options_.size);
        return err_;
    }
    std::size_t n = LZ4F_compressEnd(cctx(cctx_), out_.data(), out_.size(), nullptr);
    if (LZ4F_isError(n)) return err_ = encodeError(n);
    return writeOut(n);
}

// ---------------------------------------------------------------------------
// Reader

ptr<Reader> NewReader(ptr<io::Reader> r) { return make_ptr<Reader>(std::move(r)); }

Reader::Reader(ptr<io::Reader> r) : r_(std::move(r)) {
    LZ4F_dctx* d = nullptr;
    if (LZ4F_isError(LZ4F_createDecompressionContext(&d, LZ4F_VERSION))) panic("lz4: out of memory");
    dctx_ = d;
    in_ = slice<byte>::make(64 << 10);
}

Reader::~Reader() { LZ4F_freeDecompressionContext(dctx(dctx_)); }

error Reader::Apply(std::initializer_list<Option> options) {
    for (auto& o : options) {
        if (auto err = o.apply(*this)) return err;
    }
    return nullptr;
}

void Reader::Reset(ptr<io::Reader> r) {
    r_ = std::move(r);
    LZ4F_resetDecompressionContext(dctx(dctx_));
    inPos_ = inLen_ = 0;
    err_ = rerr_ = nullptr;
    size_ = 0;
    frameDone_ = true;
    haveInfo_ = false;
}

std::pair<isize, error> Reader::Read(std::span<byte> p) {
    if (err_) return {0, err_};
    if (p.empty()) return {0, nullptr};
    for (int empty = 0;;) {
        // Decode what's buffered, or flush what liblz4 holds of a frame
        // that's in progress.
        if (inPos_ < inLen_ || !frameDone_) {
            if (frameDone_) {
                size_ = 0;
                magicLen_ = 0;
                haveInfo_ = false;
            }
            std::size_t dstSize = p.size();
            std::size_t srcSize = inLen_ - inPos_;
            std::size_t r = LZ4F_decompress(dctx(dctx_), p.data(), &dstSize, in_.data() + inPos_, &srcSize, nullptr);
            // liblz4 checks the magic number with the rest of the header,
            // once it has all of it: check it as soon as it's here, so
            // that what isn't a frame isn't taken for a truncated one.
            for (std::size_t i = 0; i < srcSize && magicLen_ < 4; i++) magic_[magicLen_++] = in_[inPos_ + i];
            inPos_ += srcSize;
            if (LZ4F_isError(r)) {
                err_ = decodeError(r);
                return {0, err_};
            }
            if (magicLen_ == 4 && r != 0) {
                uint32 m = uint32(magic_[0]) | uint32(magic_[1]) << 8 | uint32(magic_[2]) << 16 | uint32(magic_[3]) << 24;
                if (m != 0x184D2204 && (m & 0xFFFFFFF0) != 0x184D2A50) {
                    err_ = ErrInvalidFrame;
                    return {0, err_};
                }
                magicLen_ = 5;  // checked
            }
            frameDone_ = r == 0;
            if (!haveInfo_ && !frameDone_) {
                LZ4F_frameInfo_t info;
                std::size_t none = 0;
                if (!LZ4F_isError(LZ4F_getFrameInfo(dctx(dctx_), &info, nullptr, &none))) {
                    haveInfo_ = true;
                    size_ = isize(info.contentSize);
                }
            }
            if (dstSize > 0) return {isize(dstSize), nullptr};
            if (inPos_ < inLen_) continue;
        }
        if (rerr_ == io::EOF_) {
            err_ = frameDone_ ? io::EOF_ : truncated();
            return {0, err_};
        }
        if (rerr_) {
            err_ = rerr_;
            return {0, err_};
        }
        auto [n, rerr] = r_->Read(in_);
        inPos_ = 0;
        inLen_ = std::size_t(n);
        rerr_ = rerr;
        if (n == 0 && !rerr && ++empty >= 100) {
            err_ = io::ErrNoProgress;
            return {0, err_};
        }
    }
}

std::pair<int64, error> Reader::WriteTo(io::Writer& w) {
    auto buf = slice<byte>::make(64 << 10);
    int64 total = 0;
    for (;;) {
        auto [n, rerr] = Read(buf);
        if (n > 0) {
            auto [m, werr] = w.Write(std::span<const byte>(buf.data(), std::size_t(n)));
            total += m;
            if (werr) return {total, werr};
            if (m != n) return {total, io::ErrShortWrite};
        }
        if (rerr == io::EOF_) return {total, nullptr};
        if (rerr) return {total, rerr};
    }
}

// ---------------------------------------------------------------------------
// Blocks

isize CompressBlockBound(isize n) { return isize(LZ4_compressBound(int(std::min<std::size_t>(std::size_t(n), maxInt)))); }

std::pair<isize, error> CompressBlock(std::span<const byte> src, std::span<byte> dst) {
    if (src.size() > std::size_t(LZ4_MAX_INPUT_SIZE)) return {0, ErrInvalidSourceShortBuffer};
    int cap = int(std::min(dst.size(), maxInt));
    int n = LZ4_compress_default(reinterpret_cast<const char*>(src.data()), reinterpret_cast<char*>(dst.data()), int(src.size()), cap);
    if (n <= 0) return {0, ErrInvalidSourceShortBuffer};
    return {isize(n), nullptr};
}

std::pair<isize, error> CompressBlockHC(std::span<const byte> src, std::span<byte> dst, CompressionLevel depth) {
    auto d = int32(depth);
    int level = d <= 0 ? LZ4HC_CLEVEL_MAX : std::clamp(int(std::bit_width(uint32(d))), 3, int(LZ4HC_CLEVEL_MAX));
    if (src.size() > std::size_t(LZ4_MAX_INPUT_SIZE)) return {0, ErrInvalidSourceShortBuffer};
    int cap = int(std::min(dst.size(), maxInt));
    int n = LZ4_compress_HC(reinterpret_cast<const char*>(src.data()), reinterpret_cast<char*>(dst.data()), int(src.size()), cap, level);
    if (n <= 0) return {0, ErrInvalidSourceShortBuffer};
    return {isize(n), nullptr};
}

std::pair<isize, error> UncompressBlock(std::span<const byte> src, std::span<byte> dst) {
    if (src.empty()) return {0, nullptr};
    if (src.size() > maxInt) return {0, ErrInvalidSourceShortBuffer};
    int cap = int(std::min(dst.size(), maxInt));
    int n = LZ4_decompress_safe(reinterpret_cast<const char*>(src.data()), reinterpret_cast<char*>(dst.data()), int(src.size()), cap);
    if (n < 0) return {0, ErrInvalidSourceShortBuffer};
    return {isize(n), nullptr};
}

}  // namespace gopp::lz4
