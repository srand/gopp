// The lz4 package: LZ4 compression, after github.com/pierrec/lz4/v4 v4.1.34.
// The codec is the C library liblz4; this package ports pierrec's API over
// its frame and block functions.
//
//     auto zw = lz4::NewWriter(out);
//     zw->Apply({lz4::CompressionLevelOption(lz4::Level5), lz4::BlockSizeOption(lz4::Block256Kb)});
//     io::Copy(*zw, *in);
//     zw->Close();
//
//     auto zr = lz4::NewReader(in);
//     io::Copy(*out, *zr);
//
//     auto dst = slice<byte>::make(lz4::CompressBlockBound(src.size()));
//     auto [n, err] = lz4::CompressBlock(src, dst);
//
// The frame format is LZ4's (lz4_Frame_format.md), as the lz4 tool writes
// it. Streaming is bounded in memory: a Writer and a Reader hold a block
// (at most the block size, 4 MiB by default) and liblz4's state, whatever
// the length of the stream.
//
// Where go++ differs: options are an initializer list given to Apply. The
// compression levels Level1 to Level9 are liblz4's high-compression (HC)
// levels 3 to 11, and Fast is its fast mode, so the compressed bytes differ
// from pierrec's (both decode the other's). Reader and Writer run on the
// calling fiber: ConcurrencyOption isn't ported, nor are LegacyOption,
// OnBlockDoneOption, DictionaryOption, CCompatFast, the Compressor types and
// NewCompressingReader. No option applies to a Reader. CompressBlock and
// CompressBlockHC take no hash tables, which liblz4 keeps itself.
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

namespace gopp::lz4 {

// lz4.ErrInvalidSourceShortBuffer: a block is corrupt, or dst is too small
// for it.
extern const error ErrInvalidSourceShortBuffer;
// lz4.ErrInvalidFrame: the input doesn't start with an LZ4 frame.
extern const error ErrInvalidFrame;
// lz4.ErrInvalidHeaderChecksum: the frame header's checksum is wrong.
extern const error ErrInvalidHeaderChecksum;
// lz4.ErrInvalidBlockChecksum: a block's checksum is wrong.
extern const error ErrInvalidBlockChecksum;
// lz4.ErrInvalidFrameChecksum: the frame's content checksum is wrong.
extern const error ErrInvalidFrameChecksum;
// lz4.ErrOptionInvalidCompressionLevel
extern const error ErrOptionInvalidCompressionLevel;
// lz4.ErrOptionClosedOrError: Apply after the first Write, or on a closed
// Writer.
extern const error ErrOptionClosedOrError;
// lz4.ErrOptionInvalidBlockSize: an invalid block size, given to
// BlockSizeOption or read from a frame.
extern const error ErrOptionInvalidBlockSize;
// lz4.ErrOptionNotApplicable: a Writer's option applied to a Reader.
extern const error ErrOptionNotApplicable;
// lz4.ErrWriterClosed: Write or ReadFrom on a closed Writer.
extern const error ErrWriterClosed;
// lz4.ErrInvalidContentSize: the data written or read differs from the
// content size of the frame header (SizeOption).
extern const error ErrInvalidContentSize;
// lz4.ErrInvalidFrameDescriptor: the frame descriptor has a version or
// reserved bits that the format doesn't define.
extern const error ErrInvalidFrameDescriptor;

// lz4.BlockSize: the largest block of a frame.
enum class BlockSize : uint32 {
    Block64Kb = 1 << 16,
    Block256Kb = 1 << 18,
    Block1Mb = 1 << 20,
    Block4Mb = 1 << 22,
};
inline constexpr BlockSize Block64Kb = BlockSize::Block64Kb;
inline constexpr BlockSize Block256Kb = BlockSize::Block256Kb;
inline constexpr BlockSize Block1Mb = BlockSize::Block1Mb;
inline constexpr BlockSize Block4Mb = BlockSize::Block4Mb;
// BlockSize.String: "Block64Kb" and so on.
string String(BlockSize b);

// lz4.CompressionLevel: Fast, or Level1 (fastest) to Level9 (best).
enum class CompressionLevel : uint32 {
    Fast = 0,
    Level1 = 1 << 9,
    Level2 = 1 << 10,
    Level3 = 1 << 11,
    Level4 = 1 << 12,
    Level5 = 1 << 13,
    Level6 = 1 << 14,
    Level7 = 1 << 15,
    Level8 = 1 << 16,
    Level9 = 1 << 17,
};
inline constexpr CompressionLevel Fast = CompressionLevel::Fast;
inline constexpr CompressionLevel Level1 = CompressionLevel::Level1;
inline constexpr CompressionLevel Level2 = CompressionLevel::Level2;
inline constexpr CompressionLevel Level3 = CompressionLevel::Level3;
inline constexpr CompressionLevel Level4 = CompressionLevel::Level4;
inline constexpr CompressionLevel Level5 = CompressionLevel::Level5;
inline constexpr CompressionLevel Level6 = CompressionLevel::Level6;
inline constexpr CompressionLevel Level7 = CompressionLevel::Level7;
inline constexpr CompressionLevel Level8 = CompressionLevel::Level8;
inline constexpr CompressionLevel Level9 = CompressionLevel::Level9;
// CompressionLevel.String: "Fast", "Level1" and so on.
string String(CompressionLevel l);

// What Options apply to: a Reader or a Writer.
class applier {
public:
    virtual ~applier() = default;
};

// lz4.Option: an option of Reader.Apply and Writer.Apply.
struct Option {
    std::function<error(applier&)> apply;
};
// lz4.BlockSizeOption: the Writer's block size; Block4Mb by default.
Option BlockSizeOption(BlockSize size);
// lz4.BlockChecksumOption: whether the Writer checksums each block; it
// doesn't by default.
Option BlockChecksumOption(bool flag);
// lz4.ChecksumOption: whether the Writer checksums the content; it does by
// default.
Option ChecksumOption(bool flag);
// lz4.SizeOption: the content size the Writer records in the frame
// header; 0 for none, the default.
Option SizeOption(uint64 size);
// lz4.CompressionLevelOption: the Writer's level; Fast by default.
Option CompressionLevelOption(CompressionLevel level);

struct writerOptions {
    BlockSize blockSize = Block4Mb;
    bool blockChecksum = false;
    bool checksum = true;
    uint64 size = 0;
    CompressionLevel level = Fast;
};

// lz4.Writer: compresses what's written to it into an LZ4 frame.
class Writer final : public io::WriteCloser, public io::ReaderFrom, public applier {
public:
    explicit Writer(ptr<io::Writer> w);
    ~Writer() override;
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    // Writer.Apply: applies options, before the first Write.
    error Apply(std::initializer_list<Option> options);
    std::pair<isize, error> Write(std::span<const byte> p) override;
    // Writer.ReadFrom: writes all of r, until io::EOF_.
    std::pair<int64, error> ReadFrom(io::Reader& r) override;
    // Writer.Flush: compresses what's buffered as a block and writes it;
    // nil after Close.
    error Flush();
    // Writer.Close: ends the frame. It doesn't close the underlying
    // writer.
    error Close() override;
    // Writer.Reset: starts a new frame to w, with the same options.
    void Reset(ptr<io::Writer> w);

private:
    friend struct optionAccess;
    error begin();
    error writeOut(std::size_t n);

