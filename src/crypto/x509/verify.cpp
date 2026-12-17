// crypto/x509: chain building and verification, after Go 1.27.3's verify.go.
#include <gopp/crypto/sha256.hpp>
#include <gopp/encoding/hex.hpp>
#include <gopp/net/netip.hpp>
#include <gopp/strings.hpp>

#include "crypto/x509/internal.hpp"

#include <algorithm>
#include <format>
#include <string>

namespace gopp::x509 {

string CertificateInvalidError::Error() const {
    switch (Reason) {
        case NotAuthorizedToSign: return "x509: certificate is not authorized to sign other certificates";
        case Expired: return "x509: certificate has expired or is not yet valid: " + Detail;
        case CANotAuthorizedForThisName:
            return "x509: a root or intermediate certificate is not authorized to sign for this name: " + Detail;
        case CANotAuthorizedForExtKeyUsage:
            return "x509: a root or intermediate certificate is not authorized for an extended key usage: " + Detail;
        case TooManyIntermediates: return "x509: too many intermediates for path length constraint";
        case IncompatibleUsage: return "x509: certificate specifies an incompatible key usage";
        case NameMismatch: return "x509: issuer name does not match subject from issuing certificate";
        case NameConstraintsWithoutSANs: return "x509: issuer has name constraints but leaf doesn't have a SAN extension";
        case UnconstrainedName:
            return "x509: issuer has name constraints but leaf contains unknown or unconstrained name: " + Detail;
        case NoValidChains: {
            string s = "x509: no valid chains built";
            if (!Detail.empty()) s = s + ": " + Detail;
            return s;
        }
        default: break;
    }
    return "x509: unknown error";
}

namespace {

std::string toLowerCaseASCII(std::string_view in) {
    std::string out(in);
    for (char& c : out)
        if ('A' <= c && c <= 'Z') c = char(c + ('a' - 'A'));
    return out;
}

std::vector<std::string> split(std::string_view s) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        size_t dot = s.find('.', start);
        if (dot == std::string_view::npos) {
            parts.emplace_back(s.substr(start));
            return parts;
        }
        parts.emplace_back(s.substr(start, dot - start));
        start = dot + 1;
    }
}

bool matchHostnames(std::string_view pattern, std::string_view host) {
    std::string p = toLowerCaseASCII(pattern);
    if (host.ends_with('.')) host.remove_suffix(1);
    std::string h = toLowerCaseASCII(host);
    if (p.empty() || h.empty()) return false;
    auto patternParts = split(p);
    auto hostParts = split(h);
    if (patternParts.size() != hostParts.size()) return false;
    for (size_t i = 0; i < patternParts.size(); i++) {
        if (i == 0 && patternParts[i] == "*") continue;
        if (patternParts[i] != hostParts[i]) return false;
    }
    return true;
}

bool matchExactly(std::string_view hostA, std::string_view hostB) {
    if (hostA.empty() || hostA == "." || hostB.empty() || hostB == ".") return false;
    return toLowerCaseASCII(hostA) == toLowerCaseASCII(hostB);
}

// validHostname: whether host is a valid host name to match or match
// against (RFC 6125 2.2), with some leniency for legacy values.
bool validHostname(std::string_view host, bool isPattern) {
    if (!isPattern && host.ends_with('.')) host.remove_suffix(1);
    if (host.empty()) return false;
    // Bare wildcards are not valid DNS names, nor allowed by RFC 6125.
    if (host == "*") return false;
    size_t i = 0, start = 0;
    for (;;) {
        size_t dot = host.find('.', start);
        std::string_view part = host.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
        if (part.empty()) return false;  // empty label
        if (!(isPattern && i == 0 && part == "*")) {
            // Only full left-most wildcards are allowed.
            for (size_t j = 0; j < part.size(); j++) {
                char c = part[j];
                if (('a' <= c && c <= 'z') || ('0' <= c && c <= '9') || ('A' <= c && c <= 'Z')) continue;
                if (c == '-' && j != 0) continue;
                // Not valid in host names, but common outside the WebPKI.
                if (c == '_') continue;
                return false;
            }
        }
        if (dot == std::string_view::npos) break;
        start = dot + 1;
        i++;
    }
    return true;
}

}  // namespace

