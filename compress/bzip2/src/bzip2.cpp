// The compress/bzip2 package, after Go 1.27.3's compress/bzip2 API, over
// libbz2's BZ2_bzDecompress and BZ2_bzCompress.
#include <gopp/compress/bzip2.hpp>

#include <gopp/fmt.hpp>

#include <bzlib.h>

#include <algorithm>
#include <climits>
#include <cstring>

namespace gopp::bzip2 {

namespace {

constexpr std::size_t bufSize = 64 << 10;

unsigned int room(std::size_t n) { return static_cast<unsigned int>(std::min<std::size_t>(n, UINT_MAX)); }

// The decompressor: one bz_stream per stream, started again for each
// stream that follows the last.
class reader final : public io::Reader {
public:
    explicit reader(ptr<io::Reader> r) : r_(std::move(r)) { std::memset(&strm_, 0, sizeof strm_); }
    ~reader() override {
        if (active_) BZ2_bzDecompressEnd(&strm_);
    }
    reader(const reader&) = delete;
    reader& operator=(const reader&) = delete;

    std::pair<isize, error> Read(std::span<byte> p) override {
        if (err_) return {0, err_};
        if (p.empty()) return {0, nullptr};
        for (int empty = 0;;) {
            if (!active_) {
                // A stream starts with the next input; none ends the data.
                if (inPos_ == inLen_) {
                    if (rerr_) {
                        err_ = rerr_ != io::EOF_ ? rerr_ : started_ ? io::EOF_ : io::ErrUnexpectedEOF;
                        return {0, err_};
                    }
                    if (!fill(empty)) return {0, err_};
                    continue;
                }
                if (int ret = BZ2_bzDecompressInit(&strm_, 0, 0); ret != BZ_OK) panic(fmt::Sprint("bzip2: BZ2_bzDecompressInit: {}", ret));
                active_ = true;
            }
            strm_.next_in = reinterpret_cast<char*>(in_.data() + inPos_);
            strm_.avail_in = room(inLen_ - inPos_);
            strm_.next_out = reinterpret_cast<char*>(p.data());
            strm_.avail_out = room(p.size());
            const unsigned int before = strm_.avail_out;
            int ret = BZ2_bzDecompress(&strm_);
            inPos_ = std::size_t(reinterpret_cast<byte*>(strm_.next_in) - in_.data());
            isize n = isize(before - strm_.avail_out);
            switch (ret) {
            case BZ_STREAM_END:
                BZ2_bzDecompressEnd(&strm_);
                active_ = false;
                started_ = true;
                if (n > 0) return {n, nullptr};
                continue;
            case BZ_OK:
                // libbz2 returns all it can: none means it wants input.
                if (n > 0) return {n, nullptr};
                if (inPos_ < inLen_) continue;
                if (rerr_) {
                    err_ = rerr_ == io::EOF_ ? io::ErrUnexpectedEOF : rerr_;
                    return {0, err_};
                }
                if (!fill(empty)) return {0, err_};
                continue;
            case BZ_DATA_ERROR_MAGIC:
                err_ = make_ptr<StructuralError>(started_ ? "bad magic value in continuation file" : "bad magic value");
                return {0, err_};
            case BZ_DATA_ERROR: err_ = make_ptr<StructuralError>("corrupt data"); return {0, err_};
            case BZ_MEM_ERROR: panic("bzip2: out of memory");
            default: panic(fmt::Sprint("bzip2: BZ2_bzDecompress: {}", ret));
            }
        }
    }

private:
    // Reads more input; false, with err_ set, after 100 reads that return
    // nothing.
    bool fill(int& empty) {
        if (in_.empty()) in_ = slice<byte>::make(bufSize);
        auto [n, err] = r_->Read(in_);
        inPos_ = 0;
        inLen_ = std::size_t(n);
        rerr_ = err;
        if (n == 0 && !err && ++empty >= 100) {
            err_ = io::ErrNoProgress;
            return false;
        }
        return true;
    }

