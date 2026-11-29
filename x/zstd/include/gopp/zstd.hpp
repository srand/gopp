// The zstd package: Zstandard compression (RFC 8878), after
// github.com/klauspost/compress/zstd v1.18.7, the de-facto Go zstd package.
// The codec is the C library libzstd; this package ports klauspost's API
// over its streaming functions.
//
//     auto [enc, err] = zstd::NewWriter(out, {zstd::WithEncoderLevel(zstd::SpeedBestCompression)});
//     io::Copy(*enc, *in);
//     enc->Close();
//
//     auto [dec, err] = zstd::NewReader(in);
//     io::Copy(*out, *dec);
//     dec->Close();
//
//     auto [enc, _] = zstd::NewWriter(nullptr);      // for EncodeAll only
//     slice<byte> frame = enc->EncodeAll(src, {});
//     auto [dec, _] = zstd::NewReader(nullptr);      // for DecodeAll only
//     auto [plain, err] = dec->DecodeAll(frame, {});
//
// Streaming is bounded in memory: the Encoder and the Decoder hold libzstd's
// stream state (the window, at most the window size the frame declares) and
// one input or output buffer each, whatever the length of the stream.
//
// Errors: the decoder's errors about the data wrap klauspost's sentinels
// where it has one (errors::Is(err, zstd::ErrCRCMismatch)), with the text
// prefixed by "zstd: "; a truncated stream wraps io::ErrUnexpectedEOF.
// Errors libzstd reports that klauspost has no sentinel for read
// "zstd: corrupt input: <libzstd's message>".
//
// Where go++ differs: the options are an initializer list, as go++'s gRPC
// options are. The levels map to libzstd's levels 1, 3, 7 and 11, which are
// what klauspost's levels approximate, so the compressed bytes differ from
// klauspost's (both decode the other's). Encoders and decoders run on the
// calling fiber: WithEncoderConcurrency and WithDecoderConcurrency aren't
// ported, nor are dictionaries, WithEncoderPadding, WithSingleSegment,
// WithLowerEncoderMem, WithDecoderLowmem and the entropy options.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <functional>
#include <initializer_list>
#include <span>
#include <utility>
#endif

namespace gopp::zstd {

// zstd.ErrMagicMismatch: the input doesn't start with a zstd frame.
extern const error ErrMagicMismatch;
// zstd.ErrWindowSizeExceeded: the frame needs a window larger than the
// decoder allows (WithDecoderMaxWindow, WithDecoderMaxMemory).
extern const error ErrWindowSizeExceeded;
// zstd.ErrDecoderSizeExceeded: DecodeAll's output would exceed
// WithDecoderMaxMemory.
extern const error ErrDecoderSizeExceeded;
// zstd.ErrCRCMismatch: the frame's checksum doesn't match its content.
extern const error ErrCRCMismatch;
// zstd.ErrDecoderClosed: the decoder was used after Close.
extern const error ErrDecoderClosed;
// zstd.ErrEncoderClosed: the encoder was used after Close.
extern const error ErrEncoderClosed;
// zstd.ErrDecoderNilInput: Read on a decoder made without a reader.
extern const error ErrDecoderNilInput;

// zstd.MinWindowSize and zstd.MaxWindowSize: the window sizes
// WithWindowSize accepts.
inline constexpr int MinWindowSize = 1 << 10;
inline constexpr int MaxWindowSize = 1 << 29;

// zstd.EncoderLevel: a compression level.
enum class EncoderLevel : int {
    // zstd.SpeedFastest: libzstd's level 1.
    SpeedFastest = 1,
    // zstd.SpeedDefault: libzstd's level 3, its default.
    SpeedDefault,
    // zstd.SpeedBetterCompression: libzstd's level 7.
    SpeedBetterCompression,
    // zstd.SpeedBestCompression: libzstd's level 11.
    SpeedBestCompression,
};
inline constexpr EncoderLevel SpeedFastest = EncoderLevel::SpeedFastest;
inline constexpr EncoderLevel SpeedDefault = EncoderLevel::SpeedDefault;
inline constexpr EncoderLevel SpeedBetterCompression = EncoderLevel::SpeedBetterCompression;
inline constexpr EncoderLevel SpeedBestCompression = EncoderLevel::SpeedBestCompression;

// EncoderLevel.String: "fastest", "default", "better", "best", or
// "invalid".
string String(EncoderLevel l);
// zstd.EncoderLevelFromString: the level of a name String returns,
// case-insensitively; false and SpeedDefault for any other.
std::pair<bool, EncoderLevel> EncoderLevelFromString(std::string_view s);
// zstd.EncoderLevelFromZstd: the level closest to a libzstd level.
EncoderLevel EncoderLevelFromZstd(int level);

struct encoderOptions {
    EncoderLevel level = SpeedDefault;
    bool crc = true;
    bool fullZero = false;
    int windowSize = 0;  // 0: the level's
};

// zstd.EOption: an option of NewWriter.
struct EOption {
    std::function<error(encoderOptions&)> apply;
};
// zstd.WithEncoderLevel
EOption WithEncoderLevel(EncoderLevel l);
// zstd.WithEncoderCRC: whether frames end with a checksum (by default they
// do).
EOption WithEncoderCRC(bool b);
// zstd.WithWindowSize: the window, a power of two between MinWindowSize
// and MaxWindowSize.
EOption WithWindowSize(int n);
// zstd.WithZeroFrames: whether empty input is encoded as an empty frame.
// By default it encodes to nothing, which the decoder reads as empty.
EOption WithZeroFrames(bool b);

// zstd.Encoder: compresses what's written to it into a zstd frame, and
// whole buffers with EncodeAll.
class Encoder final : public io::WriteCloser, public io::ReaderFrom {
public:
    Encoder(ptr<io::Writer> w, encoderOptions o);
    ~Encoder() override;
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    std::pair<isize, error> Write(std::span<const byte> p) override;
    // Encoder.ReadFrom: writes all of r, until io::EOF_.
    std::pair<int64, error> ReadFrom(io::Reader& r) override;
    // Encoder.Flush: writes what's buffered as complete blocks, so that a
    // decoder can return it. The frame continues.
    error Flush();
    // Encoder.Close: ends the frame. It doesn't close the underlying
    // writer. Write after Close returns ErrEncoderClosed; Flush and Close
    // after Close return nil.
    error Close() override;
    // Encoder.Reset: starts a new frame to w, with the same options.
    void Reset(ptr<io::Writer> w);
    // Encoder.ResetContentSize: Reset, with the content size the frame's
    // header records; writing more fails, and so does Close after writing
    // less. Sizes <= 0 record none.
    void ResetContentSize(ptr<io::Writer> w, int64 size);

