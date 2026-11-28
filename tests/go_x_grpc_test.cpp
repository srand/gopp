// x/grpc end to end: a server and a client of x/grpc/testdata/testsvc.proto
// (generated with --gopp_out=grpc:) over a loopback connection, h2c and
// TLS. Not a port of a Go test file: grpc-go's own tests run on its
// internal test framework (stubserver, leakcheck, its transport's knobs),
// which x/grpc leaves out. The checks follow what grpc-go's end2end tests
// check: each kind of call, status codes and messages, metadata, deadlines,
// cancellation, message size limits and per-RPC credentials.
#include "net/http/testcert.hpp"
#include "testsvc_grpc.pb.hpp"

#include <gopp/crypto/tls.hpp>
#include <gopp/bufio.hpp>
#include <gopp/grpc.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/strings.hpp>
#include <gopp/runtime.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <string>

using namespace gopp;
namespace pb = gopp::testsvc;

namespace {

class testServer final : public pb::UnimplementedTestServiceServer {
public:
    std::atomic<bool> sawDeadline{false};
    std::atomic<bool> sawCancel{false};

    std::pair<ptr<pb::SimpleResponse>, gopp::error> UnaryCall(ptr<context::Context> ctx, const pb::SimpleRequest& in) override {
        if (ctx->Deadline()) sawDeadline = true;
        if (in.SleepMs > 0) {
            bool canceled = false;
            select(recv(ctx->Done(), [&] { canceled = true; }), recv(time::After(in.SleepMs * time::Millisecond), [] {}));
            if (canceled) {
                sawCancel = true;
                return {nullptr, grpc::status::FromContextError(ctx->Err())->Err()};
            }
        }
        if (in.FailCode != 0) return {nullptr, grpc::status::Error(static_cast<grpc::codes::Code>(in.FailCode), in.FailMessage.view())};
        grpc::SetHeader(ctx, grpc::metadata::Pairs({"x-header", "h1"}));
        grpc::SetTrailer(ctx, grpc::metadata::Pairs({"x-trailer", "t1", "x-trailer-bin", std::string_view("\x00\xff", 2)}));
        auto out = make_ptr<pb::SimpleResponse>();
        out->Greeting = string("hello " + in.Name.str());
        if (auto v = grpc::metadata::ValueFromIncomingContext(ctx, "x-echo"); !v.empty()) out->Echo = v[0];
        if (auto v = grpc::metadata::ValueFromIncomingContext(ctx, "x-echo-bin"); !v.empty()) out->Echo = string(out->Echo.str() + v[0].str());
        if (auto v = grpc::metadata::ValueFromIncomingContext(ctx, "authorization"); !v.empty()) out->Echo = v[0];
        out->Method = grpc::Method(ctx).first;
        out->Payload = slice<byte>::make(static_cast<std::size_t>(in.ResponseCount));
        return {out, nullptr};
    }

    gopp::error StreamingOutputCall(const pb::SimpleRequest& in, ptr<grpc::ServerStreamingServer<pb::StreamingResponse>> stream) override {
        for (int i = 0; i < in.ResponseCount; ++i) {
            if (in.SleepMs > 0) {
                bool canceled = false;
                select(recv(stream->Context()->Done(), [&] { canceled = true; }), recv(time::After(in.SleepMs * time::Millisecond), [] {}));
                if (canceled) {
                    sawCancel = true;
                    return stream->Context()->Err();
                }
            }
            pb::StreamingResponse r;
            r.Value = i;
            if (auto err = stream->Send(r)) return err;
        }
        if (in.FailCode != 0) return grpc::status::Error(static_cast<grpc::codes::Code>(in.FailCode), in.FailMessage.view());
        return nullptr;
    }

    gopp::error StreamingInputCall(ptr<grpc::ClientStreamingServer<pb::StreamingRequest, pb::StreamingResponse>> stream) override {
        int32 sum = 0;
        for (;;) {
            auto [m, err] = stream->Recv();
            if (err == io::EOF_) break;
            if (err) return err;
            sum += m->Value;
        }
        pb::StreamingResponse r;
        r.Value = sum;
        return stream->SendAndClose(r);
    }

