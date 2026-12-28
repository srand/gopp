# go++

**Write C++ like Go. Run it faster than Go.**

go++ is Go's standard library as a C++26 framework: `net/http`, `encoding/json`,
`context`, `sync`, `go`, channels and `select`. It keeps Go's names
and Go's semantics, ported from the Go 1.27.3 sources. Underneath is a Go-style
runtime: stackful fibers scheduled M:N over OS threads with work stealing,
and an epoll network poller. Handlers are plain blocking code, with no
callbacks, no `co_await` and no function coloring. You get native code with
no garbage collector.

```cpp
#include <gopp/encoding/json.hpp>
#include <gopp/fmt.hpp>
#include <gopp/net/http.hpp>

using namespace gopp;

struct Item {
    string id;
    string name;
    [[=json::tag("price_cents,omitempty")]] int64 price;   // a Go struct tag
};

int main() {
    auto mux = http::NewServeMux();
    
    mux->HandleFunc("GET /items/{id}", [](http::ResponseWriter& w, http::Request& r) {
        auto [item, ok] = db.Lookup(r.PathValue("id"));
        if (!ok) {
            http::Error(w, "no such item", http::StatusNotFound);
            return;
        }
        w.Header().Set("Content-Type", "application/json");
        json::NewEncoder(w).Encode(item);        // struct to JSON by C++26 reflection
    });
    
    http::Server srv{.Addr = ":8080", .Handler = mux};
    if (auto err = srv.ListenAndServe()) {
        fmt::Println("{}", err);
    }
}
```

If you read Go, you can already read this. Every request runs on its own
fiber, as it does in Go.

## Faster than Go, on Go's home turf

The same hello-world server, written once with Go's `net/http` and once with
go++, under the same load on the same machine (`jolt build benchmark`):

| Load | Throughput | p99 latency | CPU cycles per request | Memory |
|---|---:|---:|---:|---:|
| 1 connection | **1.3x** Go | **0.65x** Go | **0.56x** Go | 4.7 vs 13.9 MiB |
| 64 connections | **1.9x** Go | **0.34x** Go | **0.50x** Go | 5.9 vs 15.2 MiB |
| 256 connections | **1.5x** Go | **0.34x** Go | **0.50x** Go | 9.9 vs 19.5 MiB |

With a path parameter (`/hello/{name}`), go++ serves 1.3 to 1.6 times Go's
requests per second, at 0.27 to 0.70 times Go's p99 latency.

go++ serves the same requests with half the CPU cycles, a third of Go's p99
latency under load, and a third of the memory. The benchmark pins the server
and the load generator to separate cores. It also measures CPU cycles per
request, which stay comparable when a laptop throttles. The full table is in
`report/benchmark.md` after a run.

## Concurrency the Go way

```cpp
// Fetch URLs concurrently; print each result as it arrives, or give up.
auto results = make_chan<string>(urls.size());

for (const string& u : urls) {
    go([u, results] {
        auto [resp, err] = http::Get(u);
        if (err) return results.send(err.Error());
        resp->Body->Close();
        results.send(u + ": " + resp->Status);
    });
}

for (std::size_t i = 0; i < urls.size(); i++) {
    select(
      recv(results, [](string line) { 
        fmt::Println("{}", line); 
      }),
      
      recv(time::After(2 * time::Second), [] { 
        fmt::Println("timed out"); 
      })
    );
}
```

Fibers are cheap: a 256 KiB stack of virtual memory, of which only the touched
pages are real. A blocked fiber parks and frees its thread for others.
Channels, `select`, mutexes, timers, `context` cancellation and network I/O
all park instead of blocking the thread.

## What's in the box

