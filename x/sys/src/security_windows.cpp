// x/sys/windows's security calls, after golang.org/x/sys v0.49.0's
// security_windows.go: SIDs, access tokens, ACLs and security
// descriptors; and go++'s additions x/sys lacks: CreateRestrictedToken, a
// token's integrity level and AppContainer, and the AppContainer profiles
// of userenv.dll with SECURITY_CAPABILITIES. Linux's builds compile this
// file to nothing.
#if defined(_WIN32)

#include <gopp/sys/windows.hpp>

#include <gopp/runtime.hpp>

#include <windows.h>
// clang-format off
#include <aclapi.h>
#include <sddl.h>
// clang-format on
// windows.h names the W or A function with the macro; this file defines
// x/sys's functions of these names.
#undef ConvertStringSidToSid
#undef ConvertSidToStringSid
#undef GetNamedSecurityInfo
#undef SetNamedSecurityInfo

#include <cstddef>
#include <cstring>
#include <cwchar>
#include <vector>

namespace gopp::windows {

// The native structures go++'s mirror.
static_assert(sizeof(SecurityAttributes) == sizeof(SECURITY_ATTRIBUTES) &&
              offsetof(SecurityAttributes, SecurityDescriptor) == offsetof(SECURITY_ATTRIBUTES, lpSecurityDescriptor) &&
              offsetof(SecurityAttributes, InheritHandle) == offsetof(SECURITY_ATTRIBUTES, bInheritHandle));
static_assert(sizeof(LUID) == sizeof(::LUID) && sizeof(LUIDAndAttributes) == sizeof(LUID_AND_ATTRIBUTES));
static_assert(sizeof(TRUSTEE_) == sizeof(TRUSTEE_W) && offsetof(TRUSTEE_, TrusteeForm) == offsetof(TRUSTEE_W, TrusteeForm) &&
              offsetof(TRUSTEE_, TrusteeValue) == offsetof(TRUSTEE_W, ptstrName));
static_assert(sizeof(EXPLICIT_ACCESS_) == sizeof(EXPLICIT_ACCESS_W) &&
              offsetof(EXPLICIT_ACCESS_, Inheritance) == offsetof(EXPLICIT_ACCESS_W, grfInheritance) &&
              offsetof(EXPLICIT_ACCESS_, Trustee) == offsetof(EXPLICIT_ACCESS_W, Trustee));
static_assert(sizeof(ACE_HEADER) == sizeof(::ACE_HEADER) && sizeof(ACCESS_ALLOWED_ACE) == sizeof(::ACCESS_ALLOWED_ACE) &&
              offsetof(ACCESS_ALLOWED_ACE, SidStart) == offsetof(::ACCESS_ALLOWED_ACE, SidStart));
static_assert(sizeof(SECURITY_CAPABILITIES::native_t) == sizeof(::SECURITY_CAPABILITIES) &&
              offsetof(SECURITY_CAPABILITIES::native_t, Capabilities) == offsetof(::SECURITY_CAPABILITIES, Capabilities) &&
              offsetof(SECURITY_CAPABILITIES::native_t, CapabilityCount) ==
                  offsetof(::SECURITY_CAPABILITIES, CapabilityCount));
static_assert(sizeof(SECURITY_CAPABILITIES::nativeSid_t) == sizeof(SID_AND_ATTRIBUTES) &&
              offsetof(SECURITY_CAPABILITIES::nativeSid_t, Attributes) == offsetof(SID_AND_ATTRIBUTES, Attributes));

// The constants, against windows.h's.
static_assert(WinBuiltinAnyPackageSid == ::WinBuiltinAnyPackageSid && WinLowLabelSid == ::WinLowLabelSid &&
              WinCapabilityInternetClientSid == ::WinCapabilityInternetClientSid &&
              WinLocalAccountAndAdministratorSid == ::WinLocalAccountAndAdministratorSid &&
              WinRestrictedCodeSid == ::WinRestrictedCodeSid && WinWriteRestrictedCodeSid == ::WinWriteRestrictedCodeSid);
static_assert(TokenIntegrityLevel == ::TokenIntegrityLevel && TokenIsAppContainer == ::TokenIsAppContainer &&
              TokenAppContainerSid == ::TokenAppContainerSid && TokenElevation == ::TokenElevation &&
              TokenAppContainerNumber == ::TokenAppContainerNumber);
static_assert(TOKEN_ALL_ACCESS_ == TOKEN_ALL_ACCESS && TOKEN_ADJUST_DEFAULT_ == TOKEN_ADJUST_DEFAULT);
static_assert(DISABLE_MAX_PRIVILEGE_ == DISABLE_MAX_PRIVILEGE && SANDBOX_INERT_ == SANDBOX_INERT &&
              LUA_TOKEN_ == LUA_TOKEN && WRITE_RESTRICTED_ == WRITE_RESTRICTED);
static_assert(SE_GROUP_INTEGRITY_ == SE_GROUP_INTEGRITY && SE_GROUP_LOGON_ID_ == SE_GROUP_LOGON_ID);
static_assert(FILE_ALL_ACCESS_ == FILE_ALL_ACCESS && FILE_GENERIC_READ_ == FILE_GENERIC_READ &&
              FILE_GENERIC_WRITE_ == FILE_GENERIC_WRITE && FILE_GENERIC_EXECUTE_ == FILE_GENERIC_EXECUTE);
static_assert(SE_FILE_OBJECT_ == ::SE_FILE_OBJECT && SE_REGISTRY_KEY_ == ::SE_REGISTRY_KEY &&
              SE_KERNEL_OBJECT_ == ::SE_KERNEL_OBJECT);
static_assert(PROTECTED_DACL_SECURITY_INFORMATION_ == PROTECTED_DACL_SECURITY_INFORMATION &&
              UNPROTECTED_DACL_SECURITY_INFORMATION_ == UNPROTECTED_DACL_SECURITY_INFORMATION &&
              LABEL_SECURITY_INFORMATION_ == LABEL_SECURITY_INFORMATION);
static_assert(GRANT_ACCESS_ == ::GRANT_ACCESS && SET_ACCESS_ == ::SET_ACCESS && DENY_ACCESS_ == ::DENY_ACCESS &&
              REVOKE_ACCESS_ == ::REVOKE_ACCESS);
static_assert(SUB_CONTAINERS_AND_OBJECTS_INHERIT_ == SUB_CONTAINERS_AND_OBJECTS_INHERIT &&
              INHERIT_ONLY_ACE_ == INHERIT_ONLY_ACE && INHERITED_ACE_ == INHERITED_ACE);
static_assert(TRUSTEE_IS_SID_ == ::TRUSTEE_IS_SID && TRUSTEE_IS_WELL_KNOWN_GROUP_ == ::TRUSTEE_IS_WELL_KNOWN_GROUP);
static_assert(SE_DACL_PROTECTED_ == SE_DACL_PROTECTED && SE_SELF_RELATIVE_ == SE_SELF_RELATIVE);
static_assert(PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES_ == PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES);

namespace {

gopp::error lastErr() {
    DWORD e = ::GetLastError();
    return syscall::errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

// The error of a function that returns a Windows error code (the ACL
// calls), nil for ERROR_SUCCESS.
gopp::error codeErr(DWORD e) { return e == ERROR_SUCCESS ? nullptr : syscall::errnoError(static_cast<int>(e)); }

// The error of an HRESULT: the Windows error a HRESULT_FROM_WIN32 wraps,
// else the HRESULT itself.
gopp::error hresultErr(HRESULT hr) {
    if (SUCCEEDED(hr)) return nullptr;
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) return syscall::errnoError(HRESULT_CODE(hr));
    return syscall::errnoError(static_cast<int>(hr));
}

std::pair<std::vector<uint16>, gopp::error> wide(std::string_view s) { return syscall::UTF16FromString(s); }

const wchar_t* wp(const std::vector<uint16>& v) { return reinterpret_cast<const wchar_t*>(v.data()); }

string fromWide(const wchar_t* s) {
    std::size_t n = std::wcslen(s);
    return syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(s), n));
}

