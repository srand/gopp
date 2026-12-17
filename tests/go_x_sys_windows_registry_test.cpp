// Ported from golang.org/x/sys v0.49.0's windows/registry/registry_test.go:
// TestReadSubKeyNames, TestCreateOpenDeleteKey, TestValues (with its
// value table, enumeration, typed reads, GetValue's sizes, Stat and
// deletion), TestExpandString and TestInvalidValues (whose values are set
// with RegSetValueExW, as Key.SetValue is x/sys's export_test.go's only).
// Left out: TestGetMUIStringValue and TestModTimeZeroValue, of what go++
// doesn't port (GetMUIStringValue, KeyInfo.modTimeZero). go++'s own: the
// keys Jolt's sandbox reads (HKLM\SOFTWARE, HKLM\SYSTEM).
#if defined(_WIN32)
#include <gopp/crypto/rand.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/os.hpp>
#include <gopp/strings.hpp>
#include <gopp/sys/windows/registry.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <windows.h>

#include <map>
#include <string>
#include <variant>
#include <vector>

using namespace gopp;

namespace {

std::string randKeyName(const std::string& prefix) {
    const char numbers[] = "0123456789";
    uint8 buf[10];
    rand::Read(std::span<byte>(buf, sizeof(buf)));
    std::string s = prefix;
    for (uint8 b : buf) s += numbers[b % 10];
    return s;
}

using Value = std::variant<std::string, std::vector<uint8>, uint64, std::vector<std::string>>;

struct ValueTest {
    uint32 Type;
    std::string Name;
    Value V;
    bool WillFail = false;
};

const std::vector<ValueTest>& valueTests() {
    using namespace std::string_literals;
    using strs = std::vector<std::string>;
    using bytes_ = std::vector<uint8>;
    static const std::vector<ValueTest> tests = {
        {registry::SZ_, "String1", ""s},
        {registry::SZ_, "String2", "\0"s, true},
        {registry::SZ_, "String3", "Hello World"s},
        {registry::SZ_, "String4", "Hello World\0"s, true},
        {registry::EXPAND_SZ_, "ExpString1", ""s},
        {registry::EXPAND_SZ_, "ExpString2", "\0"s, true},
        {registry::EXPAND_SZ_, "ExpString3", "Hello World"s},
        {registry::EXPAND_SZ_, "ExpString4", "Hello\0World"s, true},
        {registry::EXPAND_SZ_, "ExpString5", "%PATH%"s},
        {registry::EXPAND_SZ_, "ExpString6", "%NO_SUCH_VARIABLE%"s},
        {registry::EXPAND_SZ_, "ExpString7", "%PATH%;."s},
        {registry::BINARY_, "Binary1", bytes_{}},
        {registry::BINARY_, "Binary2", bytes_{1, 2, 3}},
        {registry::BINARY_, "Binary3", bytes_{3, 2, 1, 0, 1, 2, 3}},
        {registry::DWORD_, "Dword1", uint64(0)},
        {registry::DWORD_, "Dword2", uint64(1)},
        {registry::DWORD_, "Dword3", uint64(0xff)},
        {registry::DWORD_, "Dword4", uint64(0xffff)},
        {registry::QWORD_, "Qword1", uint64(0)},
        {registry::QWORD_, "Qword2", uint64(1)},
        {registry::QWORD_, "Qword3", uint64(0xff)},
        {registry::QWORD_, "Qword4", uint64(0xffff)},
        {registry::QWORD_, "Qword5", uint64(0xffffff)},
        {registry::QWORD_, "Qword6", uint64(0xffffffff)},
        {registry::MULTI_SZ_, "MultiString1", strs{"a", "b", "c"}},
        {registry::MULTI_SZ_, "MultiString2", strs{"abc", "", "cba"}},
        {registry::MULTI_SZ_, "MultiString3", strs{""}},
        {registry::MULTI_SZ_, "MultiString4", strs{"abcdef"}},
        {registry::MULTI_SZ_, "MultiString5", strs{"\0"s}, true},
        {registry::MULTI_SZ_, "MultiString6", strs{"a\0b"s}, true},
        {registry::MULTI_SZ_, "MultiString7", strs{"ab", "\0"s, "cd"}, true},
        {registry::MULTI_SZ_, "MultiString8", strs{"\0"s, "cd"}, true},
        {registry::MULTI_SZ_, "MultiString9", strs{"ab", "\0"s}, true},
    };
    return tests;
}

std::vector<string> toStrings(const std::vector<std::string>& v) { return {v.begin(), v.end()}; }

void setValues(registry::Key k) {
    for (const ValueTest& test : valueTests()) {
        error err;
        switch (test.Type) {
        case registry::SZ_: err = k.SetStringValue(test.Name, std::get<std::string>(test.V)); break;
        case registry::EXPAND_SZ_: err = k.SetExpandStringValue(test.Name, std::get<std::string>(test.V)); break;
        case registry::MULTI_SZ_: {
            auto v = toStrings(std::get<std::vector<std::string>>(test.V));
            err = k.SetStringsValue(test.Name, v);
            break;
        }
        case registry::BINARY_: {
            const auto& b = std::get<std::vector<uint8>>(test.V);
            err = k.SetBinaryValue(test.Name, std::span<const byte>(b.data(), b.size()));
            break;
        }
        case registry::DWORD_: err = k.SetDWordValue(test.Name, static_cast<uint32>(std::get<uint64>(test.V))); break;
        case registry::QWORD_: err = k.SetQWordValue(test.Name, std::get<uint64>(test.V)); break;
        default: FAIL() << "unsupported type " << test.Type << " for " << test.Name << " value";
        }
        if (test.WillFail) {
            ASSERT_TRUE(err) << "setting " << test.Name << " value should fail, but succeeded";
        } else {
            ASSERT_FALSE(err) << err;
        }
    }
}

void enumerateValues(registry::Key k) {
    auto [names, err] = k.ReadValueNames(-1);
    if (err) {
        ADD_FAILURE() << err;
        return;
    }
    std::map<std::string, bool> haveNames;
    for (const string& n : names) haveNames[std::string(n.view())] = false;
    for (const ValueTest& test : valueTests()) {
        bool wantFound = !test.WillFail;
        bool haveFound = haveNames.contains(test.Name);
        if (wantFound && !haveFound) ADD_FAILURE() << "value " << test.Name << " is not found while enumerating";
        if (haveFound && !wantFound) {
            ADD_FAILURE() << "value " << test.Name << " is found while enumerating, but expected to fail";
        }
        if (haveFound) haveNames.erase(test.Name);
    }
    for (const auto& [n, v] : haveNames) {
        ADD_FAILURE() << "value " << n << " is found while enumerating, but has not been created";
    }
}

void testErrNotExist(const std::string& name, const error& err) {
    if (!err) {
        ADD_FAILURE() << name << " value should not exist";
        return;
    }
    EXPECT_EQ(err, registry::ErrNotExist) << "reading " << name << " value should return 'not exist' error, but got: " << err;
}

void testErrUnexpectedType(const ValueTest& test, uint32 gottype, const error& err) {
    if (!err) {
        ADD_FAILURE() << "GetXValue(" << test.Name << ") should not succeed";
        return;
    }
    EXPECT_EQ(err, registry::ErrUnexpectedType) << "reading " << test.Name << ": " << err;
    EXPECT_EQ(gottype, test.Type) << test.Name;
}

void testGetValue(registry::Key k, const ValueTest& test, int size) {
    if (size <= 0) return;
    // Read data with no buffer.
    auto [gotsize, gottype, err] = k.GetValue(test.Name, {});
    ASSERT_FALSE(err) << "GetValue(" << test.Name << ") failed: " << err;
    EXPECT_EQ(gotsize, size) << test.Name;
    EXPECT_EQ(gottype, test.Type) << test.Name;
    // Read data with a short buffer.
    std::vector<byte> buf(size);
    auto [gotsize2, gottype2, err2] = k.GetValue(test.Name, std::span<byte>(buf.data(), size - 1));
    EXPECT_EQ(err2, registry::ErrShortBuffer) << test.Name << ": " << err2;
    EXPECT_EQ(gotsize2, size) << test.Name;
    EXPECT_EQ(gottype2, test.Type) << test.Name;
    // Read full data.
    auto [gotsize3, gottype3, err3] = k.GetValue(test.Name, buf);
    ASSERT_FALSE(err3) << test.Name << ": " << err3;
    EXPECT_EQ(gotsize3, size) << test.Name;
    EXPECT_EQ(gottype3, test.Type) << test.Name;
    // GetValue returns ErrNotExist as required.
    auto [n4, t4, err4] = k.GetValue(test.Name + "_not_there", buf);
    EXPECT_EQ(err4, registry::ErrNotExist) << test.Name << ": " << err4;
}

void testValues(registry::Key k) {
    for (const ValueTest& test : valueTests()) {
        switch (test.Type) {
        case registry::SZ_:
        case registry::EXPAND_SZ_: {
            if (test.WillFail) {
                auto [v, t, err] = k.GetStringValue(test.Name);
                testErrNotExist(test.Name, err);
            } else {
                auto [got, gottype, err] = k.GetStringValue(test.Name);
                EXPECT_FALSE(err) << "GetStringValue(" << test.Name << ") failed: " << err;
                EXPECT_EQ(got, std::get<std::string>(test.V)) << test.Name;
                EXPECT_EQ(gottype, test.Type) << test.Name;
                if (gottype == registry::EXPAND_SZ_) {
                    auto [x, xerr] = registry::ExpandString(got.view());
                    EXPECT_FALSE(xerr) << "ExpandString(" << got << ") failed: " << xerr;
                }
                auto [iv, itype, ierr] = k.GetIntegerValue(test.Name);
                testErrUnexpectedType(test, itype, ierr);
                testGetValue(k, test, static_cast<int>((std::get<std::string>(test.V).size() + 1) * 2));
            }
            auto [v2, t2, err2] = k.GetStringValue(test.Name + "_string_not_created");
            testErrNotExist(test.Name + "_string_not_created", err2);
            break;
        }
        case registry::DWORD_:
        case registry::QWORD_: {
            auto [got, gottype, err] = k.GetIntegerValue(test.Name);
            EXPECT_FALSE(err) << "GetIntegerValue(" << test.Name << ") failed: " << err;
            EXPECT_EQ(got, std::get<uint64>(test.V)) << test.Name;
            EXPECT_EQ(gottype, test.Type) << test.Name;
            auto [bv, btype, berr] = k.GetBinaryValue(test.Name);
            testErrUnexpectedType(test, btype, berr);
            auto [v2, t2, err2] = k.GetIntegerValue(test.Name + "_int_not_created");
            testErrNotExist(test.Name + "_int_not_created", err2);
            testGetValue(k, test, test.Type == registry::DWORD_ ? 4 : 8);
            break;
        }
        case registry::BINARY_: {
            auto [got, gottype, err] = k.GetBinaryValue(test.Name);
            EXPECT_FALSE(err) << "GetBinaryValue(" << test.Name << ") failed: " << err;
            const auto& want = std::get<std::vector<uint8>>(test.V);
            EXPECT_EQ(std::vector<uint8>(got.begin(), got.end()), want) << test.Name;
            EXPECT_EQ(gottype, test.Type) << test.Name;
            auto [sv, stype, serr] = k.GetStringsValue(test.Name);
            testErrUnexpectedType(test, stype, serr);
            auto [v2, t2, err2] = k.GetBinaryValue(test.Name + "_byte_not_created");
            testErrNotExist(test.Name + "_byte_not_created", err2);
            testGetValue(k, test, static_cast<int>(want.size()));
            break;
        }
        case registry::MULTI_SZ_: {
            if (test.WillFail) {
                auto [v, t, err] = k.GetStringsValue(test.Name);
                testErrNotExist(test.Name, err);
            } else {
                auto [got, gottype, err] = k.GetStringsValue(test.Name);
                EXPECT_FALSE(err) << "GetStringsValue(" << test.Name << ") failed: " << err;
                EXPECT_EQ(got, toStrings(std::get<std::vector<std::string>>(test.V))) << test.Name;
                EXPECT_EQ(gottype, test.Type) << test.Name;
                auto [sv, stype, serr] = k.GetStringValue(test.Name);
                testErrUnexpectedType(test, stype, serr);
                int size = 0;
                for (const auto& s : std::get<std::vector<std::string>>(test.V)) size += static_cast<int>(s.size()) + 1;
                size += 1;  // extra nil at the end
                size *= 2;  // count bytes, not uint16
                testGetValue(k, test, size);
            }
            auto [v2, t2, err2] = k.GetStringsValue(test.Name + "_strings_not_created");
            testErrNotExist(test.Name + "_strings_not_created", err2);
            break;
        }
        default: ADD_FAILURE() << "unsupported type " << test.Type << " for " << test.Name << " value";
        }
    }
}

void testStat(registry::Key k) {
    auto [subk, existed, err] = registry::CreateKey(k, "subkey", registry::CREATE_SUB_KEY_);
    ASSERT_FALSE(err) << err;
    auto [ki, serr] = k.Stat();
    subk.Close();
    registry::DeleteKey(k, "subkey");
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(ki.SubKeyCount, 1u) << "key must have 1 subkey";
    EXPECT_EQ(ki.MaxSubKeyLen, 6u) << "key max subkey name length must be 6";
    EXPECT_EQ(ki.ValueCount, 24u) << "key must have 24 values";
    EXPECT_EQ(ki.MaxValueNameLen, 12u) << "key max value name length must be 12";
    EXPECT_EQ(ki.MaxValueLen, 38u) << "key max value length must be 38";
    auto mt = ki.ModTime();
    auto ct = time::Now();
    EXPECT_LE(ct.Sub(mt), 100 * time::Millisecond) << "key mod time is not close to current time";
}

void deleteValues(registry::Key k) {
    for (const ValueTest& test : valueTests()) {
        if (test.WillFail) continue;
        EXPECT_FALSE(k.DeleteValue(test.Name)) << test.Name;
    }
    auto [names, err] = k.ReadValueNames(-1);
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(names.empty()) << "some values remain after deletion";
}

}  // namespace

