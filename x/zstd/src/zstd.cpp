// The zstd package, after github.com/klauspost/compress/zstd v1.18.7
// (encoder.go, encoder_options.go, decoder.go, decoder_options.go and
// errors.go), over libzstd's streaming API.
#include <gopp/zstd.hpp>

#include <gopp/fmt.hpp>
#include <gopp/strings.hpp>

// ZSTD_d_forceIgnoreChecksum is one of the experimental parameters.
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>
#include <zstd_errors.h>

#include <algorithm>
#include <bit>
#include <memory>

namespace gopp::zstd {

const error ErrMagicMismatch = errors::detail::forever(errors::New("invalid input: magic number mismatch"));
const error ErrWindowSizeExceeded = errors::detail::forever(errors::New("window size exceeded"));
const error ErrDecoderSizeExceeded = errors::detail::forever(errors::New("decompressed size exceeds configured limit"));
const error ErrCRCMismatch = errors::detail::forever(errors::New("CRC check failed"));
const error ErrDecoderClosed = errors::detail::forever(errors::New("decoder used after Close"));
const error ErrEncoderClosed = errors::detail::forever(errors::New("encoder used after Close"));
const error ErrDecoderNilInput = errors::detail::forever(errors::New("nil input provided as reader"));

namespace {

struct cctxDeleter {
    void operator()(ZSTD_CCtx* c) const noexcept { ZSTD_freeCCtx(c); }
};
struct dctxDeleter {
    void operator()(ZSTD_DCtx* d) const noexcept { ZSTD_freeDCtx(d); }
};
using cctxPtr = std::unique_ptr<ZSTD_CCtx, cctxDeleter>;
using dctxPtr = std::unique_ptr<ZSTD_DCtx, dctxDeleter>;

int zstdLevel(EncoderLevel l) {
    switch (l) {
    case SpeedFastest: return 1;
    case SpeedDefault: return 3;
    case SpeedBetterCompression: return 7;
    case SpeedBestCompression: return 11;
    }
    return ZSTD_CLEVEL_DEFAULT;
}

// The error of a libzstd result code, from the decoder.
error decodeError(std::size_t code) {
    switch (ZSTD_getErrorCode(code)) {
    case ZSTD_error_prefix_unknown: return fmt::Errorf("zstd: {}", fmt::W(ErrMagicMismatch));
    case ZSTD_error_checksum_wrong: return fmt::Errorf("zstd: {}", fmt::W(ErrCRCMismatch));
    case ZSTD_error_frameParameter_windowTooLarge: return fmt::Errorf("zstd: {}", fmt::W(ErrWindowSizeExceeded));
    case ZSTD_error_memory_allocation: panic("zstd: out of memory");
    default: return fmt::Errorf("zstd: corrupt input: {}", ZSTD_getErrorName(code));
    }
}

// The error of a libzstd result code, from the encoder.
error encodeError(std::size_t code) {
    if (ZSTD_getErrorCode(code) == ZSTD_error_memory_allocation) panic("zstd: out of memory");
    return fmt::Errorf("zstd: {}", ZSTD_getErrorName(code));
}

error truncated() { return fmt::Errorf("zstd: truncated frame: {}", fmt::W(io::ErrUnexpectedEOF)); }

void check(std::size_t code) {
    if (ZSTD_isError(code)) panic(fmt::Sprint("zstd: {}", ZSTD_getErrorName(code)));
}

cctxPtr newCCtx(const encoderOptions& o) {
    cctxPtr c(ZSTD_createCCtx());
    if (!c) panic("zstd: out of memory");
    check(ZSTD_CCtx_setParameter(c.get(), ZSTD_c_compressionLevel, zstdLevel(o.level)));
    check(ZSTD_CCtx_setParameter(c.get(), ZSTD_c_checksumFlag, o.crc ? 1 : 0));
    if (o.windowSize > 0) {
        check(ZSTD_CCtx_setParameter(c.get(), ZSTD_c_windowLog, std::countr_zero(unsigned(o.windowSize))));
    }
    return c;
}

dctxPtr newDCtx(const decoderOptions& o) {
    dctxPtr d(ZSTD_createDCtx());
    if (!d) panic("zstd: out of memory");
    // libzstd limits windows to a power of two: the largest one within
    // both limits.
    uint64 limit = std::min(o.maxWindowSize, o.maxDecodedSize);
    int windowLog = std::clamp(int(std::bit_width(limit)) - 1, int(ZSTD_WINDOWLOG_MIN), int(ZSTD_WINDOWLOG_MAX));
    check(ZSTD_DCtx_setParameter(d.get(), ZSTD_d_windowLogMax, windowLog));
    if (o.ignoreChecksum) check(ZSTD_DCtx_setParameter(d.get(), ZSTD_d_forceIgnoreChecksum, ZSTD_d_ignoreChecksum));
    return d;
}

ZSTD_CCtx* cctx(void* p) { return static_cast<ZSTD_CCtx*>(p); }
ZSTD_DCtx* dctx(void* p) { return static_cast<ZSTD_DCtx*>(p); }

}  // namespace

// ---------------------------------------------------------------------------
// Levels and options

string String(EncoderLevel l) {
    switch (l) {
    case SpeedFastest: return "fastest";
    case SpeedDefault: return "default";
    case SpeedBetterCompression: return "better";
    case SpeedBestCompression: return "best";
    }
    return "invalid";
}

std::pair<bool, EncoderLevel> EncoderLevelFromString(std::string_view s) {
    for (auto l : {SpeedFastest, SpeedDefault, SpeedBetterCompression, SpeedBestCompression}) {
        if (strings::EqualFold(s, String(l))) return {true, l};
    }
    return {false, SpeedDefault};
}

EncoderLevel EncoderLevelFromZstd(int level) {
    if (level < 3) return SpeedFastest;
    if (level < 6) return SpeedDefault;
    if (level < 10) return SpeedBetterCompression;
    return SpeedBestCompression;
}

EOption WithEncoderLevel(EncoderLevel l) {
    return {[l](encoderOptions& o) -> error {
        if (int(l) < int(SpeedFastest) || int(l) > int(SpeedBestCompression)) return errors::New("unknown encoder level");
        o.level = l;
        return nullptr;
    }};
}

EOption WithEncoderCRC(bool b) {
    return {[b](encoderOptions& o) -> error {
        o.crc = b;
        return nullptr;
    }};
}

EOption WithWindowSize(int n) {
    return {[n](encoderOptions& o) -> error {
        if (n < MinWindowSize) return fmt::Errorf("window size must be at least {}", MinWindowSize);
        if (n > MaxWindowSize) return fmt::Errorf("window size must be at most {}", MaxWindowSize);
        if ((n & (n - 1)) != 0) return errors::New("window size must be a power of 2");
        o.windowSize = n;
        return nullptr;
    }};
}

EOption WithZeroFrames(bool b) {
    return {[b](encoderOptions& o) -> error {
        o.fullZero = b;
        return nullptr;
    }};
}

DOption WithDecoderMaxMemory(uint64 n) {
    return {[n](decoderOptions& o) -> error {
        if (n == 0) return errors::New("WithDecoderMaxMemory must be at least 1");
        if (n > uint64(1) << 63) return errors::New("WithDecoderMaxmemory must be less than 1 << 63");
        o.maxDecodedSize = n;
        return nullptr;
    }};
}

DOption WithDecoderMaxWindow(uint64 size) {
    return {[size](decoderOptions& o) -> error {
        if (size < MinWindowSize) return errors::New("WithMaxWindowSize must be at least 1KB, 1024 bytes");
        if (size > (uint64(1) << 41) + 7 * (uint64(1) << 38)) {
            return errors::New("WithMaxWindowSize must be less than (1<<41) + 7*(1<<38) ~ 3.75TB");
        }
        o.maxWindowSize = size;
        return nullptr;
    }};
}

DOption IgnoreChecksum(bool b) {
    return {[b](decoderOptions& o) -> error {
        o.ignoreChecksum = b;
        return nullptr;
    }};
}

// ---------------------------------------------------------------------------
// Encoder

std::pair<ptr<Encoder>, error> NewWriter(ptr<io::Writer> w, std::initializer_list<EOption> opts) {
    encoderOptions o;
    for (auto& opt : opts) {
        if (auto err = opt.apply(o)) return {nullptr, err};
    }
    return {make_ptr<Encoder>(std::move(w), o), nullptr};
}

Encoder::Encoder(ptr<io::Writer> w, encoderOptions o) : o_(o) {
    cctx_ = newCCtx(o_).release();
    Reset(std::move(w));
}

Encoder::~Encoder() { ZSTD_freeCCtx(cctx(cctx_)); }

void Encoder::Reset(ptr<io::Writer> w) {
    w_ = std::move(w);
    ZSTD_CCtx_reset(cctx(cctx_), ZSTD_reset_session_only);
    if (w_ && out_.empty()) out_ = slice<byte>::make(ZSTD_CStreamOutSize());
    err_ = nullptr;
    written_ = 0;
    pledged_ = -1;
    started_ = false;
    closed_ = false;
}

void Encoder::ResetContentSize(ptr<io::Writer> w, int64 size) {
    Reset(std::move(w));
    if (size <= 0) return;
    pledged_ = size;
    check(ZSTD_CCtx_setPledgedSrcSize(cctx(cctx_), uint64(size)));
}

// Compresses in with the end directive mode, writing the output to w_.
// Returns how much of in it consumed.
std::pair<std::size_t, error> Encoder::compress(std::span<const byte> in, int mode) {
    auto directive = ZSTD_EndDirective(mode);
    ZSTD_inBuffer ib{in.data(), in.size(), 0};
    for (;;) {
        ZSTD_outBuffer ob{out_.data(), out_.size(), 0};
        std::size_t r = ZSTD_compressStream2(cctx(cctx_), &ob, &ib, directive);
        if (ZSTD_isError(r)) {
            err_ = encodeError(r);
            return {ib.pos, err_};
        }
        if (ob.pos > 0) {
            started_ = true;
            if (auto [_, err] = w_->Write(std::span<const byte>(out_.data(), ob.pos)); err) {
                err_ = err;
                return {ib.pos, err_};
            }
        }
        if (directive == ZSTD_e_continue ? ib.pos == ib.size : r == 0) return {ib.pos, nullptr};
    }
}

std::pair<isize, error> Encoder::Write(std::span<const byte> p) {
    if (closed_) return {0, ErrEncoderClosed};
    if (err_) return {0, err_};
    if (!w_) return {0, errors::New("zstd: Write on an encoder without a writer")};
    if (pledged_ > 0 && written_ + int64(p.size()) > pledged_) {
        err_ = fmt::Errorf("frame content size {} given, but {} bytes was written", pledged_, written_ + int64(p.size()));
        return {0, err_};
    }
    auto [n, err] = compress(p, ZSTD_e_continue);
    written_ += int64(n);
    return {isize(n), err};
}

std::pair<int64, error> Encoder::ReadFrom(io::Reader& r) {
    auto buf = slice<byte>::make(ZSTD_CStreamInSize());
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

error Encoder::Flush() {
    if (closed_) return nullptr;
    if (err_) return err_;
    if (!w_) return nullptr;
    return compress({}, ZSTD_e_flush).second;
}

error Encoder::Close() {
    if (closed_) return nullptr;
    if (err_) return err_;
    if (!w_) {
        if (written_ == 0) return nullptr;
        return errors::New("zstd: encoder has no writer");
    }
    closed_ = true;
    if (pledged_ > 0 && written_ != pledged_) {
        err_ = fmt::Errorf("frame content size {} given, but {} bytes was written", pledged_, written_);
        return err_;
    }
    // Empty input encodes to nothing, unless WithZeroFrames.
    if (written_ == 0 && !started_ && !o_.fullZero) {
        ZSTD_CCtx_reset(cctx(cctx_), ZSTD_reset_session_only);
        return nullptr;
    }
    return compress({}, ZSTD_e_end).second;
}

isize Encoder::MaxEncodedSize(isize size) const { return isize(ZSTD_compressBound(std::size_t(size))); }

slice<byte> Encoder::EncodeAll(std::span<const byte> src, slice<byte> dst) const {
    if (src.empty() && !o_.fullZero) return dst;
    auto c = newCCtx(o_);
    std::size_t bound = ZSTD_compressBound(src.size());
    std::size_t len = dst.len();
    if (dst.cap() - len < bound) {
        auto t = slice<byte>::make(len, len + bound);
        std::copy(dst.begin(), dst.end(), t.begin());
        dst = std::move(t);
    }
    auto out = dst.Sub(0, len + bound);
    std::size_t n = ZSTD_compress2(c.get(), out.data() + len, bound, src.data(), src.size());
    // The bound is enough for any input: an error is a bug.
    check(n);
    return dst.Sub(0, len + n);
}

// ---------------------------------------------------------------------------
// Decoder

std::pair<ptr<Decoder>, error> NewReader(ptr<io::Reader> r, std::initializer_list<DOption> opts) {
    decoderOptions o;
    for (auto& opt : opts) {
        if (auto err = opt.apply(o)) return {nullptr, err};
    }
    auto d = make_ptr<Decoder>(nullptr, o);
    if (r) {
        if (auto err = d->Reset(std::move(r))) return {nullptr, err};
    }
    return {d, nullptr};
}

Decoder::Decoder(ptr<io::Reader> r, decoderOptions o) : r_(std::move(r)), o_(o) { dctx_ = newDCtx(o_).release(); }

Decoder::~Decoder() { ZSTD_freeDCtx(dctx(dctx_)); }

error Decoder::Reset(ptr<io::Reader> r) {
    if (closed_) return ErrDecoderClosed;
    r_ = std::move(r);
    ZSTD_DCtx_reset(dctx(dctx_), ZSTD_reset_session_only);
    if (in_.empty()) in_ = slice<byte>::make(ZSTD_DStreamInSize());
    inPos_ = inLen_ = 0;
    err_ = rerr_ = nullptr;
    frameDone_ = true;
    return nullptr;
}

void Decoder::Close() {
    if (closed_) return;
    closed_ = true;
    ZSTD_freeDCtx(dctx(dctx_));
    dctx_ = nullptr;
    r_ = nullptr;
    in_ = {};
    inPos_ = inLen_ = 0;
}

std::pair<isize, error> Decoder::Read(std::span<byte> p) {
    if (closed_) return {0, ErrDecoderClosed};
    if (!r_) return {0, ErrDecoderNilInput};
    if (err_) return {0, err_};
    if (p.empty()) return {0, nullptr};
    for (int empty = 0;;) {
        // Decode what's buffered, or flush what libzstd holds of a frame
        // that's in progress.
        if (inPos_ < inLen_ || !frameDone_) {
            ZSTD_outBuffer ob{p.data(), p.size(), 0};
            ZSTD_inBuffer ib{in_.data(), inLen_, inPos_};
            std::size_t r = ZSTD_decompressStream(dctx(dctx_), &ob, &ib);
            inPos_ = ib.pos;
            if (ZSTD_isError(r)) {
                err_ = decodeError(r);
                return {0, err_};
            }
            frameDone_ = r == 0;
            if (ob.pos > 0) return {isize(ob.pos), nullptr};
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

std::pair<int64, error> Decoder::WriteTo(io::Writer& w) {
    auto buf = slice<byte>::make(ZSTD_DStreamOutSize());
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

namespace {

// Decoder.IOReadCloser's ReadCloser.
class readCloser final : public io::ReadCloser {
public:
    explicit readCloser(ptr<Decoder> d) : d_(std::move(d)) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return d_->Read(p); }
    error Close() override {
        d_->Close();
        return nullptr;
    }

private:
    ptr<Decoder> d_;
};

}  // namespace

ptr<io::ReadCloser> Decoder::IOReadCloser() { return make_ptr<readCloser>(ptr<Decoder>(this)); }

std::pair<slice<byte>, error> Decoder::DecodeAll(std::span<const byte> input, slice<byte> dst) const {
    if (closed_) return {dst, ErrDecoderClosed};
    if (input.empty()) return {dst, nullptr};
    auto d = newDCtx(o_);
    const std::size_t start = dst.len();
    // The decoded size never exceeds maxDecodedSize, so the buffer needn't
    // either, plus one byte to tell a size at the limit from one over it.
    const uint64 limit = o_.maxDecodedSize;
    std::size_t len = dst.len();
    auto room = [&](std::size_t want) {
        uint64 most = limit + 1 - std::min<uint64>(limit + 1, len - start);
        return std::size_t(std::min<uint64>(want, most));
    };
    {
        // The first frame's size, when its header records it.
        uint64 size = ZSTD_getFrameContentSize(input.data(), input.size());
        std::size_t want = size < ZSTD_CONTENTSIZE_ERROR ? std::size_t(std::min<uint64>(size, uint64(1) << 30))
                                                         : std::max<std::size_t>(input.size() * 4, 1 << 16);
        want = room(std::max<std::size_t>(want, 1));
        if (dst.cap() - len < want) {
            auto t = slice<byte>::make(len, len + want);
            std::copy(dst.begin(), dst.end(), t.begin());
            dst = std::move(t);
        }
    }
    ZSTD_inBuffer ib{input.data(), input.size(), 0};
    for (;;) {
        if (len == dst.cap()) {
            if (len - start > limit) return {dst.Sub(0, start), ErrDecoderSizeExceeded};
            std::size_t grow = room(std::max<std::size_t>(dst.cap(), 1 << 16));
            if (grow == 0) return {dst.Sub(0, start), ErrDecoderSizeExceeded};
            auto t = slice<byte>::make(len, len + grow);
            std::copy(dst.begin(), dst.begin() + len, t.begin());
            dst = std::move(t);
        }
        std::size_t spare = dst.cap() - len;
        ZSTD_outBuffer ob{dst.data() + len, spare, 0};
        std::size_t r = ZSTD_decompressStream(d.get(), &ob, &ib);
        if (ZSTD_isError(r)) return {dst.Sub(0, start), decodeError(r)};
        len += ob.pos;
        if (len - start > limit) return {dst.Sub(0, start), ErrDecoderSizeExceeded};
        if (ib.pos < ib.size) continue;
        // A frame that ended with the input is the end, even with the
        // output full: calling again would start another frame.
        if (r == 0) return {dst.Sub(0, len), nullptr};
        // libzstd flushes all it can: with room left, it's waiting for
        // input.
        if (ob.pos < spare) return {dst.Sub(0, start), truncated()};
    }
}

}  // namespace gopp::zstd