HANDLE h(Handle x) noexcept { return reinterpret_cast<HANDLE>(x); }

ptr<SID> sidOrNil(const void* p) { return p ? make_ptr<SID>(p) : nullptr; }

// The native SID_AND_ATTRIBUTES of sids, pointing into their SIDs.
std::vector<SID_AND_ATTRIBUTES> nativeSids(std::span<const SIDAndAttributes> sids) {
    std::vector<SID_AND_ATTRIBUTES> v;
    v.reserve(sids.size());
    for (const SIDAndAttributes& s : sids) v.push_back({s.Sid ? s.Sid->Pointer() : nullptr, s.Attributes});
    return v;
}

}  // namespace

// ---------------------------------------------------------------------------
// SIDs.

SID::SID(const void* p) {
    auto* s = const_cast<void*>(p);
    if (p && ::IsValidSid(s)) {
        auto* b = static_cast<const uint8*>(p);
        b_.assign(b, b + ::GetLengthSid(s));
    }
}

string SID::String() const {
    LPWSTR s = nullptr;
    if (!IsValid() || !::ConvertSidToStringSidW(Pointer(), &s)) return {};
    string r = fromWide(s);
    ::LocalFree(s);
    return r;
}

std::pair<ptr<SID>, gopp::error> SID::Copy() const {
    if (!IsValid()) return {nullptr, ERROR_INVALID_PARAMETER_};
    return {make_ptr<SID>(Pointer()), nullptr};
}

