// The net/smtp package, ported from Go 1.27.3's net/smtp: smtp.go and
// auth.go. Left out: the deprecation of the package's API, which Go only
// documents.
#include <gopp/crypto/hmac.hpp>
#include <gopp/crypto/md5.hpp>
#include <gopp/encoding/base64.hpp>
#include <gopp/encoding/hex.hpp>
#include <gopp/net/smtp.hpp>
#include <gopp/strings.hpp>

#include <format>

namespace gopp::smtp {

namespace {

// A net::Conn as an io::ReadWriteCloser, for textproto::Conn.
struct netConn final : io::ReadWriteCloser {
    explicit netConn(ptr<net::Conn> c) : c_(std::move(c)) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return c_->Read(p); }
    std::pair<isize, error> Write(std::span<const byte> p) override { return c_->Write(p); }
    error Close() override { return c_->Close(); }
    ptr<net::Conn> c_;
};

ptr<textproto::Conn> newText(const ptr<net::Conn>& conn) { return textproto::NewConn(make_ptr<netConn>(conn)); }

// validateLine checks that a line has no CR or LF, which would let it end
// the command early (an injection).
error validateLine(std::string_view line) {
    if (line.find_first_of("\r\n") != std::string_view::npos) return errors::New("smtp: A line must not contain CR or LF");
    return nullptr;
}

bool isLocalhost(std::string_view name) { return name == "localhost" || name == "127.0.0.1" || name == "::1"; }

class plainAuth final : public Auth {
public:
    plainAuth(string identity, string username, string password, string host)
        : identity_(std::move(identity)), username_(std::move(username)), password_(std::move(password)), host_(std::move(host)) {}

    std::tuple<string, slice<byte>, error> Start(const ServerInfo& server) override {
        // Must have TLS, or else localhost server. Note: If any of the next
        // two conditions change, also change the password's checks.
        if (!server.TLS && !isLocalhost(server.Name)) return {string(), slice<byte>(), errors::New("unencrypted connection")};
        if (server.Name != host_) return {string(), slice<byte>(), errors::New("wrong host name")};
        std::string resp;
        resp.reserve(identity_.size() + username_.size() + password_.size() + 2);
        resp.append(identity_.view()).push_back('\0');
        resp.append(username_.view()).push_back('\0');
        resp.append(password_.view());
        auto b = toBytes(resp);
        // Don't leave the password in the temporary.
        std::fill(resp.begin(), resp.end(), '\0');
        return {string("PLAIN"), std::move(b), nullptr};
    }

    std::pair<slice<byte>, error> Next(std::span<const byte>, bool more) override {
        if (more) {
            // We've already sent everything.
            return {slice<byte>(), errors::New("unexpected server challenge")};
        }
        return {slice<byte>(), nullptr};
    }

private:
    string identity_, username_, password_, host_;
};

class cramMD5Auth final : public Auth {
public:
    cramMD5Auth(string username, string secret) : username_(std::move(username)), secret_(std::move(secret)) {}

    std::tuple<string, slice<byte>, error> Start(const ServerInfo&) override {
        return {string("CRAM-MD5"), slice<byte>(), nullptr};
    }

    std::pair<slice<byte>, error> Next(std::span<const byte> fromServer, bool more) override {
        if (more) {
            auto d = hmac::New([] { return md5::New(); }, as_bytes(secret_.view()));
            d->Write(fromServer);
            auto s = d->Sum(slice<byte>());
            return {toBytes(std::format("{} {}", username_.view(), hex::EncodeToString(s).view())), nullptr};
        }
        return {slice<byte>(), nullptr};
    }

private:
    string username_, secret_;
};

// The WriteCloser of Data: closing it ends the dot-encoded message and
// reads the server's response.
class dataCloser final : public io::WriteCloser {
public:
    dataCloser(ptr<textproto::Conn> text, ptr<io::WriteCloser> w) : text_(std::move(text)), w_(std::move(w)) {}
    std::pair<isize, error> Write(std::span<const byte> p) override { return w_->Write(p); }
    error Close() override {
        w_->Close();
        auto [code, msg, err] = text_->ReadResponse(250);
        return err;
    }

private:
    ptr<textproto::Conn> text_;
    ptr<io::WriteCloser> w_;
};

}  // namespace

