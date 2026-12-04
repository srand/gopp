// The xz package, after github.com/ulikunitz/xz v0.5.18 (reader.go,
// writer.go, format.go and lzmafilter.go), over liblzma's stream encoder
// and decoder.
#include <gopp/xz.hpp>

#include <gopp/fmt.hpp>

#include <lzma.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace gopp::xz {

namespace {

constexpr std::size_t bufSize = 64 << 10;
constexpr int64 defaultReaderDictCap = 128 << 20;
constexpr int64 defaultWriterDictCap = 8 << 20;

const error errHeaderMagic = errors::detail::forever(errors::New("xz: invalid header magic bytes"));
const error errInvalidFlags = errors::detail::forever(errors::New("xz: invalid flags"));
const error errHeaderChecksum = errors::detail::forever(errors::New("xz: invalid checksum for file header"));
const error errUnexpectedData = errors::detail::forever(errors::New("xz: unexpected data after stream"));
const error errClosed = errors::detail::forever(errors::New("xz: writer already closed"));

lzma_stream* stream(void* p) { return static_cast<lzma_stream*>(p); }

lzma_stream* newStream() {
    auto* s = new lzma_stream;
    *s = LZMA_STREAM_INIT;
    return s;
}

void freeStream(void* p) {
    if (!p) return;
    lzma_end(stream(p));
    delete stream(p);
}

// The memory liblzma's decoder needs for one LZMA2 block with a dictionary
// of dictSize: what its memory limit is compared with. It grows with the
// dictionary byte for byte.
uint64 lzma2Memusage(uint64 dictSize) {
    lzma_options_lzma opt;
    lzma_lzma_preset(&opt, LZMA_PRESET_DEFAULT);
    opt.dict_size = uint32(dictSize);
    lzma_filter filters[] = {{LZMA_FILTER_LZMA2, &opt}, {LZMA_VLI_UNKNOWN, nullptr}};
    return lzma_raw_decoder_memusage(filters);
}

error truncated() { return fmt::Errorf("xz: truncated stream: {}", fmt::W(io::ErrUnexpectedEOF)); }

}  // namespace

ErrDictSize::ErrDictSize(int64 configDictCap, uint32 headerDictSize)
    : ConfigDictCap(configDictCap),
      HeaderDictSize(headerDictSize),
      Message(fmt::Sprint("xz: block dictionary size {} exceeds configured dictionary capacity {}", headerDictSize, configDictCap)) {}

bool ValidHeader(std::span<const byte> data) {
    if (data.size() < std::size_t(HeaderLen)) return false;
    lzma_stream_flags flags;
    return lzma_stream_header_decode(&flags, data.data()) == LZMA_OK;
}

// ---------------------------------------------------------------------------
// Reader

error ReaderConfig::Verify() const {
    int64 cap = DictCap == 0 ? defaultReaderDictCap : DictCap;
    if (cap < MinDictCap || cap > MaxDictCap) return errors::New("lzma: dictionary capacity is out of range");
    return nullptr;
}

std::pair<ptr<Reader>, error> ReaderConfig::NewReader(ptr<io::Reader> xz) const {
    ReaderConfig c = *this;
    if (c.DictCap == 0) c.DictCap = defaultReaderDictCap;
    if (auto err = c.Verify()) return {nullptr, err};
    // The first stream's header, checked before any data is read.
    auto header = slice<byte>::make(HeaderLen);
    auto [n, err] = io::ReadFull(*xz, header);
    if (err == io::EOF_) err = io::ErrUnexpectedEOF;
    if (err) return {nullptr, err};
    lzma_stream_flags flags;
    switch (lzma_stream_header_decode(&flags, header.data())) {
    case LZMA_OK: break;
    case LZMA_FORMAT_ERROR: return {nullptr, errHeaderMagic};
    case LZMA_DATA_ERROR: return {nullptr, errHeaderChecksum};
    default: return {nullptr, errInvalidFlags};
    }
    (void)n;
    return {make_ptr<Reader>(c, std::move(xz), std::move(header)), nullptr};
}

std::pair<ptr<Reader>, error> NewReader(ptr<io::Reader> xz) { return ReaderConfig{}.NewReader(std::move(xz)); }

