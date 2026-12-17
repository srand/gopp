// crypto/x509: the system roots, after Go 1.27.3's root.go.
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>

#include "crypto/x509/internal.hpp"

namespace gopp::x509 {

namespace {

// Loaded on first use, under a sync::Once: a fiber must not park inside a
// static's initializer. Never freed.
struct systemRootsState {
    sync::Once once;
    ptr<CertPool> roots;
    error err;
};

systemRootsState* rootsState() {
    static auto* s = new systemRootsState;
    return s;
}

bool isSameDirSymlink(const ptr<os::DirEntry>& f, std::string_view dir) {
    if (!(f->Type() & fs::ModeSymlink)) return false;
    auto [target, err] = os::Readlink(filepath::Join({dir, f->Name().view()}).view());
    return !err && target.view().find(filepath::Separator) == std::string_view::npos;
}

}  // namespace

std::pair<ptr<CertPool>, error> systemRootsPool() {
    auto* s = rootsState();
    s->once.Do([&] {
        auto [roots, err] = loadSystemRoots();
        if (err) roots = nullptr;
        s->roots = roots;
        s->err = err;
    });
    return {s->roots, s->err};
}

std::pair<ptr<CertPool>, error> SystemCertPool() {
    auto [roots, err] = systemRootsPool();
    if (!roots) return {nullptr, err ? err : errors::New("crypto/x509: system root pool is not available")};
    return {roots->Clone(), nullptr};
}

std::pair<ptr<CertPool>, error> loadOnDiskRoots(std::span<const std::string_view> certFiles,
                                                std::span<const std::string_view> certDirectories) {
    auto roots = NewCertPool();
    string certFilePath = os::Getenv("SSL_CERT_FILE");
    string certDirPath = os::Getenv("SSL_CERT_DIR");

    std::vector<string> files;
    if (!certFilePath.empty()) files.push_back(certFilePath);
    else
        for (auto f : certFiles) files.emplace_back(f);

    error firstErr;
    for (const auto& file : files) {
        auto [data, err] = os::ReadFile(file.view());
        if (!err) {
            roots->AppendCertsFromPEM(data);
            break;
        }
        if (!firstErr && !os::IsNotExist(err)) firstErr = err;
    }

    std::vector<string> dirs;
    if (!certDirPath.empty()) {
        // OpenSSL's separator: ':' on Unix, ';' on Windows.
        for (const auto& d : filepath::SplitList(certDirPath.view())) dirs.push_back(d);
    } else {
        for (auto d : certDirectories) dirs.emplace_back(d);
    }

    for (const auto& directory : dirs) {
        auto [fis, err] = os::ReadDir(directory.view());
        if (err) {
            if (!firstErr && !os::IsNotExist(err)) firstErr = err;
            continue;
        }
        for (const auto& fi : fis) {
            if (isSameDirSymlink(fi, directory.view())) continue;
            auto [data, rerr] = os::ReadFile(filepath::Join({directory.view(), fi->Name().view()}).view());
            if (!rerr) roots->AppendCertsFromPEM(data);
        }
    }

    if (!roots->certs().empty() || !firstErr) return {roots, nullptr};
    return {nullptr, firstErr};
}

}  // namespace gopp::x509
