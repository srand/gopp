// protoc-gen-gopp: a protoc plugin that generates go++ messages from .proto
// files, as protoc-gen-go does Go messages, and with --gopp_opt=grpc, gRPC
// service stubs for x/grpc, as protoc-gen-go-grpc does.
//
//     protoc --plugin=protoc-gen-gopp=<path> --gopp_out=<dir> foo.proto
//     protoc --plugin=protoc-gen-gopp=<path> --gopp_out=grpc:<dir> foo.proto
//
// For foo.proto it writes foo.pb.hpp and foo.pb.cpp, and, with grpc and
// services, foo_grpc.pb.hpp and foo_grpc.pb.cpp. A message is a struct that
// implements proto::Message; its fields are named as protoc-gen-go names
// them, but for those that would collide with the methods protoc-gen-gopp
// generates, as "size" would with Size(): they take an underscore, as
// protoc-gen-go's do for Go's methods. The C++ namespace is the proto package, its dots made "::".
//
// It reads the CodeGeneratorRequest with an untyped decoder over protowire,
// as messages of descriptor.proto and plugin.proto are what it generates
// code for: it can't use its own output to read its input.
#include <gopp/protowire.hpp>

#include <algorithm>
#include <cstdio>
#include <format>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace pw = gopp::protowire;
using gopp::byte;

namespace {

// ---- an untyped message: the fields of an encoded message, in order

struct Field {
    pw::Number num = 0;
    pw::Type typ{};
    gopp::uint64 varint = 0;
    std::string bytes;
};

struct Msg {
    std::vector<Field> fields;

    static Msg parse(std::string_view data) {
        Msg m;
        std::span<const byte> b(reinterpret_cast<const byte*>(data.data()), data.size());
        while (!b.empty()) {
            auto [num, typ, n] = pw::ConsumeTag(b);
            if (n < 0) throw std::runtime_error("malformed CodeGeneratorRequest");
            b = b.subspan(static_cast<std::size_t>(n));
            Field f{num, typ, 0, {}};
            int m2 = 0;
            if (typ == pw::VarintType) {
                auto [v, k] = pw::ConsumeVarint(b);
                f.varint = v;
                m2 = k;
            } else if (typ == pw::BytesType) {
                auto [v, k] = pw::ConsumeBytes(b);
                f.bytes.assign(reinterpret_cast<const char*>(v.data()), v.size());
                m2 = k;
            } else {
                m2 = pw::ConsumeFieldValue(num, typ, b);
            }
            if (m2 < 0) throw std::runtime_error("malformed CodeGeneratorRequest");
            b = b.subspan(static_cast<std::size_t>(m2));
            m.fields.push_back(std::move(f));
        }
        return m;
    }
    std::string str(pw::Number n) const {
        std::string s;
        for (const auto& f : fields) {
            if (f.num == n) s = f.bytes;
        }
        return s;
    }
    bool has(pw::Number n) const {
        return std::any_of(fields.begin(), fields.end(), [&](const Field& f) { return f.num == n; });
    }
    gopp::uint64 var(pw::Number n) const {
        gopp::uint64 v = 0;
        for (const auto& f : fields) {
            if (f.num == n) v = f.varint;
        }
        return v;
    }
    std::vector<Msg> msgs(pw::Number n) const {
        std::vector<Msg> out;
        for (const auto& f : fields) {
            if (f.num == n) out.push_back(parse(f.bytes));
        }
        return out;
    }
    std::vector<std::string> strs(pw::Number n) const {
        std::vector<std::string> out;
        for (const auto& f : fields) {
            if (f.num == n) out.push_back(f.bytes);
        }
        return out;
    }
};

// ---- descriptor.proto, as far as the generator needs

enum FieldType {
    TYPE_DOUBLE = 1, TYPE_FLOAT = 2, TYPE_INT64 = 3, TYPE_UINT64 = 4, TYPE_INT32 = 5, TYPE_FIXED64 = 6, TYPE_FIXED32 = 7,
    TYPE_BOOL = 8, TYPE_STRING = 9, TYPE_GROUP = 10, TYPE_MESSAGE = 11, TYPE_BYTES = 12, TYPE_UINT32 = 13, TYPE_ENUM = 14,
    TYPE_SFIXED32 = 15, TYPE_SFIXED64 = 16, TYPE_SINT32 = 17, TYPE_SINT64 = 18,
};
enum { LABEL_OPTIONAL = 1, LABEL_REQUIRED = 2, LABEL_REPEATED = 3 };

struct FieldDesc {
    std::string name;
    int number = 0;
    int label = LABEL_OPTIONAL;
    int type = 0;
    std::string typeName;  // ".pkg.Msg"
    std::optional<int> oneofIndex;
    bool proto3Optional = false;
    std::optional<bool> packed;
};
struct EnumDesc {
    std::string name;
    std::vector<std::pair<std::string, int>> values;
};
struct MessageDesc {
    std::string name;
    std::vector<FieldDesc> fields;
    std::vector<MessageDesc> nested;
    std::vector<EnumDesc> enums;
    std::vector<std::string> oneofs;
    bool mapEntry = false;
};
struct MethodDesc {
    std::string name, input, output;
    bool clientStreaming = false, serverStreaming = false;
};
struct ServiceDesc {
    std::string name;
    std::vector<MethodDesc> methods;
};
struct FileDesc {
    std::string name, package, syntax;
    std::vector<std::string> deps;
    std::vector<MessageDesc> messages;
    std::vector<EnumDesc> enums;
    std::vector<ServiceDesc> services;
};

EnumDesc enumOf(const Msg& m) {
    EnumDesc e{m.str(1), {}};
    for (const auto& v : m.msgs(2)) e.values.emplace_back(v.str(1), static_cast<int>(static_cast<gopp::int32>(v.var(2))));
    return e;
}
MessageDesc messageOf(const Msg& m) {
    MessageDesc d;
    d.name = m.str(1);
    for (const auto& f : m.msgs(2)) {
        FieldDesc fd;
        fd.name = f.str(1);
        fd.number = static_cast<int>(f.var(3));
        fd.label = static_cast<int>(f.var(4));
        fd.type = static_cast<int>(f.var(5));
        fd.typeName = f.str(6);
        if (f.has(9)) fd.oneofIndex = static_cast<int>(f.var(9));
        fd.proto3Optional = f.var(17) != 0;
        for (const auto& o : f.msgs(8)) {
            if (o.has(2)) fd.packed = o.var(2) != 0;
        }
        d.fields.push_back(std::move(fd));
    }
    for (const auto& n : m.msgs(3)) d.nested.push_back(messageOf(n));
    for (const auto& e : m.msgs(4)) d.enums.push_back(enumOf(e));
    for (const auto& o : m.msgs(8)) d.oneofs.push_back(o.str(1));
    for (const auto& o : m.msgs(7)) d.mapEntry = d.mapEntry || o.var(7) != 0;
    return d;
}
FileDesc fileOf(const Msg& m) {
    FileDesc f;
    f.name = m.str(1);
    f.package = m.str(2);
    f.deps = m.strs(3);
    for (const auto& x : m.msgs(4)) f.messages.push_back(messageOf(x));
    for (const auto& x : m.msgs(5)) f.enums.push_back(enumOf(x));
    for (const auto& s : m.msgs(6)) {
        ServiceDesc sd{s.str(1), {}};
        for (const auto& x : s.msgs(2)) sd.methods.push_back(MethodDesc{x.str(1), x.str(2), x.str(3), x.var(5) != 0, x.var(6) != 0});
        f.services.push_back(std::move(sd));
    }
    f.syntax = m.str(12);
    if (f.syntax.empty()) f.syntax = "proto2";
    return f;
}

// ---- names

bool isLower(char c) { return c >= 'a' && c <= 'z'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

// strs.GoCamelCase of protobuf-go.
std::string goCamelCase(std::string_view s) {
    std::string b;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '.' && i + 1 < s.size() && isLower(s[i + 1])) {
            continue;
        } else if (c == '.') {
            b += '_';
        } else if (c == '_' && (i == 0 || s[i - 1] == '.')) {
            b += 'X';
        } else if (c == '_' && i + 1 < s.size() && isLower(s[i + 1])) {
            continue;
        } else if (isDigit(c)) {
            b += c;
        } else {
            if (isLower(c)) c = static_cast<char>(c - ('a' - 'A'));
            b += c;
            for (; i + 1 < s.size() && isLower(s[i + 1]); ++i) b += s[i + 1];
        }
    }
    return b;
}