bool SID::Equals(const ptr<SID>& sid2) const noexcept {
    return sid2 && IsValid() && sid2->IsValid() && ::EqualSid(Pointer(), sid2->Pointer());
}

bool SID::IsValid() const noexcept { return !b_.empty() && ::IsValidSid(Pointer()); }

bool SID::IsWellKnown(uint32 sidType) const noexcept {
    return IsValid() && ::IsWellKnownSid(Pointer(), static_cast<::WELL_KNOWN_SID_TYPE>(sidType));
}

std::tuple<string, string, uint32, gopp::error> SID::LookupAccount(std::string_view system) const {
    if (!IsValid()) return {{}, {}, 0, ERROR_INVALID_PARAMETER_};
    std::vector<uint16> sys;
    if (!system.empty()) {
        auto [w, err] = wide(system);
        if (err) return {{}, {}, 0, err};
        sys = std::move(w);
    }
    // As x/sys: grow the buffers until they hold the names.
    DWORD n = 50, dn = 50;
    for (;;) {
        std::vector<wchar_t> name(n), domain(dn);
        SID_NAME_USE use{};
        if (::LookupAccountSidW(sys.empty() ? nullptr : wp(sys), Pointer(), name.data(), &n, domain.data(), &dn, &use)) {
            return {fromWide(name.data()), fromWide(domain.data()), static_cast<uint32>(use), nullptr};
        }
        if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER) return {{}, {}, 0, lastErr()};
        if (n <= name.size() && dn <= domain.size()) return {{}, {}, 0, lastErr()};
    }
}

uint8 SID::SubAuthorityCount() const noexcept { return IsValid() ? *::GetSidSubAuthorityCount(Pointer()) : 0; }

uint32 SID::SubAuthority(uint32 idx) const noexcept {
    return idx < SubAuthorityCount() ? *::GetSidSubAuthority(Pointer(), idx) : 0;
}

std::pair<ptr<SID>, gopp::error> StringToSid(std::string_view s) {
    auto [w, err] = wide(s);
    if (err) return {nullptr, err};
    PSID p = nullptr;
    if (!::ConvertStringSidToSidW(wp(w), &p)) return {nullptr, lastErr()};
    auto sid = make_ptr<SID>(p);
    ::LocalFree(p);
    return {sid, nullptr};
}

std::pair<ptr<SID>, gopp::error> ConvertStringSidToSid(std::string_view stringSid) { return StringToSid(stringSid); }

std::pair<string, gopp::error> ConvertSidToStringSid(const ptr<SID>& sid) {
    if (!sid || !sid->IsValid()) return {{}, ERROR_INVALID_PARAMETER_};
    LPWSTR s = nullptr;
    if (!::ConvertSidToStringSidW(sid->Pointer(), &s)) return {{}, lastErr()};
    string r = fromWide(s);
    ::LocalFree(s);
    return {r, nullptr};
}