Reader::Reader(ReaderConfig c, ptr<io::Reader> xz, slice<byte> header) : ReaderConfig(c), xz_(std::move(xz)) {
    in_ = slice<byte>::make(bufSize);
    std::copy(header.begin(), header.end(), in_.begin());
    inLen_ = header.size();
    lzma_stream* s = newStream();
    uint32 flags = SingleStream ? 0 : LZMA_CONCATENATED;
    lzma_ret ret = lzma_stream_decoder(s, lzma2Memusage(uint64(DictCap)), flags);
    if (ret == LZMA_MEM_ERROR) panic("xz: out of memory");
    if (ret != LZMA_OK) panic(fmt::Sprint("xz: lzma_stream_decoder: {}", int(ret)));
    strm_ = s;
}

Reader::~Reader() { freeStream(strm_); }

// The error of a liblzma result.
error Reader::fail(int ret) {
    switch (lzma_ret(ret)) {
    case LZMA_MEMLIMIT_ERROR: {
        // The block's dictionary, from the memory it needs.
        uint64 base = lzma2Memusage(uint64(DictCap)) - uint64(DictCap);
        uint64 need = lzma_memusage(stream(strm_));
        uint64 dict = need > base ? need - base : 0;
        err_ = make_ptr<ErrDictSize>(DictCap, uint32(std::min<uint64>(dict, uint64(MaxDictCap))));
        break;
    }
    case LZMA_FORMAT_ERROR: err_ = errHeaderMagic; break;
    case LZMA_OPTIONS_ERROR: err_ = errors::New("xz: unsupported options"); break;
    case LZMA_DATA_ERROR: err_ = errors::New("xz: corrupt data"); break;
    case LZMA_BUF_ERROR: err_ = truncated(); break;
    case LZMA_MEM_ERROR: panic("xz: out of memory");
    default: err_ = fmt::Errorf("xz: liblzma error {}", ret); break;
    }
    return err_;
}

std::pair<isize, error> Reader::Read(std::span<byte> p) {
    if (err_) return {0, err_};
    if (p.empty()) return {0, nullptr};
    lzma_stream* s = stream(strm_);
    for (int empty = 0;;) {
        lzma_action action = LZMA_RUN;
        if (inPos_ == inLen_ && rerr_) {
            if (rerr_ != io::EOF_) {
                err_ = rerr_;
                return {0, err_};
            }
            action = LZMA_FINISH;
        }
        s->next_in = in_.data() + inPos_;
        s->avail_in = inLen_ - inPos_;
        s->next_out = p.data();
        s->avail_out = p.size();
        lzma_ret ret = lzma_code(s, action);
        inPos_ = std::size_t(s->next_in - in_.data());
        isize n = isize(p.size() - s->avail_out);
        if (ret == LZMA_STREAM_END) {
            if (SingleStream) {
                // Nothing may follow the stream.
                bool more = inPos_ < inLen_;
                if (!more && !rerr_) {
                    byte b[1];
                    auto [m, err] = io::ReadFull(*xz_, std::span<byte>(b, 1));
                    more = m > 0;
                    if (err && err != io::EOF_ && !more) {
                        err_ = err;
                        return {n, nullptr};
                    }
                }
                err_ = more ? errUnexpectedData : io::EOF_;
            } else {
                err_ = io::EOF_;
            }
            if (n > 0) return {n, nullptr};
            return {0, err_};
        }
        if (ret != LZMA_OK) {
            if (n > 0) {
                // The error comes with the next Read.
                fail(ret);
                return {n, nullptr};
            }
            return {0, fail(ret)};
        }
        if (n > 0) return {n, nullptr};
        if (inPos_ < inLen_) continue;
        if (action == LZMA_FINISH) {
            err_ = truncated();
            return {0, err_};
        }
        auto [m, rerr] = xz_->Read(in_);
        inPos_ = 0;
        inLen_ = std::size_t(m);
        rerr_ = rerr;
        if (m == 0 && !rerr && ++empty >= 100) {
            err_ = io::ErrNoProgress;
            return {0, err_};
        }
    }
}

// ---------------------------------------------------------------------------
// Writer