// Names that are C macros or C++ keywords get a trailing underscore, as
// go++'s own names do.
std::string safe(std::string s) {
    static const std::set<std::string> reserved = {
        "EOF", "NULL", "TRUE", "FALSE", "DOMAIN", "OVERFLOW", "UNDERFLOW", "SING", "TLOSS", "PLOSS", "linux", "unix", "errno",
        "EPERM", "ENOENT", "EINTR", "EIO", "EBADF", "EAGAIN", "ENOMEM", "EACCES", "EEXIST", "EINVAL", "ERANGE", "EDOM", "ENOSYS",
        "ETIMEDOUT", "ECANCELED", "assert", "stdin", "stdout", "stderr", "BUFSIZ", "SIGTERM", "SIGINT", "SIGKILL", "PATH_MAX",
        "alignas", "alignof", "and", "asm", "auto", "bool", "break", "case", "catch", "char", "class", "const", "constexpr",
        "continue", "default", "delete", "do", "double", "else", "enum", "explicit", "export", "extern", "false", "float", "for",
        "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not", "nullptr", "operator",
        "or", "private", "protected", "public", "register", "return", "short", "signed", "sizeof", "static", "struct", "switch",
        "template", "this", "throw", "true", "try", "typedef", "typename", "union", "unsigned", "using", "virtual", "void",
        "volatile", "while", "xor", "requires", "concept", "co_await", "co_return", "co_yield"};
    if (reserved.contains(s)) s += '_';
    return s;
}