    gopp::error FullDuplexCall(ptr<grpc::BidiStreamingServer<pb::StreamingRequest, pb::StreamingResponse>> stream) override {
        stream->SendHeader(grpc::metadata::Pairs({"x-bidi", "yes"}));
        for (;;) {
            auto [m, err] = stream->Recv();
            if (err == io::EOF_) return nullptr;
            if (err) return err;
            if (m->Value < 0) return grpc::status::Error(grpc::codes::InvalidArgument, "negative");
            pb::StreamingResponse r;
            r.Value = m->Value * 2;
            if (auto e = stream->Send(r)) return e;
        }
    }
};

tls::Config serverTLS() {
    auto [cert, err] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    EXPECT_FALSE(err) << err;
    tls::Config cfg;
    cfg.Certificates = {cert};
    return cfg;
}

tls::Config clientTLS() {
    tls::Config cfg;
    cfg.RootCAs = x509::NewCertPool();
    EXPECT_TRUE(cfg.RootCAs->AppendCertsFromPEM(testcert::localhostCert));
    return cfg;
}

// A server of testServer on a loopback port, and a client of it.
struct env {
    ptr<testServer> impl = make_ptr<testServer>();
    ptr<grpc::Server> server;
    ptr<grpc::ClientConn> cc;
    ptr<pb::TestServiceClient> client;
    chan<gopp::error> served = make_chan<gopp::error>(1);

    explicit env(bool useTLS = false, std::initializer_list<grpc::ServerOption> sopts = {}, std::vector<grpc::DialOption> dopts = {}) {
        std::vector<grpc::ServerOption> so(sopts);
        so.push_back(grpc::Creds(useTLS ? grpc::credentials::NewTLS(serverTLS()) : grpc::insecure::NewCredentials()));
        grpc::serverOptions o;
        for (const auto& opt : so) opt.apply(o);
        server = make_ptr<grpc::Server>(std::move(o));
        pb::RegisterTestServiceServer(*server, impl);
        auto [ln, err] = net::Listen("tcp", "127.0.0.1:0");
        EXPECT_FALSE(err) << err;
        auto s = server;
        auto ch = served;
        go([s, ln, ch] { ch.send(s->Serve(ln)); });
        grpc::dialOptions d;
        grpc::WithTransportCredentials(useTLS ? grpc::credentials::NewTLS(clientTLS()) : grpc::insecure::NewCredentials()).apply(d);
        for (const auto& opt : dopts) opt.apply(d);
        cc = make_ptr<grpc::ClientConn>(ln->Addr()->String(), std::move(d));
        client = pb::NewTestServiceClient(cc);
    }

    ~env() {
        cc->Close();
        server->Stop();
        EXPECT_FALSE(served.recv());
    }
};

ptr<context::Context> bg() { return context::Background(); }

}  // namespace

TEST(GoGrpc, UnaryCall) {
    env e;
    pb::SimpleRequest req;
    req.Name = "go++";
    auto ctx = grpc::metadata::NewOutgoingContext(bg(), grpc::metadata::Pairs({"x-echo", "e1", "x-echo-bin", std::string_view("\x01\x00", 2)}));
    grpc::metadata::MD header, trailer;
    grpc::CallOption opts[] = {grpc::Header(&header), grpc::Trailer(&trailer)};
    auto [res, err] = e.client->UnaryCall(ctx, req, opts);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(res->Greeting, "hello go++");
    EXPECT_EQ(res->Echo, std::string("e1\x01\x00", 4));
    EXPECT_EQ(res->Method, "/gopp.testsvc.TestService/UnaryCall");
    ASSERT_EQ(header.Get("x-header").size(), 1u);
    EXPECT_EQ(header.Get("x-header")[0], "h1");
    ASSERT_EQ(trailer.Get("x-trailer").size(), 1u);
    EXPECT_EQ(trailer.Get("x-trailer")[0], "t1");
    ASSERT_EQ(trailer.Get("x-trailer-bin").size(), 1u);
    EXPECT_EQ(trailer.Get("x-trailer-bin")[0], std::string("\x00\xff", 2));
}

TEST(GoGrpc, ManyCallsOnOneConnection) {
    env e;
    auto done = make_chan<gopp::error>(20);
    for (int i = 0; i < 20; ++i) {
        auto client = e.client;
        go([client, done, i] {
            pb::SimpleRequest req;
            req.Name = string(std::to_string(i));
            auto [res, err] = client->UnaryCall(context::Background(), req);
            if (!err && res->Greeting != "hello " + std::to_string(i)) err = errors::New("wrong greeting " + res->Greeting.str());
            done.send(err);
        });
    }
    for (int i = 0; i < 20; ++i) EXPECT_FALSE(done.recv());
}