std::pair<ptr<SID>, gopp::error> CreateWellKnownSid(WELL_KNOWN_SID_TYPE sidType) {
    alignas(8) uint8 b[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof(b);
    if (!::CreateWellKnownSid(static_cast<::WELL_KNOWN_SID_TYPE>(sidType), nullptr, b, &n)) return {nullptr, lastErr()};
    return {make_ptr<SID>(b), nullptr};
}

// ---------------------------------------------------------------------------
// Access tokens.

namespace {

// x/sys's (Token).getInfo: the token's information of class, in a buffer
// that grows until it fits.
std::pair<std::vector<uint64>, gopp::error> tokenInfo(Token t, uint32 cls, DWORD initSize) {
    DWORD n = initSize;
    for (;;) {
        std::vector<uint64> b((n + 7) / 8);  // aligned for the structures
        DWORD size = static_cast<DWORD>(b.size() * 8);
        if (::GetTokenInformation(h(t.Value), static_cast<TOKEN_INFORMATION_CLASS>(cls), b.data(), size, &n)) {
            return {std::move(b), nullptr};
        }
        DWORD e = ::GetLastError();
        if (e != ERROR_INSUFFICIENT_BUFFER || n <= size) return {{}, syscall::errnoError(static_cast<int>(e))};
    }
}

}  // namespace

gopp::error Token::Close() const { return CloseHandle(Value); }

std::pair<Tokenuser, gopp::error> Token::GetTokenUser() const {
    auto [b, err] = tokenInfo(*this, TokenUser, 50);
    if (err) return {{}, err};
    auto* u = reinterpret_cast<const TOKEN_USER*>(b.data());
    return {Tokenuser{SIDAndAttributes{sidOrNil(u->User.Sid), u->User.Attributes}}, nullptr};
}

std::pair<Tokengroups, gopp::error> Token::GetTokenGroups() const {
    auto [b, err] = tokenInfo(*this, TokenGroups, 50);
    if (err) return {{}, err};
    auto* g = reinterpret_cast<const TOKEN_GROUPS*>(b.data());
    Tokengroups r;
    r.Groups.reserve(g->GroupCount);
    for (DWORD i = 0; i < g->GroupCount; i++) {
        r.Groups.push_back(SIDAndAttributes{sidOrNil(g->Groups[i].Sid), g->Groups[i].Attributes});
    }
    return {std::move(r), nullptr};
}

bool Token::IsElevated() const {
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    if (!::GetTokenInformation(h(Value), ::TokenElevation, &e, sizeof(e), &n)) return false;
    return e.TokenIsElevated != 0;
}

std::pair<bool, gopp::error> Token::IsMember(const ptr<SID>& sid) const {
    if (!sid) return {false, ERROR_INVALID_PARAMETER_};
    BOOL b = FALSE;
    if (!::CheckTokenMembership(h(Value), sid->Pointer(), &b)) return {false, lastErr()};
    return {b != FALSE, nullptr};
}

std::pair<bool, gopp::error> Token::IsRestricted() const {
    ::SetLastError(ERROR_SUCCESS);
    BOOL r = ::IsTokenRestricted(h(Value));
    if (!r) {
        DWORD e = ::GetLastError();
        if (e != ERROR_SUCCESS) return {false, syscall::errnoError(static_cast<int>(e))};
    }
    return {r != FALSE, nullptr};
}

std::pair<Tokenmandatorylabel, gopp::error> Token::GetIntegrityLevel() const {
    auto [b, err] = tokenInfo(*this, TokenIntegrityLevel, 64);
    if (err) return {{}, err};
    auto* l = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(b.data());
    return {Tokenmandatorylabel{SIDAndAttributes{sidOrNil(l->Label.Sid), l->Label.Attributes}}, nullptr};
}

gopp::error Token::SetIntegrityLevel(const ptr<SID>& label) const {
    if (!label || !label->IsValid()) return ERROR_INVALID_PARAMETER_;
    TOKEN_MANDATORY_LABEL l{};
    l.Label.Sid = label->Pointer();
    l.Label.Attributes = SE_GROUP_INTEGRITY;
    DWORD n = static_cast<DWORD>(sizeof(l) + label->Len());
    if (!::SetTokenInformation(h(Value), ::TokenIntegrityLevel, &l, n)) return lastErr();
    return nullptr;
}

std::pair<bool, gopp::error> Token::IsAppContainer() const {
    DWORD v = 0, n = 0;
    if (!::GetTokenInformation(h(Value), ::TokenIsAppContainer, &v, sizeof(v), &n)) return {false, lastErr()};
    return {v != 0, nullptr};
}

std::pair<ptr<SID>, gopp::error> Token::GetAppContainerSid() const {
    auto [b, err] = tokenInfo(*this, TokenAppContainerSid, 64);
    if (err) return {nullptr, err};
    auto* i = reinterpret_cast<const TOKEN_APPCONTAINER_INFORMATION*>(b.data());
    return {sidOrNil(i->TokenAppContainer), nullptr};
}

gopp::error OpenProcessToken(Handle process, uint32 access, Token* token) {
    HANDLE t = nullptr;
    if (!::OpenProcessToken(h(process), access, &t)) return lastErr();
    *token = Token(reinterpret_cast<Handle>(t));
    return nullptr;
}

gopp::error GetTokenInformation(Token token, uint32 infoClass, void* info, uint32 infoLen, uint32* returnedLen) {
    DWORD n = 0;
    BOOL ok = ::GetTokenInformation(h(token.Value), static_cast<TOKEN_INFORMATION_CLASS>(infoClass), info, infoLen, &n);
    if (returnedLen) *returnedLen = n;
    return ok ? nullptr : lastErr();
}

gopp::error SetTokenInformation(Token token, uint32 infoClass, const void* info, uint32 infoLen) {
    if (!::SetTokenInformation(h(token.Value), static_cast<TOKEN_INFORMATION_CLASS>(infoClass), const_cast<void*>(info),
                               infoLen)) {
        return lastErr();
    }
    return nullptr;
}

gopp::error DuplicateTokenEx(Token existingToken, uint32 desiredAccess, const SecurityAttributes* tokenAttributes,
                             uint32 impersonationLevel, uint32 tokenType, Token* newToken) {
    HANDLE t = nullptr;
    if (!::DuplicateTokenEx(h(existingToken.Value), desiredAccess,
                            reinterpret_cast<LPSECURITY_ATTRIBUTES>(const_cast<SecurityAttributes*>(tokenAttributes)),
                            static_cast<SECURITY_IMPERSONATION_LEVEL>(impersonationLevel),
                            static_cast<TOKEN_TYPE>(tokenType), &t)) {
        return lastErr();
    }
    *newToken = Token(reinterpret_cast<Handle>(t));
    return nullptr;
}

gopp::error CreateRestrictedToken(Token existingToken, uint32 flags, std::span<const SIDAndAttributes> sidsToDisable,
                                  std::span<const LUIDAndAttributes> privilegesToDelete,
                                  std::span<const SIDAndAttributes> sidsToRestrict, Token* newToken) {
    std::vector<SID_AND_ATTRIBUTES> disable = nativeSids(sidsToDisable), restricting = nativeSids(sidsToRestrict);
    HANDLE t = nullptr;
    if (!::CreateRestrictedToken(
            h(existingToken.Value), flags, static_cast<DWORD>(disable.size()), disable.empty() ? nullptr : disable.data(),
            static_cast<DWORD>(privilegesToDelete.size()),
            privilegesToDelete.empty()
                ? nullptr
                : reinterpret_cast<PLUID_AND_ATTRIBUTES>(const_cast<LUIDAndAttributes*>(privilegesToDelete.data())),
            static_cast<DWORD>(restricting.size()), restricting.empty() ? nullptr : restricting.data(), &t)) {
        return lastErr();
    }
    *newToken = Token(reinterpret_cast<Handle>(t));
    return nullptr;
}

// ---------------------------------------------------------------------------
// ACLs and security descriptors.

ptr<SID> ACCESS_ALLOWED_ACE::Sid() const { return make_ptr<SID>(&SidStart); }

ACL::ACL(const void* p) {
    if (p) {
        auto* b = static_cast<const uint8*>(p);
        b_.assign(b, b + static_cast<const ::ACL*>(p)->AclSize);
    }
}

uint16 ACL::AceCount() const noexcept { return b_.empty() ? 0 : reinterpret_cast<const ::ACL*>(b_.data())->AceCount; }

std::pair<const ACCESS_ALLOWED_ACE*, gopp::error> GetAce(const ptr<ACL>& acl, uint32 aceIndex) {
    if (!acl) return {nullptr, ERROR_INVALID_PARAMETER_};
    void* ace = nullptr;
    if (!::GetAce(static_cast<PACL>(acl->Pointer()), aceIndex, &ace)) return {nullptr, lastErr()};
    return {static_cast<const ACCESS_ALLOWED_ACE*>(ace), nullptr};
}

std::pair<ptr<ACL>, gopp::error> ACLFromEntries(std::span<const EXPLICIT_ACCESS_> explicitEntries,
                                                const ptr<ACL>& mergedACL) {
    PACL acl = nullptr;
    DWORD e = ::SetEntriesInAclW(
        static_cast<ULONG>(explicitEntries.size()),
        explicitEntries.empty() ? nullptr
                                : reinterpret_cast<PEXPLICIT_ACCESS_W>(const_cast<EXPLICIT_ACCESS_*>(explicitEntries.data())),
        mergedACL ? static_cast<PACL>(mergedACL->Pointer()) : nullptr, &acl);
    if (e != ERROR_SUCCESS) return {nullptr, codeErr(e)};
    ptr<ACL> r = acl ? make_ptr<ACL>(acl) : nullptr;
    if (acl) ::LocalFree(acl);
    return {r, nullptr};
}

SECURITY_DESCRIPTOR::SECURITY_DESCRIPTOR(const void* p) {
    auto* sd = const_cast<void*>(p);
    if (p && ::IsValidSecurityDescriptor(sd)) {
        auto* b = static_cast<const uint8*>(p);
        b_.assign(b, b + ::GetSecurityDescriptorLength(sd));
    }
}

std::tuple<SECURITY_DESCRIPTOR_CONTROL, uint32, gopp::error> SECURITY_DESCRIPTOR::Control() const {
    ::SECURITY_DESCRIPTOR_CONTROL c = 0;
    DWORD rev = 0;
    if (!::GetSecurityDescriptorControl(Pointer(), &c, &rev)) return {0, 0, lastErr()};
    return {c, rev, nullptr};
}

std::tuple<ptr<ACL>, bool, gopp::error> SECURITY_DESCRIPTOR::DACL() const {
    BOOL present = FALSE, defaulted = FALSE;
    PACL acl = nullptr;
    if (!::GetSecurityDescriptorDacl(Pointer(), &present, &acl, &defaulted)) return {nullptr, false, lastErr()};
    if (!present) return {nullptr, defaulted != FALSE, ERROR_OBJECT_NOT_FOUND_};
    return {acl ? make_ptr<ACL>(acl) : nullptr, defaulted != FALSE, nullptr};
}

std::tuple<ptr<ACL>, bool, gopp::error> SECURITY_DESCRIPTOR::SACL() const {
    BOOL present = FALSE, defaulted = FALSE;
    PACL acl = nullptr;
    if (!::GetSecurityDescriptorSacl(Pointer(), &present, &acl, &defaulted)) return {nullptr, false, lastErr()};
    if (!present) return {nullptr, defaulted != FALSE, ERROR_OBJECT_NOT_FOUND_};
    return {acl ? make_ptr<ACL>(acl) : nullptr, defaulted != FALSE, nullptr};
}

std::tuple<ptr<SID>, bool, gopp::error> SECURITY_DESCRIPTOR::Owner() const {
    PSID s = nullptr;
    BOOL defaulted = FALSE;
    if (!::GetSecurityDescriptorOwner(Pointer(), &s, &defaulted)) return {nullptr, false, lastErr()};
    return {sidOrNil(s), defaulted != FALSE, nullptr};
}

std::tuple<ptr<SID>, bool, gopp::error> SECURITY_DESCRIPTOR::Group() const {
    PSID s = nullptr;
    BOOL defaulted = FALSE;
    if (!::GetSecurityDescriptorGroup(Pointer(), &s, &defaulted)) return {nullptr, false, lastErr()};
    return {sidOrNil(s), defaulted != FALSE, nullptr};
}

bool SECURITY_DESCRIPTOR::IsValid() const noexcept { return !b_.empty() && ::IsValidSecurityDescriptor(Pointer()); }

string SECURITY_DESCRIPTOR::String() const {
    if (!IsValid()) return {};
    LPWSTR s = nullptr;
    if (!::ConvertSecurityDescriptorToStringSecurityDescriptorW(Pointer(), SDDL_REVISION_1, 0xff, &s, nullptr)) return {};
    string r = fromWide(s);
    ::LocalFree(s);
    return r;
}

std::pair<ptr<SECURITY_DESCRIPTOR>, gopp::error> SecurityDescriptorFromString(std::string_view sddl) {
    auto [w, err] = wide(sddl);
    if (err) return {nullptr, err};
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(wp(w), SDDL_REVISION_1, &sd, nullptr)) {
        return {nullptr, lastErr()};
    }
    auto r = make_ptr<SECURITY_DESCRIPTOR>(sd);
    ::LocalFree(sd);
    return {r, nullptr};
}