| Package | What you get |
|---|---|
| runtime | `go()`, M:N scheduler with work stealing (Go's `proc.go` design), preemption of long-running fibers, epoll netpoller, timers, semaphores |
| `net/http` | Server with Go 1.22 `ServeMux` patterns (`GET /items/{id}`, `{path...}`, `{$}`, conflict detection), keep-alive, pipelining, chunked encoding, content sniffing, timeouts, graceful `Shutdown`, HTTPS. HTTP/2 on both sides, negotiated over TLS or spoken as h2c (`http::Protocols`), with flow control, multiplexing and GOAWAY; server push (`http::Pusher`, PUSH_PROMISE, for clients that still accept it); RFC 9218 priorities (the `Priority` header and PRIORITY_UPDATE frames: urgent responses first, non-incremental ones one at a time, as Go's scheduler does; `Server::DisableClientPriority` for round-robin); trailers both ways over HTTP/1.1 and HTTP/2 (`Request::Trailer`, `Response::Trailer`, declared with a `Trailer` header or set with `TrailerPrefix`); tested against Go's client and server and curl. Protocol upgrades: `http::Hijacker` and `ResponseController` (`Flush`, `Hijack`, read and write deadlines, `EnableFullDuplex`), a 101 response whose `Body` is the connection both ways, and `ReverseProxy` carrying WebSockets with TCP half-close. Client with `http::Get`/`Head`/`Post`, `Client` with redirects and timeouts, pooling `Transport`, HTTPS, proxies (`Transport::Proxy`, `ProxyFromEnvironment` with `HTTP_PROXY`, `HTTPS_PROXY` and `NO_PROXY`, `ProxyURL`, `ProxyConnectHeader`: https through a `CONNECT` tunnel, http with absolute URLs, `Proxy-Authorization` from the proxy URL's user info; no SOCKS5); request bodies stream out on their own fiber, as Go's do, so a response can come, and be read, while the body is still going (full duplex). File servers: `FileServer`/`FileServerFS` over `Dir`, `FS` or an `os::Root`, with index pages, directory listings and canonical-path redirects; `ServeFile`/`ServeFileFS`; `ServeContent` with ranges (`multipart/byteranges` for several) and the conditional requests (ETags, `If-Modified-Since`, `If-Range`, ...); the `ResponseWriter` is an `io::ReaderFrom`, as Go's is, so files go out with `sendfile(2)`, from an `FS` too, where Go copies them; `ParseTime`. Forms and uploads: `ParseForm`, `ParseMultipartForm`, `FormValue`/`PostFormValue`, `FormFile` and `MultipartReader`, with `Form`, `PostForm` and `MultipartForm` (whose temporary files the server removes after the handler); `MaxBytesReader`; `PostForm` on the client. The `Transport` asks for gzip and decompresses it transparently, as Go's does (`DisableCompression`, `Response::Uncompressed`) |
| `net/http/httputil` | `ReverseProxy` with `Rewrite` (`ProxyRequest::SetURL`, `SetXForwarded`) or `Director`, `NewSingleHostReverseProxy`, hop-by-hop header removal, `X-Forwarded-For`, query parameter smuggling protection, `ModifyResponse`, `ErrorHandler`, `FlushInterval` (streaming and server-sent events flushed as they come) and `BufferPool` |
| `net/http/httptest` | `NewRecorder`, `NewRequest`, `NewServer`, `NewTLSServer`, `NewUnstartedServer` |
| `golang.org/x/net/http/httpproxy` | `<gopp/net/http/httpproxy.hpp>`, which Go vendors for `ProxyFromEnvironment`: `Config` (`HTTPProxy`, `HTTPSProxy`, `NoProxy`, `CGI`), `FromEnvironment` and `ProxyFunc`, with `NO_PROXY`'s hosts, domains, `*.domains`, addresses, CIDRs and ports (no IDNA) |
| `crypto/tls` | TLS 1.2/1.3 over any `net::Conn` (OpenSSL underneath), ALPN, SNI, certificate verification, `Config::GetCertificate` (the server's certificate chosen on each handshake from the `ClientHelloInfo`, for SNI or certificates reloaded without a restart), `Config::VerifyPeerCertificate` (a client's own check of the server's certificates, such as pinning), `tls::Listen`/`Dial` |
| `crypto/x509`, `crypto/x509/pkix` | Certificates on go++'s own DER parser and builder: `ParseCertificate(s)`, `CreateCertificate` (RSA, RSA-PSS, ECDSA and Ed25519 signers, any `crypto::Signer`), `Certificate` with Go's fields, `Equal`, `CheckSignature(From)`, `VerifyHostname`, and `Verify` with Go's chain builder (key usages, path lengths, name constraints checked with OpenSSL's `NAME_CONSTRAINTS_check`). `CertPool` with `AppendCertsFromPEM`, `AddCert` and `SystemCertPool` (Go's file lists on Unix, the ROOT store on Windows). The key functions (`PKCS8`, `EC`, `PKIX`, `PKCS1`), Go's error types, and `pkix::Name` with `String()`. Left out: CRLs, certificate requests, encrypted PEM blocks, policies, the `OID` type, DSA, ML-DSA and X25519 keys, and the platform verifiers |
| `crypto/sha256`, `sha512`, `sha1`, `md5`, `hmac`, `hash` | Go's digests on OpenSSL's EVP: `sha256::Sum256(data)` as a `std::array<byte, 32>`, and `New()` for a running `hash::Hash` whose `Sum` doesn't stop it; SHA-224/256, SHA-384/512 and SHA-512/224 and /256, SHA-1 and MD5. `hmac::New(sha256::New, key)` over any `hash::Hash`, and `hmac::Equal` |
| `net/http/cgi` | `cgi::Handler` runs a CGI program per request, with Go's environment (`SCRIPT_NAME`, `PATH_INFO`, `HTTP_*`, `Env`, `InheritEnv`, `Dir`, `Args`, `Stderr`), status and header parsing, and the child killed when the client goes; `cgi::Serve` and `cgi::Request` for the program's side |
| `crypto/rsa`, `crypto/ecdsa`, `crypto/ed25519`, `crypto/elliptic`, `crypto` | Public-key signatures on OpenSSL's EVP: RSA PKCS#1 v1.5 and PSS, ECDSA over P-256, P-384 and P-521 with ASN.1 signatures, Ed25519, key generation, and `crypto::Hash` with `Hash::New`/`Size`/`Available`. RSA keys under 1024 bits are refused, as Go 1.24 does |
| `math/big` | A minimal `big::Int` (`SetBytes`, `Bytes`, `Cmp`, `Int64`, `BitLen`, ...) so that `rsa::PublicKey::N` and `ecdsa::PublicKey::X`, `Y` keep Go's shapes |
| `crypto/rand`, `crypto/subtle` | Random bytes from `getrandom(2)`: `rand::Read` (which never fails, as in Go 1.24) and `rand::Reader`, and `rand::Text` for 128-bit tokens. Constant-time comparisons: `ConstantTimeCompare`, `ConstantTimeSelect`, `ConstantTimeEq`, `ConstantTimeCopy`, `ConstantTimeLessOrEq` and `XORBytes` |
| `compress/gzip`, `compress/zlib`, `compress/flate` | Go's gzip and zlib formats, ported, over DEFLATE from zlib: `gzip::NewReader` with the `Header` (name, comment, modification time, extra data) and multistream files, `gzip::NewWriter`/`NewWriterLevel` with `Flush`; `zlib::NewReaderDict`/`NewWriterLevelDict` with preset dictionaries; `flate::NewReader`/`NewWriter` with Go's levels and `HuffmanOnly`, and `Resetter`. Readers read no further than their stream: from a `bufio::Reader`, or seeking a source back |
| `compress/bzip2` | Go's bzip2 reader, over libbz2 (a library of its own, `gopp/compress/bzip2`, so that only the programs that use it link libbz2): `bzip2::NewReader` reads one stream or several concatenated, with `StructuralError`; and a writer, which Go lacks: `bzip2::NewWriter`/`NewWriterLevel` (block sizes `BestSpeed` to `BestCompression`). It interoperates with the `bzip2` tool |
| `archive/tar`, `archive/zip` | Go's tar and zip, ported. `tar::Reader` reads USTAR, PAX (records, global headers, xattrs), GNU (long names, sparse files in all of GNU's and PAX's sparse formats) and V7 and STAR archives, and `tar::Writer` writes USTAR, PAX or GNU headers as a `Header` needs, with `FileInfoHeader` and `AddFS`. `zip::Reader` (`OpenReader`, `NewReader` over any `io::ReaderAt`) with ZIP64, data descriptors, extended timestamps and a prefix before the archive (self-extracting or JAR files), `File::Open`, `OpenRaw` and `DataOffset`, and the archive as an `fs::FS`; `zip::Writer` with `Create`/`CreateHeader`/`CreateRaw`, `Copy`, `SetOffset`, `SetComment` and `AddFS`, and `RegisterCompressor`/`RegisterDecompressor` for methods beyond Store and Deflate. Insecure names come with `ErrInsecurePath` only under `GODEBUG=tarinsecurepath=0` or `zipinsecurepath=0`, as in Go |
| `hash/crc32`, `hash/adler32` | `crc32::ChecksumIEEE` (zlib's fast CRC), `MakeTable` with `Castagnoli` (slicing-by-8) and `Koopman`, `New`/`NewIEEE` as `hash::Hash32`; `adler32::Checksum` and `New` |
| `encoding/hex`, `encoding/base64` | Go's hex: `EncodeToString`/`DecodeString`, `Encode`/`Decode`, the append forms, `Dump` and `Dumper` (like `hexdump -C`), streaming `NewEncoder`/`NewDecoder`. Go's base64: `StdEncoding`, `URLEncoding`, `RawStdEncoding` and `RawURLEncoding` as `constexpr` values, `NewEncoding`, `WithPadding`, `Strict`, and streaming encoders and decoders |
| `encoding/pem` | Go's PEM: `Decode`, `Encode`, `EncodeToMemory` and `Block` with its headers |
| `encoding/json` | `Marshal`/`Unmarshal` of plain structs through C++26 reflection, with no macros and no registration. Struct tags as annotations (`omitempty`, `string`, `-`), `Encoder`/`Decoder` streams, `json::Value` for Go's `any`, Go's error messages and number formatting. A go++ extension, `UnmarshalCaseSensitive` and `Decoder::CaseSensitive`, matches keys by their exact name only, as go-jose's fork does |
| `encoding/binary` | `BigEndian`, `LittleEndian` and `NativeEndian` (`Uint32`, `PutUint32`, `AppendUint32`, ...); `Read`, `Write`, `Encode`, `Decode`, `Append` and `Size` of numbers, arrays and plain structs (fields by C++26 reflection) and of vectors and spans of them, data that isn't fixed-size failing to compile; varints (`PutUvarint`, `Uvarint`, `AppendVarint`, `ReadUvarint`, ...) |
| `encoding/csv` | `csv::Reader` with Go's options (`Comma`, `Comment`, `FieldsPerRecord`, `LazyQuotes`, `TrimLeadingSpace`, `ReuseRecord`), `Read`, `ReadAll`, `FieldPos` and `InputOffset`, and `ParseError`s with lines and columns; `csv::Writer` quoting fields as needed, with `UseCRLF` |
| `database/sql` | Go's connection pool (`SetMaxOpenConns`, idle limits, lifetimes, waiting with context cancellation, bad-connection retries), `Query`/`QueryRow`/`Exec`, prepared `Stmt`s that follow connections, `Tx` rolled back when its context ends, `Conn`, `Rows`/`Scan` with Go's conversions, `Null*` types and `sql::Named`, and the `driver` interfaces |
| `sqlite3` | A SQLite driver for `database/sql` after `mattn/go-sqlite3` (`<gopp/sqlite3.hpp>`, its own library `gopp/sqlite3`): `sql::Open("sqlite3", "app.db?_foreign_keys=1&_journal_mode=WAL")` with mattn's DSN options (`_busy_timeout`, `_txlock`, `_loc`, `_synchronous`, ... and `file:` URIs), multi-statement `Exec`, `?`, `$1`, `:name`/`@name`/`$name` parameters, mattn's type conversions (`DATETIME` columns as `time::Time`, `BOOLEAN` as `bool`), `sqlite3::Error` with result codes (`ErrConstraintUnique`, ...), and contexts that interrupt queries. SQLite calls run as blocking calls, so a slow query doesn't hold up other fibers |
| `html` | `EscapeString` and `UnescapeString`, with all of HTML5's named entities and the numeric ones as browsers read them |
| `html/template` | Go's contextual autoescaping on top of `text/template` (`gopp::html::tmpl`): each action is escaped for where it lands, HTML text, attributes, URLs, `srcset`, JavaScript (values as JSON, strings, regexps, template literals) or CSS, with `ZgotmplZ` for unsafe values; the content types `HTML`, `JS`, `URL`, `CSS` and the rest, `Clone`, `ParseFiles`/`ParseGlob`, and Go's escaping errors |
| `text/template` | Go's templates (`gopp::text::tmpl`, as `template` is a keyword): `{{if}}`, `{{range}}` over slices, maps in key order and integers, `{{with}}`, `{{define}}`/`{{template}}`/`{{block}}`, pipelines, variables, the builtins with Go's `printf` verbs, and plain C++ lambdas as functions. The data is any C++ struct, read by reflection: fields, const methods with arguments, containers and smart pointers, and Go's named string types as classes deriving from `tmpl::NamedString` |
| `net`, `net/url` | TCP, UDP, raw IP and Unix domain sockets with deadlines. `Dialer` with contexts, timeouts, Happy Eyeballs (RFC 6555) and `Control` hooks; `ListenConfig`; `Listen`/`Dial`, `ListenTCP`/`DialTCP`, `ListenUDP`/`DialUDP`, `ListenIP`/`DialIP`, `ListenUnix`/`DialUnix`; `TCPConn` with keep-alive settings (`KeepAliveConfig`), `SetLinger`, Multipath TCP, and `io::Copy` through `splice(2)` and `sendfile(2)`; `UDPConn` with `ReadFrom`/`WriteTo`, the `ReadMsg`/`WriteMsg` and `AddrPort` variants, and `ListenMulticastUDP`; `UnixConn` and `UnixListener` for `"unix"`, `"unixgram"` and `"unixpacket"`, with abstract names, autobind and descriptor passing (`syscall::UnixRights`); `SyscallConn`, `Buffers` (`writev(2)`), `Pipe`, `FileConn`/`FileListener`/`FilePacketConn`. Go's own resolver, from fibers on the poller: `Resolver` with `LookupHost`/`LookupIP`/`LookupNetIP`/`LookupCNAME`/`LookupMX`/`LookupNS`/`LookupSRV`/`LookupTXT`/`LookupAddr`, `/etc/hosts`, `resolv.conf` and `nsswitch.conf`, EDNS(0), UDP with TCP fallback, and RFC 6724 address sorting. `Interfaces`, `InterfaceAddrs`, `HardwareAddr`/`ParseMAC`; addresses as `net::Addr` (`TCPAddr`, `UDPAddr`, `IPAddr`, `UnixAddr`), `IP`/`IPMask`/`IPNet` with `ParseIP` and `ParseCIDR`, and Go's errors (`OpError`, `AddrError`, `DNSError`). URL parsing and escaping, with user info (`url::User`, `UserPassword`, `URL::Redacted`) |
| `net/netip` | `Addr`, `AddrPort` and `Prefix` as small comparable values: parsing, formatting, `Compare`, masking, `Contains`/`Overlaps`, text and binary marshaling |
| `mime/multipart`, `mime/quotedprintable` | Multipart bodies, as forms post them: `multipart::Reader` with `NextPart`/`NextRawPart` and `ReadForm` (files past `maxMemory` go to one temporary file; Go's limits on parts and headers), `Part` with `FormName`/`FileName`, `Form` and `FileHeader::Open`; `multipart::Writer` with `CreateFormFile`, `WriteField`, `CreatePart` and `FormDataContentType`. Quoted-printable `Reader` and `Writer`, which parts decode by themselves |
| `net/textproto` | `MIMEHeader` (a sorted map, as Go's map is), `Reader` with `ReadMIMEHeader`, continued lines, code lines and multi-line responses (RFC 959) and dot-encoding; `Writer` with `PrintfLine` and `DotWriter`; `Pipeline`, `Conn` and `Dial` for SMTP-style clients |
| `net/smtp` | `Client` over any `net::Conn` (`Dial`, `NewClient`; implicit TLS with a `tls::Conn`): `Hello`, `Extension`, `StartTLS`, `Auth` with `PlainAuth` (TLS or localhost only) and `CRAMMD5Auth`, `Mail`, `Rcpt`, `Data` (dot-encoded), `Verify`, `Reset`, `Noop`, `Quit`; `SendMail` |
| `mime` | `TypeByExtension` from Go's built-in types and the system's (the shared MIME-info database, or `mime.types`), `ExtensionsByType`, `AddExtensionType`; `ParseMediaType` with RFC 2231 continuations and encodings, and `FormatMediaType` |
| `container/heap`, `container/list` | `heap::Init`/`Push`/`Pop`/`Remove`/`Fix` over a `heap::Interface<T>` (a `sort::Interface` with typed `Push` and `Pop`); `list::List<T>`, Go's doubly linked list, whose reference-counted elements stay valid after removal, as Go's do |
| `context`, `sync`, `sync/atomic` | Cancellation and deadlines; `Mutex`, `RWMutex`, `WaitGroup`, `Once`, `Cond`; Go's atomic types (`atomic::Int64`, `Uint32`, `Bool`, ... with `Load`, `Store`, `Add`, `Swap`, `CompareAndSwap`, `And`, `Or`), `Pointer<T>` for a `ptr<T>`, a typed `Value<T>`, and the functions on plain integers (`AddInt64`, `LoadUint32`, ...) |
| `time` | Go's `Time`: zero time in year 1, wall and monotonic readings, time zones (`Location`, `UTC`, `Local` from `TZ` or `/etc/localtime`, `LoadLocation` from the system's zoneinfo or `$ZONEINFO`, `FixedZone`, `LoadLocationFromTZData`, POSIX TZ rules past the last transition), the calendar (`Date`, `Year`/`Month`/`Day`/`Clock`/`YearDay`/`ISOWeek`/`Weekday`, `AddDate`, `Truncate`/`Round`), `Format`/`Parse`/`ParseInLocation` with Go's layouts (`RFC3339`, `DateTime`, `Kitchen`, ...), `MarshalJSON`/`MarshalText`; `Duration` with `String`, `Round` and `ParseDuration`; `Timer`, `Ticker`, `AfterFunc` |
| `log`, `log/slog` | `log`: Go's logger with `std::format` messages: `Print`/`Println`/`Fatal`/`Panic`, the flags (`Ldate`, `Lmicroseconds`, `Lshortfile`, `LUTC`, `Lmsgprefix`, ...), prefixes, `Output`, and the file and line from `std::source_location`. `log/slog`: structured logging, `slog::Info("msg", "k", v, slog::Int("n", 1))`, with keys and values sorted out at compile time; `Logger` with `With`, `WithGroup` and the `Context` variants; `TextHandler` and `JSONHandler` with `HandlerOptions` (`AddSource`, `Level`, `ReplaceAttr`), `MultiHandler` and `DiscardHandler`; `Value`s of every `Kind`, `LogValuer`s, `LevelVar`; other values written with their `MarshalText` or `MarshalJSON`, `std::format`, or by reflection. The default logger writes through `log`, and `SetDefault` sends `log` through slog, as in Go |
| `slices`, `maps`, `sort`, `cmp` | Go's pattern-defeating quicksort and stable SymMerge, so sorts compare and order as Go's do: `slices::Sort`/`SortFunc`/`SortStableFunc`, `BinarySearch`, `Index`/`Contains`/`Equal`/`Compare`/`Min`/`Max`, and `Insert`/`Delete`/`Compact`/`Clone`/`Concat`/... over `gopp::slice`, `std::vector` or any contiguous range; Go's iterators as C++ ranges (`slices::Sorted(maps::Keys(m))`, `All`, `Backward`, `Chunk`, `Collect`); `maps::Clone`/`Copy`/`DeleteFunc`/`Equal`; `sort::Sort`/`Stable`/`Slice`/`Search`/`Find` over `sort::Interface`; `cmp::Compare`/`Less`/`Or` |
| `os`, `io/fs` | Files, on io_uring when the kernel has it: `Open`/`Create`/`OpenFile`, `ReadFile`/`WriteFile`, `File` with `Read`/`Write`/`ReadAt`/`WriteAt`/`Seek`, `Stat`, `Truncate`, `Sync`, `ReadDir`/`Readdir`/`Readdirnames`; paths: `Stat`/`Lstat`, `Mkdir`/`MkdirAll`, `Remove`/`RemoveAll`, `Rename`, `Chmod`/`Chown`/`Chtimes`, links, `CreateTemp`/`MkdirTemp`, `Getwd`/`Chdir`; `Pipe` with deadlines; `io::Copy` between files with `copy_file_range(2)`, from sockets with `splice(2)` and to them with `sendfile(2)` (`File::ReadFrom`/`WriteTo`), and `SyscallConn`; `os::Root`, Go's escape-proof directory handle, resolving every name with `openat(2)` one element at a time (symbolic links followed only within it), and `OpenInRoot`; `DirFS`, `Root::FS` and `CopyFS`; the `io/fs` functions over any `fs::FS` (`ReadFile`, `ReadDir`, `Stat`, `Sub`, `Glob`, `WalkDir`, `ReadLink`, `Lstat`); processes: `StartProcess`/`FindProcess`, `Process` with `Wait`/`Signal`/`Kill`/`Release`, `ProcessState`, pidfds waited for through the poller; the environment (`Environ`, `Setenv`, `LookupEnv`, `ExpandEnv`, ...), `Getpid` and friends, `Hostname`, `Executable`, `UserHomeDir`/`UserCacheDir`/`UserConfigDir`. Go's errors (`PathError`, `IsNotExist`, `errors::Is(err, fs::ErrNotExist)`) and `FileMode`/`FileInfo`/`DirEntry`. A file call parks only its fiber, on io_uring, or blocks its thread, which hands its processor on, as in Go; pipes park only their fiber |
| `os/exec` | `Command`/`CommandContext`, `Cmd` with `Run`/`Start`/`Wait`/`Output`/`CombinedOutput`, `StdinPipe`/`StdoutPipe`/`StderrPipe`, any `io::Reader`/`io::Writer` as standard streams (copied by fibers), `ExtraFiles`, `SysProcAttr` (namespaces, user namespace ID mappings, credentials, ambient capabilities, cgroups through `clone3(2)`, pidfds), `Cancel` and `WaitDelay`, `LookPath`, `ExitError`. Children are started with `clone(CLONE_VM\|CLONE_VFORK)`, safely from many threads, as Go does; unlike Go, also one that waits for the parent to write its new user namespace's ID maps (`CLONE_VM` alone), so a large process isn't copied |
| `os/signal` | `Notify`, `Stop`, `Ignore`, `Ignored`, `Reset`, `NotifyContext`, delivering `os::Signal`s to channels; the handler only queues the signal, and a fiber delivers it |
| `syscall` | Linux's system calls with Go's names: `Errno` errors (`syscall::ENOENT_`, ...), `Signal`, `WaitStatus`, `SysProcAttr` and `ForkExec`, `Kill`, `Mount`/`Unmount`, `Chroot`, `UnixRights`, `Sockaddr` (`SockaddrInet4`, `SockaddrInet6`, `SockaddrUnix`) with `Bind`/`Sendto`/`Recvfrom`; and Go's `syscall_linux.go` calls on files and processes: `Stat_t` with `Stat`/`Lstat`/`Fstat` (what `os::FileInfo::Sys()` points to, as in Go), `Statfs_t` with `Statfs`/`Fstatfs`, `Flock`, `Mkfifo`/`Mknod`, `Open`/`Openat`/`Read`/`Write`/`Pread`/`Pwrite`/`Seek`/`Close`, `Dup`/`Dup2`/`Dup3`, `Pipe`/`Pipe2`, `SetNonblock`, `Fsync`/`Fdatasync`/`Ftruncate`/`Truncate`, `UtimesNano`, `Chmod`/`Fchmod`/`Fchmodat`/`Fchown`, `Access`/`Faccessat`, `Chdir`/`Fchdir`, `Umask`, `Getrusage`, `Getrlimit`/`Setrlimit`, `Wait4`, `Setsid`/`Setpgid`/`Getpgid`, `Unshare`, `PivotRoot`, `Socket`, `Exec`, `Syscall`/`RawSyscall`. The file calls go through io_uring and park only their fiber; the ones that wait otherwise (`Flock`, `Wait4`, ...) hand their processor on |
| `testing/fstest`, `testing/iotest` | `MapFS`, the in-memory file system, and `TestFS`, which checks an `fs::FS` implementation; `iotest::TestReader` and `iotest::TruncateWriter` |
| `regexp`, `regexp/syntax` | Go's RE2 engine, ported: linear time in the input, with Go's NFA, backtracker and one-pass matchers chosen per expression and input, as Go chooses them. `Compile`/`MustCompile` (and the POSIX leftmost-longest variants), `Match`/`Find`/`FindAll` with their `Index`, `Submatch` and `String` forms (results share the input's memory, as Go's do), the `Reader` forms over an `io::RuneReader`, `ReplaceAll` with `$1`/`${name}` expansion, `ReplaceAllFunc`, `Expand`, `Split`, `SubexpNames`, `LiteralPrefix`, `QuoteMeta`; Unicode classes (`\p{Greek}`) from Go's tables. `regexp/syntax`'s parser, simplifier and compiler |
| `strings`, `bytes` | Go's functions over `gopp::string` and `slice<byte>`, Unicode-aware as Go's are: `Fields`, `Split`/`SplitN`/`SplitAfter`, `Cut`/`CutLast`/`CutPrefix`/`CutSuffix`, the `Trim` family, `EqualFold`, `ToUpper`/`ToLower`/`ToTitle` and their `Special` forms, `Replace`, `Map`, `Repeat`, `Index`/`IndexAny`/`IndexRune`/`IndexFunc` and the `Last` forms, `Count`, `ToValidUTF8`, and the iterators (`Lines`, `SplitSeq`, `FieldsSeq`, ...) as `std::generator`s. The parts they return share their input's buffer, as Go's substrings and subslices do. `bytes::Buffer` and `bytes::Reader`, and `strings::Builder` |
| `unicode`, `unicode/utf8` | Go's Unicode 17.0.0 tables, generated from Go's and constant-initialized: the categories, scripts and properties as `RangeTable`s (`unicode::Is(unicode::Han, r)`, `unicode::Scripts["Greek"]`), `IsLetter`/`IsUpper`/`IsSpace`/`IsPunct`/..., `ToUpper`/`ToLower`/`ToTitle`, `SimpleFold` and `TurkishCase`. `utf8`'s decoding, encoding, counting and validation, `constexpr` |
| `path/filepath` | Linux paths: `Abs`, `Rel`, `EvalSymlinks`, `Glob`, `Walk`/`WalkDir`, `IsLocal`, `Localize`, `SplitList`, and `path`'s lexical functions (`Join`, `Clean`, `Split`, `Base`, `Dir`, `Ext`, `Match`) |
| `cmd`, `pflag` | Command-line programs as kubectl, gh and hugo write them (libraries of their own, `gopp/x/cmd` and `gopp/x/pflag`; see [x/README.md](x/README.md)): `cmd` is spf13/cobra (v1.10.2), ported, over `pflag`, spf13/pflag's GNU-style flags (`--name=x`, `-n x`, `-abc`, interspersed with arguments). `cmd::New({.Use = "get NAME", .Args = cmd::ExactArgs(1), .RunE = ...})` builds a tree of `Command`s, with subcommands, aliases and "did you mean" suggestions, persistent flags and pre/post run hooks, argument validators, required, required-together, one-required and mutually exclusive flags, command groups, `--help`, a `help` command and `--version`, and help and usage templates (text/template over the `Command`, with cobra's functions). Shell completion for bash, zsh, fish and PowerShell (the scripts are cobra's), with dynamic completions from `ValidArgsFunction` and `RegisterFlagCompletionFunc`, and active help. `pflag` has every pflag type: numbers, `Count`, durations, slices and arrays, maps (`StringToString`, ...), IPs and networks, bytes in hex or base64, `Time`, `Func`/`BoolFunc` and `TextVar`; `NoOptDefVal`, deprecated and hidden flags, name normalization. Help, errors and completion output match cobra's byte for byte |
| `vfs` | File systems to read and write, as Hugo and other cobra programs use them (a library of its own, `gopp/x/vfs`; see [x/README.md](x/README.md)): spf13/afero (v1.15.0), ported. `vfs::Fs` and `vfs::File` are afero's interfaces; `NewOsFs()` is the disk and `NewMemoryFs()` a tree in memory (afero's `MemMapFs`), for tests that don't touch the disk. Layers wrap them: `BasePathFs` (a directory as the root), `ReadOnlyFs`, `RegexpFs` (only matching files), `CopyOnWriteFs` (a writable layer over a base it leaves alone, with merged directories) and `CacheOnReadFs`. `IOFS` makes an `Fs` an `fs::FS`, for `io/fs` and `http::FileServerFS`, and `FromIOFS` the reverse; `HttpFs` (`<gopp/vfs/http.hpp>`) serves one with `http::FileServer`. afero's helpers: `ReadFile`, `WriteFile`, `ReadDir`, `TempFile`, `TempDir`, `Walk`, `Glob`, `Exists`, `DirExists`, `IsEmpty`, `WriteReader`, ..., and the `Vfs` struct (afero's `Afero`) with them as methods |
| `yaml` | YAML (a library of its own, `gopp/x/yaml`; see [x/README.md](x/README.md)): go.yaml.in/yaml/v3 (v3.0.5, the maintained gopkg.in/yaml.v3), ported with its libyaml scanner, parser and emitter. `yaml::Marshal` and `yaml::Unmarshal` map structs by C++26 reflection, as `encoding/json` does, with Go's struct tags as annotations (`[[=yaml::tag("name,omitempty,flow,inline")]]`), and maps, sequences, pointers, `std::optional`, `time::Time` and `time::Duration`; `yaml::Value` is Go's `interface{}`. `Decoder` (with `KnownFields`) and `Encoder` (with `SetIndent`, `CompactSeqIndent`) for streams of documents; `Node` keeps the document tree with its styles, anchors, aliases and comments, and decodes and encodes values; anchors, aliases and `<<` merges, with Go's limit on alias expansion; types with `UnmarshalYAML`/`MarshalYAML` or `UnmarshalText`/`MarshalText` decode and encode themselves; a syntax error is a `ParserError` (go.yaml.in/yaml/v4's) with v3's message, its `Line` and, added by go++, its `Column` |
| `zstd`, `lz4`, `xz` | Compression outside Go's standard library (libraries of their own, `gopp/x/zstd`, `gopp/x/lz4` and `gopp/x/xz`; see [x/README.md](x/README.md)), over the C libraries libzstd, liblz4 and liblzma. `xz` is ulikunitz/xz's API (v0.5.18): `xz::NewWriter(w)` and `WriterConfig{DictCap, BlockSize, CheckSum, NoCheckSum}.NewWriter(w)` write one stream; `xz::NewReader(r)` and `ReaderConfig{DictCap, SingleStream}.NewReader(r)` read concatenated streams with padding, refusing a block whose dictionary exceeds `DictCap` (128 MiB by default) with `xz::ErrDictSize`; `ValidHeader`. It interoperates with the `xz` tool. `zstd` is klauspost/compress/zstd's API (v1.18.7): `zstd::NewWriter(w, {zstd::WithEncoderLevel(zstd::SpeedBestCompression)})` is an `io::WriteCloser` (`Flush`, `Reset`, `ResetContentSize`, `ReadFrom`), `zstd::NewReader(r)` an `io::Reader` (`WriteTo`, `Reset`, `Close`, `IOReadCloser`), and `EncodeAll`/`DecodeAll` do whole buffers; the four levels, `WithEncoderCRC`, `WithWindowSize`, `WithZeroFrames`, `WithDecoderMaxMemory`, `WithDecoderMaxWindow` and `IgnoreChecksum`. `lz4` is pierrec/lz4/v4's (v4.1.34): frames with `lz4::NewWriter`/`NewReader` and `Apply` options (`CompressionLevelOption`, `BlockSizeOption`, `BlockChecksumOption`, `ChecksumOption`, `SizeOption`), and blocks with `CompressBlock`, `CompressBlockHC`, `UncompressBlock` and `CompressBlockBound`. Both stream in bounded memory, read concatenated and skippable frames, and interoperate with the `zstd` and `lz4` tools |
| `sys/unix`, `term`, `pty` | Linux's system calls beyond `syscall`, terminals and pseudo-terminals (libraries of their own, `gopp/x/sys`, `gopp/x/term` and `gopp/x/pty`; see [x/README.md](x/README.md)). `unix` is golang.org/x/sys/unix's (v0.49.0, `<gopp/sys/unix.hpp>`): `Statx`, `Fstatat`, `Openat2`, `UtimesNanoAt`, `Renameat`, `Fadvise`, `InotifyInit1`/`InotifyAddWatch`/`InotifyRmWatch`, `CloseRange`, `FcntlInt`, `Poll`, `Prctl`/`PrctlRetInt`, `Setns`, `PidfdOpen`/`PidfdGetfd`, `ProcessVMReadv`, `Prlimit`, `SchedGetaffinity`/`SchedSetaffinity` with `CPUSet`, the ioctls of terminals and interfaces (`IoctlGetTermios`, `IoctlGetWinsize`, `IoctlIfreq` with `Ifreq`, ...), `IoctlFileClone`/`IoctlFileCloneRange` (FICLONE, reflinks), and seccomp: `SockFprog` filters, `SeccompSetModeFilter` and user notification (`SeccompNotif`, `IoctlSeccompNotifRecv`/`Send`), with syscall's calls under unix's names too. `term` is golang.org/x/term's (v0.41.0): `IsTerminal`, `MakeRaw`/`GetState`/`Restore`, `GetSize` and `ReadPassword`. `pty` is creack/pty's (v1.1.24): `Open`, `Start`/`StartWithSize`, `Setsize`/`Getsize`, with the pty on the poller |
| `fsnotify` | File system notifications (a library of its own, `gopp/x/fsnotify`; see [x/README.md](x/README.md)): fsnotify/fsnotify (v1.10.1), ported, with inotify on Linux and ReadDirectoryChangesW on Windows. `NewWatcher` and `NewBufferedWatcher` give a `Watcher` that sends `Event`s (`Name`, `Op`: `Create`, `Write`, `Remove`, `Rename`, `Chmod`) on its `Events` channel and errors on `Errors`; `Add`/`AddWith`, `Remove`, `WatchList` and `Close`. Not recursive, as in fsnotify |
| `io`, `bufio`, `fmt`, `strconv`, `errors`, `path`, `flag` | The everyday packages, with `io`'s `Pipe` (parking fibers), `MultiReader`, `MultiWriter`, `TeeReader`, `SectionReader`, `OffsetWriter` and `RuneReader`/`RuneScanner` (`bufio::Reader` reads runes too), and `fmt` on `std::format` (`fmt::W(err)` is Go's `%w`; `errors::Join` and `errors::Is`/`As` see wrapped lists), and Go's whole `flag` (`flag::String`/`Int`/... and their Var forms, `Func`/`BoolFunc`, `TextVar`, custom `Value`s, `FlagSet` with `ErrorHandling`, `Visit`/`Lookup`/`Set`, and Go's usage output) |

**Tested against Go's own tests.** 3308 unit tests, 2609 of them ported
from Go: `net/http`'s routing and ServeMux tests, its trailer, `ResponseController` and hijacking tests, its HTTP/2 server, priority and server push tests,
its file server tests (over HTTP/1.1, HTTPS and HTTP/2), its form, multipart request and `MaxBytesReader` tests, its Transport's gzip tests, its proxy tests and `golang.org/x/net/http/httpproxy`'s, `net/http/httputil`'s reverse proxy tests (with WebSocket proxying), `sync/atomic`'s tests, `container/heap`'s and `container/list`'s tests, `regexp`'s and `regexp/syntax`'s tests (with RE2's search tests and the AT&T POSIX tests), `mime`'s,
`encoding/json`'s scanner, encoding and decoding tests, HPACK's RFC 7541
vectors, `database/sql`'s pool, statement, transaction and conversion
tests against Go's fake driver, `text/template`'s lexer, parser and
executor tests, `html/template`'s escaping, escaper, content, clone and multi-template tests, `os`'s and `io/fs`'s file, directory, pipe, error,
process, environment, zero-copy, `DirFS`, `CopyFS` and `os.Root` tests
(with the matrix that checks each `Root` operation against the plain
`os` one), `testing/fstest`'s, `path`'s, `errors`' and `flag`'s tests, `syscall`'s
fork and exec tests (namespaces, ID mappings, ambient capabilities,
cgroups, chroot) and its `Faccessat`, `Fchmodat` and `Gettimeofday` tests, `os/signal`'s tests, `os/exec`'s tests (which run
the test program again as their helper commands), `time`'s format,
calendar, monotonic clock and zoneinfo tests (against the system's
tzdata), `net`'s
address, dialing and listening, TCP, UDP, Unix socket, raw IP, interface,
DNS client and resolver configuration tests (against Go's fake DNS server
and testdata), `net/netip`'s and `dnsmessage`'s tests (with SVCB and HTTPS records), `sort`'s, `slices`', `maps`' and `cmp`'s tests, `log`'s and `log/slog`'s tests, `io`'s pipe, multi-reader and section reader tests, `net/textproto`'s, `net/smtp`'s (tests/go_net_smtp_test.cpp, with an SMTP server in the test for STARTTLS, implicit TLS, AUTH and refused recipients), `mime/quotedprintable`'s and `mime/multipart`'s tests, `strings`', `bytes`', `unicode`'s, `unicode/utf8`'s and `path/filepath`'s tests, and the test vectors and tests of `crypto/sha256`, `sha512`, `sha1`, `md5`, `hmac`, `rand` and `subtle`, `encoding/hex` and `encoding/base64`, `encoding/binary`'s and `encoding/csv`'s tests, `net/http/cgi`'s tests (tests/go_net_http_cgi_test.cpp), the RSA, ECDSA and Ed25519 tests (tests/go_crypto_pubkey_test.cpp), `encoding/pem`'s tests (tests/go_encoding_pem_test.cpp), `crypto/x509`'s PKCS#8 and SEC 1 tests and most of its certificate and verification tests with Go's test certificates, among them the whole `verifyTests` table (tests/go_crypto_x509_test.cpp), `crypto/tls`'s `GetCertificate` and `VerifyPeerCertificate` handshake tests (tests/go_crypto_tls_test.cpp), `math/big`'s (tests/go_math_big_test.cpp), and go-jose's, oauth2's and go-oidc's (tests/go_x_jose_*_test.cpp, go_x_oauth2_test.cpp, go_x_oidc_test.cpp), protobuf-go's `protowire` tests (tests/go_x_protowire_test.cpp), grpc-go's transport encoding, metadata and status tests (tests/go_x_grpc_util_test.cpp), `html`'s, `compress/gzip`'s, `compress/zlib`'s and `compress/flate`'s decoding tests and vectors, `compress/bzip2`'s vectors and testdata (tests/go_compress_bzip2_test.cpp), `hash/crc32`'s and `hash/adler32`'s golden values, `archive/tar`'s and `archive/zip`'s tests with Go's testdata (tests/go_archive_tar_test.cpp, go_archive_zip_test.cpp; the zip ones include the Zip64 tests that write 4 GiB archives, as Go runs them without `-short`), and `testing/iotest`'s writer test. They keep Go's
test names and tables. The SQLite driver runs 59 tests ported from
`mattn/go-sqlite3`'s, `cmd` and `pflag` 192 ported from cobra's and pflag's, `vfs` 97 ported from afero's, `yaml` 52 from go.yaml.in/yaml/v3's decode, encode, node and limit tests (tests/go_x_yaml_*_test.cpp) and 3 of go++'s own for `ParserError`'s line and column, `zstd` 15 from klauspost/compress's, `lz4` 12 from pierrec/lz4's and `xz` 18 from ulikunitz/xz's (tests/go_x_zstd_test.cpp, go_x_lz4_test.cpp, go_x_xz_test.cpp), `sys/unix` 24 from x/sys's unix tests, `term` 3 from x/term's, `pty` 10 from creack/pty's and `fsnotify` 15 from fsnotify's, one of which runs 49 of its scripts of file operations and the events they must give (the other 10 need the unportable operations) (tests/go_x_sys_unix_test.cpp, go_x_term_test.cpp, go_x_pty_test.cpp, go_x_fsnotify_test.cpp).

## Get started

go++ builds with [Jolt](https://github.com/srand/jolt), which builds every
dependency on first use: GCC 16, liburing, OpenSSL, SQLite
and googletest. Your host compiler doesn't matter.

```sh
jolt build examples/hello          # the hello-world server (-cert/-key for HTTPS and HTTP/2, -h2c); Ctrl-C shuts it down gracefully
jolt build examples/fetch          # a small curl: fetch -i https://go.dev/, or a load generator: -n 1000 -c 50
jolt build examples/httpfileserver # serve a directory: httpfileserver -dir ./public (an os::Root: nothing outside it)
jolt build examples/proxy          # TCP proxy with splice(2): proxy -listen :8443 -to go.dev:443
jolt build examples/lookup         # concurrent DNS lookups: lookup go.dev example.com
jolt build examples/grep           # search a tree with fs::WalkDir, a pool of fibers and regexp: grep -dir src -ext .cpp 'TODO|FIXME'
jolt build examples/parallel       # run shell commands concurrently, like xargs -P: ... | parallel -j 8
jolt build examples/sandbox        # run a command in new namespaces, unprivileged: sandbox -net=false -- sh
jolt build examples/modules        # go++ imported as C++ modules
jolt build examples/prime          # concurrent prime sieve using fibers and channels
jolt build examples/mandelbrot     # ASCII fractal rendered by a fiber worker pool
jolt build examples/tcp-echo       # TCP echo server; connect with: nc localhost 8081
jolt build examples/udp-echo       # UDP echo server; try: nc -u -w1 localhost 8082
jolt build examples/tcp-chat       # multi-client chat room; connect from multiple terminals with nc localhost 8083
jolt build examples/template       # render a Markdown report from reflected C++ structs
jolt build examples/json-file      # a JSON task list, saved atomically: json-file -add "Buy milk"
jolt build examples/todo           # a JSON to-do API over SQLite: curl -d '{"title":"Buy milk"}' localhost:8080/todos
jolt build examples/search         # replicated search with a context deadline: search -replicas 1 golang
jolt build examples/sha256sum      # checksum files concurrently, like coreutils: sha256sum -a md5 *.cpp
jolt build examples/wordfreq       # the most common words, by Go's Unicode tables: wordfreq -n 10 README.md
jolt build examples/panic          # crash on purpose to see the fiber tracebacks: GOTRACEBACK=all panic
jolt build test                    # run the unit tests
jolt build benchmark               # go++ vs Go, report in report/benchmark.md
```

The programs land in `artifacts/`, as
`artifacts/examples_hello/bin/examples_hello`. [examples/README.md](examples/README.md)
says what each example shows, and where to start.

| Task | What it builds |
|---|---|
| `jolt build gopp` | the library: `libgopp.a` and `include/gopp/` |
| `jolt build gopp/sqlite3` | the SQLite driver: `libgopp_sqlite3.a` and `<gopp/sqlite3.hpp>`, with SQLite 3.54 |
| `jolt build gopp/libpq` | the PostgreSQL driver: `libgopp_libpq.a` and `<gopp/libpq.hpp>`, with libpq |
| `jolt build gopp/x/oidc` | ports of Go libraries outside the standard library, each its own library (`gopp/x/jose`, `gopp/x/oauth2`, `gopp/x/oidc`, `gopp/x/protobuf`, `gopp/x/grpc`, `gopp/x/pflag`, `gopp/x/cmd`, `gopp/x/vfs`, `gopp/x/yaml`, `gopp/x/zstd`, `gopp/x/lz4`, `gopp/x/xz`, `gopp/x/sys`, `gopp/x/term`, `gopp/x/pty`, `gopp/x/fsnotify`): JOSE, OAuth 2.0, OpenID Connect, protocol buffers, gRPC, cobra, pflag, afero, YAML, zstd, lz4, xz, x/sys/unix, x/term, creack/pty and fsnotify; see [x/README.md](x/README.md) |
| `jolt build examples` | the example programs |
| `jolt build gopp/tests` | the unit test program |
| `jolt build test` | runs the unit tests |
| `jolt build benchmarks/files-gopp` | `files -op stat\|read\|open\|write\|readdir -c 64 -d 3s`: file system calls per second from many fibers; run with `GOPP_IOURING=0` to compare |
| `jolt build benchmark` | runs `examples/hello` and the same server in Go 1.27 (`benchmarks/hello-go`) under the same load; publishes `report/benchmark.md` and `.json` |

Requirements: Linux, x86-64. A Windows x86-64 port (GCC 16 for MinGW-w64)
covers everything but the PostgreSQL driver and the Linux-only
x/sys/unix and x/pty, and passes its tests under wine: the runtime, `syscall`, `os`
(`os.Root` too), `os/exec`, `os/signal`, `net`, `net/http`, `crypto`
and the rest of the standard library, and the libraries of `x/` and the
SQLite driver (with zlib, OpenSSL, the codecs and SQLite built for
MinGW); x/sys/windows has job objects, SIDs, tokens, ACLs,
AppContainers and the registry, though wine can't check the access
they control; see
[docs/windows-port.md](docs/windows-port.md). A macOS port, for Apple
silicon (Intel is on hold), has begun (CMake and GCC 16, tested on GitHub
Actions): the runtime, files (`syscall`, `os` without processes, `path/filepath`,
`log`) and the
packages that need no operating system; see
[docs/macos-port.md](docs/macos-port.md). go++ is C++26 with static reflection (P2996),
which GCC 16 implements (`-freflection`); Clang doesn't yet. Programs link
libstdc++ statically.

### With CMake

go++ also builds with CMake (3.25 or later), for those who don't have
Jolt. This build builds no dependency: it needs GCC 16 as the compiler,
and liburing, OpenSSL and zlib installed, which it finds on the
compiler's own search paths (`-luring`), or else as CMake packages or with
pkg-config (name a prefix of their own in `CMAKE_PREFIX_PATH`). A library
whose dependency isn't installed is left out: `gopp::zstd`, `gopp::lz4`,
`gopp::xz` and `gopp::bzip2` need libzstd, liblz4, liblzma and libbz2, the
drivers SQLite and libpq, and the tests googletest.

```sh
cmake -S . -B build/cmake -G Ninja
cmake --build build/cmake                           # the libraries, protoc-gen-gopp and gopp_tests
ctest --test-dir build/cmake --output-on-failure    # runs gopp_tests
build/cmake/gopp_tests --gtest_filter='Json*'       # a subset
cmake --install build/cmake --prefix /opt/gopp      # lib/libgopp*.a, include/gopp/ and bin/protoc-gen-gopp
```

| Option | Meaning |
|---|---|
| `GOPP_STATIC` | link programs fully statically (`-static`); on by default when the compiler targets musl or is MinGW's, otherwise they link libstdc++ and libgcc statically |
| `GOPP_BUILD_TESTS` | build `gopp_tests` and register it with CTest; on by default, off when go++ is a subdirectory of another project |
| `GOPP_INSTALL` | install rules for the libraries, the headers and `protoc-gen-gopp`; same default |
| `GOPP_TEST_FILTER` | the googletest filter of the test CTest runs (`*`) |

Without a `CMAKE_BUILD_TYPE` the sources are compiled as `build.jolt`
compiles them (`-O2 -g`, warnings as errors); with one, with CMake's flags
for it, and the tests of tracebacks then need one with debug information.
`--compile-no-warning-as-error` turns the errors back into warnings.

A CMake project uses go++ as a subdirectory, and links `gopp::gopp` and
the libraries it needs, each `gopp::<name>`: `protobuf`, `grpc`, `pflag`,
`cmd`, `jose`, `oauth2`, `oidc`, `vfs`, `yaml`, `zstd`, `lz4`, `xz`,
`bzip2`, `sys`, `term`, `pty`, `fsnotify`, `sqlite3` and `postgres`. They
carry their include directories, C++26 and `-freflection` with them. The
protoc plugin is the target `gopp::protoc-gen-gopp`.

```cmake
add_subdirectory(third_party/go++ EXCLUDE_FROM_ALL)
add_executable(hello main.cpp)
target_link_libraries(hello PRIVATE gopp::gopp gopp::cmd)
```

The Jolt builds stay the reference: the CMake build has no examples,
benchmarks, coverage or leak checking (`test:leaks=true`), and has only
been tested on Linux.

### As C++ modules

Each header is also a named module: `<gopp/net/http.hpp>` is
`gopp.net.http`, `<gopp/text/template.hpp>` is `gopp.text.tmpl` (and
`<gopp/html/template.hpp>` `gopp.html.tmpl`), and
`gopp` imports them all. The libraries of `x/` are headers only, not
modules. A module exports the modules it depends on, as a
header includes them, but not the standard library: import that too.

```cpp
import std;
import gopp.encoding.json;
import gopp.fmt;
```

A Jolt task that imports them compiles the interfaces with its own
sources (`sources = ["modules/*.cppm", ...]`, see `examples/modules`),
together with `std` and `std.compat`. `gopp` publishes no modules, so
tasks that only include its headers aren't compiled in module mode. The
compiled interfaces can't be shared through a library's artifact: GCC
records the paths of an interface's imports relative to the build
directory it was compiled in, and reads them from there. Don't `#include` a go++
header after an `import` in the same file: GCC can't merge the declarations
in that order.

The interfaces are in `modules/`, one per header. In module mode
(`GOPP_MODULE`), a header skips its `#include`s, and the interface imports
`std.compat` and the modules of the go++ headers it included.

## Coming from Go

- **Packages are namespaces** under `gopp`: `http::Get`, `json::Marshal`,
  `time::Sleep`. Exported names keep Go's spelling, and that includes methods
  and struct fields: `w.Header().Set(...)`, `r.PathValue("id")`,
  `resp->StatusCode`, `http::Server{.Addr = ":8080", .Handler = mux}`.
- **Builtins stay lowercase**: `error`, `string`, `go`, `select`,
  `make_chan`, `panic`, and channels' `send`, `recv` and `close`.
- **Errors are values.** Functions return `gopp::error`, which is nil on
  success, and multiple results come as pairs:
  `auto [n, err] = conn->Read(buf);`.
- **Pointers are reference-counted.** There's no garbage collector: values
  and RAII by default. Shared objects derive from `gopp::object` and are held
  by `gopp::ptr<T>`, an intrusive count. Copying or slicing a `gopp::string`
  or `gopp::slice<T>` doesn't copy bytes.
- **Interfaces are abstract classes**, and type assertions are
  `dynamic_cast`: `if (auto* f = dynamic_cast<http::Flusher*>(&w)) f->Flush();`.
- **`fmt` uses `std::format`'s `{}`** instead of Go's verbs.
- **afero is `vfs`**, and `afero.NewMemMapFs()` is `vfs::NewMemoryFs()`.
- **cobra is `cmd`, pflag is `pflag`.** `&cobra.Command{Use: "get", RunE: ...}`
  is `cmd::New({.Use = "get", .RunE = ...})`, with the fields in cobra's
  order, as designated initializers want; callbacks take the command as
  `cmd::Command&` and the arguments as a `std::span<const string>`.
  `os::Args()` is set before `main`, as `os.Args` is, so `Execute()` needs
  no `argc` and `argv`.
- **Threads the runtime didn't start can join in.** The main thread, for
  example, can use channels, locks, timers and the network; it blocks the
  thread where a fiber would park.
- **Returning from `main` destroys static objects under running fibers.**
  A Go program ends when `main` returns, whatever its goroutines do;
  returning from C++'s `main` calls `exit`, which runs the destructors of
  static objects and the atexit handlers while fibers still run on other
  threads, and a fiber that touches what they destroyed may crash. A
  program whose fibers may still run ends `main` with `os::Exit(code)`,
  which flushes C stdio and exits as Go does:
  `int main() { os::Exit(run()); }`.
- **Writing to a broken pipe returns EPIPE**, as in Go: the runtime handles
  SIGPIPE, except that a write to a broken standard output or error still
  ends the program with the signal, so `prog | head` exits quietly. A
  program started with SIGPIPE ignored, or that installs its own handler,
  keeps it; with `signal::Notify(c, syscall::SIGPIPE_)` the channel gets it.
- **Signals nobody is notified of keep their default action.** Go's
  runtime handles every signal and ignores some, such as SIGUSR1, when no
  channel asks for them; go++ installs its handler only for the signals
  `signal::Notify` asks for, so an unexpected SIGUSR1 ends the program as
  in C. Signals the program started with ignored stay ignored (Go keeps
  only SIGHUP and SIGINT so).
- **Crashes print the fibers' stacks**, as Go's do: `panic`, an
  exception that escapes a fiber or a thread, a fatal error, a segfault,
  SIGFPE, SIGABRT (`abort`, a failed `assert`), Ctrl-\\ (SIGQUIT) and the
  other crash signals print the message and `fiber N [chan receive]:`
  blocks with each function, its file and line, and `created by`, then exit
  with status 2. An exception is reported from where it was thrown, before
  any destructor runs. `GOTRACEBACK` works as in Go: `none`, `single` (the
  default: panics print the crashing fiber, fatal errors and signals
  all of them), `all`, `system` (with the runtime's frames) and `crash`
  (dies of SIGABRT, for a core dump). Threads that use the runtime, the
  main thread among them, are listed as `thread TID`. Frames print as
  `name(...)`, without Go's argument words, and the files and lines come
  from the debug information (`-g`). Without it the names come from the
  symbol table, and where there is no file and line, a frame prints its pc
  and its address in the program, as in
  `? pc=0x40acb4 (/usr/bin/prog+0x40acb3)`, which
  `addr2line -e prog 0x40acb3` resolves on a copy that isn't stripped. With optimization, a call inlined into
  a frame shows the plain name the debug information gives it, such as
  `operator()`, and a tail call leaves no frame.
- A few spellings differ from Go. `io.EOF` is `io::EOF_` and `os.O_RDONLY`
  is `os::O_RDONLY_` (and so on for `os`'s `O_` flags), because C headers
  define Go's names as macros; so are `syscall::SIGTERM_` and the other
  signals, and the errno errors such as `syscall::ECHILD_`. And `url::Error` can't declare `Error()`,
  because C++ reserves a class's own name for its constructors: call it
  through `gopp::error`, or use `message()`; so does `exec::Error`. For the
  same reason `os::Signal` is a value type, like `gopp::error`, and the
  interface behind it is `os::signalInterface`.

## Under the hood

```
include/gopp/       public headers, one per Go package
src/runtime/        scheduler (proc.cpp), channels and select (chan.cpp),
                    netpoller (netpoll.cpp), timers, semaphores, stacks
src/<package>/      the other packages, ported from Go 1.27.3
examples/           example programs
benchmarks/         the Go and go++ servers and load generators
tests/              googletest unit tests; tests/go_*_test.cpp are Go's
```

`jolt build test:leaks=true,repeat=2` checks every test for leaks: built
with `GOPP_DEBUG_LEAKS`, go++ records each live `gopp::object`, and a test
fails if it leaves objects alive, which are listed by type. The first round
is a warm-up, so that objects kept for good (default clients, caches)
don't count.

`GOPP_SCHEDTRACE=<ms>` prints the scheduler's counters to standard error
every `<ms>` milliseconds, like Go's `GODEBUG=schedtrace`. It shows fibers
scheduled, steals, network polls, threads parked and woken, and I/O that
would block. `GOPP_STACK_SIZE` sets the fiber stack size.

File system calls go through io_uring when the kernel allows it: a fiber
submits its call to its thread's ring and parks, and its thread runs other
fibers until the completion comes in, which the network poller picks up
from the rings' descriptors. That's done only when the thread has other
fibers to run. With nothing else to run, a direct system call is faster:
the kernel hands most of these calls (`statx`, `unlinkat`, reads on tmpfs,
...) to a worker thread, whose wakeup costs more than the call. Calls on
regular files and paths take this route; pipes and terminals that aren't
on the poller don't. `GOPP_IOURING=0` turns io_uring off, and without it
file calls are direct system calls. A direct file call keeps its thread's
processor, as Go's `entersyscall` does: most return within microseconds,
and sysmon hands the processor to another thread only when a call lasts
(after one of its rounds, 20 µs and more, while fibers wait for a
processor; after 10 ms otherwise). Calls that are known to wait, such as
`Wait4` and `Flock`, and `runtime::blocking`, hand the processor off at
once. `benchmarks/files-gopp` compares io_uring with direct calls; its
figures (with 64 fibers, stat, open and read calls 2 to 4 times faster
through io_uring) are from when every direct call handed its processor
off, and haven't been measured again since.

The benchmark's load generator exists in Go (`benchmarks/load-go`, the
default) and in go++ (`benchmarks/load-gopp`, `benchmark:loader=gopp`).
Both send `http.Get` requests in a loop over keep-alive connections.
Options:
`benchmark:connections=1+64+256,paths=/+/hello/gopher,duration=5,warmup=1,rounds=2,cooldown=0,loader=go,server_cpus=6-9,client_cpus=0-5`.
By default the load generator gets the fastest cores. The servers take
turns, and the report records each side's clock.

## Status

go++ is a prototype, and a fast one. It is in active development; here is
what it doesn't do yet:

- **Preemption moves the processor, not the fiber.** A fiber that computes
  for more than 10 ms while other fibers wait loses its processor to
  another thread, which runs them. The fiber itself is never switched out
  mid-code: it keeps running on its own thread, so `errno`, `thread_local`
  values and held locks stay valid, and it gets a processor back when it
  next blocks or yields. Meanwhile more threads than `GOMAXPROCS` can be
  busy, at most twice as many from preemption: sysmon takes no more
  processors while `GOMAXPROCS` fibers run without one. As in Go, system calls made without `runtime::blocking` may fail
  with `EINTR` from SIGURG. `GODEBUG=asyncpreemptoff=1` turns preemption
  off.
- **Fixed-size fiber stacks**, set by `GOPP_STACK_SIZE` (256 KiB of
  virtual memory by default). A stack uses the memory its fibers have
  touched, and keeps it while it waits for the next fiber: up to 1024
  stacks wait, beside a few per thread, and the others go back to the
  operating system (on Windows all of them wait). Go shrinks a
  goroutine's stack by itself; a fiber that is about to wait long, among
  thousands, calls `runtime::ShrinkStack()` to give back the memory below
  its current frame.
- **Sockets and pipes use epoll**; io_uring carries only file system calls so
  far.
- **Name resolution is Go's own resolver only**, as `GODEBUG=netdns=go`
  has it: `/etc/hosts`, then DNS. Name service switch modules such as
  `mdns4` or `myhostname` aren't consulted.
- **x86-64 only for now.** The code supports ARM64, but it isn't built or
  tested there yet.
- **Request contexts notice a client going away only when asked for.** As
  in Go, a handler's context is canceled when the client closes its
  connection while the handler runs with the body read; the server reads in
  the background for that only once the handler calls `Context()`, so that
  handlers that never ask pay nothing for it.