TEST(GoGrpc, StatusCodeAndMessage) {
    env e;
    pb::SimpleRequest req;
    req.FailCode = static_cast<int32>(grpc::codes::NotFound);
    req.FailMessage = "no such thing: ünïcode\n100%";
    auto [res, err] = e.client->UnaryCall(bg(), req);
    ASSERT_TRUE(err);
    EXPECT_FALSE(res);
    auto [st, ok] = grpc::status::FromError(err);
    ASSERT_TRUE(ok);
    EXPECT_EQ(st->Code(), grpc::codes::NotFound);
    EXPECT_EQ(st->Message(), "no such thing: ünïcode\n100%");
    EXPECT_EQ(err.Error(), "rpc error: code = NotFound desc = no such thing: ünïcode\n100%");
}

TEST(GoGrpc, ServerStreaming) {
    env e;
    pb::SimpleRequest req;
    req.ResponseCount = 5;
    auto [stream, err] = e.client->StreamingOutputCall(bg(), req);
    ASSERT_FALSE(err) << err;
    for (int i = 0; i < 5; ++i) {
        auto [r, rerr] = stream->Recv();
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_EQ(r->Value, i);
    }
    auto [r, rerr] = stream->Recv();
    EXPECT_EQ(rerr, io::EOF_);
    // And stays at its end.
    EXPECT_EQ(stream->Recv().second, io::EOF_);
}

TEST(GoGrpc, ServerStreamingEndsWithAnError) {
    env e;
    pb::SimpleRequest req;
    req.ResponseCount = 2;
    req.FailCode = static_cast<int32>(grpc::codes::DataLoss);
    req.FailMessage = "lost";
    auto [stream, err] = e.client->StreamingOutputCall(bg(), req);
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(stream->Recv().second);
    EXPECT_FALSE(stream->Recv().second);
    auto rerr = stream->Recv().second;
    EXPECT_EQ(grpc::status::Code(rerr), grpc::codes::DataLoss);
    EXPECT_EQ(grpc::status::Convert(rerr)->Message(), "lost");
}

TEST(GoGrpc, ClientStreaming) {
    env e;
    auto [stream, err] = e.client->StreamingInputCall(bg());
    ASSERT_FALSE(err) << err;
    for (int v : {1, 2, 3, 4}) {
        pb::StreamingRequest r;
        r.Value = v;
        ASSERT_FALSE(stream->Send(r));
    }
    auto [res, rerr] = stream->CloseAndRecv();
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(res->Value, 10);
}

TEST(GoGrpc, BidiStreamingIsFullDuplex) {
    env e;
    auto [stream, err] = e.client->FullDuplexCall(bg());
    ASSERT_FALSE(err) << err;
    // Each response arrives before the next request is sent.
    for (int v = 1; v <= 3; ++v) {
        pb::StreamingRequest r;
        r.Value = v;
        ASSERT_FALSE(stream->Send(r));
        auto [res, rerr] = stream->Recv();
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_EQ(res->Value, v * 2);
    }
    auto [h, herr] = stream->Header();
    ASSERT_FALSE(herr);
    ASSERT_EQ(h.Get("x-bidi").size(), 1u);
    EXPECT_EQ(h.Get("x-bidi")[0], "yes");
    stream->CloseSend();
    EXPECT_EQ(stream->Recv().second, io::EOF_);
}

TEST(GoGrpc, BidiStreamingError) {
    env e;
    auto [stream, err] = e.client->FullDuplexCall(bg());
    ASSERT_FALSE(err) << err;
    pb::StreamingRequest r;
    r.Value = -1;
    ASSERT_FALSE(stream->Send(r));
    auto rerr = stream->Recv().second;
    EXPECT_EQ(grpc::status::Code(rerr), grpc::codes::InvalidArgument);
    // Sending after the call ended: io::EOF_, as in Go.
    EXPECT_EQ(stream->Send(r), io::EOF_);
}

TEST(GoGrpc, DeadlineExceeded) {
    env e;
    pb::SimpleRequest req;
    req.SleepMs = 5000;
    auto [ctx, cancel] = context::WithTimeout(bg(), 100 * time::Millisecond);
    auto start = time::Now();
    auto [res, err] = e.client->UnaryCall(ctx, req);
    cancel();
    EXPECT_EQ(grpc::status::Code(err), grpc::codes::DeadlineExceeded) << err;
    EXPECT_LT(time::Since(start), 3 * time::Second);
    EXPECT_TRUE(e.impl->sawDeadline);
}

