// After google.golang.org/grpc server.go and internal/transport/
// handler_server.go (v1.83.2): the server, serving each call as a request
// of net/http's HTTP/2 server.
#include "grpc_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/strings.hpp>

#include <atomic>
#include <format>
#include <optional>

namespace gopp::grpc {

namespace {

const char streamKey = 0;

// A call as the handler sees it: the request, the response and what is
// still to be sent.
class serverStream final : public ServerStream {
public:
    serverStream(http::ResponseWriter& w, http::Request& r, ptr<context::Context> ctx, string method, const serverOptions& opts)
        : w_(w), r_(r), ctx_(std::move(ctx)), method_(std::move(method)), opts_(opts) {}

    gopp::error SetHeader(const metadata::MD& md) override {
        std::lock_guard g(mu_);
        if (headerSent_) return status::Error(codes::Internal, "transport: the stream is done or WriteHeader was already called");
        header_ = metadata::Join({&header_, &md});
        return nullptr;
    }
    gopp::error SendHeader(const metadata::MD& md) override {
        if (auto e = SetHeader(md)) return e;
        std::lock_guard g(mu_);
        writeHeaderLocked();
        return nullptr;
    }
    void SetTrailer(const metadata::MD& md) override {
        std::lock_guard g(mu_);
        trailer_ = metadata::Join({&trailer_, &md});
    }
    ptr<context::Context> Context() override { return ctx_; }

    gopp::error SendMsg(const proto::Message& m) override {
        slice<byte> b = internal::frame(m);
        if (b.size() - 5 > static_cast<std::size_t>(opts_.maxSendMsgSize)) {
            return status::Errorf(codes::ResourceExhausted, "grpc: trying to send message larger than max ({} vs. {})", b.size() - 5,
                                  opts_.maxSendMsgSize);
        }
        std::lock_guard g(mu_);
        if (done_) return io::EOF_;
        writeHeaderLocked();
        auto [n, err] = w_.Write(std::span<const byte>(b.data(), b.size()));
        if (err) return internal::toRPCErr(err);
        if (auto* f = dynamic_cast<http::Flusher*>(&w_)) f->Flush();
        return nullptr;
    }
    gopp::error RecvMsg(proto::Message& m) override {
        auto err = internal::readMsg(*r_.Body, m, opts_.maxRecvMsgSize);
        if (err && err != io::EOF_) return internal::toRPCErr(err);
        return err;
    }

    // Ends the call with st: the header if not yet sent, then the trailer.
    void finish(const ptr<status::Status>& st) {
        std::lock_guard g(mu_);
        if (done_) return;
        writeHeaderLocked();
        http::Header& h = w_.Header();
        auto prefixed = [](std::string_view k) { return std::string(http::TrailerPrefix) + std::string(k); };
        h.Set(prefixed("Grpc-Status"), string(std::format("{}", static_cast<uint32>(st->Code()))));
        if (!st->Message().empty()) h.Set(prefixed("Grpc-Message"), internal::encodeGrpcMessage(st->Message().view()));
        http::Header t;
        internal::mdToHeader(trailer_, t);
        for (const auto& e : t) h.Add(prefixed(e.key.view()), e.value);
        done_ = true;
    }

    const string& method() const { return method_; }

private:
    void writeHeaderLocked() {
        if (headerSent_) return;
        headerSent_ = true;
        http::Header& h = w_.Header();
        h.Set("Content-Type", string(internal::contentType));
        internal::mdToHeader(header_, h);
        w_.WriteHeader(200);
        if (auto* f = dynamic_cast<http::Flusher*>(&w_)) f->Flush();
    }