bool validHostnamePattern(std::string_view host) { return validHostname(host, true); }
bool validHostnameInput(std::string_view host) { return validHostname(host, false); }

string HostnameError::Error() const {
    const auto& c = Certificate;
    constexpr size_t maxNamesIncluded = 100;
    if (!c->hasSANExtension() && matchHostnames(c->Subject.CommonName.view(), Host.view()))
        return "x509: certificate relies on legacy Common Name field, use SANs instead";
    std::string valid;
    if (auto ip = net::ParseIP(Host.view()); !ip.empty()) {
        // Validating an IP.
        if (c->IPAddresses.empty())
            return "x509: cannot validate certificate for " + Host + " because it doesn't contain any IP SANs";
        if (c->IPAddresses.size() >= maxNamesIncluded)
            return string(std::format("x509: certificate is valid for {} IP SANs, but none matched {}",
                                      c->IPAddresses.size(), Host.view()));
        for (const auto& san : c->IPAddresses) {
            if (!valid.empty()) valid += ", ";
            valid += san.String().view();
        }
    } else {
        if (c->DNSNames.size() >= maxNamesIncluded)
            return string(std::format("x509: certificate is valid for {} names, but none matched {}", c->DNSNames.size(),
                                      Host.view()));
        for (size_t i = 0; i < c->DNSNames.size(); i++) {
            if (i > 0) valid += ", ";
            valid += c->DNSNames[i].view();
        }
    }
    if (valid.empty()) return "x509: certificate is not valid for any names, but wanted to match " + Host;
    return string("x509: certificate is valid for " + valid + ", not " + std::string(Host.view()));
}

string UnknownAuthorityError::Error() const {
    std::string s = "x509: certificate signed by unknown authority";
    if (hintErr_) {
        string certName = hintCert_->Subject.CommonName;
        if (certName.empty()) {
            if (!hintCert_->Subject.Organization.empty()) certName = hintCert_->Subject.Organization[0];
            else certName = "serial:" + hintCert_->SerialNumber.String();
        }
        // %q of both.
        auto quote = [](std::string_view v) {
            std::string q = "\"";
            for (char c : v) {
                if (c == '"' || c == '\\') q += '\\';
                q += c;
            }
            return q + "\"";
        };
        s += std::format(" (possibly because of {} while trying to verify candidate authority certificate {})",
                         quote(hintErr_.Error().view()), quote(certName.view()));
    }
    return string(s);
}

string SystemRootsError::Error() const {
    string msg = "x509: failed to load system roots and no roots provided";
    if (Err) return msg + "; " + Err.Error();
    return msg;
}