std::pair<ptr<SECURITY_DESCRIPTOR>, gopp::error> GetNamedSecurityInfo(std::string_view objectName,
                                                                      SE_OBJECT_TYPE objectType,
                                                                      SECURITY_INFORMATION securityInformation) {
    auto [w, err] = wide(objectName);
    if (err) return {nullptr, err};
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD e;
    {
        runtime::blockingCall b;
        e = ::GetNamedSecurityInfoW(wp(w), static_cast<::SE_OBJECT_TYPE>(objectType), securityInformation, nullptr,
                                    nullptr, nullptr, nullptr, &sd);
    }
    if (e != ERROR_SUCCESS) return {nullptr, codeErr(e)};
    if (!sd) return {nullptr, nullptr};
    auto r = make_ptr<SECURITY_DESCRIPTOR>(sd);
    ::LocalFree(sd);
    return {r, nullptr};
}

gopp::error SetNamedSecurityInfo(std::string_view objectName, SE_OBJECT_TYPE objectType,
                                 SECURITY_INFORMATION securityInformation, const ptr<SID>& owner,
                                 const ptr<SID>& group, const ptr<ACL>& dacl, const ptr<ACL>& sacl) {
    auto [w, err] = wide(objectName);
    if (err) return err;
    DWORD e;
    {
        // Windows propagates an inheritable DACL to the tree below: it may
        // take long.
        runtime::blockingCall b;
        e = ::SetNamedSecurityInfoW(reinterpret_cast<LPWSTR>(w.data()), static_cast<::SE_OBJECT_TYPE>(objectType),
                                    securityInformation, owner ? owner->Pointer() : nullptr,
                                    group ? group->Pointer() : nullptr,
                                    dacl ? static_cast<PACL>(dacl->Pointer()) : nullptr,
                                    sacl ? static_cast<PACL>(sacl->Pointer()) : nullptr);
    }
    return codeErr(e);
}

