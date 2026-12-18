// After go.yaml.in/yaml/v3 v3.0.5's encode.go: the parts of the encoder
// that don't depend on the type encoded (the rest is in <gopp/yaml.hpp>).
//
// Copyright (c) 2011-2019 Canonical Ltd
// Apache License 2.0 (x/yaml/LICENSE).
#include "internal.hpp"

#include <gopp/strings.hpp>
#include <gopp/unicode/utf8.hpp>

#include <format>

namespace gopp::yaml::detail {

struct encoder::state {
    yaml_emitter_t emitter;
    yaml_event_t event;
    bool doneInit = false;
};

namespace {

void emit(encoder::state* s);

}  // namespace

encoder::encoder() : s_(new state()) {
    yaml_emitter_initialize(&s_->emitter);
    yaml_emitter_set_output_string(&s_->emitter, &out);
    yaml_emitter_set_unicode(&s_->emitter, true);
}

encoder::encoder(io::Writer& w) : s_(new state()) {
    yaml_emitter_initialize(&s_->emitter);
    yaml_emitter_set_output_writer(&s_->emitter, &w);
    yaml_emitter_set_unicode(&s_->emitter, true);
}

encoder::~encoder() {
    yaml_emitter_delete(&s_->emitter);
    delete s_;
}

namespace {

void must(encoder::state* s, bool ok) {
    if (!ok) {
        std::string msg = s->emitter.problem;
        if (msg.empty()) msg = "unknown problem generating YAML content";
        failf(msg);
    }
}

void emit(encoder::state* s) {
    // This will internally delete the e.event value.
    must(s, yaml_emitter_emit(&s->emitter, &s->event));
}

// isBase60Float returns whether s is in base 60 notation as defined in YAML 1.1.
//
// The base 60 float notation in YAML 1.1 is a terrible idea and is unsupported
// in YAML 1.2 and by this package, but these should be marshalled quoted for
// the time being for compatibility with other parsers.
bool isBase60Float(std::string_view s) {
    // Fast path.
    if (s.empty()) return false;
    char c = s[0];
    if (!(c == '+' || c == '-' || (c >= '0' && c <= '9')) || s.find(':') == std::string_view::npos) return false;
    // Do the full match: ^[-+]?[0-9][0-9_]*(?::[0-5]?[0-9])+(?:\.[0-9_]*)?$
    // (From http://yaml.org/type/float.html, except the regular expression
    // there is bogus. In practice parsers do not enforce the "\.[0-9_]*"
    // suffix.)
    auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    std::size_t i = 0, n = s.size();
    if (s[i] == '-' || s[i] == '+') i++;
    if (i >= n || !digit(s[i])) return false;
    i++;
    while (i < n && (digit(s[i]) || s[i] == '_')) i++;
    int groups = 0;
    while (i < n && s[i] == ':') {
        i++;
        // [0-5]?[0-9]
        if (i + 1 < n && s[i] >= '0' && s[i] <= '5' && digit(s[i + 1])) i += 2;
        else if (i < n && digit(s[i])) i++;
        else return false;
        groups++;
    }
    if (groups == 0) return false;
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && (digit(s[i]) || s[i] == '_')) i++;
    }
    return i == n;
}

// isOldBool returns whether s is bool notation as defined in YAML 1.1.
//
// We continue to force strings that YAML 1.1 would interpret as booleans to be
// rendered as quotes strings so that the marshalled output valid for YAML 1.1
// parsing.
bool isOldBool(std::string_view s) {
    for (std::string_view b : {"y", "Y", "yes", "Yes", "YES", "on", "On", "ON", "n", "N", "no", "No", "NO", "off", "Off", "OFF"}) {
        if (s == b) return true;
    }
    return false;
}

void emitScalar(encoder::state* s, std::string_view value, std::string_view anchor, std::string_view tag,
                yaml_scalar_style_t style, std::string_view head, std::string_view line, std::string_view foot,
                std::string_view tail) {
    // TODO Kill this function. Replace all initialize calls by their underlining Go literals.
    bool implicit = tag.empty();
    string ltag;
    if (!implicit) ltag = longTag(tag);
    must(s, yaml_scalar_event_initialize(&s->event, std::string(anchor), std::string(ltag.view()), std::string(value), implicit,
                                         implicit, style));
    s->event.head_comment = head;
    s->event.line_comment = line;
    s->event.foot_comment = foot;
    s->event.tail_comment = tail;
    emit(s);
}

}  // namespace

