// crypto/x509: CertPool, after Go 1.27.3's cert_pool.go.
#include <gopp/crypto/sha256.hpp>
#include <gopp/encoding/pem.hpp>

#include "crypto/x509/internal.hpp"

namespace gopp::x509 {

string sum224(std::span<const byte> b) {
    auto h = sha256::Sum224(b);
    return string(asStringView(std::span<const byte>(h)));
}

ptr<CertPool> NewCertPool() { return make_ptr<CertPool>(); }

bool CertPool::contains(const Certificate& cert) const { return haveSum_.contains(sum224(cert.Raw)); }

void CertPool::AddCert(ptr<Certificate> cert) {
    if (!cert) panic("adding nil Certificate to CertPool");
    string sum = sum224(cert->Raw);
    if (haveSum_.contains(sum)) return;
    haveSum_.insert(sum);
    byName_[stringOf(cert->RawSubject)].push_back(certs_.size());
    certs_.push_back(std::move(cert));
}

bool CertPool::AppendCertsFromPEM(std::span<const byte> pemCerts) {
    bool ok = false;
    slice<byte> rest = bytesOf(pemCerts);
    while (!rest.empty()) {
        auto [block, r] = pem::Decode(rest);
        rest = r;
        if (!block) break;
        if (block->Type != "CERTIFICATE" || !block->Headers.empty()) continue;
        auto [cert, err] = ParseCertificate(block->Bytes);
        if (err) continue;
        AddCert(cert);
        ok = true;
    }
    return ok;
}

std::vector<slice<byte>> CertPool::Subjects() const {
    std::vector<slice<byte>> res;
    res.reserve(certs_.size());
    for (const auto& c : certs_) res.push_back(c->RawSubject);
    return res;
}

ptr<CertPool> CertPool::Clone() const {
    auto p = make_ptr<CertPool>();
    p->byName_ = byName_;
    p->certs_ = certs_;
    p->haveSum_ = haveSum_;
    p->systemPool_ = systemPool_;
    return p;
}

bool CertPool::Equal(const ptr<CertPool>& other) const {
    if (!other) return false;
    if (systemPool_ != other->systemPool_ || haveSum_.size() != other->haveSum_.size()) return false;
    for (const auto& h : haveSum_)
        if (!other->haveSum_.contains(h)) return false;
    return true;
}

std::vector<string> CertPool::Pems() const {
    std::vector<string> res;
    res.reserve(certs_.size());
    for (const auto& c : certs_) {
        pem::Block b;
        b.Type = "CERTIFICATE";
        b.Bytes = c->Raw;
        res.push_back(stringOf(pem::EncodeToMemory(b)));
    }
    return res;
}

std::vector<ptr<Certificate>> CertPool::findPotentialParents(const Certificate& cert) const {
    // Candidates whose subject is cert's issuer, those whose key IDs match
    // first, then those with one key ID missing, then the rest.
    std::vector<ptr<Certificate>> matchingKeyID, oneKeyID, mismatchKeyID;
    auto it = byName_.find(asStringView(cert.RawIssuer));
    if (it == byName_.end()) return {};
    for (size_t i : it->second) {
        const auto& candidate = certs_[i];
        bool kidMatch = std::ranges::equal(candidate->SubjectKeyId, cert.AuthorityKeyId);
        if (kidMatch) matchingKeyID.push_back(candidate);
        else if ((candidate->SubjectKeyId.empty() && !cert.AuthorityKeyId.empty()) ||
                 (!candidate->SubjectKeyId.empty() && cert.AuthorityKeyId.empty()))
            oneKeyID.push_back(candidate);
        else mismatchKeyID.push_back(candidate);
    }
    std::vector<ptr<Certificate>> found;
    found.reserve(matchingKeyID.size() + oneKeyID.size() + mismatchKeyID.size());
    for (auto* v : {&matchingKeyID, &oneKeyID, &mismatchKeyID})
        for (auto& c : *v) found.push_back(std::move(c));
    return found;
}

}  // namespace gopp::x509