    ptr<io::Reader> r_;
    bz_stream strm_;
    slice<byte> in_;
    std::size_t inPos_ = 0;
    std::size_t inLen_ = 0;
    error err_;
    error rerr_;
    bool active_ = false;   // inside a stream
    bool started_ = false;  // a stream has ended
};

bz_stream* stream(void* p) { return static_cast<bz_stream*>(p); }

const error errClosed = errors::detail::forever(errors::New("bzip2: write to a closed Writer"));

}  // namespace

ptr<io::Reader> NewReader(ptr<io::Reader> r) { return make_ptr<reader>(std::move(r)); }

Writer::Writer(ptr<io::Writer> w, int level) : w_(std::move(w)), out_(slice<byte>::make(bufSize)) {
    auto* s = new bz_stream;
    std::memset(s, 0, sizeof *s);
    if (int ret = BZ2_bzCompressInit(s, level == DefaultCompression ? BestCompression : level, 0, 0); ret != BZ_OK) {
        delete s;
        if (ret == BZ_MEM_ERROR) panic("bzip2: out of memory");
        panic(fmt::Sprint("bzip2: BZ2_bzCompressInit: {}", ret));
    }
    strm_ = s;
}

Writer::~Writer() {
    BZ2_bzCompressEnd(stream(strm_));
    delete stream(strm_);
}

// Runs the compressor with action over what next_in holds, writing its
// output to w_, until it has taken all of it (BZ_RUN) or ended the stream
// (BZ_FINISH).
error Writer::compress(int action) {
    bz_stream* s = stream(strm_);
    for (;;) {
        s->next_out = reinterpret_cast<char*>(out_.data());
        s->avail_out = room(out_.size());
        int ret = BZ2_bzCompress(s, action);
        if (ret != BZ_RUN_OK && ret != BZ_FINISH_OK && ret != BZ_STREAM_END) panic(fmt::Sprint("bzip2: BZ2_bzCompress: {}", ret));
        std::size_t n = out_.size() - s->avail_out;
        if (n > 0) {
            if (auto [_, err] = w_->Write(std::span<const byte>(out_.data(), n)); err) {
                err_ = err;
                return err_;
            }
        }
        if (action == BZ_RUN ? s->avail_in == 0 : ret == BZ_STREAM_END) return nullptr;
    }
}

std::pair<isize, error> Writer::Write(std::span<const byte> p) {
    if (closed_) return {0, errClosed};
    if (err_) return {0, err_};
    bz_stream* s = stream(strm_);
    std::size_t done = 0;
    while (done < p.size()) {
        std::size_t chunk = std::min<std::size_t>(p.size() - done, UINT_MAX);
        s->next_in = const_cast<char*>(reinterpret_cast<const char*>(p.data() + done));
        s->avail_in = static_cast<unsigned int>(chunk);
        if (auto err = compress(BZ_RUN)) return {isize(done + chunk - s->avail_in), err};
        done += chunk;
    }
    return {isize(p.size()), nullptr};
}

error Writer::Close() {
    if (closed_) return nullptr;
    if (err_) return err_;
    closed_ = true;
    bz_stream* s = stream(strm_);
    s->next_in = nullptr;
    s->avail_in = 0;
    return compress(BZ_FINISH);
}

ptr<Writer> NewWriter(ptr<io::Writer> w) { return make_ptr<Writer>(std::move(w), DefaultCompression); }

std::pair<ptr<Writer>, error> NewWriterLevel(ptr<io::Writer> w, int level) {
    if (level != DefaultCompression && (level < BestSpeed || level > BestCompression)) {
        return {nullptr, fmt::Errorf("bzip2: invalid compression level: {}", level)};
    }
    return {make_ptr<Writer>(std::move(w), level), nullptr};
}

}  // namespace gopp::bzip2