std::pair<ptr<SECURITY_DESCRIPTOR>, gopp::error> GetSecurityInfo(Handle handle, SE_OBJECT_TYPE objectType,
                                                                 SECURITY_INFORMATION securityInformation) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD e = ::GetSecurityInfo(h(handle), static_cast<::SE_OBJECT_TYPE>(objectType), securityInformation, nullptr,
                                nullptr, nullptr, nullptr, &sd);
    if (e != ERROR_SUCCESS) return {nullptr, codeErr(e)};
    if (!sd) return {nullptr, nullptr};
    auto r = make_ptr<SECURITY_DESCRIPTOR>(sd);
    ::LocalFree(sd);
    return {r, nullptr};
}

gopp::error SetSecurityInfo(Handle handle, SE_OBJECT_TYPE objectType, SECURITY_INFORMATION securityInformation,
                            const ptr<SID>& owner, const ptr<SID>& group, const ptr<ACL>& dacl,
                            const ptr<ACL>& sacl) {
    DWORD e = ::SetSecurityInfo(h(handle), static_cast<::SE_OBJECT_TYPE>(objectType), securityInformation,
                                owner ? owner->Pointer() : nullptr, group ? group->Pointer() : nullptr,
                                dacl ? static_cast<PACL>(dacl->Pointer()) : nullptr,
                                sacl ? static_cast<PACL>(sacl->Pointer()) : nullptr);
    return codeErr(e);
}