ptr<Auth> PlainAuth(string identity, string username, string password, string host) {
    return make_ptr<plainAuth>(std::move(identity), std::move(username), std::move(password), std::move(host));
}

ptr<Auth> CRAMMD5Auth(string username, string secret) { return make_ptr<cramMD5Auth>(std::move(username), std::move(secret)); }

Client::Client(ptr<textproto::Conn> text, ptr<net::Conn> conn, string host)
    : Text(std::move(text)), conn_(std::move(conn)), serverName_(std::move(host)) {
    tls_ = dynamic_cast<tls::Conn*>(conn_.get()) != nullptr;
}

Client::~Client() = default;

std::pair<ptr<Client>, error> Dial(std::string_view addr) {
    auto [conn, err] = net::Dial("tcp", addr);
    if (err) return {nullptr, err};
    auto [host, port, herr] = net::SplitHostPort(addr);
    return NewClient(std::move(conn), host);
}

std::pair<ptr<Client>, error> NewClient(ptr<net::Conn> conn, string host) {
    auto text = newText(conn);
    auto [code, msg, err] = text->ReadResponse(220);
    if (err) {
        text->Close();
        return {nullptr, err};
    }
    return {make_ptr<Client>(std::move(text), std::move(conn), std::move(host)), nullptr};
}

error Client::Close() { return Text->Close(); }

// hello runs a hello exchange if needed.
error Client::hello() {
    if (!didHello_) {
        didHello_ = true;
        if (auto err = ehlo()) helloError_ = helo();
    }
    return helloError_;
}

error Client::Hello(std::string_view localName) {
    if (auto err = validateLine(localName)) return err;
    if (didHello_) return errors::New("smtp: Hello called after other methods");
    localName_ = string(localName);
    return hello();
}

std::tuple<int, string, error> Client::cmd(int expectCode, std::string_view line) {
    auto [id, err] = Text->Cmd("{}", line);
    if (err) return {0, string(), err};
    Text->StartResponse(id);
    auto res = Text->ReadResponse(expectCode);
    Text->EndResponse(id);
    return res;
}

// helo sends the HELO greeting, for servers that don't support EHLO.
error Client::helo() {
    ext_.clear();
    hasExt_ = false;
    auto [code, msg, err] = cmd(250, std::format("HELO {}", localName_.view()));
    return err;
}

// ehlo sends the EHLO (extended hello) greeting and records the server's
// extensions.
error Client::ehlo() {
    auto [code, msg, err] = cmd(250, std::format("EHLO {}", localName_.view()));
    if (err) return err;
    std::map<string, string, std::less<>> ext;
    auto extList = strings::Split(msg, "\n");
    if (extList.size() > 1) {
        for (size_t i = 1; i < extList.size(); i++) {
            auto [k, v, found] = strings::Cut(extList[i], " ");
            ext[k] = v;
        }
    }
    if (auto it = ext.find("AUTH"); it != ext.end()) {
        auth_.clear();
        for (auto& m : strings::Split(it->second, " ")) auth_.push_back(m);
    }
    ext_ = std::move(ext);
    hasExt_ = true;
    return err;
}

error Client::StartTLS(const tls::Config& config) {
    if (auto err = hello()) return err;
    if (auto [code, msg, err] = cmd(220, "STARTTLS"); err) return err;
    conn_ = tls::Client(conn_, config);
    Text = newText(conn_);
    tls_ = true;
    return ehlo();
}

std::pair<tls::ConnectionState, bool> Client::TLSConnectionState() const {
    auto* tc = dynamic_cast<tls::Conn*>(conn_.get());
    if (!tc) return {tls::ConnectionState{}, false};
    return {tc->ConnectionState(), true};
}

error Client::Verify(std::string_view addr) {
    if (auto err = validateLine(addr)) return err;
    if (auto err = hello()) return err;
    auto [code, msg, err] = cmd(250, std::format("VRFY {}", addr));
    return err;
}