void encoder::init() {
    if (s_->doneInit) return;
    if (indent == 0) indent = 4;
    s_->emitter.best_indent = indent;
    yaml_stream_start_event_initialize(&s_->event, yaml_UTF8_ENCODING);
    emit(s_);
    s_->doneInit = true;
}

void encoder::finish() {
    s_->emitter.open_ended = false;
    yaml_stream_end_event_initialize(&s_->event);
    emit(s_);
}

void encoder::setCompactSequenceIndent(bool on) { s_->emitter.compact_sequence_indent = on; }

void encoder::documentStart() {
    yaml_document_start_event_initialize(&s_->event, std::nullopt, {}, true);
    emit(s_);
}

void encoder::documentEnd() {
    yaml_document_end_event_initialize(&s_->event, true);
    emit(s_);
}

// The start of Go's mappingv.
void encoder::mappingStart(std::string_view tag) {
    bool implicit = tag.empty();
    yaml_mapping_style_t style = yaml_BLOCK_MAPPING_STYLE;
    if (flow) {
        flow = false;
        style = yaml_FLOW_MAPPING_STYLE;
    }
    yaml_mapping_start_event_initialize(&s_->event, "", std::string(tag), implicit, style);
    emit(s_);
}

void encoder::mappingEnd() {
    yaml_mapping_end_event_initialize(&s_->event);
    emit(s_);
}

// The start of Go's slicev.
void encoder::sequenceStart(std::string_view tag) {
    bool implicit = tag.empty();
    yaml_sequence_style_t style = yaml_BLOCK_SEQUENCE_STYLE;
    if (flow) {
        flow = false;
        style = yaml_FLOW_SEQUENCE_STYLE;
    }
    must(s_, yaml_sequence_start_event_initialize(&s_->event, "", std::string(tag), implicit, style));
    emit(s_);
}

void encoder::sequenceEnd() {
    must(s_, yaml_sequence_end_event_initialize(&s_->event));
    emit(s_);
}

void encoder::stringv(std::string_view tagIn, std::string_view sIn) {
    yaml_scalar_style_t style;
    string tag(tagIn);
    std::string_view s = sIn;
    string encoded;
    bool canUsePlain = true;
    if (!utf8::ValidString(s)) {
        if (tag == binaryTag) failf("explicitly tagged !!binary data must be base64-encoded");
        if (!tag.empty()) failf(std::format("cannot marshal invalid UTF-8 data as {}", shortTag(tag.view()).view()));
        // It can't be encoded directly as YAML so use a binary tag
        // and encode it as base64.
        tag = string::fromStatic(binaryTag);
        encoded = encodeBase64(s);
        s = encoded.view();
    } else if (tag.empty()) {
        // Check to see if it would resolve to a specific
        // tag when encoded unquoted. If it doesn't,
        // there's no need to quote it.
        auto [rtag, _] = resolve("", s);
        canUsePlain = rtag == strTag && !(isBase60Float(s) || isOldBool(s));
    }
    // Note: it's possible for user code to emit invalid YAML
    // if they explicitly specify a tag and a string containing
    // text that's incompatible with that tag.
    if (s.find('\n') != std::string_view::npos) {
        if (flow) style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
        else style = yaml_LITERAL_SCALAR_STYLE;
    } else if (canUsePlain) {
        style = yaml_PLAIN_SCALAR_STYLE;
    } else {
        style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
    }
    emitScalar(s_, s, "", tag.view(), style, "", "", "", "");
}

void encoder::boolv(std::string_view tag, bool b) {
    emitScalar(s_, b ? "true" : "false", "", tag, yaml_PLAIN_SCALAR_STYLE, "", "", "", "");
}

