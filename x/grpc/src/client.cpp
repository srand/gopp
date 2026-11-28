// After google.golang.org/grpc clientconn.go, call.go, stream.go and
// internal/transport/http2_client.go (v1.83.2): the client, each call a
// request of net/http's HTTP/2 Transport whose body is a pipe the call
// writes its messages into.
#include "grpc_internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>

#include <format>

namespace gopp::grpc {

namespace {

const string userAgentName = string::fromStatic("grpc-go++/1.83.2");

// grpc-go's HTTPStatusConvTab: the code of a response that isn't gRPC's.
codes::Code httpStatusCode(int status) {
    switch (status) {
    case 400: return codes::Internal;
    case 401: return codes::Unauthenticated;
    case 403: return codes::PermissionDenied;
    case 404: return codes::Unimplemented;
    case 429:
    case 502:
    case 503:
    case 504: return codes::Unavailable;
    default: return codes::Unknown;
    }
}

// A message that reads anything: what follows the one response of a call
// that has one.
struct discard final : proto::Message {
    slice<byte> MarshalAppend(slice<byte> b) const override { return b; }
    int Size() const override { return 0; }
    gopp::error UnmarshalMerge(std::span<const byte>) override { return nullptr; }
    void Reset() override {}
    std::string_view FullName() const override { return "grpc.discard"; }
};

using roundTripResult = std::pair<ptr<http::Response>, gopp::error>;

class clientStream final : public ClientStream {
public:
    clientStream(ptr<context::Context> ctx, context::CancelFunc cancel, bool serverStreams, int maxRecv, std::vector<CallOption> opts)
        : ctx_(std::move(ctx)), cancel_(std::move(cancel)), serverStreams_(serverStreams), maxRecv_(maxRecv), opts_(std::move(opts)) {}
    ~clientStream() override {
        if (pw_) pw_->CloseWithError(io::ErrClosedPipe);
        if (resp_ && resp_->Body) resp_->Body->Close();
        cancel_();
    }

    // Sends the request; the response comes on resp_.
    void start(ptr<http::Transport> t, ptr<http::Request> req, ptr<io::PipeWriter> pw) {
        pw_ = std::move(pw);
        auto ch = respCh_;
        go([t, req, ch] { ch.send(t->RoundTrip(*req)); });
    }

    std::pair<metadata::MD, gopp::error> Header() override {
        if (auto err = waitResponse()) return {metadata::MD(), err};
        std::lock_guard g(mu_);
        return {header_, nullptr};
    }
    metadata::MD Trailer() override {
        std::lock_guard g(mu_);
        return trailer_;
    }
    gopp::error CloseSend() override {
        std::lock_guard g(mu_);
        if (sendClosed_) return nullptr;
        sendClosed_ = true;
        pw_->Close();
        return nullptr;
    }
    ptr<context::Context> Context() override { return ctx_; }

    gopp::error SendMsg(const proto::Message& m) override {
        {
            std::lock_guard g(mu_);
            if (sendClosed_) return status::Error(codes::Internal, "SendMsg called after CloseSend");
        }
        slice<byte> b = internal::frame(m);
        auto [n, err] = pw_->Write(std::span<const byte>(b.data(), b.size()));
        // The call ended: RecvMsg returns its status.
        if (err) return io::EOF_;
        return nullptr;
    }

    gopp::error RecvMsg(proto::Message& m) override {
        if (auto err = waitResponse()) return err;
        {
            std::lock_guard g(mu_);
            if (done_) return finalErr_;
        }
        gopp::error err = internal::readMsg(*resp_->Body, m, maxRecv_);
        if (err == io::EOF_) return finish(statusOfTrailer());
        if (err) return finish(internal::toRPCErr(err));
        if (serverStreams_) return nullptr;
        // A unary or client-streaming call has one response; the stream
        // must end after it.
        discard extra;
        err = internal::readMsg(*resp_->Body, extra, maxRecv_);
        if (err == io::EOF_) {
            gopp::error st = finish(statusOfTrailer());
            return st == io::EOF_ ? nullptr : st;
        }
        if (err) return finish(internal::toRPCErr(err));
        return finish(status::Error(codes::Internal, "cardinality violation: expected <EOF> for non server-streaming RPCs, but received another message"));
    }