// ---------------------------------------------------------------------------
// AppContainers, from userenv.dll, loaded on first use.

namespace {

using createAppContainerProfileFn = HRESULT(WINAPI*)(PCWSTR, PCWSTR, PCWSTR, PSID_AND_ATTRIBUTES, DWORD, PSID*);
using deleteAppContainerProfileFn = HRESULT(WINAPI*)(PCWSTR);
using deriveAppContainerSidFn = HRESULT(WINAPI*)(PCWSTR, PSID*);

struct userenv {
    createAppContainerProfileFn create = nullptr;
    deleteAppContainerProfileFn del = nullptr;
    deriveAppContainerSidFn derive = nullptr;
};

// Loads userenv.dll from the system directory, once; plain calls only, as
// a function-local static's initializer must not park.
const userenv& loadUserenv() {
    static const userenv u = [] {
        userenv r;
        HMODULE m = ::LoadLibraryExW(L"userenv.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return r;
        r.create = reinterpret_cast<createAppContainerProfileFn>(
            reinterpret_cast<void*>(::GetProcAddress(m, "CreateAppContainerProfile")));
        r.del = reinterpret_cast<deleteAppContainerProfileFn>(
            reinterpret_cast<void*>(::GetProcAddress(m, "DeleteAppContainerProfile")));
        r.derive = reinterpret_cast<deriveAppContainerSidFn>(
            reinterpret_cast<void*>(::GetProcAddress(m, "DeriveAppContainerSidFromAppContainerName")));
        return r;
    }();
    return u;
}

}  // namespace

std::pair<ptr<SID>, gopp::error> CreateAppContainerProfile(std::string_view name, std::string_view displayName,
                                                           std::string_view description,
                                                           std::span<const SIDAndAttributes> capabilities) {
    auto f = loadUserenv().create;
    if (!f) return {nullptr, ERROR_PROC_NOT_FOUND_};
    auto [n, e1] = wide(name);
    if (e1) return {nullptr, e1};
    auto [d, e2] = wide(displayName);
    if (e2) return {nullptr, e2};
    auto [desc, e3] = wide(description);
    if (e3) return {nullptr, e3};
    std::vector<SID_AND_ATTRIBUTES> caps = nativeSids(capabilities);
    PSID sid = nullptr;
    HRESULT hr;
    {
        // It creates the profile's directories and registry keys.
        runtime::blockingCall b;
        hr = f(wp(n), wp(d), wp(desc), caps.empty() ? nullptr : caps.data(), static_cast<DWORD>(caps.size()), &sid);
    }
    if (gopp::error err = hresultErr(hr)) return {nullptr, err};
    ptr<SID> r = sidOrNil(sid);
    if (sid) ::FreeSid(sid);
    return {r, nullptr};
}

gopp::error DeleteAppContainerProfile(std::string_view name) {
    auto f = loadUserenv().del;
    if (!f) return ERROR_PROC_NOT_FOUND_;
    auto [n, err] = wide(name);
    if (err) return err;
    HRESULT hr;
    {
        runtime::blockingCall b;
        hr = f(wp(n));
    }
    // A profile that doesn't exist is already deleted.
    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
        hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
        return nullptr;
    }
    return hresultErr(hr);
}

std::pair<ptr<SID>, gopp::error> DeriveAppContainerSidFromAppContainerName(std::string_view name) {
    auto f = loadUserenv().derive;
    if (!f) return {nullptr, ERROR_PROC_NOT_FOUND_};
    auto [n, err] = wide(name);
    if (err) return {nullptr, err};
    PSID sid = nullptr;
    if (gopp::error e = hresultErr(f(wp(n), &sid))) return {nullptr, e};
    ptr<SID> r = sidOrNil(sid);
    if (sid) ::FreeSid(sid);
    return {r, nullptr};
}

syscall::ProcThreadAttribute SECURITY_CAPABILITIES::ProcThreadAttribute() {
    caps_.clear();
    for (const SIDAndAttributes& c : Capabilities) caps_.push_back({c.Sid ? c.Sid->Pointer() : nullptr, c.Attributes});
    native_ = native_t{AppContainerSid ? AppContainerSid->Pointer() : nullptr, caps_.empty() ? nullptr : caps_.data(),
                       static_cast<uint32>(caps_.size()), 0};
    return {PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES_, &native_, sizeof(native_)};
}

}  // namespace gopp::windows

#endif  // _WIN32