TEST(GoGrpc, AnExpiredDeadlineFailsAtOnce) {
    env e;
    auto [ctx, cancel] = context::WithTimeout(bg(), time::Duration{0});
    auto [res, err] = e.client->UnaryCall(ctx, pb::SimpleRequest());
    cancel();
    EXPECT_EQ(grpc::status::Code(err), grpc::codes::DeadlineExceeded) << err;
}

TEST(GoGrpc, CancelingAStreamReachesTheServer) {
    env e;
    pb::SimpleRequest req;
    req.ResponseCount = 1000;
    req.SleepMs = 20;
    auto [ctx, cancel] = context::WithCancel(bg());
    auto [stream, err] = e.client->StreamingOutputCall(ctx, req);
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(stream->Recv().second);
    cancel();
    auto rerr = stream->Recv().second;
    EXPECT_EQ(grpc::status::Code(rerr), grpc::codes::Canceled) << rerr;
    for (int i = 0; i < 200 && !e.impl->sawCancel; ++i) time::Sleep(10 * time::Millisecond);
    EXPECT_TRUE(e.impl->sawCancel);
}

TEST(GoGrpc, UnknownServiceAndMethod) {
    env e;
    pb::SimpleRequest req;
    pb::SimpleResponse res;
    auto err = e.cc->Invoke(bg(), "/gopp.testsvc.TestService/Nope", req, res);
    EXPECT_EQ(grpc::status::Code(err), grpc::codes::Unimplemented);
    EXPECT_EQ(grpc::status::Convert(err)->Message(), "unknown method Nope for service gopp.testsvc.TestService");
    err = e.cc->Invoke(bg(), "/nope.Service/Call", req, res);
    EXPECT_EQ(grpc::status::Code(err), grpc::codes::Unimplemented);
    EXPECT_EQ(grpc::status::Convert(err)->Message(), "unknown service nope.Service");
}

TEST(GoGrpc, MessageSizeLimits) {
    {
        env e({}, {grpc::MaxRecvMsgSize(100)});
        pb::SimpleRequest req;
        req.Payload = slice<byte>::make(200);
        auto [res, err] = e.client->UnaryCall(bg(), req);
        EXPECT_EQ(grpc::status::Code(err), grpc::codes::ResourceExhausted) << err;
    }
    {
        env e(false, {}, {grpc::WithDefaultCallOptions_MaxCallRecvMsgSize(100)});
        pb::SimpleRequest req;
        req.ResponseCount = 200;
        auto [res, err] = e.client->UnaryCall(bg(), req);
        EXPECT_EQ(grpc::status::Code(err), grpc::codes::ResourceExhausted) << err;
    }
}

TEST(GoGrpc, TLS) {
    env e(true);
    pb::SimpleRequest req;
    req.Name = "tls";
    req.ResponseCount = 100000;
    auto [res, err] = e.client->UnaryCall(bg(), req);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(res->Greeting, "hello tls");
    EXPECT_EQ(res->Payload.size(), 100000u);
}

TEST(GoGrpc, UnaryInterceptor) {
    grpc::UnaryServerInterceptor in = [](ptr<context::Context> ctx, const proto::Message& req, const grpc::UnaryServerInfo& info,
                                         const grpc::UnaryHandler& handler) -> std::pair<ptr<proto::Message>, gopp::error> {
        auto& r = dynamic_cast<const pb::SimpleRequest&>(req);
        if (r.Name == "blocked") return {nullptr, grpc::status::Errorf(grpc::codes::PermissionDenied, "{} is blocked", info.FullMethod.view())};
        return handler(ctx, req);
    };
    env e(false, {grpc::UnaryInterceptor(in)});
    pb::SimpleRequest req;
    req.Name = "ok";
    EXPECT_FALSE(e.client->UnaryCall(bg(), req).second);
    req.Name = "blocked";
    auto err = e.client->UnaryCall(bg(), req).second;
    EXPECT_EQ(grpc::status::Code(err), grpc::codes::PermissionDenied);
    EXPECT_EQ(grpc::status::Convert(err)->Message(), "/gopp.testsvc.TestService/UnaryCall is blocked");
}

namespace {

class tokenCreds final : public grpc::credentials::PerRPCCredentials {
public:
    explicit tokenCreds(bool secure) : secure_(secure) {}
    std::pair<std::map<string, string>, gopp::error> GetRequestMetadata(ptr<context::Context>, std::span<const string> uri) override {
        return {{{string("authorization"), string("Bearer " + uri[0].str())}}, nullptr};
    }
    bool RequireTransportSecurity() const override { return secure_; }

private:
    bool secure_;
};

}  // namespace