    // Ends the call with err: io::EOF_ for codes::OK, a status error
    // otherwise. The call's context is canceled, which resets the stream if
    // it is still open.
    gopp::error finish(gopp::error err) {
        {
            std::lock_guard g(mu_);
            if (done_) return finalErr_;
            done_ = true;
            finalErr_ = err;
            for (const auto& o : opts_) {
                if (o.trailer) *o.trailer = trailer_;
            }
        }
        if (resp_ && resp_->Body) resp_->Body->Close();
        pw_->CloseWithError(io::ErrClosedPipe);
        cancel_();
        return err;
    }

private:
    // Waits for the response header and takes in what it says: the header
    // metadata, or the status of a response that isn't a gRPC response or
    // has no messages (trailers-only).
    gopp::error waitResponse() {
        std::lock_guard g(respMu_);
        if (gotResp_) return respErr_;
        auto [resp, err] = respCh_.recv();
        gotResp_ = true;
        if (err) {
            respErr_ = finish(internal::toRPCErr(err));
            return respErr_;
        }
        resp_ = resp;
        metadata::MD md = internal::headerToMD(resp->Header);
        {
            std::lock_guard g2(mu_);
            header_ = md;
            for (const auto& o : opts_) {
                if (o.header) *o.header = md;
            }
        }
        string ct = resp->Header.Get("Content-Type");
        if (resp->StatusCode != 200 || !internal::isGrpcContentType(ct.view())) {
            if (auto st = internal::statusOf(resp->Header); st && resp->StatusCode == 200) {
                respErr_ = finish((*st)->Code() == codes::OK ? io::EOF_ : (*st)->Err());
                return respErr_;
            }
            if (resp->StatusCode != 200) {
                respErr_ = finish(status::Errorf(httpStatusCode(resp->StatusCode),
                                                 "unexpected HTTP status code received from server: {} ({})", resp->StatusCode,
                                                 resp->Status.view()));
            } else {
                respErr_ = finish(status::Errorf(codes::Unknown, "transport: received unexpected content-type \"{}\"", ct.view()));
            }
            return respErr_;
        }
        if (auto st = internal::statusOf(resp->Header)) {
            // Trailers-only: the status in the header, and no messages.
            gopp::error e = (*st)->Code() == codes::OK ? io::EOF_ : (*st)->Err();
            std::lock_guard g2(mu_);
            trailer_ = md;
            header_ = metadata::MD();
            for (const auto& o : opts_) {
                if (o.header) *o.header = metadata::MD();
            }
            pendingStatus_ = e;
        }
        return nullptr;
    }

    // The call's status, from the trailer (or from a trailers-only header).
    gopp::error statusOfTrailer() {
        {
            std::lock_guard g(mu_);
            if (pendingStatus_) return pendingStatus_;
        }
        auto st = internal::statusOf(resp_->Trailer);
        {
            std::lock_guard g(mu_);
            trailer_ = internal::headerToMD(resp_->Trailer);
        }
        if (!st) return status::Error(codes::Internal, "server closed the stream without sending trailers");
        return (*st)->Code() == codes::OK ? io::EOF_ : (*st)->Err();
    }

    ptr<context::Context> ctx_;
    context::CancelFunc cancel_;
    bool serverStreams_;
    int maxRecv_;
    std::vector<CallOption> opts_;
    ptr<io::PipeWriter> pw_;
    chan<roundTripResult> respCh_ = make_chan<roundTripResult>(1);

    sync::Mutex respMu_;  // held while waiting for the response
    bool gotResp_ = false;
    gopp::error respErr_;
    ptr<http::Response> resp_;