void encoder::intv(std::string_view tag, int64 i) {
    emitScalar(s_, strconv::FormatInt(i, 10).view(), "", tag, yaml_PLAIN_SCALAR_STYLE, "", "", "", "");
}

void encoder::uintv(std::string_view tag, uint64 u) {
    emitScalar(s_, strconv::FormatUint(u, 10).view(), "", tag, yaml_PLAIN_SCALAR_STYLE, "", "", "", "");
}

void encoder::timev(std::string_view tag, const time::Time& t) {
    string s = t.Format(time::RFC3339Nano);
    emitScalar(s_, s.view(), "", tag, yaml_PLAIN_SCALAR_STYLE, "", "", "", "");
}

void encoder::floatv(std::string_view tag, double f, int precision) {
    // Issue #352: When formatting, use the precision of the underlying value
    string s = strconv::FormatFloat(f, 'g', -1, precision);
    if (s == "+Inf") s = string::fromStatic(".inf");
    else if (s == "-Inf") s = string::fromStatic("-.inf");
    else if (s == "NaN") s = string::fromStatic(".nan");
    emitScalar(s_, s.view(), "", tag, yaml_PLAIN_SCALAR_STYLE, "", "", "", "");
}

void encoder::nilv() { emitScalar(s_, "null", "", "", yaml_PLAIN_SCALAR_STYLE, "", "", "", ""); }

// Go's marshal for the dynamic values of an interface{}.
void encoder::valuev(std::string_view tag, const Value& v) {
    switch (v.type()) {
    case Value::kind::null: nilv(); break;
    case Value::kind::boolean: boolv(tag, v.AsBool()); break;
    case Value::kind::integer: intv(tag, v.AsInt()); break;
    case Value::kind::unsignedInteger: uintv(tag, v.AsUint()); break;
    case Value::kind::floating: floatv(tag, v.AsFloat(), 64); break;
    case Value::kind::string: stringv(tag, v.AsString().view()); break;
    case Value::kind::time: timev(tag, v.AsTime()); break;
    case Value::kind::sequence:
        sequenceStart(tag);
        for (const Value& x : v.AsSequence()) valuev("", x);
        sequenceEnd();
        break;
    case Value::kind::mapping: {
        mappingStart(tag);
        std::vector<const std::pair<const Value, Value>*> kv;
        for (const auto& p : v.AsMapping()) kv.push_back(&p);
        std::stable_sort(kv.begin(), kv.end(), [](auto* a, auto* b) { return keyListLess(a->first, b->first); });
        for (auto* p : kv) {
            valuev("", p->first);
            valuev("", p->second);
        }
        mappingEnd();
        break;
    }
    }
}