    http::ResponseWriter& w_;
    http::Request& r_;
    ptr<context::Context> ctx_;
    string method_;
    const serverOptions& opts_;
    sync::Mutex mu_;
    metadata::MD header_, trailer_;
    bool headerSent_ = false;
    bool done_ = false;
};

// What a call's context holds to find its stream: a reference the call
// clears when it ends, as the stream holds the context.
struct streamRef final : object {
    std::atomic<serverStream*> s;
    explicit streamRef(serverStream* p) : s(p) {}
};

serverStream* streamOf(const ptr<context::Context>& ctx) {
    auto ref = dynamic_pointer_cast<streamRef>(ctx ? ctx->Value(&streamKey) : nullptr);
    return ref ? ref->s.load() : nullptr;
}

}  // namespace

struct Server::impl {
    serverOptions opts;
    sync::Mutex mu;
    std::map<string, std::pair<const ServiceDesc*, ptr<object>>> services;
    std::vector<std::shared_ptr<http::Server>> servers;
    bool stopped = false;
};

Server::Server(serverOptions opts) : impl_(std::make_unique<impl>()) { impl_->opts = std::move(opts); }
Server::~Server() = default;

ptr<Server> NewServer(std::initializer_list<ServerOption> opts) {
    serverOptions o;
    for (const auto& opt : opts) opt.apply(o);
    return make_ptr<Server>(std::move(o));
}

ServerOption Creds(ptr<credentials::TransportCredentials> c) {
    return {[c](serverOptions& o) { o.creds = c; }};
}
ServerOption UnaryInterceptor(UnaryServerInterceptor i) {
    return {[i](serverOptions& o) { o.unaryInt = i; }};
}
ServerOption StreamInterceptor(StreamServerInterceptor i) {
    return {[i](serverOptions& o) { o.streamInt = i; }};
}
ServerOption MaxRecvMsgSize(int n) {
    return {[n](serverOptions& o) { o.maxRecvMsgSize = n; }};
}
ServerOption MaxSendMsgSize(int n) {
    return {[n](serverOptions& o) { o.maxSendMsgSize = n; }};
}

void Server::RegisterService(const ServiceDesc* desc, ptr<object> impl) {
    std::lock_guard g(impl_->mu);
    if (impl_->services.contains(desc->ServiceName)) {
        throw std::logic_error(std::format("grpc: Server.RegisterService found duplicate service registration for \"{}\"", desc->ServiceName.view()));
    }
    impl_->services[desc->ServiceName] = {desc, std::move(impl)};
}

gopp::error Server::Serve(ptr<net::Listener> lis) {
    auto srv = std::make_shared<http::Server>();
    srv->Handler = ptr<http::Handler>(this);
    http::Protocols p;
    std::optional<tls::Config> cfg = impl_->opts.creds ? impl_->opts.creds->TLSConfig() : std::nullopt;
    if (cfg) {
        p.SetHTTP2(true);
        srv->TLSConfig = *cfg;
    } else {
        p.SetUnencryptedHTTP2(true);
    }
    srv->Protocols = p;
    {
        std::lock_guard g(impl_->mu);
        if (impl_->stopped) {
            lis->Close();
            return nullptr;
        }
        impl_->servers.push_back(srv);
    }
    gopp::error err = cfg ? srv->ServeTLS(lis, "", "") : srv->Serve(lis);
    if (err == http::ErrServerClosed) return nullptr;
    return err;
}

void Server::Stop() {
    std::vector<std::shared_ptr<http::Server>> servers;
    {
        std::lock_guard g(impl_->mu);
        impl_->stopped = true;
        servers = impl_->servers;
    }
    for (auto& s : servers) s->Close();
}

void Server::GracefulStop() {
    std::vector<std::shared_ptr<http::Server>> servers;
    {
        std::lock_guard g(impl_->mu);
        impl_->stopped = true;
        servers = impl_->servers;
    }
    for (auto& s : servers) s->Shutdown(context::Background());
}

void Server::ServeHTTP(http::ResponseWriter& w, http::Request& r) {
    if (r.ProtoMajor != 2) {
        http::Error(w, "gRPC requires HTTP/2", 505);
        return;
    }
    if (r.Method != "POST") {
        w.Header().Set("Allow", string::fromStatic("POST"));
        http::Error(w, std::format("invalid gRPC request method {}", r.Method.view()), 405);
        return;
    }
    string ct = r.Header.Get("Content-Type");
    if (!internal::isGrpcContentType(ct.view())) {
        http::Error(w, std::format("invalid gRPC request content-type {}", ct.view()), 415);
        return;
    }

    // The call's context: its deadline and incoming metadata.
    ptr<context::Context> ctx = r.Context();
    context::CancelFunc cancel;
    if (r.Header.Has("Grpc-Timeout")) {
        auto d = internal::decodeTimeout(r.Header.Get("Grpc-Timeout").view());
        if (d) {
            auto [c, f] = context::WithTimeout(ctx, *d);
            ctx = c;
            cancel = f;
        }
    }
    metadata::MD md = internal::headerToMD(r.Header);
    if (!r.Host.empty()) md.Set(":authority", {r.Host});
    ctx = metadata::NewIncomingContext(ctx, std::move(md));

    string path = r.URL.Path;
    auto ref = make_ptr<streamRef>(nullptr);
    ctx = context::WithValue(ctx, &streamKey, ref);
    auto stream = make_ptr<serverStream>(w, r, ctx, path, impl_->opts);
    ref->s = stream.get();

    auto finish = [&](const gopp::error& err) {
        stream->finish(err ? status::Convert(err) : status::New(codes::OK, ""));
        ref->s = nullptr;
        if (cancel) cancel();
    };

    std::string_view p = path.view();
    if (p.starts_with('/')) p.remove_prefix(1);
    auto slash = p.rfind('/');
    if (slash == std::string_view::npos) {
        finish(status::Errorf(codes::Unimplemented, "malformed method name: \"{}\"", path.view()));
        return;
    }
    string service(p.substr(0, slash)), method(p.substr(slash + 1));
    const ServiceDesc* desc = nullptr;
    ptr<object> srv;
    {
        std::lock_guard g(impl_->mu);
        if (auto it = impl_->services.find(service); it != impl_->services.end()) {
            desc = it->second.first;
            srv = it->second.second;
        }
    }
    if (!desc) {
        finish(status::Errorf(codes::Unimplemented, "unknown service {}", service.view()));
        return;
    }

    gopp::error err;
    try {
        bool found = false;
        for (const auto& m : desc->Methods) {
            if (m.MethodName != method) continue;
            found = true;
            Decoder dec = [&](proto::Message& in) -> gopp::error {
                auto e = stream->RecvMsg(in);
                if (e == io::EOF_) return status::Error(codes::Internal, "grpc: the client sent no request message");
                return e;
            };
            auto [reply, e] = m.Handler(srv, ctx, dec, impl_->opts.unaryInt);
            err = e;
            if (!err && reply) err = stream->SendMsg(*reply);
            break;
        }
        if (!found) {
            for (const auto& s : desc->Streams) {
                if (s.StreamName != method) continue;
                found = true;
                if (impl_->opts.streamInt) {
                    StreamServerInfo info{path, s.ClientStreams, s.ServerStreams};
                    err = impl_->opts.streamInt(srv, stream, info, s.Handler);
                } else {
                    err = s.Handler(srv, stream);
                }
                break;
            }
        }
        if (!found) err = status::Errorf(codes::Unimplemented, "unknown method {} for service {}", method.view(), service.view());
    } catch (const std::exception& e) {
        err = status::Errorf(codes::Unknown, "grpc: the handler failed: {}", e.what());
    }
    finish(err);
}

gopp::error SetHeader(const ptr<context::Context>& ctx, const metadata::MD& md) {
    auto s = streamOf(ctx);
    if (!s) return status::Error(codes::Internal, "grpc: failed to fetch the stream from the context");
    return s->SetHeader(md);
}

gopp::error SendHeader(const ptr<context::Context>& ctx, const metadata::MD& md) {
    auto s = streamOf(ctx);
    if (!s) return status::Error(codes::Internal, "grpc: failed to fetch the stream from the context");
    return s->SendHeader(md);
}

gopp::error SetTrailer(const ptr<context::Context>& ctx, const metadata::MD& md) {
    auto s = streamOf(ctx);
    if (!s) return status::Error(codes::Internal, "grpc: failed to fetch the stream from the context");
    s->SetTrailer(md);
    return nullptr;
}

std::pair<string, bool> Method(const ptr<context::Context>& ctx) {
    auto s = streamOf(ctx);
    if (!s) return {string(), false};
    return {s->method(), true};
}

}  // namespace gopp::grpc
