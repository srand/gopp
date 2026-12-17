// crypto/x509: name constraints. Go 1.27.3 checks them itself
// (constraints.go); go++ hands them to OpenSSL's NAME_CONSTRAINTS_check,
// for the certificates Go checks: those below a constraining CA that have a
// SAN extension.
#include "crypto/x509/internal.hpp"

#include <openssl/err.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <memory>

namespace gopp::x509 {

namespace {

struct x509Deleter {
    void operator()(X509* x) const { X509_free(x); }
};
struct ncDeleter {
    void operator()(NAME_CONSTRAINTS* n) const { NAME_CONSTRAINTS_free(n); }
};
using X509Ptr = std::unique_ptr<X509, x509Deleter>;
using NCPtr = std::unique_ptr<NAME_CONSTRAINTS, ncDeleter>;

X509Ptr toX509(const Certificate& c) {
    const unsigned char* p = c.Raw.data();
    return X509Ptr(d2i_X509(nullptr, &p, long(c.Raw.len())));
}

}  // namespace

error checkChainConstraints(const std::vector<ptr<Certificate>>& chain) {
    for (size_t i = 1; i < chain.size(); i++) {
        if (!chain[i]->hasNameConstraints()) continue;
        auto ca = toX509(*chain[i]);
        if (!ca) {
            ERR_clear_error();
            return errors::New("x509: cannot parse the name constraints of a CA certificate");
        }
        NCPtr nc(static_cast<NAME_CONSTRAINTS*>(X509_get_ext_d2i(ca.get(), NID_name_constraints, nullptr, nullptr)));
        if (!nc) {
            ERR_clear_error();
            return errors::New("x509: cannot parse the name constraints of a CA certificate");
        }
        for (size_t j = 0; j < i; j++) {
            if (!chain[j]->hasSANExtension()) continue;
            auto x = toX509(*chain[j]);
            if (!x) {
                ERR_clear_error();
                return errors::New("x509: cannot parse a certificate to check name constraints");
            }
            // NAME_CONSTRAINTS_check reads the names OpenSSL caches from
            // the extensions, which a certificate fresh from d2i_X509
            // doesn't have yet.
            X509_check_purpose(x.get(), -1, 0);
            int rc = NAME_CONSTRAINTS_check(x.get(), nc.get());
            ERR_clear_error();
            if (rc != X509_V_OK)
                return errors::New(string("x509: a name of the certificate is not permitted by the name constraints: ") +
                                   X509_verify_cert_error_string(rc));
        }
    }
    return nullptr;
}

}  // namespace gopp::x509
