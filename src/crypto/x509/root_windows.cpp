// crypto/x509: the system roots on Windows. Go verifies with the Windows
// chain engine (root_windows.go); go++ verifies with its own chain builder
// and so reads the certificates of the ROOT store into the pool. As in Go,
// SSL_CERT_FILE or SSL_CERT_DIR replace the store with files.
#if defined(_WIN32)

#include <gopp/os.hpp>

#include "crypto/x509/internal.hpp"

#include <windows.h>
#include <wincrypt.h>

namespace gopp::x509 {

std::pair<ptr<CertPool>, error> loadSystemRoots() {
    if (!os::Getenv("SSL_CERT_FILE").empty() || !os::Getenv("SSL_CERT_DIR").empty())
        return loadOnDiskRoots({}, {});
    HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
    if (!store) return {nullptr, errors::New("x509: cannot open the Windows ROOT certificate store")};
    auto pool = NewCertPool();
    PCCERT_CONTEXT ctx = nullptr;
    while ((ctx = CertEnumCertificatesInStore(store, ctx)) != nullptr) {
        if (!(ctx->dwCertEncodingType & X509_ASN_ENCODING)) continue;
        auto [cert, err] = ParseCertificate(std::span<const byte>(ctx->pbCertEncoded, ctx->cbCertEncoded));
        if (!err) pool->AddCert(cert);
    }
    CertCloseStore(store, 0);
    pool->systemPool_ = true;
    return {pool, nullptr};
}

}  // namespace gopp::x509

#endif