TEST(GoGrpc, PerRPCCredentials) {
    {
        env e(true, {}, {grpc::WithPerRPCCredentials(make_ptr<tokenCreds>(true))});
        auto [res, err] = e.client->UnaryCall(bg(), pb::SimpleRequest());
        ASSERT_FALSE(err) << err;
        EXPECT_TRUE(res->Echo.view().starts_with("Bearer https://127.0.0.1:"));
        EXPECT_TRUE(res->Echo.view().ends_with("/gopp.testsvc.TestService"));
    }
    {
        // Credentials that need TLS aren't sent without it.
        env e;
        grpc::CallOption opt[] = {grpc::PerRPCCredentials(make_ptr<tokenCreds>(true))};
        auto err = e.client->UnaryCall(bg(), pb::SimpleRequest(), opt).second;
        EXPECT_EQ(grpc::status::Code(err), grpc::codes::Unauthenticated);
    }
}

TEST(GoGrpc, NewClientNeedsTransportCredentials) {
    auto [cc, err] = grpc::NewClient("localhost:1", {});
    EXPECT_TRUE(err);
    auto [cc2, err2] = grpc::NewClient("dns:///localhost:1", {grpc::WithTransportCredentials(grpc::insecure::NewCredentials())});
    ASSERT_FALSE(err2) << err2;
    EXPECT_EQ(cc2->Target(), "dns:///localhost:1");
}

TEST(GoGrpc, UnavailableServer) {
    // A port nothing listens on.
    auto [ln, lerr] = net::Listen("tcp", "127.0.0.1:0");
    ASSERT_FALSE(lerr);
    string addr = ln->Addr()->String();
    ln->Close();
    auto [cc, err] = grpc::NewClient(addr.view(), {grpc::WithTransportCredentials(grpc::insecure::NewCredentials())});
    ASSERT_FALSE(err);
    auto res = pb::NewTestServiceClient(cc)->UnaryCall(bg(), pb::SimpleRequest());
    EXPECT_EQ(grpc::status::Code(res.second), grpc::codes::Unavailable) << res.second;
}

TEST(GoGrpc, ARequestThatIsNotGrpc) {
    env e;
    // An HTTP/2 request without gRPC's content type.
    auto t = make_ptr<http::Transport>();
    http::Protocols p;
    p.SetUnencryptedHTTP2(true);
    t->Protocols = p;
    auto [req, err] = http::NewRequestWithContext(bg(), "POST", "http://" + e.cc->Target().str() + "/gopp.testsvc.TestService/UnaryCall", nullptr);
    ASSERT_FALSE(err);
    req->Header.Set("Content-Type", string::fromStatic("text/plain"));
    auto [resp, rerr] = t->RoundTrip(*req);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(resp->StatusCode, 415);
    resp->Body->Close();
    t->CloseIdleConnections();
}

TEST(GoGrpc, TimeoutEncoding) {
    // Covered through the headers a call sends; the server reads them back.
    env e;
    pb::SimpleRequest req;
    auto [ctx, cancel] = context::WithTimeout(bg(), time::Hour);
    auto [res, err] = e.client->UnaryCall(ctx, req);
    cancel();
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(e.impl->sawDeadline);
}