    writerOptions options_;
    ptr<io::Writer> w_;
    void* cctx_ = nullptr;  // LZ4F_cctx
    slice<byte> out_;
    error err_;
    uint64 written_ = 0;
    bool begun_ = false;
    bool closed_ = false;
};

// lz4.NewWriter: a Writer to w with the default options.
ptr<Writer> NewWriter(ptr<io::Writer> w);

// lz4.Reader: decompresses the LZ4 frames (one or more, concatenated, with
// skippable frames skipped) read from a reader.
class Reader final : public io::Reader, public io::WriterTo, public applier {
public:
    explicit Reader(ptr<io::Reader> r);
    ~Reader() override;
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Reader.Apply: no Writer options apply.
    error Apply(std::initializer_list<Option> options);
    // Reader.Read: io::EOF_ at the end of a complete frame where the input
    // ends; an error wrapping io::ErrUnexpectedEOF if the input ends inside
    // a frame.
    std::pair<isize, error> Read(std::span<byte> p) override;
    // Reader.WriteTo: writes everything decoded to w; io::Copy uses it.
    std::pair<int64, error> WriteTo(io::Writer& w) override;
    // Reader.Reset: starts reading frames from r.
    void Reset(ptr<io::Reader> r);
    // Reader.Size: the content size the current frame's header records, 0
    // if none (or before the first Read).
    isize Size() const { return size_; }

private:
    ptr<io::Reader> r_;
    void* dctx_ = nullptr;  // LZ4F_dctx
    slice<byte> in_;
    std::size_t inPos_ = 0;
    std::size_t inLen_ = 0;
    error err_;
    error rerr_;
    isize size_ = 0;
    byte magic_[4] = {};
    int magicLen_ = 0;
    bool frameDone_ = true;
    bool haveInfo_ = false;
};

// lz4.NewReader: a Reader of the frames read from r.
ptr<Reader> NewReader(ptr<io::Reader> r);

// lz4.CompressBlockBound: the largest block CompressBlock makes of n bytes.
isize CompressBlockBound(isize n);
// lz4.CompressBlock: compresses src into dst as one LZ4 block, and returns
// its size. With dst at least CompressBlockBound(len(src)) long it always
// succeeds; with a shorter dst that the block doesn't fit in, it returns
// ErrInvalidSourceShortBuffer. (pierrec may also return 0 and nil there,
// for likely incompressible data; liblz4 doesn't tell the two apart.)
std::pair<isize, error> CompressBlock(std::span<const byte> src, std::span<byte> dst);
// lz4.CompressBlockHC: CompressBlock with liblz4's high compression, which
// searches about depth positions for matches: the HC level is the bit
// width of depth, between 3 and 12; depth <= 0 means no limit (level 12).
std::pair<isize, error> CompressBlockHC(std::span<const byte> src, std::span<byte> dst, CompressionLevel depth);
// lz4.UncompressBlock: decompresses the block src into dst, and returns
// its size; ErrInvalidSourceShortBuffer if src is corrupt or dst too small.
std::pair<isize, error> UncompressBlock(std::span<const byte> src, std::span<byte> dst);

}  // namespace gopp::lz4