void encoder::node(const Node* node, std::string_view tail) {
    // Zero nodes behave as nil.
    if (node->Kind == 0 && node->IsZero()) {
        nilv();
        return;
    }

    // If the tag was not explicitly requested, and dropping it won't change the
    // implicit tag of the value, don't include it in the presentation.
    string tag = node->Tag;
    string stag = shortTag(tag.view());
    bool forceQuoting = false;
    if (!tag.empty() && (node->Style & TaggedStyle) == 0) {
        if (node->Kind == ScalarNode) {
            if (stag == strTag && (node->Style & (SingleQuotedStyle | DoubleQuotedStyle | LiteralStyle | FoldedStyle)) != 0) {
                tag = string();
            } else {
                auto [rtag, _] = resolve("", node->Value.view());
                if (rtag == stag) {
                    tag = string();
                } else if (stag == strTag) {
                    tag = string();
                    forceQuoting = true;
                }
            }
        } else {
            std::string_view rtag;
            switch (node->Kind) {
            case MappingNode: rtag = mapTag; break;
            case SequenceNode: rtag = seqTag; break;
            default: break;
            }
            if (rtag == stag) tag = string();
        }
    }

    yaml_event_t& event = s_->event;
    switch (node->Kind) {
    case DocumentNode:
        yaml_document_start_event_initialize(&event, std::nullopt, {}, true);
        event.head_comment = node->HeadComment.view();
        emit(s_);
        for (const auto& n : node->Content) this->node(n.get(), "");
        yaml_document_end_event_initialize(&event, true);
        event.foot_comment = node->FootComment.view();
        emit(s_);
        break;

    case SequenceNode: {
        yaml_sequence_style_t style = yaml_BLOCK_SEQUENCE_STYLE;
        if (node->Style & FlowStyle) style = yaml_FLOW_SEQUENCE_STYLE;
        must(s_, yaml_sequence_start_event_initialize(&event, std::string(node->Anchor.view()),
                                                      std::string(longTag(tag.view()).view()), tag.empty(), style));
        event.head_comment = node->HeadComment.view();
        emit(s_);
        for (const auto& n : node->Content) this->node(n.get(), "");
        must(s_, yaml_sequence_end_event_initialize(&event));
        event.line_comment = node->LineComment.view();
        event.foot_comment = node->FootComment.view();
        emit(s_);
        break;
    }

    case MappingNode: {
        yaml_mapping_style_t style = yaml_BLOCK_MAPPING_STYLE;
        if (node->Style & FlowStyle) style = yaml_FLOW_MAPPING_STYLE;
        yaml_mapping_start_event_initialize(&event, std::string(node->Anchor.view()), std::string(longTag(tag.view()).view()),
                                            tag.empty(), style);
        event.tail_comment = tail;
        event.head_comment = node->HeadComment.view();
        emit(s_);

        // The tail logic below moves the foot comment of prior keys to the following key,
        // since the value for each key may be a nested structure and the foot needs to be
        // processed only the entirety of the value is streamed. The last tail is processed
        // with the mapping end event.
        string ntail;
        for (std::size_t i = 0; i + 1 < node->Content.size(); i += 2) {
            const Node* k = node->Content[i].get();
            string foot = k->FootComment;
            Node kopy;
            if (!foot.empty()) {
                kopy = *k;
                kopy.FootComment = string();
                k = &kopy;
            }
            this->node(k, ntail.view());
            ntail = foot;

            const Node* v = node->Content[i + 1].get();
            this->node(v, "");
        }

        yaml_mapping_end_event_initialize(&event);
        event.tail_comment = ntail.view();
        event.line_comment = node->LineComment.view();
        event.foot_comment = node->FootComment.view();
        emit(s_);
        break;
    }

    case AliasNode:
        yaml_alias_event_initialize(&event, std::string(node->Value.view()));
        event.head_comment = node->HeadComment.view();
        event.line_comment = node->LineComment.view();
        event.foot_comment = node->FootComment.view();
        emit(s_);
        break;

    case ScalarNode: {
        std::string_view value = node->Value.view();
        string encoded;
        if (!utf8::ValidString(value)) {
            if (stag == binaryTag) failf("explicitly tagged !!binary data must be base64-encoded");
            if (!stag.empty()) failf(std::format("cannot marshal invalid UTF-8 data as {}", stag.view()));
            // It can't be encoded directly as YAML so use a binary tag
            // and encode it as base64.
            tag = string::fromStatic(binaryTag);
            encoded = encodeBase64(value);
            value = encoded.view();
        }

        yaml_scalar_style_t style = yaml_PLAIN_SCALAR_STYLE;
        if (node->Style & DoubleQuotedStyle) style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
        else if (node->Style & SingleQuotedStyle) style = yaml_SINGLE_QUOTED_SCALAR_STYLE;
        else if (node->Style & LiteralStyle) style = yaml_LITERAL_SCALAR_STYLE;
        else if (node->Style & FoldedStyle) style = yaml_FOLDED_SCALAR_STYLE;
        else if (value.find('\n') != std::string_view::npos) style = yaml_LITERAL_SCALAR_STYLE;
        else if (forceQuoting) style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;

        emitScalar(s_, value, node->Anchor.view(), tag.view(), style, node->HeadComment.view(), node->LineComment.view(),
                   node->FootComment.view(), tail);
        break;
    }
    default: failf(std::format("cannot encode node with unknown kind {}", uint32(node->Kind)));
    }
}

void panicInlineConflict(const string& key) {
    panic(std::format("cannot have key {} in inlined map: conflicts with struct field", strconv::Quote(key.view()).view()));
}

}  // namespace gopp::yaml::detail