namespace {

constexpr int leafCertificate = 0;
constexpr int intermediateCertificate = 1;
constexpr int rootCertificate = 2;

// isValid: the checks of c as a candidate to append to currentChain.
error isValid(const ptr<Certificate>& c, int certType, const std::vector<ptr<Certificate>>& currentChain,
              const VerifyOptions& opts) {
    if (!c->UnhandledCriticalExtensions.empty()) return make_ptr<UnhandledCriticalExtension>();
    if (!currentChain.empty()) {
        const auto& child = currentChain.back();
        if (!std::ranges::equal(child->RawIssuer, c->RawSubject))
            return make_ptr<CertificateInvalidError>(c, NameMismatch);
    }
    time::Time now = opts.CurrentTime;
    if (now.IsZero()) now = time::Now();
    if (now.Before(c->NotBefore)) {
        return make_ptr<CertificateInvalidError>(
            c, Expired,
            string(std::format("current time {} is before {}", now.Format(time::RFC3339).view(),
                               c->NotBefore.Format(time::RFC3339).view())));
    } else if (now.After(c->NotAfter)) {
        return make_ptr<CertificateInvalidError>(
            c, Expired,
            string(std::format("current time {} is after {}", now.Format(time::RFC3339).view(),
                               c->NotAfter.Format(time::RFC3339).view())));
    }
    if ((certType == intermediateCertificate || certType == rootCertificate) && currentChain.empty())
        return errors::New("x509: internal error: empty chain when appending CA cert");
    // KeyUsage status flags are ignored, as Go ignores them: CAs have got
    // them wrong too often.
    if (certType == intermediateCertificate && (!c->BasicConstraintsValid || !c->IsCA))
        return make_ptr<CertificateInvalidError>(c, NotAuthorizedToSign);
    if (c->BasicConstraintsValid && c->MaxPathLen >= 0) {
        long numIntermediates = long(currentChain.size()) - 1;
        if (numIntermediates > c->MaxPathLen) return make_ptr<CertificateInvalidError>(c, TooManyIntermediates);
    }
    return nullptr;
}

std::vector<ptr<Certificate>> appendToFreshChain(const std::vector<ptr<Certificate>>& chain, ptr<Certificate> cert) {
    std::vector<ptr<Certificate>> n(chain);
    n.push_back(std::move(cert));
    return n;
}

const pkix::Extension* sanExtension(const Certificate& c) {
    for (const auto& ext : c.Extensions)
        if (ext.Id.Equal(oidExtensionSubjectAltName)) return &ext;
    return nullptr;
}

// alreadyInChain: whether a certificate of the same subject, public key and
// SAN is in chain, which avoids loops of cross-signatures.
bool alreadyInChain(const Certificate& candidate, const std::vector<ptr<Certificate>>& chain) {
    const pkix::Extension* candidateSAN = sanExtension(candidate);
    for (const auto& cert : chain) {
        if (!std::ranges::equal(candidate.RawSubject, cert->RawSubject)) continue;
        if (!std::ranges::equal(candidate.RawSubjectPublicKeyInfo, cert->RawSubjectPublicKeyInfo)) continue;
        const pkix::Extension* certSAN = sanExtension(*cert);
        if (!candidateSAN && !certSAN) return true;
        if (!candidateSAN || !certSAN) return false;
        if (std::ranges::equal(candidateSAN->Value, certSAN->Value)) return true;
    }
    return false;
}

// The most CheckSignatureFrom calls one buildChains makes, transitively.
constexpr int maxChainSignatureChecks = 100;

const error errSignatureLimit = errors::detail::forever(
    errors::New("x509: signature check attempts limit reached while verifying certificate chain"));

std::pair<std::vector<std::vector<ptr<Certificate>>>, error> buildChains(const ptr<Certificate>& c,
                                                                         const std::vector<ptr<Certificate>>& currentChain,
                                                                         int& sigChecks, const VerifyOptions& opts) {
    std::vector<std::vector<ptr<Certificate>>> chains;
    error err, hintErr;
    ptr<Certificate> hintCert;

    auto considerCandidate = [&](int certType, const ptr<Certificate>& candidate) {
        sigChecks++;
        if (sigChecks > maxChainSignatureChecks) {
            err = errSignatureLimit;
            return;
        }
        if (!candidate->PublicKey || alreadyInChain(*candidate, currentChain)) return;
        if (error e = c->CheckSignatureFrom(*candidate)) {
            if (!hintErr) {
                hintErr = e;
                hintCert = candidate;
            }
            return;
        }
        err = isValid(candidate, certType, currentChain, opts);
        if (err) {
            if (!hintErr) {
                hintErr = err;
                hintCert = candidate;
            }
            return;
        }
        if (certType == rootCertificate) {
            chains.push_back(appendToFreshChain(currentChain, candidate));
        } else if (certType == intermediateCertificate) {
            auto [childChains, cerr] = buildChains(candidate, appendToFreshChain(currentChain, candidate), sigChecks, opts);
            err = cerr;
            for (auto& ch : childChains) chains.push_back(std::move(ch));
        }
    };

    std::vector<ptr<Certificate>> roots, intermediates;
    if (opts.Roots) roots = opts.Roots->findPotentialParents(*c);
    if (opts.Intermediates) intermediates = opts.Intermediates->findPotentialParents(*c);
    bool stop = false;
    for (const auto& parent : roots) {
        considerCandidate(rootCertificate, parent);
        if (err == errSignatureLimit) {
            stop = true;
            break;
        }
    }
    if (!stop) {
        for (const auto& parent : intermediates) {
            considerCandidate(intermediateCertificate, parent);
            if (err == errSignatureLimit) break;
        }
    }

    if (!chains.empty()) err = nullptr;
    if (chains.empty() && !err) err = make_ptr<UnknownAuthorityError>(c, hintErr, hintCert);
    return {chains, err};
}

bool checkChainForKeyUsage(const std::vector<ptr<Certificate>>& chain, const std::vector<ExtKeyUsage>& keyUsages) {
    constexpr int invalidUsage = -1;
    std::vector<int> usages(keyUsages.begin(), keyUsages.end());
    if (chain.empty()) return false;
    size_t usagesRemaining = usages.size();
    // Down the chain, cross out the usages that each certificate doesn't
    // allow; none left means the chain is unacceptable.
    for (size_t k = chain.size(); k-- > 0;) {
        const auto& cert = chain[k];
        if (cert->ExtKeyUsage.empty() && cert->UnknownExtKeyUsage.empty()) continue;  // no EKU
        if (std::ranges::find(cert->ExtKeyUsage, ExtKeyUsageAny) != cert->ExtKeyUsage.end()) continue;
        for (auto& requestedUsage : usages) {
            if (requestedUsage == invalidUsage) continue;
            if (std::ranges::find(cert->ExtKeyUsage, ExtKeyUsage(requestedUsage)) != cert->ExtKeyUsage.end()) continue;
            requestedUsage = invalidUsage;
            if (--usagesRemaining == 0) return false;
        }
    }
    return true;
}

// The SPKIs that Go distrusts, by SHA-256.
constexpr std::string_view distrustedSPKIHashes[] = {
    "ebed6475c2c2d80fcb199f3fe8dd6e6b3ce60b77eb15d4e42c3dec0c6f5b5105",
    "49dd353dc2b919a3770645117d0e60c16115e7d1bc259eefe734b00ea434fe5f",
    "e0254c7fcdc265e2f0f8a428dabb75ab4ae039b4872d62f5ee57f0877d5a8a41",
    "5c0660a2b164910d8ff589c18e14552e9e0ec237dcefe2cb736d41a4811f81a0",
    "43bffa19d6ef651451f6841e019931e96f6f2eaeff28ab4b6f1ce4576de2717b",
    "63ecefee431d49523bc1136c4e72d0206a477086caf606cd5cf025686c109cf8",
    "ec4ffa1ad0ac88081314b7aaffef6a91f97cd57291bb5ba686c5415f5eb4f6b6",
    "92c063d67e8f14db71d288e11266ffdaf69cbf115f7bab14f3bc2f68d25e0e30",
};

bool containsDistrustedSPKIHash(const std::vector<ptr<Certificate>>& chain) {
    for (const auto& c : chain) {
        auto h = sha256::Sum256(c->RawSubjectPublicKeyInfo);
        string hx = hex::EncodeToString(h);
        if (std::ranges::find(distrustedSPKIHashes, hx.view()) != std::end(distrustedSPKIHashes)) return true;
    }
    return false;
}

const error errNotParsed =
    errors::detail::forever(errors::New("x509: missing ASN.1 contents; use ParseCertificate"));

}  // namespace

