// x/grpc's credentials, after google.golang.org/grpc/credentials and
// credentials/insecure (v1.83.2): how a connection is secured, and what a
// call sends to authenticate.
//
//     auto creds = credentials::NewTLS(tlsConfig);          // HTTP/2 over TLS
//     auto plain = insecure::NewCredentials();              // HTTP/2 without TLS (h2c)
//
// Go's TransportCredentials does the TLS handshake itself; go++'s says how,
// and net/http's HTTP/2 does it. Left out: ClientHandshake, ServerHandshake,
// Info, Clone and OverrideServerName, and ALTS.
#pragma once

#include <gopp/context.hpp>
#include <gopp/crypto/tls.hpp>
#include <gopp/errors.hpp>
#include <gopp/ptr.hpp>
#include <gopp/string.hpp>

#include <map>
#include <optional>
#include <span>
#include <utility>

namespace gopp::grpc::credentials {

// credentials.TransportCredentials
class TransportCredentials : public virtual object {
public:
    // The TLS configuration, or nothing for an unencrypted connection.
    virtual std::optional<tls::Config> TLSConfig() const = 0;
};

// credentials.NewTLS
ptr<TransportCredentials> NewTLS(tls::Config c);

// credentials.PerRPCCredentials: metadata to attach to every call, such as
// an authorization token.
class PerRPCCredentials : public virtual object {
public:
    virtual std::pair<std::map<string, string>, gopp::error> GetRequestMetadata(ptr<context::Context> ctx, std::span<const string> uri) = 0;
    // Whether these credentials may only travel over TLS.
    virtual bool RequireTransportSecurity() const = 0;
};

}  // namespace gopp::grpc::credentials

namespace gopp::grpc::insecure {

// insecure.NewCredentials: no TLS. Calls on such a connection fail if they
// have PerRPCCredentials that require transport security.
ptr<credentials::TransportCredentials> NewCredentials();

}  // namespace gopp::grpc::insecure
