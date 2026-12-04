// The xz package: the xz file format (version 1.0.4 of its specification)
// with the LZMA2 filter, after github.com/ulikunitz/xz v0.5.18, the
// de-facto Go xz package. The codec is the C library liblzma (XZ Utils);
// this package ports ulikunitz's API over its stream encoder and decoder.
//
//     auto [zw, err] = xz::NewWriter(out);
//     io::Copy(*zw, *in);
//     zw->Close();
//
//     auto [zr, err] = xz::NewReader(in);
//     io::Copy(*out, *zr);
//
// Streaming is bounded in memory: a Writer and a Reader hold liblzma's
// state (the dictionary, at most ReaderConfig::DictCap when reading) and
// one buffer each, whatever the length of the stream.
//
// Where go++ differs: errors about the data are liblzma's, so most read
// "xz: corrupt data" rather than naming the structure that is wrong; a
// stream cut short wraps io::ErrUnexpectedEOF. The dictionary limit's
// error is xz::ErrDictSize (ulikunitz's lzma.ErrDictSize). A Reader may
// read more of its reader than the streams hold. liblzma also decodes the
// filters that ulikunitz's package doesn't (BCJ, delta), and its encoder
// takes dictionaries up to 1.5 GiB. WriterConfig's Properties, BufSize and
// Matcher, which configure ulikunitz's own LZMA encoder, aren't ported:
// the encoder is liblzma's at its default preset (6), with DictCap as the
// dictionary, so the compressed bytes differ from ulikunitz's (both decode
// the other's). Readers and writers run on the calling fiber.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <span>
#include <utility>
#endif

namespace gopp::xz {

// xz.HeaderLen: the length of a stream's header.
inline constexpr int HeaderLen = 12;

// The checksums a stream's blocks carry (WriterConfig::CheckSum).
inline constexpr byte None = 0x0;
inline constexpr byte CRC32 = 0x1;
inline constexpr byte CRC64 = 0x4;
inline constexpr byte SHA256 = 0xa;

// lzma.MinDictCap and lzma.MaxDictCap: the dictionary capacities that
// ReaderConfig and WriterConfig accept.
inline constexpr int64 MinDictCap = 1 << 12;
inline constexpr int64 MaxDictCap = (int64(1) << 32) - 1;

// xz.ValidHeader: whether data starts with a valid stream header.
bool ValidHeader(std::span<const byte> data);

// lzma.ErrDictSize: a block's dictionary is larger than the reader allows
// (ReaderConfig::DictCap).
struct ErrDictSize : errorInterface {
    ErrDictSize(int64 configDictCap, uint32 headerDictSize);
    string Error() const override { return Message; }
    int64 ConfigDictCap;
    uint32 HeaderDictSize;
    string Message;
};

class Reader;
class Writer;

// xz.ReaderConfig: the parameters of a Reader.
struct ReaderConfig {
    // The largest dictionary a block may declare: 128 MiB if 0.
    int64 DictCap = 0;
    // Whether the input holds one stream, and nothing after it.
    bool SingleStream = false;

    // ReaderConfig.Verify: an error if a parameter is out of range. It
    // doesn't change the configuration.
    error Verify() const;
    // ReaderConfig.NewReader: a Reader of xz with these parameters, after
    // reading and checking the first stream's header.
    std::pair<ptr<Reader>, error> NewReader(ptr<io::Reader> xz) const;

    bool operator==(const ReaderConfig&) const = default;
};

// xz.Reader: decompresses the xz streams (one or more, concatenated, with
// stream padding) read from a reader. Its configuration, filled with the
// defaults, is the ReaderConfig it derives from.
class Reader final : public io::Reader, public ReaderConfig {
public:
    Reader(ReaderConfig c, ptr<io::Reader> xz, slice<byte> header);
    ~Reader() override;
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Reader.Read: io::EOF_ at the end of the last stream; an error
    // wrapping io::ErrUnexpectedEOF if the input ends inside one.
    std::pair<isize, error> Read(std::span<byte> p) override;

private:
    error fail(int ret);

    ptr<io::Reader> xz_;
    void* strm_ = nullptr;  // lzma_stream
    slice<byte> in_;
    std::size_t inPos_ = 0;
    std::size_t inLen_ = 0;
    error err_;
    error rerr_;
};

// xz.NewReader: a Reader of xz with the default parameters.
std::pair<ptr<Reader>, error> NewReader(ptr<io::Reader> xz);

// xz.WriterConfig: the parameters of a Writer.
struct WriterConfig {
    // The dictionary capacity: 8 MiB if 0.
    int64 DictCap = 0;
    // The uncompressed size of a block, after which the next starts: one
    // block if 0.
    int64 BlockSize = 0;
    // The checksum, CRC32, CRC64 or SHA256: CRC64 if 0.
    byte CheckSum = 0;
    // No checksum, whatever CheckSum says.
    bool NoCheckSum = false;

    // WriterConfig.Verify: replaces zero values with the defaults, then an
    // error if a parameter is out of range.
    error Verify();
    // WriterConfig.NewWriter: a Writer to xz with these parameters.
    std::pair<ptr<Writer>, error> NewWriter(ptr<io::Writer> xz) const;
};

// xz.Writer: compresses what's written to it into one xz stream.
class Writer final : public io::WriteCloser, public WriterConfig {
public:
    Writer(WriterConfig c, ptr<io::Writer> xz, void* strm);
    ~Writer() override;
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    std::pair<isize, error> Write(std::span<const byte> p) override;
    // Writer.Close: ends the stream (its index and footer). It doesn't
    // close the underlying writer. Write after Close returns an error;
    // Close after Close returns nil.
    error Close() override;

private:
    error code(std::span<const byte> in, int action);

    ptr<io::Writer> xz_;
    void* strm_ = nullptr;  // lzma_stream
    slice<byte> out_;
    int64 inBlock_ = 0;
    error err_;
    bool closed_ = false;
};

// xz.NewWriter: a Writer to xz with the default parameters.
std::pair<ptr<Writer>, error> NewWriter(ptr<io::Writer> xz);

}  // namespace gopp::xz