TEST(GoXSysWindowsRegistry, ReadSubKeyNames) {
    auto [k, err] = registry::OpenKey(registry::CLASSES_ROOT_, "TypeLib", registry::ENUMERATE_SUB_KEYS_);
    ASSERT_FALSE(err) << err;
    auto [names, rerr] = k.ReadSubKeyNames(-1);
    ASSERT_FALSE(rerr) << rerr;
    bool foundStdOle = false;
    for (const string& name : names) {
        // Every PC has "stdole 2.0 OLE Automation" library installed.
        if (name == "{00020430-0000-0000-C000-000000000046}") foundStdOle = true;
    }
    EXPECT_TRUE(foundStdOle) << "could not find stdole 2.0 OLE Automation";
    // At most n names, with io.EOF if there are fewer.
    auto [one, oerr] = k.ReadSubKeyNames(1);
    EXPECT_FALSE(oerr) << oerr;
    EXPECT_EQ(one.size(), 1u);
    auto [all, aerr] = k.ReadSubKeyNames(static_cast<int>(names.size()) + 1);
    EXPECT_EQ(aerr, io::EOF_);
    EXPECT_EQ(all.size(), names.size());
    k.Close();
}

TEST(GoXSysWindowsRegistry, CreateOpenDeleteKey) {
    auto [k, err] = registry::OpenKey(registry::CURRENT_USER_, "Software", registry::QUERY_VALUE_);
    ASSERT_FALSE(err) << err;
    std::string testKName = randKeyName("TestCreateOpenDeleteKey_");
    auto [testK, exist, cerr] = registry::CreateKey(k, testKName, registry::CREATE_SUB_KEY_);
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_FALSE(exist) << "key " << testKName << " already exists";
    auto [testKAgain, exist2, cerr2] = registry::CreateKey(k, testKName, registry::CREATE_SUB_KEY_);
    ASSERT_FALSE(cerr2) << cerr2;
    EXPECT_TRUE(exist2) << "key " << testKName << " should already exist";
    auto [testKOpened, oerr] = registry::OpenKey(k, testKName, registry::ENUMERATE_SUB_KEYS_);
    ASSERT_FALSE(oerr) << oerr;
    EXPECT_FALSE(registry::DeleteKey(k, testKName));
    auto [testKOpenedAgain, oerr2] = registry::OpenKey(k, testKName, registry::ENUMERATE_SUB_KEYS_);
    if (!oerr2) {
        testKOpenedAgain.Close();
        ADD_FAILURE() << "key " << testKName << " should already been deleted";
    }
    EXPECT_EQ(oerr2, registry::ErrNotExist) << "unexpected error (\"not exist\" expected): " << oerr2;
    EXPECT_TRUE(errors::Is(oerr2, fs::ErrNotExist));
    testKOpened.Close();
    testKAgain.Close();
    testK.Close();
    k.Close();
}