error Certificate::VerifyHostname(std::string_view h) const {
    auto self = ptr<Certificate>(const_cast<Certificate*>(this));
    // IP addresses may be written in [ ].
    std::string_view candidateIP = h;
    if (h.size() >= 3 && h.front() == '[' && h.back() == ']') candidateIP = h.substr(1, h.size() - 2);
    // netip.ParseAddr, which allows IPv6 zones.
    if (auto [addr, err] = netip::ParseAddr(candidateIP); !err) {
        // IP addresses match IP SANs only (RFC 6125, Appendix B.2).
        net::IP ip(addr.AsSlice());
        for (const auto& candidate : IPAddresses)
            if (ip.Equal(candidate)) return nullptr;
        return make_ptr<HostnameError>(self, ip.String());
    }
    std::string candidateName = toLowerCaseASCII(h);
    bool validCandidateName = validHostnameInput(candidateName);
    for (const auto& match : DNSNames) {
        // Perfect matches always; wildcards and trailing dots for valid
        // host names only.
        if (validCandidateName && validHostnamePattern(match.view())) {
            if (matchHostnames(match.view(), candidateName)) return nullptr;
        } else if (matchExactly(match.view(), candidateName)) {
            return nullptr;
        }
    }
    return make_ptr<HostnameError>(self, string(h));
}

