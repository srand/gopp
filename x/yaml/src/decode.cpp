// After go.yaml.in/yaml/v3 v3.0.5's decode.go: the parser that builds
// nodes, and the parts of the decoder that don't depend on the type
// decoded into (the rest is in <gopp/yaml.hpp>).
//
// Copyright (c) 2011-2019 Canonical Ltd
// Apache License 2.0 (x/yaml/LICENSE).
#include "internal.hpp"

#include <gopp/encoding/base64.hpp>
#include <gopp/strings.hpp>

#include <format>

namespace gopp::yaml::detail {

// ----------------------------------------------------------------------------
// Parser, produces a node tree out of a libyaml event stream.

void parserDeleter::operator()(parser* p) const noexcept {
    p->destroy();
    delete p;
}

parserPtr newParser(std::span<const byte> b) {
    parserPtr p(new parser());
    if (!yaml_parser_initialize(&p->parser_)) panic("failed to initialize YAML emitter");
    if (b.empty()) p->input = "\n";
    else p->input.assign(asStringView(b));
    yaml_parser_set_input_string(&p->parser_, p->input);
    return p;
}

parserPtr newParserFromReader(io::Reader& r) {
    parserPtr p(new parser());
    if (!yaml_parser_initialize(&p->parser_)) panic("failed to initialize YAML emitter");
    yaml_parser_set_input_reader(&p->parser_, &r);
    return p;
}

ptr<Node> parse(parser& p) { return p.parse(); }

ptr<Node> parseTextless(std::string_view data) {
    parserPtr p = newParser(as_bytes(data));
    p->textless = true;
    return p->parse();
}

void parser::init() {
    if (doneInit) return;
    anchors.clear();
    expect(yaml_STREAM_START_EVENT);
    doneInit = true;
}

void parser::destroy() {
    if (event.typ != yaml_NO_EVENT) yaml_event_delete(&event);
    yaml_parser_delete(&parser_);
}

// expect consumes an event from the event stream and
// checks that it's of the expected type.
void parser::expect(yaml_event_type_t e) {
    if (event.typ == yaml_NO_EVENT) {
        if (!yaml_parser_parse(&parser_, &event)) fail();
    }
    if (event.typ == yaml_STREAM_END_EVENT) failf("attempted to go past the end of stream; corrupted value?");
    if (event.typ != e) {
        parser_.problem = std::format("expected {} event but got {}", String(e), String(event.typ));
        fail();
    }
    yaml_event_delete(&event);
    event.typ = yaml_NO_EVENT;
}

// peek peeks at the next event in the event stream,
// puts the results into p.event and returns the event type.
yaml_event_type_t parser::peek() {
    if (event.typ != yaml_NO_EVENT) return event.typ;
    // It's curious choice from the underlying API to generally return a
    // positive result on success, but on this case return true in an error
    // scenario. This was the source of bugs in the past (issue #666).
    if (!yaml_parser_parse(&parser_, &event) || parser_.error != yaml_NO_ERROR) fail();
    return event.typ;
}

void parser::fail() {
    // go++ adds the column of the mark whose line v3 reports.
    int line = 0, column = 0;
    if (parser_.context_mark.line != 0) {
        line = parser_.context_mark.line;
        column = parser_.context_mark.column + 1;
        // Scanner errors don't iterate line before returning error
        if (parser_.error == yaml_SCANNER_ERROR) line++;
    } else if (parser_.problem_mark.line != 0) {
        line = parser_.problem_mark.line;
        column = parser_.problem_mark.column + 1;
        // Scanner errors don't iterate line before returning error
        if (parser_.error == yaml_SCANNER_ERROR) line++;
    }
    std::string msg;
    if (!parser_.problem.empty()) msg = parser_.problem;
    else msg = "unknown problem parsing YAML content";
    yaml::detail::fail(make_ptr<ParserError>(string(msg), line, column));
}

void parser::anchor(Node* n, const std::string& anchor) {
    if (!anchor.empty()) {
        n->Anchor = string(anchor);
        anchors[n->Anchor] = ptr<Node>(n);
    }
}

ptr<Node> parser::parse() {
    init();
    switch (peek()) {
    case yaml_SCALAR_EVENT: return scalar();
    case yaml_ALIAS_EVENT: return alias();
    case yaml_MAPPING_START_EVENT: return mapping();
    case yaml_SEQUENCE_START_EVENT: return sequence();
    case yaml_DOCUMENT_START_EVENT: return document();
    case yaml_STREAM_END_EVENT:
        // Happens when attempting to decode an empty buffer.
        return nullptr;
    case yaml_TAIL_COMMENT_EVENT: panic("internal error: unexpected tail comment event (please report)");
    default: panic("internal error: attempted to parse unknown event (please report): " + String(event.typ));
    }
}

ptr<Node> parser::node(Kind kind, std::string_view defaultTag, std::string_view tag, std::string_view value) {
    yaml::Style style{};
    string t;
    if (tag != "" && tag != "!") {
        t = shortTag(tag);
        style = TaggedStyle;
    } else if (defaultTag != "") {
        t = string(defaultTag);
    } else if (kind == ScalarNode) {
        t = resolve("", value).first;
    }
    auto n = make_ptr<Node>();
    n->Kind = kind;
    n->Tag = t;
    n->Value = string(value);
    n->Style = style;
    if (!textless) {
        n->Line = event.start_mark.line + 1;
        n->Column = event.start_mark.column + 1;
        n->HeadComment = string(event.head_comment);
        n->LineComment = string(event.line_comment);
        n->FootComment = string(event.foot_comment);
    }
    return n;
}

Node* parser::parseChild(Node* parent) {
    ptr<Node> child = parse();
    parent->Content.push_back(child);
    return child.get();
}

ptr<Node> parser::document() {
    ptr<Node> n = node(DocumentNode, "", "", "");
    doc = n.get();
    expect(yaml_DOCUMENT_START_EVENT);
    parseChild(n.get());
    if (peek() == yaml_DOCUMENT_END_EVENT) n->FootComment = string(event.foot_comment);
    expect(yaml_DOCUMENT_END_EVENT);
    return n;
}

ptr<Node> parser::alias() {
    ptr<Node> n = node(AliasNode, "", "", event.anchor);
    if (auto it = anchors.find(n->Value); it != anchors.end()) n->Alias = it->second;
    if (!n->Alias) failf(std::format("unknown anchor '{}' referenced", n->Value.view()));
    expect(yaml_ALIAS_EVENT);
    return n;
}

ptr<Node> parser::scalar() {
    auto parsedStyle = event.scalar_style();
    yaml::Style nodeStyle{};
    if (parsedStyle & yaml_DOUBLE_QUOTED_SCALAR_STYLE) nodeStyle = DoubleQuotedStyle;
    else if (parsedStyle & yaml_SINGLE_QUOTED_SCALAR_STYLE) nodeStyle = SingleQuotedStyle;
    else if (parsedStyle & yaml_LITERAL_SCALAR_STYLE) nodeStyle = LiteralStyle;
    else if (parsedStyle & yaml_FOLDED_SCALAR_STYLE) nodeStyle = FoldedStyle;
    std::string nodeValue = event.value;
    std::string nodeTag = event.tag;
    std::string_view defaultTag;
    if (nodeStyle == 0) {
        if (nodeValue == "<<") defaultTag = mergeTag;
    } else {
        defaultTag = strTag;
    }
    ptr<Node> n = node(ScalarNode, defaultTag, nodeTag, nodeValue);
    n->Style |= nodeStyle;
    anchor(n.get(), event.anchor);
    expect(yaml_SCALAR_EVENT);
    return n;
}

ptr<Node> parser::sequence() {
    ptr<Node> n = node(SequenceNode, seqTag, event.tag, "");
    if (event.sequence_style() & yaml_FLOW_SEQUENCE_STYLE) n->Style |= FlowStyle;
    anchor(n.get(), event.anchor);
    expect(yaml_SEQUENCE_START_EVENT);
    while (peek() != yaml_SEQUENCE_END_EVENT) parseChild(n.get());
    n->LineComment = string(event.line_comment);
    n->FootComment = string(event.foot_comment);
    expect(yaml_SEQUENCE_END_EVENT);
    return n;
}

ptr<Node> parser::mapping() {
    ptr<Node> n = node(MappingNode, mapTag, event.tag, "");
    bool block = true;
    if (event.mapping_style() & yaml_FLOW_MAPPING_STYLE) {
        block = false;
        n->Style |= FlowStyle;
    }
    anchor(n.get(), event.anchor);
    expect(yaml_MAPPING_START_EVENT);
    while (peek() != yaml_MAPPING_END_EVENT) {
        Node* k = parseChild(n.get());
        if (block && !k->FootComment.empty()) {
            // Must be a foot comment for the prior value when being dedented.
            if (n->Content.size() > 2) {
                n->Content[n->Content.size() - 3]->FootComment = k->FootComment;
                k->FootComment = string();
            }
        }
        Node* v = parseChild(n.get());
        if (k->FootComment.empty() && !v->FootComment.empty()) {
            k->FootComment = v->FootComment;
            v->FootComment = string();
        }
        if (peek() == yaml_TAIL_COMMENT_EVENT) {
            if (k->FootComment.empty()) k->FootComment = string(event.foot_comment);
            expect(yaml_TAIL_COMMENT_EVENT);
        }
    }
    n->LineComment = string(event.line_comment);
    n->FootComment = string(event.foot_comment);
    if ((n->Style & FlowStyle) == 0 && !n->FootComment.empty() && n->Content.size() > 1) {
        n->Content[n->Content.size() - 2]->FootComment = n->FootComment;
        n->FootComment = string();
    }
    expect(yaml_MAPPING_END_EVENT);
    return n;
}

// ----------------------------------------------------------------------------
// Decoder, unmarshals a node into a provided value.

void fail(error err) { throw yamlError{std::move(err)}; }

void failf(std::string_view msg) { throw yamlError{errors::New(string::concat("yaml: ", msg))}; }

void decoder::terror(const Node* n, std::string_view tag, std::string_view type) {
    if (!n->Tag.empty()) tag = n->Tag.view();
    std::string value(n->Value.view());
    if (tag != seqTag && tag != mapTag) {
        if (value.size() > 10) value = " `" + value.substr(0, 7) + "...`";
        else value = " `" + value + "`";
    }
    terrors.push_back(string(std::format("line {}: cannot unmarshal {}{} into {}", n->Line, shortTag(tag).view(), value, type)));
}

bool decoder::unmarshalerResult(error err) {
    if (auto* e = dynamic_cast<const TypeError*>(err.get())) {
        terrors.insert(terrors.end(), e->Errors.begin(), e->Errors.end());
        return false;
    }
    if (err) yaml::detail::fail(err);
    return true;
}

namespace {

// 400,000 decode operations is ~500kb of dense object declarations, or
// ~5kb of dense object declarations with 10000% alias expansion
constexpr int alias_ratio_range_low = 400000;

// 4,000,000 decode operations is ~5MB of dense object declarations, or
// ~4.5MB of dense object declarations with 10% alias expansion
constexpr int alias_ratio_range_high = 4000000;

// alias_ratio_range is the range over which we scale allowed alias ratios
constexpr double alias_ratio_range = double(alias_ratio_range_high - alias_ratio_range_low);

double allowedAliasRatio(int decodeCount) {
    if (decodeCount <= alias_ratio_range_low) {
        // allow 99% to come from alias expansion for small-to-medium documents
        return 0.99;
    } else if (decodeCount >= alias_ratio_range_high) {
        // allow 10% to come from alias expansion for very large documents
        return 0.10;
    } else {
        // scale smoothly from 99% down to 10% over the range.
        // this maps to 396,000 - 400,000 allowed alias-driven decodes over the range.
        // 400,000 decode operations is ~100MB of allocations in worst-case scenarios (single-item maps).
        return 0.99 - 0.89 * (double(decodeCount - alias_ratio_range_low) / alias_ratio_range);
    }
}

}  // namespace

void decoder::count() {
    decodeCount++;
    if (aliasDepth > 0) aliasCount++;
    if (aliasCount > 100 && decodeCount > 1000 && double(aliasCount) / double(decodeCount) > allowedAliasRatio(decodeCount)) {
        failf("document contains excessive aliasing");
    }
}

void decoder::enterAlias(const Node* n) {
    if (aliases.contains(n)) {
        // TODO this could actually be allowed in some circumstances.
        failf(std::format("anchor '{}' value contains itself", n->Value.view()));
    }
    aliases.insert(n);
    aliasDepth++;
}

void decoder::leaveAlias(const Node* n) {
    aliasDepth--;
    aliases.erase(n);
}

std::pair<string, Value> decoder::resolveScalar(const Node* n) {
    if (n->indicatedString()) return {string::fromStatic(strTag), Value(n->Value)};
    auto [tag, resolved] = resolve(n->Tag.view(), n->Value.view());
    if (tag == binaryTag) {
        auto [data, err] = base64::StdEncoding.DecodeString(resolved.AsString().view());
        if (err) failf("!!binary value contains invalid base64 data");
        resolved = Value(asStringView(data));
    }
    return {tag, resolved};
}

bool decoder::checkUniqueKeys(const Node* n) {
    std::size_t l = n->Content.size();
    std::size_t nerrs = terrors.size();
    for (std::size_t i = 0; i < l; i += 2) {
        const Node* ni = n->Content[i].get();
        for (std::size_t j = i + 2; j < l; j += 2) {
            const Node* nj = n->Content[j].get();
            if (ni->Kind == nj->Kind && ni->Value == nj->Value) {
                terrors.push_back(string(std::format("line {}: mapping key {} already defined at line {}", nj->Line,
                                                     strconv::Quote(nj->Value.view()).view(), ni->Line)));
            }
        }
    }
    return terrors.size() == nerrs;
}

bool decoder::mergedKey(const Value& k) {
    if (k.IsSequence() || k.IsMapping()) failUnhashable(k);
    if (mergedFields->contains(k)) return true;
    mergedFields->insert(k);
    return false;
}

void failWantMap() { failf("map merge requires map or sequence of maps as the value"); }

string goSyntax(const Value& v);
string goTypeName(const Value& v);

void failInvalidMapKey(const Value& k) { failf(std::format("invalid map key: {}", goSyntax(k).view())); }

void failUnhashable(const Value& k) {
    failf(std::format("runtime error: hash of unhashable type {}", goTypeName(k).view()));
}

string fieldAlreadySet(const Node* ni, const string& name, std::string_view type) {
    return string(std::format("line {}: field {} already set in type {}", ni->Line, name.view(), type));
}

string fieldNotFound(const Node* ni, const string& name, std::string_view type) {
    return string(std::format("line {}: field {} not found in type {}", ni->Line, name.view(), type));
}

bool isMerge(const Node* n) {
    return n->Kind == ScalarNode && n->Value == "<<" && (n->Tag.empty() || n->Tag == "!" || shortTag(n->Tag.view()) == mergeTag);
}

}  // namespace gopp::yaml::detail