TEST(GoXSysWindowsRegistry, Values) {
    auto [softwareK, err] = registry::OpenKey(registry::CURRENT_USER_, "Software", registry::QUERY_VALUE_);
    ASSERT_FALSE(err) << err;
    std::string testKName = randKeyName("TestValues_");
    auto [k, exist, cerr] = registry::CreateKey(
        softwareK, testKName, registry::CREATE_SUB_KEY_ | registry::QUERY_VALUE_ | registry::SET_VALUE_);
    ASSERT_FALSE(cerr) << cerr;
    ASSERT_FALSE(exist) << "key " << testKName << " already exists";
    setValues(k);
    enumerateValues(k);
    testValues(k);
    testStat(k);
    deleteValues(k);
    k.Close();
    registry::DeleteKey(softwareK, testKName);
    softwareK.Close();
}

TEST(GoXSysWindowsRegistry, ExpandString) {
    auto [got, err] = registry::ExpandString("%PATH%");
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(got, os::Getenv("PATH"));
}

TEST(GoXSysWindowsRegistry, InvalidValues) {
    auto [softwareK, err] = registry::OpenKey(registry::CURRENT_USER_, "Software", registry::QUERY_VALUE_);
    ASSERT_FALSE(err) << err;
    std::string testKName = randKeyName("TestInvalidValues_");
    auto [k, exist, cerr] = registry::CreateKey(
        softwareK, testKName, registry::CREATE_SUB_KEY_ | registry::QUERY_VALUE_ | registry::SET_VALUE_);
    ASSERT_FALSE(cerr) << cerr;
    ASSERT_FALSE(exist) << "key " << testKName << " already exists";
    const struct {
        uint32 Type;
        std::wstring Name;
        std::vector<uint8> Data;
    } tests[] = {
        {registry::DWORD_, L"Dword1", {}},
        {registry::DWORD_, L"Dword2", {1, 2, 3}},
        {registry::QWORD_, L"Qword1", {}},
        {registry::QWORD_, L"Qword2", {1, 2, 3}},
        {registry::QWORD_, L"Qword3", {1, 2, 3, 4, 5, 6, 7}},
        {registry::MULTI_SZ_, L"MultiString1", {}},
        {registry::MULTI_SZ_, L"MultiString2", {0}},
        {registry::MULTI_SZ_, L"MultiString3", {'a', 'b', 0}},
        {registry::MULTI_SZ_, L"MultiString4", {'a', 0, 0, 'b', 0}},
        {registry::MULTI_SZ_, L"MultiString5", {'a', 0, 0}},
    };
    for (const auto& test : tests) {
        LSTATUS e = ::RegSetValueExW(reinterpret_cast<HKEY>(k.Value), test.Name.c_str(), 0, test.Type,
                                     test.Data.empty() ? nullptr : test.Data.data(),
                                     static_cast<DWORD>(test.Data.size()));
        ASSERT_EQ(e, ERROR_SUCCESS) << "SetValue failed";
    }
    for (const auto& test : tests) {
        std::string name(test.Name.begin(), test.Name.end());
        switch (test.Type) {
        case registry::DWORD_:
        case registry::QWORD_: {
            auto [value, valType, verr] = k.GetIntegerValue(name);
            EXPECT_TRUE(verr) << "GetIntegerValue(" << name << ") succeeded. Returns type=" << valType
                              << " value=" << value;
            break;
        }
        case registry::MULTI_SZ_: {
            auto [value, valType, verr] = k.GetStringsValue(name);
            if (!verr) {
                EXPECT_TRUE(value.empty()) << "GetStringsValue(" << name << ") succeeded. Returns type=" << valType;
            }
            break;
        }
        }
    }
    k.Close();
    registry::DeleteKey(softwareK, testKName);
    softwareK.Close();
}