std::pair<std::vector<std::vector<ptr<Certificate>>>, error> Certificate::Verify(VerifyOptions opts) const {
    auto c = ptr<Certificate>(const_cast<Certificate*>(this));
    if (Raw.empty()) return {{}, errNotParsed};
    if (opts.Intermediates) {
        for (const auto& ic : opts.Intermediates->certs())
            if (ic->Raw.empty()) return {{}, errNotParsed};
    }
    if (!opts.Roots) {
        auto [roots, err] = systemRootsPool();
        if (!roots) return {{}, make_ptr<SystemRootsError>(err)};
        opts.Roots = roots;
    }

    if (error err = isValid(c, leafCertificate, {}, opts)) return {{}, err};
    if (!opts.DNSName.empty()) {
        if (error err = VerifyHostname(opts.DNSName.view())) return {{}, err};
    }

    std::vector<std::vector<ptr<Certificate>>> candidateChains;
    if (opts.Roots->contains(*this)) {
        candidateChains = {{c}};
    } else {
        int sigChecks = 0;
        auto [chains, err] = buildChains(c, {c}, sigChecks, opts);
        if (err) return {{}, err};
        candidateChains = std::move(chains);
    }

    bool anyKeyUsage = std::ranges::find(opts.KeyUsages, ExtKeyUsageAny) != opts.KeyUsages.end();
    if (opts.KeyUsages.empty()) opts.KeyUsages = {ExtKeyUsageServerAuth};

    int incompatibleKeyUsageChains = 0;
    error constraintsHintErr;
    std::vector<std::vector<ptr<Certificate>>> valid;
    for (auto& chain : candidateChains) {
        // Any key usage is acceptable: no need to check the chain for one.
        if (!anyKeyUsage && !checkChainForKeyUsage(chain, opts.KeyUsages)) {
            incompatibleKeyUsageChains++;
            continue;
        }
        if (error err = checkChainConstraints(chain)) {
            if (!constraintsHintErr)
                constraintsHintErr = make_ptr<CertificateInvalidError>(c, CANotAuthorizedForThisName, err.Error());
            continue;
        }
        if (containsDistrustedSPKIHash(chain)) continue;
        valid.push_back(std::move(chain));
    }

    if (valid.empty()) {
        if (constraintsHintErr) return {{}, constraintsHintErr};
        if (incompatibleKeyUsageChains > 0) return {{}, make_ptr<CertificateInvalidError>(c, IncompatibleUsage)};
        return {{}, make_ptr<CertificateInvalidError>(c, NoValidChains)};
    }
    return {valid, nullptr};
}

}  // namespace gopp::x509