std::string replaceAll(std::string s, std::string_view from, std::string_view to) {
    for (std::size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    return s;
}

std::string cppNamespace(const std::string& package) { return replaceAll(package, ".", "::"); }

// "dir/foo.proto" -> "dir/foo"
std::string stem(const std::string& file) {
    auto dot = file.rfind(".proto");
    return dot == std::string::npos ? file : file.substr(0, dot);
}

// ---- types of the whole request

struct TypeInfo {
    std::string cpp;  // "::pkg::Outer_Inner"
    bool isEnum = false;
    const MessageDesc* message = nullptr;  // for messages
    std::string file;                      // where it is defined
};

std::map<std::string, TypeInfo> types;  // ".pkg.Outer.Inner" -> info

void collectTypes(const FileDesc& f) {
    std::string ns = f.package.empty() ? std::string() : "::" + cppNamespace(f.package);
    std::function<void(const MessageDesc&, const std::string&, const std::string&)> walk = [&](const MessageDesc& m, const std::string& protoPrefix,
                                                                                               const std::string& cppPrefix) {
        std::string full = protoPrefix + "." + m.name;
        std::string cpp = cppPrefix.empty() ? safe(goCamelCase(m.name)) : cppPrefix + "_" + goCamelCase(m.name);
        types[full] = TypeInfo{ns + "::" + cpp, false, &m, f.name};
        for (const auto& e : m.enums) types[full + "." + e.name] = TypeInfo{ns + "::" + cpp + "_" + goCamelCase(e.name), true, nullptr, f.name};
        for (const auto& n : m.nested) walk(n, full, cpp);
    };
    std::string prefix = f.package.empty() ? std::string() : "." + f.package;
    for (const auto& e : f.enums) types[prefix + "." + e.name] = TypeInfo{ns + "::" + safe(goCamelCase(e.name)), true, nullptr, f.name};
    for (const auto& m : f.messages) walk(m, prefix, "");
}

// ---- C++ types and encodings of fields

std::string encodingOf(int type) {
    switch (type) {
    case TYPE_SINT32:
    case TYPE_SINT64: return "pi::ZigZag";
    case TYPE_FIXED32:
    case TYPE_SFIXED32:
    case TYPE_FLOAT: return "pi::Fixed32";
    case TYPE_FIXED64:
    case TYPE_SFIXED64:
    case TYPE_DOUBLE: return "pi::Fixed64";
    default: return "pi::Varint";
    }
}
std::string wireTypeOf(int type) {
    switch (type) {
    case TYPE_FIXED32:
    case TYPE_SFIXED32:
    case TYPE_FLOAT: return "pw::Fixed32Type";
    case TYPE_FIXED64:
    case TYPE_SFIXED64:
    case TYPE_DOUBLE: return "pw::Fixed64Type";
    case TYPE_STRING:
    case TYPE_BYTES:
    case TYPE_MESSAGE: return "pw::BytesType";
    default: return "pw::VarintType";
    }
}
bool isScalar(int type) { return type != TYPE_STRING && type != TYPE_BYTES && type != TYPE_MESSAGE && type != TYPE_GROUP; }

// The C++ type of one value of a field.
std::string valueType(const FieldDesc& f) {
    switch (f.type) {
    case TYPE_DOUBLE: return "double";
    case TYPE_FLOAT: return "float";
    case TYPE_INT64:
    case TYPE_SINT64:
    case TYPE_SFIXED64: return "gopp::int64";
    case TYPE_UINT64:
    case TYPE_FIXED64: return "gopp::uint64";
    case TYPE_INT32:
    case TYPE_SINT32:
    case TYPE_SFIXED32: return "gopp::int32";
    case TYPE_UINT32:
    case TYPE_FIXED32: return "gopp::uint32";
    case TYPE_BOOL: return "bool";
    case TYPE_STRING: return "gopp::string";
    case TYPE_BYTES: return "gopp::slice<gopp::byte>";
    case TYPE_ENUM: return types.at(f.typeName).cpp;
    case TYPE_MESSAGE: return "gopp::ptr<" + types.at(f.typeName).cpp + ">";
    default: throw std::runtime_error("groups aren't supported: " + f.name);
    }
}

const MessageDesc* mapEntryOf(const FieldDesc& f) {
    if (f.type != TYPE_MESSAGE || f.label != LABEL_REPEATED) return nullptr;
    const auto& t = types.at(f.typeName);
    return t.message && t.message->mapEntry ? t.message : nullptr;
}

// How a field is held.
enum class Kind { implicit, optional, oneof, repeated, map, message };

struct Gen {
    const FileDesc& file;
    std::ostringstream h, c;

    bool proto3() const { return file.syntax == "proto3"; }

    Kind kindOf(const FieldDesc& f) const {
        if (mapEntryOf(f)) return Kind::map;
        if (f.label == LABEL_REPEATED) return Kind::repeated;
        if (f.type == TYPE_MESSAGE) return Kind::message;
        if (f.oneofIndex && !f.proto3Optional) return Kind::oneof;
        if (f.proto3Optional || !proto3()) return Kind::optional;
        return Kind::implicit;
    }
    bool packed(const FieldDesc& f) const {
        if (!isScalar(f.type)) return false;
        if (f.packed) return *f.packed;
        return proto3();
    }

    std::string fieldType(const FieldDesc& f) const {
        switch (kindOf(f)) {
        case Kind::map: {
            const MessageDesc* e = mapEntryOf(f);
            return "std::map<" + valueType(e->fields[0]) + ", " + valueType(e->fields[1]) + ">";
        }
        case Kind::repeated: return "gopp::slice<" + valueType(f) + ">";
        case Kind::message: return valueType(f);
        case Kind::optional:
        case Kind::oneof: return "std::optional<" + valueType(f) + ">";
        default: return valueType(f);
        }
    }
    // The member names of the message being generated, by field.
    std::map<const FieldDesc*, std::string> members;
    std::string member(const FieldDesc& f) const { return members.at(&f); }

    // Names the fields of message m (C++ struct cppName) as protogen's
    // newMessage does (google.golang.org/protobuf v1.36.12,
    // compiler/protogen/protogen.go, "Field name conflict resolution"): in
    // declaration order, a field's GoCamelCase name takes underscores until
    // it collides neither with a name already used nor, as each field has a
    // getter, with "Get"+name; the name of a oneof (synthetic ones of proto3
    // optional fields too) is made unique the same way, without a getter,
    // at its first field. The names used from the start are protogen's
    // (the methods of Go's messages), and, where go++ differs, the methods
    // of proto::Message that protoc-gen-gopp generates and the struct's own
    // name, which C++ doesn't allow a member to take. So "size" is Size_,
    // where protoc-gen-go names it Size.
    void nameFields(const MessageDesc& m, const std::string& cppName) {
        std::map<std::string, bool> usedNames = {
            {"Reset", true}, {"String", true}, {"ProtoMessage", true}, {"Marshal", true}, {"Unmarshal", true},
            {"ExtensionRangeArray", true}, {"ExtensionMap", true}, {"Descriptor", true},
            // go++'s
            {"MarshalAppend", true}, {"Size", true}, {"UnmarshalMerge", true}, {"FullName", true}, {cppName, true}};
        auto used = [&](const std::string& n) {
            auto it = usedNames.find(n);
            return it != usedNames.end() && it->second;
        };
        auto makeNameUnique = [&](std::string name, bool hasGetter) {
            while (used(name) || (hasGetter && used("Get" + name))) name += '_';
            usedNames[name] = true;
            usedNames["Get" + name] = hasGetter;
            return name;
        };
        members.clear();
        std::set<int> oneofsNamed;
        for (const auto& f : m.fields) {
            std::string name = makeNameUnique(goCamelCase(f.name), true);
            // A C macro or C++ keyword takes one more underscore, as
            // go++'s own names do.
            std::string s = safe(name);
            usedNames[s] = true;
            members[&f] = s;
            if (f.oneofIndex && oneofsNamed.insert(*f.oneofIndex).second && *f.oneofIndex < static_cast<int>(m.oneofs.size())) {
                makeNameUnique(goCamelCase(m.oneofs[static_cast<std::size_t>(*f.oneofIndex)]), false);
            }
        }
    }

    // ---- marshaling one value

    // Appends value v (an expression of the field's value type) as field num.
    std::string appendValue(const FieldDesc& f, int num, const std::string& v) const {
        if (f.type == TYPE_STRING) return std::format("b = pi::appendString(std::move(b), {}, {});", num, v);
        if (f.type == TYPE_BYTES) return std::format("b = pi::appendBytes(std::move(b), {}, pi::spanOf({}));", num, v);
        if (f.type == TYPE_MESSAGE) return std::format("b = {} ? pi::appendMessage(std::move(b), {}, *{}) : pi::appendBytes(std::move(b), {}, {{}});", v, num, v, num);
        return std::format("b = pi::appendScalar<{}>(std::move(b), {}, {});", encodingOf(f.type), num, v);
    }
    std::string sizeValue(const FieldDesc& f, int num, const std::string& v) const {
        if (f.type == TYPE_STRING || f.type == TYPE_BYTES) return std::format("pi::sizeBytes({}, {}.size())", num, v);
        if (f.type == TYPE_MESSAGE) return std::format("({} ? pi::sizeMessage({}, *{}) : pi::sizeBytes({}, 0))", v, num, v, num);
        return std::format("pi::sizeScalar<{}>({}, {})", encodingOf(f.type), num, v);
    }
    // A consume call that reads one value into lvalue out (of the value type).
    std::string consumeValue(const FieldDesc& f, const std::string& span, const std::string& out) const {
        if (f.type == TYPE_STRING) return std::format("pi::consumeString({}, {})", span, out);
        if (f.type == TYPE_BYTES) return std::format("pi::consumeBytes({}, {})", span, out);
        if (f.type == TYPE_MESSAGE) return std::format("pi::consumeMessage({}, {})", span, out);
        return std::format("pi::consumeScalar<{}>({}, {})", encodingOf(f.type), span, out);
    }
    static std::string isSet(const FieldDesc& f, const std::string& v) {
        if (f.type == TYPE_STRING || f.type == TYPE_BYTES) return "!" + v + ".empty()";
        return "!pi::isZero(" + v + ")";
    }

    void message(const MessageDesc& m, const std::string& protoName, const std::string& cppName) {
        // Nested types first, as their own structs.
        for (const auto& e : m.enums) enumDecl(e, cppName + "_" + goCamelCase(e.name));
        for (const auto& n : m.nested) {
            if (!n.mapEntry) message(n, protoName + "." + n.name, cppName + "_" + goCamelCase(n.name));
        }
        nameFields(m, cppName);
        std::vector<const FieldDesc*> fields;
        for (const auto& f : m.fields) fields.push_back(&f);
        // In field number order, the members of oneofs after the others, as
        // protobuf-go writes them.
        auto inOneof = [&](const FieldDesc* f) { return f->oneofIndex && !f->proto3Optional; };
        std::sort(fields.begin(), fields.end(), [&](const FieldDesc* a, const FieldDesc* b) {
            if (inOneof(a) != inOneof(b)) return !inOneof(a);
            return a->number < b->number;
        });

        h << "\n// " << protoName.substr(1) << "\n";
        h << "struct " << cppName << " final : public gopp::proto::Message {\n";
        for (const auto& f : m.fields) {
            std::string init = (kindOf(f) == Kind::implicit && isScalar(f.type)) ? "{}" : "";
            h << "    " << fieldType(f) << " " << member(f) << init << ";\n";
        }
        h << "    gopp::slice<gopp::byte> unknownFields_;  // the fields this version doesn't know, as read\n\n";
        h << "    " << cppName << "();\n";
        h << "    " << cppName << "(const " << cppName << "&);\n";
        h << "    " << cppName << "(" << cppName << "&&) noexcept;\n";
        h << "    " << cppName << "& operator=(const " << cppName << "&);\n";
        h << "    " << cppName << "& operator=(" << cppName << "&&) noexcept;\n";
        h << "    ~" << cppName << "() override;\n\n";
        h << "    gopp::slice<gopp::byte> MarshalAppend(gopp::slice<gopp::byte> b) const override;\n";
        h << "    int Size() const override;\n";
        h << "    gopp::error UnmarshalMerge(std::span<const gopp::byte> b) override;\n";
        h << "    void Reset() override;\n";
        h << "    std::string_view FullName() const override { return \"" << protoName.substr(1) << "\"; }\n";
        h << "};\n";

        // Special members, out of line, so that messages may refer to each
        // other through gopp::ptr.
        c << "\n" << cppName << "::" << cppName << "() = default;\n";
        c << cppName << "::" << cppName << "(const " << cppName << "&) = default;\n";
        c << cppName << "::" << cppName << "(" << cppName << "&&) noexcept = default;\n";
        c << cppName << "& " << cppName << "::operator=(const " << cppName << "&) = default;\n";
        c << cppName << "& " << cppName << "::operator=(" << cppName << "&&) noexcept = default;\n";
        c << cppName << "::~" << cppName << "() = default;\n";
        c << "void " << cppName << "::Reset() { *this = " << cppName << "(); }\n";

        // MarshalAppend
        c << "\ngopp::slice<gopp::byte> " << cppName << "::MarshalAppend(gopp::slice<gopp::byte> b) const {\n";
        for (const FieldDesc* fp : fields) {
            const FieldDesc& f = *fp;
            std::string v = member(f);
            switch (kindOf(f)) {
            case Kind::implicit: c << "    if (" << isSet(f, v) << ") " << appendValue(f, f.number, v) << "\n"; break;
            case Kind::optional:
            case Kind::oneof: c << "    if (" << v << ") " << appendValue(f, f.number, "(*" + v + ")") << "\n"; break;
            case Kind::message: c << "    if (" << v << ") " << appendValue(f, f.number, v) << "\n"; break;
            case Kind::repeated:
                if (packed(f)) c << "    b = pi::appendPacked<" << encodingOf(f.type) << ">(std::move(b), " << f.number << ", " << v << ");\n";
                else c << "    for (const auto& x : " << v << ") " << appendValue(f, f.number, "x") << "\n";
                break;
            case Kind::map: {
                const MessageDesc* e = mapEntryOf(f);
                c << "    for (const auto& [k, v] : " << v << ") {\n";
                c << "        int n = " << sizeValue(e->fields[0], 1, "k") << " + " << sizeValue(e->fields[1], 2, "v") << ";\n";
                c << "        b = pw::AppendTag(std::move(b), " << f.number << ", pw::BytesType);\n";
                c << "        b = pw::AppendVarint(std::move(b), static_cast<gopp::uint64>(n));\n";
                c << "        " << appendValue(e->fields[0], 1, "k") << "\n";
                c << "        " << appendValue(e->fields[1], 2, "v") << "\n";
                c << "    }\n";
                break;
            }
            }
        }
        c << "    return gopp::appendSpan(std::move(b), pi::spanOf(unknownFields_));\n}\n";

        // Size
        c << "\nint " << cppName << "::Size() const {\n    int n = static_cast<int>(unknownFields_.size());\n";
        for (const FieldDesc* fp : fields) {
            const FieldDesc& f = *fp;
            std::string v = member(f);
            switch (kindOf(f)) {
            case Kind::implicit: c << "    if (" << isSet(f, v) << ") n += " << sizeValue(f, f.number, v) << ";\n"; break;
            case Kind::optional:
            case Kind::oneof: c << "    if (" << v << ") n += " << sizeValue(f, f.number, "(*" + v + ")") << ";\n"; break;
            case Kind::message: c << "    if (" << v << ") n += " << sizeValue(f, f.number, v) << ";\n"; break;
            case Kind::repeated:
                if (packed(f)) c << "    n += pi::sizePacked<" << encodingOf(f.type) << ">(" << f.number << ", " << v << ");\n";
                else c << "    for (const auto& x : " << v << ") n += " << sizeValue(f, f.number, "x") << ";\n";
                break;
            case Kind::map: {
                const MessageDesc* e = mapEntryOf(f);
                c << "    for (const auto& [k, v] : " << v << ") n += pi::sizeBytes(" << f.number << ", static_cast<std::size_t>("
                  << sizeValue(e->fields[0], 1, "k") << " + " << sizeValue(e->fields[1], 2, "v") << "));\n";
                break;
            }
            }
        }
        c << "    return n;\n}\n";

        // UnmarshalMerge
        c << "\ngopp::error " << cppName << "::UnmarshalMerge(std::span<const gopp::byte> b) {\n";
        c << "    while (!b.empty()) {\n";
        c << "        auto field = b;\n";
        c << "        auto [num, typ, n] = pw::ConsumeTag(b);\n";
        c << "        if (n < 0) return pi::parseError(n);\n";
        c << "        b = b.subspan(static_cast<std::size_t>(n));\n";
        c << "        switch (num) {\n";
        for (const FieldDesc* fp : fields) {
            const FieldDesc& f = *fp;
            std::string v = member(f);
            c << "        case " << f.number << ":\n";
            switch (kindOf(f)) {
            case Kind::implicit:
            case Kind::optional:
            case Kind::message:
                c << "            if (typ == " << wireTypeOf(f.type) << ") {\n";
                c << "                if (auto e = " << consumeValue(f, "b", v) << ") return e;\n";
                c << "                continue;\n            }\n            break;\n";
                break;
            case Kind::oneof: {
                c << "            if (typ == " << wireTypeOf(f.type) << ") {\n";
                c << "                " << valueType(f) << " x{};\n";
                c << "                if (auto e = " << consumeValue(f, "b", "x") << ") return e;\n";
                for (const auto& o : m.fields) {
                    if (&o != &f && o.oneofIndex == f.oneofIndex && !o.proto3Optional) c << "                " << member(o) << ".reset();\n";
                }
                c << "                " << v << " = std::move(x);\n";
                c << "                continue;\n            }\n            break;\n";
                break;
            }
            case Kind::repeated:
                if (isScalar(f.type)) {
                    c << "            if (typ == pw::BytesType || typ == " << wireTypeOf(f.type) << ") {\n";
                    c << "                if (auto e = pi::consumeRepeated<" << encodingOf(f.type) << ">(b, typ, " << v << ")) return e;\n";
                } else {
                    c << "            if (typ == pw::BytesType) {\n";
                    c << "                " << valueType(f) << " x{};\n";
                    c << "                if (auto e = " << consumeValue(f, "b", "x") << ") return e;\n";
                    if (f.type == TYPE_MESSAGE) c << "                if (!x) x = gopp::make_ptr<" << types.at(f.typeName).cpp << ">();\n";
                    c << "                " << v << " = gopp::append(std::move(" << v << "), std::move(x));\n";
                }
                c << "                continue;\n            }\n            break;\n";
                break;
            case Kind::map: {
                const MessageDesc* e = mapEntryOf(f);
                const FieldDesc& kf = e->fields[0];
                const FieldDesc& vf = e->fields[1];
                c << "            if (typ == pw::BytesType) {\n";
                c << "                std::span<const gopp::byte> entry;\n";
                c << "                if (auto e = pi::consumeBytesSpan(b, entry)) return e;\n";
                c << "                " << valueType(kf) << " k{};\n";
                c << "                " << valueType(vf) << " v{};\n";
                c << "                while (!entry.empty()) {\n";
                c << "                    auto [en, et, el] = pw::ConsumeTag(entry);\n";
                c << "                    if (el < 0) return pi::parseError(el);\n";
                c << "                    entry = entry.subspan(static_cast<std::size_t>(el));\n";
                c << "                    if (en == 1 && et == " << wireTypeOf(kf.type) << ") {\n";
                c << "                        if (auto e = " << consumeValue(kf, "entry", "k") << ") return e;\n";
                c << "                    } else if (en == 2 && et == " << wireTypeOf(vf.type) << ") {\n";
                c << "                        if (auto e = " << consumeValue(vf, "entry", "v") << ") return e;\n";
                c << "                    } else {\n";
                c << "                        int m = pw::ConsumeFieldValue(en, et, entry);\n";
                c << "                        if (m < 0) return pi::parseError(m);\n";
                c << "                        entry = entry.subspan(static_cast<std::size_t>(m));\n";
                c << "                    }\n";
                c << "                }\n";
                if (vf.type == TYPE_MESSAGE) c << "                if (!v) v = gopp::make_ptr<" << types.at(vf.typeName).cpp << ">();\n";
                c << "                " << v << "[std::move(k)] = std::move(v);\n";
                c << "                continue;\n            }\n            break;\n";
                break;
            }
            }
        }
        c << "        default:\n            break;\n";
        c << "        }\n";
        c << "        if (auto e = pi::consumeUnknown(field, num, typ, n, b, unknownFields_)) return e;\n";
        c << "    }\n    return nullptr;\n}\n";
    }

    void enumDecl(const EnumDesc& e, const std::string& cppName) {
        h << "\nenum class " << cppName << " : gopp::int32 {\n";
        for (const auto& [name, num] : e.values) h << "    " << safe(name) << " = " << num << ",\n";
        h << "};\n";
        // The names of the values, as Go's <Enum>_name map.
        h << "std::string_view " << cppName << "_name(" << cppName << " v);\n";
        c << "\nstd::string_view " << cppName << "_name(" << cppName << " v) {\n    switch (v) {\n";
        std::set<int> seen;
        for (const auto& [name, num] : e.values) {
            if (seen.insert(num).second) c << "    case " << cppName << "::" << safe(name) << ": return \"" << name << "\";\n";
        }
        c << "    }\n    return {};\n}\n";
    }

    // The messages a message's fields hold by value: none, as messages are
    // held by gopp::ptr; so any order works once every struct is declared.
    void generate() {
        std::string base = stem(file.name);
        std::string slash = base.find('/') == std::string::npos ? std::string() : base.substr(0, base.rfind('/') + 1);
        h << "// Code generated by protoc-gen-gopp. DO NOT EDIT.\n// source: " << file.name << "\n#pragma once\n\n";
        h << "#include <gopp/protoimpl.hpp>\n\n";
        for (const auto& d : file.deps) h << "#include \"" << stem(d) << ".pb.hpp\"\n";
        h << "\n#include <map>\n#include <optional>\n#include <span>\n#include <string_view>\n";
        std::string ns = cppNamespace(file.package);
        if (!ns.empty()) h << "\nnamespace " << ns << " {\n";
        // Every message, declared first.
        std::function<void(const MessageDesc&, const std::string&)> declare = [&](const MessageDesc& m, const std::string& cpp) {
            if (m.mapEntry) return;
            h << "struct " << cpp << ";\n";
            for (const auto& n : m.nested) declare(n, cpp + "_" + goCamelCase(n.name));
        };
        for (const auto& m : file.messages) declare(m, safe(goCamelCase(m.name)));

        c << "// Code generated by protoc-gen-gopp. DO NOT EDIT.\n// source: " << file.name << "\n";
        c << "#include \"" << base.substr(slash.size()) << ".pb.hpp\"\n\n";
        if (!ns.empty()) c << "namespace " << ns << " {\n\n";
        c << "namespace pi = gopp::protoimpl;\nnamespace pw = gopp::protowire;\n";

        for (const auto& e : file.enums) enumDecl(e, safe(goCamelCase(e.name)));
        std::string prefix = file.package.empty() ? std::string() : "." + file.package;
        for (const auto& m : file.messages) message(m, prefix + "." + m.name, safe(goCamelCase(m.name)));

        if (!ns.empty()) {
            h << "\n}  // namespace " << ns << "\n";
            c << "\n}  // namespace " << ns << "\n";
        }
    }
};


// ---- gRPC service stubs, as protoc-gen-go-grpc writes them

std::pair<std::string, std::string> grpcFiles(const FileDesc& file) {
    std::ostringstream h, c;
    std::string base = stem(file.name);
    std::string slash = base.find('/') == std::string::npos ? std::string() : base.substr(0, base.rfind('/') + 1);
    std::string ns = cppNamespace(file.package);
    h << "// Code generated by protoc-gen-gopp. DO NOT EDIT.\n// source: " << file.name << "\n#pragma once\n\n";
    h << "#include \"" << base.substr(slash.size()) << ".pb.hpp\"\n\n#include <gopp/grpc.hpp>\n\n#include <span>\n#include <string_view>\n#include <utility>\n";
    if (!ns.empty()) h << "\nnamespace " << ns << " {\n";
    c << "// Code generated by protoc-gen-gopp. DO NOT EDIT.\n// source: " << file.name << "\n";
    c << "#include \"" << base.substr(slash.size()) << "_grpc.pb.hpp\"\n\n#include <gopp/grpc/codes.hpp>\n#include <gopp/grpc/status.hpp>\n";
    if (!ns.empty()) c << "\nnamespace " << ns << " {\n";
    std::string pkg = file.package.empty() ? std::string() : file.package + ".";
    for (const auto& s : file.services) {
        std::string svc = goCamelCase(s.name);
        std::string full = pkg + s.name;
        auto in = [](const MethodDesc& m) { return types.at(m.input).cpp; };
        auto out = [](const MethodDesc& m) { return types.at(m.output).cpp; };
        auto method = [](const MethodDesc& m) { return goCamelCase(m.name); };
        h << "\n";
        for (const auto& m : s.methods) {
            h << "inline constexpr std::string_view " << svc << "_" << method(m) << "_FullMethodName = \"/" << full << "/" << m.name << "\";\n";
        }
        // The client.
        auto clientSig = [&](const MethodDesc& m, bool decl) {
            std::string ret;
            std::string args = "gopp::ptr<gopp::context::Context> ctx";
            if (!m.clientStreaming && !m.serverStreaming) {
                ret = "std::pair<gopp::ptr<" + out(m) + ">, gopp::error>";
                args += ", const " + in(m) + "& in";
            } else if (m.clientStreaming && m.serverStreaming) {
                ret = "std::pair<gopp::ptr<gopp::grpc::BidiStreamingClient<" + in(m) + ", " + out(m) + ">>, gopp::error>";
            } else if (m.clientStreaming) {
                ret = "std::pair<gopp::ptr<gopp::grpc::ClientStreamingClient<" + in(m) + ", " + out(m) + ">>, gopp::error>";
            } else {
                ret = "std::pair<gopp::ptr<gopp::grpc::ServerStreamingClient<" + out(m) + ">>, gopp::error>";
                args += ", const " + in(m) + "& in";
            }
            args += decl ? ", std::span<const gopp::grpc::CallOption> opts = {}" : ", std::span<const gopp::grpc::CallOption> opts";
            return std::pair{ret, args};
        };
        h << "\n// " << svc << "Client is the client API for the " << s.name << " service.\n";
        h << "struct " << svc << "Client : public virtual gopp::object {\n";
        for (const auto& m : s.methods) {
            auto [ret, args] = clientSig(m, true);
            h << "    virtual " << ret << " " << method(m) << "(" << args << ") = 0;\n";
        }
        h << "};\n";
        h << "gopp::ptr<" << svc << "Client> New" << svc << "Client(gopp::ptr<gopp::grpc::ClientConnInterface> cc);\n";

        c << "\nnamespace {\n\nstruct " << s.name << "ClientImpl final : public " << svc << "Client {\n";
        c << "    gopp::ptr<gopp::grpc::ClientConnInterface> cc;\n";
        c << "    explicit " << s.name << "ClientImpl(gopp::ptr<gopp::grpc::ClientConnInterface> c) : cc(std::move(c)) {}\n";
        int streamIndex = 0;
        for (const auto& m : s.methods) {
            auto [ret, args] = clientSig(m, false);
            std::string fm = svc + "_" + method(m) + "_FullMethodName";
            c << "    " << ret << " " << method(m) << "(" << args << ") override {\n";
            if (!m.clientStreaming && !m.serverStreaming) {
                c << "        auto reply = gopp::make_ptr<" << out(m) << ">();\n";
                c << "        if (auto err = cc->Invoke(ctx, " << fm << ", in, *reply, opts)) return {nullptr, err};\n";
                c << "        return {reply, nullptr};\n";
            } else {
                c << "        auto [stream, err] = cc->NewStream(ctx, " << svc << "_ServiceDesc.Streams[" << streamIndex << "], " << fm << ", opts);\n";
                c << "        if (err) return {nullptr, err};\n";
                std::string t = m.clientStreaming && m.serverStreaming ? "BidiStreamingClient<" + in(m) + ", " + out(m) + ">"
                                : m.clientStreaming ? "ClientStreamingClient<" + in(m) + ", " + out(m) + ">"
                                                    : "ServerStreamingClient<" + out(m) + ">";
                c << "        auto x = gopp::make_ptr<gopp::grpc::" << t << ">(stream);\n";
                if (!m.clientStreaming) {
                    c << "        if (auto e = x->SendMsg(in)) return {nullptr, e};\n";
                    c << "        if (auto e = x->CloseSend()) return {nullptr, e};\n";
                }
                c << "        return {x, nullptr};\n";
                ++streamIndex;
            }
            c << "    }\n";
        }
        c << "};\n\n}  // namespace\n\n";
        c << "gopp::ptr<" << svc << "Client> New" << svc << "Client(gopp::ptr<gopp::grpc::ClientConnInterface> cc) {\n";
        c << "    return gopp::make_ptr<" << s.name << "ClientImpl>(std::move(cc));\n}\n";

        // The server.
        auto serverSig = [&](const MethodDesc& m) {
            if (!m.clientStreaming && !m.serverStreaming)
                return "std::pair<gopp::ptr<" + out(m) + ">, gopp::error> " + method(m) + "(gopp::ptr<gopp::context::Context> ctx, const " + in(m) + "& in)";
            if (m.clientStreaming && m.serverStreaming)
                return "gopp::error " + method(m) + "(gopp::ptr<gopp::grpc::BidiStreamingServer<" + in(m) + ", " + out(m) + ">> stream)";
            if (m.clientStreaming)
                return "gopp::error " + method(m) + "(gopp::ptr<gopp::grpc::ClientStreamingServer<" + in(m) + ", " + out(m) + ">> stream)";
            return "gopp::error " + method(m) + "(const " + in(m) + "& in, gopp::ptr<gopp::grpc::ServerStreamingServer<" + out(m) + ">> stream)";
        };
        h << "\n// " << svc << "Server is the server API for the " << s.name << " service.\n";
        h << "struct " << svc << "Server : public virtual gopp::object {\n";
        for (const auto& m : s.methods) h << "    virtual " << serverSig(m) << " = 0;\n";
        h << "};\n";
        h << "\n// Unimplemented" << svc << "Server: every method fails with codes::Unimplemented.\n";
        h << "struct Unimplemented" << svc << "Server : public " << svc << "Server {\n";
        for (const auto& m : s.methods) {
            h << "    " << serverSig(m) << " override;\n";
            std::string sig = serverSig(m);
            auto paren = sig.find(method(m) + "(");
            c << "\n" << sig.substr(0, paren) << "Unimplemented" << svc << "Server::" << sig.substr(paren) << " {\n";
            std::string err = "gopp::grpc::status::Errorf(gopp::grpc::codes::Unimplemented, \"method " + m.name + " not implemented\")";
            if (!m.clientStreaming && !m.serverStreaming) c << "    return {nullptr, " << err << "};\n}\n";
            else c << "    return " << err << ";\n}\n";
        }
        h << "};\n";
        h << "\nextern const gopp::grpc::ServiceDesc " << svc << "_ServiceDesc;\n";
        h << "void Register" << svc << "Server(gopp::grpc::ServiceRegistrar& s, gopp::ptr<" << svc << "Server> srv);\n";

        c << "\nnamespace {\n";
        for (const auto& m : s.methods) {
            std::string fm = svc + "_" + method(m) + "_FullMethodName";
            if (!m.clientStreaming && !m.serverStreaming) {
                c << "\nstd::pair<gopp::ptr<gopp::proto::Message>, gopp::error> " << svc << "_" << method(m)
                  << "_Handler(gopp::ptr<gopp::object> srv, gopp::ptr<gopp::context::Context> ctx, const gopp::grpc::Decoder& dec, const gopp::grpc::UnaryServerInterceptor& interceptor) {\n";
                c << "    auto in = gopp::make_ptr<" << in(m) << ">();\n";
                c << "    if (auto err = dec(*in)) return {nullptr, err};\n";
                c << "    auto s = gopp::dynamic_pointer_cast<" << svc << "Server>(srv);\n";
                c << "    if (!interceptor) {\n        auto [r, err] = s->" << method(m) << "(ctx, *in);\n        return {r, err};\n    }\n";
                c << "    gopp::grpc::UnaryServerInfo info{srv, gopp::string(" << fm << ")};\n";
                c << "    gopp::grpc::UnaryHandler handler = [s](gopp::ptr<gopp::context::Context> ctx, const gopp::proto::Message& req) -> std::pair<gopp::ptr<gopp::proto::Message>, gopp::error> {\n";
                c << "        auto [r, err] = s->" << method(m) << "(ctx, dynamic_cast<const " << in(m) << "&>(req));\n        return {r, err};\n    };\n";
                c << "    return interceptor(ctx, *in, info, handler);\n}\n";
            } else {
                c << "\ngopp::error " << svc << "_" << method(m) << "_Handler(gopp::ptr<gopp::object> srv, gopp::ptr<gopp::grpc::ServerStream> stream) {\n";
                c << "    auto s = gopp::dynamic_pointer_cast<" << svc << "Server>(srv);\n";
                if (m.clientStreaming && m.serverStreaming) {
                    c << "    return s->" << method(m) << "(gopp::make_ptr<gopp::grpc::BidiStreamingServer<" << in(m) << ", " << out(m) << ">>(stream));\n}\n";
                } else if (m.clientStreaming) {
                    c << "    return s->" << method(m) << "(gopp::make_ptr<gopp::grpc::ClientStreamingServer<" << in(m) << ", " << out(m) << ">>(stream));\n}\n";
                } else {
                    c << "    " << in(m) << " in;\n    if (auto err = stream->RecvMsg(in)) return err;\n";
                    c << "    return s->" << method(m) << "(in, gopp::make_ptr<gopp::grpc::ServerStreamingServer<" << out(m) << ">>(stream));\n}\n";
                }
            }
        }
        c << "\n}  // namespace\n";
        c << "\nconst gopp::grpc::ServiceDesc " << svc << "_ServiceDesc = {\n";
        c << "    .ServiceName = \"" << full << "\",\n";
        c << "    .Methods = {\n";
        for (const auto& m : s.methods) {
            if (!m.clientStreaming && !m.serverStreaming) c << "        {.MethodName = \"" << m.name << "\", .Handler = " << svc << "_" << method(m) << "_Handler},\n";
        }
        c << "    },\n    .Streams = {\n";
        for (const auto& m : s.methods) {
            if (m.clientStreaming || m.serverStreaming) {
                c << "        {.StreamName = \"" << m.name << "\", .Handler = " << svc << "_" << method(m) << "_Handler, .ServerStreams = "
                  << (m.serverStreaming ? "true" : "false") << ", .ClientStreams = " << (m.clientStreaming ? "true" : "false") << "},\n";
            }
        }
        c << "    },\n    .Metadata = \"" << file.name << "\",\n};\n";
        c << "\nvoid Register" << svc << "Server(gopp::grpc::ServiceRegistrar& s, gopp::ptr<" << svc << "Server> srv) {\n";
        c << "    s.RegisterService(&" << svc << "_ServiceDesc, srv);\n}\n";
    }
    if (!ns.empty()) {
        h << "\n}  // namespace " << ns << "\n";
        c << "\n}  // namespace " << ns << "\n";
    }
    return {h.str(), c.str()};
}

std::string encodeResponse(const std::vector<std::pair<std::string, std::string>>& files, const std::string& error) {
    gopp::slice<byte> b;
    auto str = [&](pw::Number n, const std::string& s) {
        b = pw::AppendTag(std::move(b), n, pw::BytesType);
        b = pw::AppendString(std::move(b), s);
    };
    if (!error.empty()) str(1, error);
    b = pw::AppendTag(std::move(b), 2, pw::VarintType);
    b = pw::AppendVarint(std::move(b), 1);  // FEATURE_PROTO3_OPTIONAL
    for (const auto& [name, content] : files) {
        gopp::slice<byte> f;
        f = pw::AppendTag(std::move(f), 1, pw::BytesType);
        f = pw::AppendString(std::move(f), name);
        f = pw::AppendTag(std::move(f), 15, pw::BytesType);
        f = pw::AppendString(std::move(f), content);
        b = pw::AppendTag(std::move(b), 15, pw::BytesType);
        b = pw::AppendBytes(std::move(b), std::span<const byte>(f.data(), f.size()));
    }
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

}  // namespace

int main() {
    std::string input((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    std::vector<std::pair<std::string, std::string>> out;
    std::string error;
    try {
        Msg req = Msg::parse(input);
        std::string parameter = req.str(2);
        bool grpc = parameter.find("grpc") != std::string::npos;
        std::vector<FileDesc> files;
        for (const auto& f : req.msgs(15)) files.push_back(fileOf(f));
        for (const auto& f : files) collectTypes(f);
        for (const auto& name : req.strs(1)) {
            auto it = std::find_if(files.begin(), files.end(), [&](const FileDesc& f) { return f.name == name; });
            if (it == files.end()) throw std::runtime_error("no descriptor for " + name);
            Gen g{*it, {}, {}, {}};
            g.generate();
            std::string base = stem(name);
            out.emplace_back(base + ".pb.hpp", g.h.str());
            out.emplace_back(base + ".pb.cpp", g.c.str());
            if (grpc && !it->services.empty()) {
                auto [hh, cc] = grpcFiles(*it);
                out.emplace_back(base + "_grpc.pb.hpp", hh);
                out.emplace_back(base + "_grpc.pb.cpp", cc);
            }
        }
    } catch (const std::exception& e) {
        error = e.what();
        out.clear();
    }
    std::string resp = encodeResponse(out, error);
    std::fwrite(resp.data(), 1, resp.size(), stdout);
    return 0;
}