    // Encoder.EncodeAll: dst with src compressed as one frame appended.
    // Safe to call concurrently, and with a stream in progress.
    slice<byte> EncodeAll(std::span<const byte> src, slice<byte> dst) const;
    // Encoder.MaxEncodedSize: the largest frame EncodeAll makes of size
    // bytes.
    isize MaxEncodedSize(isize size) const;

private:
    std::pair<std::size_t, error> compress(std::span<const byte> in, int mode);

    ptr<io::Writer> w_;
    encoderOptions o_;
    void* cctx_ = nullptr;  // ZSTD_CCtx
    slice<byte> out_;
    error err_;
    int64 written_ = 0;
    int64 pledged_ = -1;
    bool started_ = false;
    bool closed_ = false;
};

// zstd.NewWriter: an Encoder to w, which may be nil for EncodeAll. Errors
// come from invalid options.
std::pair<ptr<Encoder>, error> NewWriter(ptr<io::Writer> w, std::initializer_list<EOption> opts = {});

struct decoderOptions {
    uint64 maxDecodedSize = uint64(1) << 36;  // 64 GiB, klauspost's default
    uint64 maxWindowSize = MaxWindowSize;
    bool ignoreChecksum = false;
};

// zstd.DOption: an option of NewReader.
struct DOption {
    std::function<error(decoderOptions&)> apply;
};
// zstd.WithDecoderMaxMemory: the largest output DecodeAll makes, and the
// largest window streams may use. 64 GiB by default.
DOption WithDecoderMaxMemory(uint64 n);
// zstd.WithDecoderMaxWindow: the largest window a frame may use, at least
// MinWindowSize. MaxWindowSize by default.
DOption WithDecoderMaxWindow(uint64 size);
// zstd.IgnoreChecksum: don't check the frames' checksums.
DOption IgnoreChecksum(bool b);

// zstd.Decoder: decompresses the zstd frames (one or more, concatenated,
// with skippable frames skipped) read from a reader, and whole buffers with
// DecodeAll.
class Decoder final : public io::Reader, public io::WriterTo {
public:
    Decoder(ptr<io::Reader> r, decoderOptions o);
    ~Decoder() override;
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // Decoder.Read: io::EOF_ at the end of a complete frame where the input
    // ends; an error wrapping io::ErrUnexpectedEOF if the input ends inside
    // a frame.
    std::pair<isize, error> Read(std::span<byte> p) override;
    // Decoder.WriteTo: writes everything decoded to w; io::Copy uses it.
    std::pair<int64, error> WriteTo(io::Writer& w) override;
    // Decoder.Reset: starts reading frames from r. With a nil r, Read
    // returns ErrDecoderNilInput.
    error Reset(ptr<io::Reader> r);
    // Decoder.Close: frees the stream's memory. Read after Close returns
    // ErrDecoderClosed. As in klauspost's package, it returns nothing and
    // doesn't close the reader.
    void Close();
    // Decoder.IOReadCloser: the decoder as an io::ReadCloser whose Close
    // calls Close.
    ptr<io::ReadCloser> IOReadCloser();

    // Decoder.DecodeAll: dst with the frames of input decoded appended.
    // Safe to call concurrently, and with a stream in progress.
    std::pair<slice<byte>, error> DecodeAll(std::span<const byte> input, slice<byte> dst) const;

private:
    ptr<io::Reader> r_;
    decoderOptions o_;
    void* dctx_ = nullptr;  // ZSTD_DCtx
    slice<byte> in_;
    std::size_t inPos_ = 0;
    std::size_t inLen_ = 0;
    error err_;
    error rerr_;
    bool frameDone_ = true;
    bool closed_ = false;
};

// zstd.NewReader: a Decoder of the frames read from r, which may be nil for
// DecodeAll. Errors come from invalid options.
std::pair<ptr<Decoder>, error> NewReader(ptr<io::Reader> r, std::initializer_list<DOption> opts = {});

}  // namespace gopp::zstd