error WriterConfig::Verify() {
    if (DictCap == 0) DictCap = defaultWriterDictCap;
    if (BlockSize == 0) BlockSize = std::numeric_limits<int64>::max();
    if (CheckSum == 0) CheckSum = CRC64;
    if (NoCheckSum) CheckSum = None;
    if (DictCap < MinDictCap || DictCap > MaxDictCap) return errors::New("lzma: dictionary capacity is out of range");
    if (BlockSize <= 0) return errors::New("xz: block size out of range");
    if (CheckSum != None && CheckSum != CRC32 && CheckSum != CRC64 && CheckSum != SHA256) return errInvalidFlags;
    return nullptr;
}

std::pair<ptr<Writer>, error> WriterConfig::NewWriter(ptr<io::Writer> xz) const {
    WriterConfig c = *this;
    if (auto err = c.Verify()) return {nullptr, err};
    lzma_options_lzma opt;
    lzma_lzma_preset(&opt, LZMA_PRESET_DEFAULT);
    opt.dict_size = uint32(c.DictCap);
    lzma_filter filters[] = {{LZMA_FILTER_LZMA2, &opt}, {LZMA_VLI_UNKNOWN, nullptr}};
    lzma_check check = c.CheckSum == None ? LZMA_CHECK_NONE : c.CheckSum == CRC32 ? LZMA_CHECK_CRC32 : c.CheckSum == SHA256 ? LZMA_CHECK_SHA256 : LZMA_CHECK_CRC64;
    lzma_stream* s = newStream();
    lzma_ret ret = lzma_stream_encoder(s, filters, check);
    if (ret != LZMA_OK) {
        freeStream(s);
        if (ret == LZMA_MEM_ERROR) panic("xz: out of memory");
        if (ret == LZMA_OPTIONS_ERROR) return {nullptr, fmt::Errorf("xz: liblzma doesn't support a dictionary capacity of {}", c.DictCap)};
        return {nullptr, fmt::Errorf("xz: liblzma error {}", int(ret))};
    }
    return {make_ptr<Writer>(c, std::move(xz), s), nullptr};
}

std::pair<ptr<Writer>, error> NewWriter(ptr<io::Writer> xz) { return WriterConfig{}.NewWriter(std::move(xz)); }

Writer::Writer(WriterConfig c, ptr<io::Writer> xz, void* strm) : WriterConfig(c), xz_(std::move(xz)), strm_(strm), out_(slice<byte>::make(bufSize)) {}

Writer::~Writer() { freeStream(strm_); }

// Runs the encoder with action over in, writing its output to xz_, until
// it has taken all of in (LZMA_RUN) or finished the block or stream.
error Writer::code(std::span<const byte> in, int action) {
    lzma_stream* s = stream(strm_);
    s->next_in = in.data();
    s->avail_in = in.size();
    for (;;) {
        s->next_out = out_.data();
        s->avail_out = out_.size();
        lzma_ret ret = lzma_code(s, lzma_action(action));
        if (ret == LZMA_MEM_ERROR) panic("xz: out of memory");
        if (ret != LZMA_OK && ret != LZMA_STREAM_END) {
            err_ = fmt::Errorf("xz: liblzma error {}", int(ret));
            return err_;
        }
        std::size_t n = out_.size() - s->avail_out;
        if (n > 0) {
            if (auto [_, err] = xz_->Write(std::span<const byte>(out_.data(), n)); err) {
                err_ = err;
                return err_;
            }
        }
        if (action == LZMA_RUN ? s->avail_in == 0 : ret == LZMA_STREAM_END) return nullptr;
    }
}

std::pair<isize, error> Writer::Write(std::span<const byte> p) {
    if (closed_) return {0, errClosed};
    if (err_) return {0, err_};
    std::size_t done = 0;
    while (done < p.size()) {
        // Up to the end of the block.
        std::size_t chunk = std::size_t(std::min<uint64>(p.size() - done, uint64(BlockSize - inBlock_)));
        if (auto err = code(p.subspan(done, chunk), LZMA_RUN)) return {isize(done), err};
        done += chunk;
        inBlock_ += int64(chunk);
        if (inBlock_ == BlockSize) {
            if (auto err = code({}, LZMA_FULL_FLUSH)) return {isize(done), err};
            inBlock_ = 0;
        }
    }
    return {isize(p.size()), nullptr};
}

error Writer::Close() {
    if (closed_) return nullptr;
    if (err_) return err_;
    closed_ = true;
    return code({}, LZMA_FINISH);
}

}  // namespace gopp::xz
