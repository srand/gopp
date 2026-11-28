// After google.golang.org/grpc/credentials/tls.go and
// credentials/insecure/insecure.go (v1.83.2).
#include <gopp/grpc/credentials.hpp>

namespace gopp::grpc {

namespace {

class tlsCreds final : public credentials::TransportCredentials {
public:
    explicit tlsCreds(tls::Config c) : c_(std::move(c)) {}
    std::optional<tls::Config> TLSConfig() const override { return c_; }

private:
    tls::Config c_;
};

class insecureCreds final : public credentials::TransportCredentials {
public:
    std::optional<tls::Config> TLSConfig() const override { return std::nullopt; }
};

}  // namespace

ptr<credentials::TransportCredentials> credentials::NewTLS(tls::Config c) { return make_ptr<tlsCreds>(std::move(c)); }

ptr<credentials::TransportCredentials> insecure::NewCredentials() { return make_ptr<insecureCreds>(); }

}  // namespace gopp::grpc