// Against grpc-go v1.83.2, both ways, when GOPP_GRPC_INTEROP names the Go
// program of x/grpc/testdata/interop: "server" prints the address it serves
// on until its stdin closes; "client <addr>" checks a server as these tests
// do and prints OK. Jolt doesn't build it, as it needs Go and grpc-go.
TEST(GoGrpc, InteropWithGrpcGo) {
    string prog = os::Getenv("GOPP_GRPC_INTEROP");
    if (prog.empty()) GTEST_SKIP() << "GOPP_GRPC_INTEROP isn't set";

    // grpc-go's client, go++'s server.
    {
        env e;
        auto [out, err] = os::exec::Command(prog.view(), string::fromStatic("client"), e.cc->Target())->CombinedOutput();
        EXPECT_FALSE(err) << err << ": " << std::string_view(reinterpret_cast<const char*>(out.data()), out.size());
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(out.data()), out.size()), "OK\n");
    }

    // go++'s client, grpc-go's server.
    auto cmd = os::exec::Command(prog.view(), string::fromStatic("server"));
    auto [stdinW, ierr] = cmd->StdinPipe();
    ASSERT_FALSE(ierr);
    auto [stdoutR, oerr] = cmd->StdoutPipe();
    ASSERT_FALSE(oerr);
    ASSERT_FALSE(cmd->Start());
    auto [line, lerr] = make_ptr<bufio::Reader>(stdoutR)->ReadString('\n');
    ASSERT_FALSE(lerr) << lerr;
    string addr = strings::TrimSpace(line);

    auto [cc, cerr] = grpc::NewClient(addr.view(), {grpc::WithTransportCredentials(grpc::insecure::NewCredentials())});
    ASSERT_FALSE(cerr);
    auto client = pb::NewTestServiceClient(cc);

    auto ctx = grpc::metadata::NewOutgoingContext(bg(), grpc::metadata::Pairs({"x-echo", "e1", "x-echo-bin", std::string_view("\x01\x00", 2)}));
    grpc::metadata::MD header, trailer;
    grpc::CallOption opts[] = {grpc::Header(&header), grpc::Trailer(&trailer)};
    pb::SimpleRequest req;
    req.Name = "go++";
    req.ResponseCount = 70000;
    auto [res, err] = client->UnaryCall(ctx, req, opts);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(res->Greeting, "hello go++");
    EXPECT_EQ(res->Echo, std::string("e1\x01\x00", 4));
    EXPECT_EQ(res->Method, "/gopp.testsvc.TestService/UnaryCall");
    EXPECT_EQ(res->Payload.size(), 70000u);
    ASSERT_EQ(header.Get("x-header").size(), 1u);
    EXPECT_EQ(header.Get("x-header")[0], "h1");
    ASSERT_EQ(trailer.Get("x-trailer-bin").size(), 1u);
    EXPECT_EQ(trailer.Get("x-trailer-bin")[0], std::string("\x00\xff", 2));

    pb::SimpleRequest fail;
    fail.FailCode = static_cast<int32>(grpc::codes::NotFound);
    fail.FailMessage = "no such thing: ünïcode\n100%";
    auto ferr = client->UnaryCall(bg(), fail).second;
    EXPECT_EQ(grpc::status::Code(ferr), grpc::codes::NotFound);
    EXPECT_EQ(grpc::status::Convert(ferr)->Message(), "no such thing: ünïcode\n100%");

    {
        pb::SimpleRequest slow;
        slow.SleepMs = 5000;
        auto [dctx, cancel] = context::WithTimeout(bg(), 100 * time::Millisecond);
        auto derr = client->UnaryCall(dctx, slow).second;
        cancel();
        EXPECT_EQ(grpc::status::Code(derr), grpc::codes::DeadlineExceeded) << derr;
    }

    pb::SimpleResponse none;
    EXPECT_EQ(grpc::status::Code(cc->Invoke(bg(), "/gopp.testsvc.TestService/Nope", req, none)), grpc::codes::Unimplemented);

    {
        pb::SimpleRequest sreq;
        sreq.ResponseCount = 3;
        sreq.FailCode = static_cast<int32>(grpc::codes::DataLoss);
        auto [ss, serr] = client->StreamingOutputCall(bg(), sreq);
        ASSERT_FALSE(serr);
        for (int i = 0; i < 3; ++i) {
            auto [m, rerr] = ss->Recv();
            ASSERT_FALSE(rerr) << rerr;
            EXPECT_EQ(m->Value, i);
        }
        EXPECT_EQ(grpc::status::Code(ss->Recv().second), grpc::codes::DataLoss);
    }
    {
        auto [cs, serr] = client->StreamingInputCall(bg());
        ASSERT_FALSE(serr);
        for (int v : {1, 2, 3, 4}) {
            pb::StreamingRequest r;
            r.Value = v;
            ASSERT_FALSE(cs->Send(r));
        }
        auto [sum, rerr] = cs->CloseAndRecv();
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_EQ(sum->Value, 10);
    }
    {
        auto [bs, serr] = client->FullDuplexCall(bg());
        ASSERT_FALSE(serr);
        for (int v = 1; v <= 3; ++v) {
            pb::StreamingRequest r;
            r.Value = v;
            ASSERT_FALSE(bs->Send(r));
            auto [m, rerr] = bs->Recv();
            ASSERT_FALSE(rerr) << rerr;
            EXPECT_EQ(m->Value, 2 * v);
        }
        auto [h, herr] = bs->Header();
        EXPECT_FALSE(herr);
        EXPECT_EQ(h.Get("x-bidi").size(), 1u);
        bs->CloseSend();
        EXPECT_EQ(bs->Recv().second, io::EOF_);
    }

    cc->Close();
    stdinW->Close();
    EXPECT_FALSE(cmd->Wait());
}
