// crypto/x509: the system roots on Linux and macOS, after Go 1.27.3's
// root_linux.go and root_bsd.go.
#if !defined(_WIN32)

#include "crypto/x509/internal.hpp"

namespace gopp::x509 {

namespace {

#if defined(__APPLE__)
// Go verifies with the macOS platform verifier and has no files there;
// go++ reads the bundle macOS ships for OpenSSL (and LibreSSL).
constexpr std::string_view certFiles[] = {
    "/etc/ssl/cert.pem",
    "/usr/local/etc/openssl/cert.pem",
    "/opt/homebrew/etc/openssl@3/cert.pem",
};
constexpr std::string_view certDirectories[] = {"/etc/ssl/certs"};
#else
// The possible certificate files; the first found is read.
constexpr std::string_view certFiles[] = {
    "/etc/ssl/certs/ca-certificates.crt",                 // Debian/Ubuntu/Gentoo etc.
    "/etc/pki/tls/certs/ca-bundle.crt",                   // Fedora/RHEL 6
    "/etc/ssl/ca-bundle.pem",                             // OpenSUSE
    "/etc/pki/tls/cacert.pem",                            // OpenELEC
    "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",  // CentOS/RHEL 7
    "/etc/ssl/cert.pem",                                  // Alpine Linux
};
// The possible directories of certificate files; all are read.
constexpr std::string_view certDirectories[] = {
    "/etc/ssl/certs",      // SLES10/SLES11
    "/etc/pki/tls/certs",  // Fedora/RHEL
};
#endif

}  // namespace

std::pair<ptr<CertPool>, error> loadSystemRoots() { return loadOnDiskRoots(certFiles, certDirectories); }

}  // namespace gopp::x509

#endif