// The keys Jolt's sandbox leaves readable: HKLM\SOFTWARE and HKLM\SYSTEM.
TEST(GoXSysWindowsRegistry, LocalMachine) {
    auto [k, err] = registry::OpenKey(registry::LOCAL_MACHINE_, R"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)",
                                      registry::QUERY_VALUE_);
    ASSERT_FALSE(err) << err;
    auto [root, typ, gerr] = k.GetStringValue("SystemRoot");
    ASSERT_FALSE(gerr) << gerr;
    EXPECT_TRUE(typ == registry::SZ_ || typ == registry::EXPAND_SZ_);
    EXPECT_TRUE(strings::EqualFold(root.view(), os::Getenv("SystemRoot").view()))
        << root << " vs " << os::Getenv("SystemRoot");
    k.Close();
    auto [sys, serr] = registry::OpenKey(registry::LOCAL_MACHINE_, "SYSTEM", registry::READ_);
    ASSERT_FALSE(serr) << serr;
    auto [names, nerr] = sys.ReadSubKeyNames(-1);
    ASSERT_FALSE(nerr) << nerr;
    bool found = false;
    for (const string& n : names) found = found || strings::EqualFold(n.view(), "CurrentControlSet");
    EXPECT_TRUE(found);
    sys.Close();
    auto [none, noerr] = registry::OpenKey(registry::LOCAL_MACHINE_, R"(SOFTWARE\no\such\key)", registry::READ_);
    EXPECT_EQ(noerr, registry::ErrNotExist);
}

#endif  // _WIN32