error Client::Auth(const ptr<smtp::Auth>& a) {
    if (auto err = hello()) return err;
    const auto& encoding = base64::StdEncoding;
    auto [mech, resp, err] = a->Start(ServerInfo{serverName_, tls_, auth_});
    if (err) {
        Quit();
        return err;
    }
    auto resp64 = encoding.EncodeToString(resp);
    auto [code, msg64, cerr] = cmd(0, strings::TrimSpace(string(std::format("AUTH {} {}", mech.view(), resp64.view()))).view());
    err = cerr;
    while (!err) {
        slice<byte> msg;
        switch (code) {
        case 334: {
            auto [m, derr] = encoding.DecodeString(msg64.view());
            msg = std::move(m);
            err = derr;
            break;
        }
        case 235:
            // The last message isn't base64 because it isn't a challenge.
            msg = toBytes(msg64.view());
            break;
        default:
            err = make_ptr<textproto::Error>(code, msg64);
        }
        if (!err) std::tie(resp, err) = a->Next(msg, code == 334);
        if (err) {
            // Abort the AUTH.
            cmd(501, "*");
            Quit();
            break;
        }
        if (resp.isNil()) break;
        resp64 = encoding.EncodeToString(resp);
        std::tie(code, msg64, err) = cmd(0, resp64.view());
    }
    return err;
}

error Client::Mail(std::string_view from) {
    if (auto err = validateLine(from)) return err;
    if (auto err = hello()) return err;
    std::string line = std::format("MAIL FROM:<{}>", from);
    if (hasExt_) {
        if (ext_.contains("8BITMIME")) line += " BODY=8BITMIME";
        if (ext_.contains("SMTPUTF8")) line += " SMTPUTF8";
    }
    auto [code, msg, err] = cmd(250, line);
    return err;
}

error Client::Rcpt(std::string_view to) {
    if (auto err = validateLine(to)) return err;
    auto [code, msg, err] = cmd(25, std::format("RCPT TO:<{}>", to));
    return err;
}

std::pair<ptr<io::WriteCloser>, error> Client::Data() {
    auto [code, msg, err] = cmd(354, "DATA");
    if (err) return {nullptr, err};
    return {make_ptr<dataCloser>(Text, Text->DotWriter()), nullptr};
}

std::pair<bool, string> Client::Extension(std::string_view ext) {
    if (auto err = hello()) return {false, string()};
    if (!hasExt_) return {false, string()};
    auto it = ext_.find(strings::ToUpper(string(ext)).view());
    if (it == ext_.end()) return {false, string()};
    return {true, it->second};
}

error Client::Reset() {
    if (auto err = hello()) return err;
    auto [code, msg, err] = cmd(250, "RSET");
    return err;
}

error Client::Noop() {
    if (auto err = hello()) return err;
    auto [code, msg, err] = cmd(250, "NOOP");
    return err;
}

error Client::Quit() {
    if (auto err = hello()) return err;
    if (auto [code, msg, err] = cmd(221, "QUIT"); err) return err;
    return Text->Close();
}

error SendMail(std::string_view addr, const ptr<smtp::Auth>& a, std::string_view from, const std::vector<string>& to,
               std::span<const byte> msg) {
    if (auto err = validateLine(from)) return err;
    for (auto& recp : to) {
        if (auto err = validateLine(recp.view())) return err;
    }
    auto [c, err] = Dial(addr);
    if (err) return err;
    struct closer {
        ptr<Client>& c;
        ~closer() { c->Close(); }
    } deferClose{c};
    if ((err = c->hello())) return err;
    if (auto [ok, param] = c->Extension("STARTTLS"); ok) {
        tls::Config config;
        config.ServerName = c->serverName_;
        if ((err = c->StartTLS(config))) return err;
    }
    if (a && c->hasExt_) {
        if (!c->ext_.contains("AUTH")) return errors::New("smtp: server doesn't support AUTH");
        if ((err = c->Auth(a))) return err;
    }
    if ((err = c->Mail(from))) return err;
    for (auto& addr : to) {
        if ((err = c->Rcpt(addr.view()))) return err;
    }
    auto [w, derr] = c->Data();
    if (derr) return derr;
    if (auto [n, werr] = w->Write(msg); werr) return werr;
    if ((err = w->Close())) return err;
    return c->Quit();
}

}  // namespace gopp::smtp