    sync::Mutex mu_;
    metadata::MD header_, trailer_;
    bool sendClosed_ = false;
    bool done_ = false;
    gopp::error finalErr_;
    gopp::error pendingStatus_;
};

}  // namespace

struct ClientConn::impl {
    string target;
    string authority;
    dialOptions opts;
    bool secure = false;
    ptr<http::Transport> transport;
    sync::Mutex mu;
    bool closed = false;
};

CallOption Header(metadata::MD* md) {
    CallOption o;
    o.header = md;
    return o;
}
CallOption Trailer(metadata::MD* md) {
    CallOption o;
    o.trailer = md;
    return o;
}
CallOption PerRPCCredentials(ptr<credentials::PerRPCCredentials> c) {
    CallOption o;
    o.creds = std::move(c);
    return o;
}

DialOption WithTransportCredentials(ptr<credentials::TransportCredentials> c) {
    return {[c](dialOptions& o) { o.creds = c; }};
}
DialOption WithPerRPCCredentials(ptr<credentials::PerRPCCredentials> c) {
    return {[c](dialOptions& o) { o.perRPC.push_back(c); }};
}
DialOption WithAuthority(std::string_view a) {
    return {[a = string(a)](dialOptions& o) { o.authority = a; }};
}
DialOption WithUserAgent(std::string_view ua) {
    return {[ua = string(ua)](dialOptions& o) { o.userAgent = ua; }};
}
DialOption WithDefaultCallOptions_MaxCallRecvMsgSize(int n) {
    return {[n](dialOptions& o) { o.maxRecvMsgSize = n; }};
}

ClientConn::ClientConn(string target, dialOptions opts) : impl_(std::make_unique<impl>()) {
    impl_->target = std::move(target);
    impl_->opts = std::move(opts);
    std::string_view host = impl_->target.view();
    for (std::string_view scheme : {"dns:///", "passthrough:///"}) {
        if (host.starts_with(scheme)) host.remove_prefix(scheme.size());
    }
    impl_->authority = impl_->opts.authority.empty() ? string(host) : impl_->opts.authority;
    auto t = make_ptr<http::Transport>();
    t->DisableCompression = true;
    http::Protocols p;
    std::optional<tls::Config> cfg = impl_->opts.creds->TLSConfig();
    if (cfg) {
        p.SetHTTP2(true);
        t->TLSClientConfig = *cfg;
        impl_->secure = true;
    } else {
        p.SetUnencryptedHTTP2(true);
    }
    t->Protocols = p;
    impl_->transport = t;
    // The address dialed; the authority may differ (WithAuthority).
    impl_->opts.authority = string(host);
}

ClientConn::~ClientConn() { impl_->transport->CloseIdleConnections(); }

string ClientConn::Target() const { return impl_->target; }

gopp::error ClientConn::Close() {
    {
        std::lock_guard g(impl_->mu);
        if (impl_->closed) return status::Error(codes::Canceled, "grpc: the client connection is closing");
        impl_->closed = true;
    }
    impl_->transport->CloseIdleConnections();
    return nullptr;
}

std::pair<ptr<ClientConn>, gopp::error> NewClient(std::string_view target, std::initializer_list<DialOption> opts) {
    dialOptions o;
    for (const auto& opt : opts) opt.apply(o);
    if (!o.creds) {
        return {nullptr, errors::New("grpc: no transport security set (use grpc.WithTransportCredentials(insecure.NewCredentials()) "
                                     "explicitly or set credentials)")};
    }
    std::string_view host = target;
    for (std::string_view scheme : {"dns:///", "passthrough:///"}) {
        if (host.starts_with(scheme)) host.remove_prefix(scheme.size());
    }
    if (host.empty() || host.find("://") != std::string_view::npos || host.starts_with("unix:")) {
        return {nullptr, fmt::Errorf("grpc: unsupported target \"{}\"", target)};
    }
    return {make_ptr<ClientConn>(string(target), std::move(o)), nullptr};
}

std::pair<ptr<ClientStream>, gopp::error> ClientConn::NewStream(ptr<context::Context> ctx, const StreamDesc& desc, std::string_view method,
                                                                std::span<const CallOption> opts) {
    {
        std::lock_guard g(impl_->mu);
        if (impl_->closed) return {nullptr, status::Error(codes::Canceled, "grpc: the client connection is closing")};
    }
    if (!ctx) ctx = context::Background();
    if (auto err = ctx->Err()) return {nullptr, status::FromContextError(err)->Err()};

    auto [req, err] = http::NewRequestWithContext(ctx, "POST", std::format("{}://{}{}", impl_->secure ? "https" : "http", impl_->opts.authority.view(), method), nullptr);
    if (err) return {nullptr, status::Error(codes::Internal, err.Error().view())};
    req->Host = impl_->authority;
    http::Header& h = req->Header;
    h.Set("Content-Type", string(internal::contentType));
    h.Set("Te", string::fromStatic("trailers"));
    h.Set("User-Agent", impl_->opts.userAgent.empty() ? userAgentName : string(std::format("{} {}", impl_->opts.userAgent.view(), userAgentName.view())));
    if (auto d = ctx->Deadline()) {
        time::Duration left = time::Until(*d);
        if (left.Nanoseconds() <= 0) return {nullptr, status::Error(codes::DeadlineExceeded, "context deadline exceeded")};
        h.Set("Grpc-Timeout", internal::encodeTimeout(left));
    }
    if (auto [md, ok] = metadata::FromOutgoingContext(ctx); ok) internal::mdToHeader(md, h);

    // Per-call credentials: the connection's, then the call's.
    std::vector<ptr<credentials::PerRPCCredentials>> creds = impl_->opts.perRPC;
    for (const auto& o : opts) {
        if (o.creds) creds.push_back(o.creds);
    }
    if (!creds.empty()) {
        std::string_view m = method;
        if (m.starts_with('/')) m.remove_prefix(1);
        string uri(std::format("https://{}/{}", impl_->authority.view(), m.substr(0, m.rfind('/'))));
        for (const auto& c : creds) {
            if (c->RequireTransportSecurity() && !impl_->secure) {
                return {nullptr, status::Error(codes::Unauthenticated, "transport: cannot send secure credentials on an insecure connection")};
            }
            auto [kv, cerr] = c->GetRequestMetadata(ctx, std::span<const string>(&uri, 1));
            if (cerr) {
                if (auto [st, ok] = status::FromError(cerr); ok) return {nullptr, cerr};
                return {nullptr, status::Errorf(codes::Unavailable, "transport: per-RPC creds failed due to error: {}", cerr.Error().view())};
            }
            for (const auto& [k, v] : kv) h.Add(strings::ToLower(k.view()).view(), v);
        }
    }

    auto [cctx, cancel] = context::WithCancel(ctx);
    auto [pr, pw] = io::Pipe();
    req = req->WithContext(cctx);
    req->Body = pr;
    req->ContentLength = -1;
    auto s = make_ptr<clientStream>(cctx, cancel, desc.ServerStreams, impl_->opts.maxRecvMsgSize, std::vector<CallOption>(opts.begin(), opts.end()));
    s->start(impl_->transport, req, pw);
    return {s, nullptr};
}

gopp::error ClientConn::Invoke(ptr<context::Context> ctx, std::string_view method, const proto::Message& args, proto::Message& reply,
                               std::span<const CallOption> opts) {
    auto [s, err] = NewStream(std::move(ctx), StreamDesc{}, method, opts);
    if (err) return err;
    if (auto e = s->SendMsg(args); e && e != io::EOF_) return e;
    s->CloseSend();
    return s->RecvMsg(reply);
}

}  // namespace gopp::grpc
