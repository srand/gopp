// The compress/bzip2 package: bzip2 decompression, after Go 1.27.3's
// compress/bzip2, and compression, which Go's package lacks. The codec is
// the C library libbz2 (bzip2 1.0.8), the reference implementation; this
// package gives it Go's API.
//
//     auto zr = bzip2::NewReader(in);
//     io::Copy(*out, *zr);
//
//     auto zw = bzip2::NewWriter(out);
//     io::Copy(*zw, *in);
//     zw->Close();
//
// A library of its own (gopp/compress/bzip2), not part of gopp, so that
// only the programs that use it link libbz2.
//
// Where go++ differs: the data errors are libbz2's, which tells a bad
// magic value from other corrupt data but not, as Go's decoder does,
// which structure is wrong: a StructuralError reads "bzip2 data invalid:
// bad magic value", "... bad magic value in continuation file" or
// "... corrupt data" (a checksum mismatch among them). Writer,
// NewWriter and NewWriterLevel are go++'s: Go has no bzip2 compressor.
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

namespace gopp::bzip2 {

// bzip2.StructuralError: the bzip2 data is syntactically invalid.
struct StructuralError : errorInterface {
    explicit StructuralError(string s) : S(std::move(s)) {}
    string Error() const override { return "bzip2 data invalid: " + S; }
    string S;
};

// bzip2.NewReader: an io::Reader that decompresses the bzip2 data read
// from r: one stream, or several concatenated, as the bzip2 tool writes
// them for concatenated files. Reading ends with io::EOF_ at the end of
// the last stream where r ends; io::ErrUnexpectedEOF if r ends inside a
// stream (or is empty); a StructuralError if the data is invalid. It may
// read more of r than the streams hold.
ptr<io::Reader> NewReader(ptr<io::Reader> r);

// The levels of NewWriterLevel: the block size, in units of 100 kB.
inline constexpr int BestSpeed = 1;
inline constexpr int BestCompression = 9;
// DefaultCompression: BestCompression, as the bzip2 tool's default.
inline constexpr int DefaultCompression = -1;

// bzip2.Writer (go++'s): compresses what's written to it into one bzip2
// stream, and writes the result to the underlying writer.
class Writer final : public io::WriteCloser {
public:
    Writer(ptr<io::Writer> w, int level);
    ~Writer() override;
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    std::pair<isize, error> Write(std::span<const byte> p) override;
    // Writes what's pending and ends the stream. It doesn't close the
    // underlying writer. Write after Close returns an error; Close after
    // Close returns nil.
    error Close() override;

private:
    error compress(int action);

    ptr<io::Writer> w_;
    void* strm_ = nullptr;  // bz_stream
    slice<byte> out_;
    error err_;
    bool closed_ = false;
};

// bzip2.NewWriter (go++'s): a Writer to w with DefaultCompression.
ptr<Writer> NewWriter(ptr<io::Writer> w);
// bzip2.NewWriterLevel (go++'s): a Writer to w with level, BestSpeed to
// BestCompression or DefaultCompression; an error for any other.
std::pair<ptr<Writer>, error> NewWriterLevel(ptr<io::Writer> w, int level);

}  // namespace gopp::bzip2
