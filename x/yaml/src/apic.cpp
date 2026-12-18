// After go.yaml.in/yaml/v3 v3.0.5's apic.go, and the String methods of
// yamlh.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
#include "yamlh.hpp"

#include <algorithm>
#include <cstring>
#include <format>

namespace gopp::yaml {

std::string_view String(yaml_token_type_t tt) {
    switch (tt) {
    case yaml_NO_TOKEN: return "yaml_NO_TOKEN";
    case yaml_STREAM_START_TOKEN: return "yaml_STREAM_START_TOKEN";
    case yaml_STREAM_END_TOKEN: return "yaml_STREAM_END_TOKEN";
    case yaml_VERSION_DIRECTIVE_TOKEN: return "yaml_VERSION_DIRECTIVE_TOKEN";
    case yaml_TAG_DIRECTIVE_TOKEN: return "yaml_TAG_DIRECTIVE_TOKEN";
    case yaml_DOCUMENT_START_TOKEN: return "yaml_DOCUMENT_START_TOKEN";
    case yaml_DOCUMENT_END_TOKEN: return "yaml_DOCUMENT_END_TOKEN";
    case yaml_BLOCK_SEQUENCE_START_TOKEN: return "yaml_BLOCK_SEQUENCE_START_TOKEN";
    case yaml_BLOCK_MAPPING_START_TOKEN: return "yaml_BLOCK_MAPPING_START_TOKEN";
    case yaml_BLOCK_END_TOKEN: return "yaml_BLOCK_END_TOKEN";
    case yaml_FLOW_SEQUENCE_START_TOKEN: return "yaml_FLOW_SEQUENCE_START_TOKEN";
    case yaml_FLOW_SEQUENCE_END_TOKEN: return "yaml_FLOW_SEQUENCE_END_TOKEN";
    case yaml_FLOW_MAPPING_START_TOKEN: return "yaml_FLOW_MAPPING_START_TOKEN";
    case yaml_FLOW_MAPPING_END_TOKEN: return "yaml_FLOW_MAPPING_END_TOKEN";
    case yaml_BLOCK_ENTRY_TOKEN: return "yaml_BLOCK_ENTRY_TOKEN";
    case yaml_FLOW_ENTRY_TOKEN: return "yaml_FLOW_ENTRY_TOKEN";
    case yaml_KEY_TOKEN: return "yaml_KEY_TOKEN";
    case yaml_VALUE_TOKEN: return "yaml_VALUE_TOKEN";
    case yaml_ALIAS_TOKEN: return "yaml_ALIAS_TOKEN";
    case yaml_ANCHOR_TOKEN: return "yaml_ANCHOR_TOKEN";
    case yaml_TAG_TOKEN: return "yaml_TAG_TOKEN";
    case yaml_SCALAR_TOKEN: return "yaml_SCALAR_TOKEN";
    }
    return "<unknown token>";
}

std::string String(yaml_event_type_t e) {
    static constexpr std::string_view eventStrings[] = {
        "none",          "stream start", "stream end",   "document start", "document end", "alias",
        "scalar",        "sequence start", "sequence end", "mapping start",  "mapping end",  "tail comment",
    };
    if (e < 0 || static_cast<std::size_t>(e) >= std::size(eventStrings)) return std::format("unknown event {}", int(e));
    return std::string(eventStrings[e]);
}

std::string_view String(yaml_parser_state_t ps) {
    switch (ps) {
    case yaml_PARSE_STREAM_START_STATE: return "yaml_PARSE_STREAM_START_STATE";
    case yaml_PARSE_IMPLICIT_DOCUMENT_START_STATE: return "yaml_PARSE_IMPLICIT_DOCUMENT_START_STATE";
    case yaml_PARSE_DOCUMENT_START_STATE: return "yaml_PARSE_DOCUMENT_START_STATE";
    case yaml_PARSE_DOCUMENT_CONTENT_STATE: return "yaml_PARSE_DOCUMENT_CONTENT_STATE";
    case yaml_PARSE_DOCUMENT_END_STATE: return "yaml_PARSE_DOCUMENT_END_STATE";
    case yaml_PARSE_BLOCK_NODE_STATE: return "yaml_PARSE_BLOCK_NODE_STATE";
    case yaml_PARSE_BLOCK_NODE_OR_INDENTLESS_SEQUENCE_STATE: return "yaml_PARSE_BLOCK_NODE_OR_INDENTLESS_SEQUENCE_STATE";
    case yaml_PARSE_FLOW_NODE_STATE: return "yaml_PARSE_FLOW_NODE_STATE";
    case yaml_PARSE_BLOCK_SEQUENCE_FIRST_ENTRY_STATE: return "yaml_PARSE_BLOCK_SEQUENCE_FIRST_ENTRY_STATE";
    case yaml_PARSE_BLOCK_SEQUENCE_ENTRY_STATE: return "yaml_PARSE_BLOCK_SEQUENCE_ENTRY_STATE";
    case yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE: return "yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE";
    case yaml_PARSE_BLOCK_MAPPING_FIRST_KEY_STATE: return "yaml_PARSE_BLOCK_MAPPING_FIRST_KEY_STATE";
    case yaml_PARSE_BLOCK_MAPPING_KEY_STATE: return "yaml_PARSE_BLOCK_MAPPING_KEY_STATE";
    case yaml_PARSE_BLOCK_MAPPING_VALUE_STATE: return "yaml_PARSE_BLOCK_MAPPING_VALUE_STATE";
    case yaml_PARSE_FLOW_SEQUENCE_FIRST_ENTRY_STATE: return "yaml_PARSE_FLOW_SEQUENCE_FIRST_ENTRY_STATE";
    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_STATE: return "yaml_PARSE_FLOW_SEQUENCE_ENTRY_STATE";
    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_KEY_STATE: return "yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_KEY_STATE";
    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE_STATE: return "yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE_STATE";
    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_END_STATE: return "yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_END_STATE";
    case yaml_PARSE_FLOW_MAPPING_FIRST_KEY_STATE: return "yaml_PARSE_FLOW_MAPPING_FIRST_KEY_STATE";
    case yaml_PARSE_FLOW_MAPPING_KEY_STATE: return "yaml_PARSE_FLOW_MAPPING_KEY_STATE";
    case yaml_PARSE_FLOW_MAPPING_VALUE_STATE: return "yaml_PARSE_FLOW_MAPPING_VALUE_STATE";
    case yaml_PARSE_FLOW_MAPPING_EMPTY_VALUE_STATE: return "yaml_PARSE_FLOW_MAPPING_EMPTY_VALUE_STATE";
    case yaml_PARSE_END_STATE: return "yaml_PARSE_END_STATE";
    }
    return "<unknown parser state>";
}

void yaml_insert_token(yaml_parser_t* parser, int pos, yaml_token_t* token) {
    // fmt.Println("yaml_insert_token", "pos:", pos, "typ:", token.typ, "head:", parser.tokens_head, "len:", len(parser.tokens))

    // Check if we can move the queue at the beginning of the buffer.
    if (parser->tokens_head > 0 && parser->tokens.size() == parser->tokens.capacity()) {
        if (static_cast<std::size_t>(parser->tokens_head) != parser->tokens.size()) {
            std::move(parser->tokens.begin() + parser->tokens_head, parser->tokens.end(), parser->tokens.begin());
        }
        parser->tokens.resize(parser->tokens.size() - parser->tokens_head);
        parser->tokens_head = 0;
    }
    parser->tokens.push_back(*token);
    if (pos < 0) return;
    std::move_backward(parser->tokens.begin() + parser->tokens_head + pos, parser->tokens.end() - 1, parser->tokens.end());
    parser->tokens[parser->tokens_head + pos] = *token;
}

// Create a new parser object.
bool yaml_parser_initialize(yaml_parser_t* parser) {
    *parser = yaml_parser_t{};
    parser->raw_buffer.reserve(input_raw_buffer_size);
    parser->buffer.reserve(input_buffer_size);
    return true;
}

// Destroy a parser object.
void yaml_parser_delete(yaml_parser_t* parser) { *parser = yaml_parser_t{}; }

// String read handler.
static std::pair<int, error> yaml_string_read_handler(yaml_parser_t* parser, char* buffer, int n) {
    if (static_cast<std::size_t>(parser->input_pos) == parser->input.size()) return {0, io::EOF_};
    int k = static_cast<int>(std::min<std::size_t>(n, parser->input.size() - parser->input_pos));
    std::memcpy(buffer, parser->input.data() + parser->input_pos, static_cast<std::size_t>(k));
    parser->input_pos += k;
    return {k, nullptr};
}

// Reader read handler.
static std::pair<int, error> yaml_reader_read_handler(yaml_parser_t* parser, char* buffer, int n) {
    auto [k, err] = parser->input_reader->Read(std::span<byte>(reinterpret_cast<byte*>(buffer), static_cast<std::size_t>(n)));
    return {static_cast<int>(k), err};
}

// Set a string input.
void yaml_parser_set_input_string(yaml_parser_t* parser, std::string_view input) {
    if (parser->read_handler != nullptr) panic("must set the input source only once");
    parser->read_handler = yaml_string_read_handler;
    parser->input = input;
    parser->input_pos = 0;
}

// Set a file input.
void yaml_parser_set_input_reader(yaml_parser_t* parser, io::Reader* r) {
    if (parser->read_handler != nullptr) panic("must set the input source only once");
    parser->read_handler = yaml_reader_read_handler;
    parser->input_reader = r;
}

// Set the source encoding.
void yaml_parser_set_encoding(yaml_parser_t* parser, yaml_encoding_t encoding) {
    if (parser->encoding != yaml_ANY_ENCODING) panic("must set the encoding only once");
    parser->encoding = encoding;
}

// Create a new emitter object.
void yaml_emitter_initialize(yaml_emitter_t* emitter) {
    *emitter = yaml_emitter_t{};
    emitter->buffer.assign(output_buffer_size, '\0');
    emitter->raw_buffer.reserve(output_raw_buffer_size);
    emitter->states.reserve(initial_stack_size);
    emitter->events.reserve(initial_queue_size);
    emitter->best_width = -1;
}

// Destroy an emitter object.
void yaml_emitter_delete(yaml_emitter_t* emitter) { *emitter = yaml_emitter_t{}; }

// String write handler.
static error yaml_string_write_handler(yaml_emitter_t* emitter, std::string_view buffer) {
    emitter->output_buffer->append(buffer);
    return nullptr;
}

// yaml_writer_write_handler uses emitter.output_writer to write the
// emitted text.
static error yaml_writer_write_handler(yaml_emitter_t* emitter, std::string_view buffer) {
    auto [n, err] = emitter->output_writer->Write(as_bytes(buffer));
    return err;
}

// Set a string output.
void yaml_emitter_set_output_string(yaml_emitter_t* emitter, std::string* output_buffer) {
    if (emitter->write_handler != nullptr) panic("must set the output target only once");
    emitter->write_handler = yaml_string_write_handler;
    emitter->output_buffer = output_buffer;
}

// Set a file output.
void yaml_emitter_set_output_writer(yaml_emitter_t* emitter, io::Writer* w) {
    if (emitter->write_handler != nullptr) panic("must set the output target only once");
    emitter->write_handler = yaml_writer_write_handler;
    emitter->output_writer = w;
}

// Set the output encoding.
void yaml_emitter_set_encoding(yaml_emitter_t* emitter, yaml_encoding_t encoding) {
    if (emitter->encoding != yaml_ANY_ENCODING) panic("must set the output encoding only once");
    emitter->encoding = encoding;
}

// Set the canonical output style.
void yaml_emitter_set_canonical(yaml_emitter_t* emitter, bool canonical) { emitter->canonical = canonical; }

// Set the indentation increment.
void yaml_emitter_set_indent(yaml_emitter_t* emitter, int indent) {
    if (indent < 2 || indent > 9) indent = 2;
    emitter->best_indent = indent;
}

// Set the preferred line width.
void yaml_emitter_set_width(yaml_emitter_t* emitter, int width) {
    if (width < 0) width = -1;
    emitter->best_width = width;
}

// Set if unescaped non-ASCII characters are allowed.
void yaml_emitter_set_unicode(yaml_emitter_t* emitter, bool unicode) { emitter->unicode = unicode; }

// Set the preferred line break character.
void yaml_emitter_set_break(yaml_emitter_t* emitter, yaml_break_t line_break) { emitter->line_break = line_break; }

// Create STREAM-START.
void yaml_stream_start_event_initialize(yaml_event_t* event, yaml_encoding_t encoding) {
    *event = yaml_event_t{};
    event->typ = yaml_STREAM_START_EVENT;
    event->encoding = encoding;
}

// Create STREAM-END.
void yaml_stream_end_event_initialize(yaml_event_t* event) {
    *event = yaml_event_t{};
    event->typ = yaml_STREAM_END_EVENT;
}

// Create DOCUMENT-START.
void yaml_document_start_event_initialize(yaml_event_t* event, std::optional<yaml_version_directive_t> version_directive,
                                          std::vector<yaml_tag_directive_t> tag_directives, bool implicit) {
    *event = yaml_event_t{};
    event->typ = yaml_DOCUMENT_START_EVENT;
    event->version_directive = version_directive;
    event->tag_directives = std::move(tag_directives);
    event->implicit = implicit;
}

// Create DOCUMENT-END.
void yaml_document_end_event_initialize(yaml_event_t* event, bool implicit) {
    *event = yaml_event_t{};
    event->typ = yaml_DOCUMENT_END_EVENT;
    event->implicit = implicit;
}

// Create ALIAS.
bool yaml_alias_event_initialize(yaml_event_t* event, std::string anchor) {
    *event = yaml_event_t{};
    event->typ = yaml_ALIAS_EVENT;
    event->anchor = std::move(anchor);
    return true;
}

// Create SCALAR.
bool yaml_scalar_event_initialize(yaml_event_t* event, std::string anchor, std::string tag, std::string value,
                                  bool plain_implicit, bool quoted_implicit, yaml_scalar_style_t style) {
    *event = yaml_event_t{};
    event->typ = yaml_SCALAR_EVENT;
    event->anchor = std::move(anchor);
    event->tag = std::move(tag);
    event->value = std::move(value);
    event->implicit = plain_implicit;
    event->quoted_implicit = quoted_implicit;
    event->style = yaml_style_t(style);
    return true;
}

// Create SEQUENCE-START.
bool yaml_sequence_start_event_initialize(yaml_event_t* event, std::string anchor, std::string tag, bool implicit,
                                          yaml_sequence_style_t style) {
    *event = yaml_event_t{};
    event->typ = yaml_SEQUENCE_START_EVENT;
    event->anchor = std::move(anchor);
    event->tag = std::move(tag);
    event->implicit = implicit;
    event->style = yaml_style_t(style);
    return true;
}

// Create SEQUENCE-END.
bool yaml_sequence_end_event_initialize(yaml_event_t* event) {
    *event = yaml_event_t{};
    event->typ = yaml_SEQUENCE_END_EVENT;
    return true;
}

// Create MAPPING-START.
void yaml_mapping_start_event_initialize(yaml_event_t* event, std::string anchor, std::string tag, bool implicit,
                                         yaml_mapping_style_t style) {
    *event = yaml_event_t{};
    event->typ = yaml_MAPPING_START_EVENT;
    event->anchor = std::move(anchor);
    event->tag = std::move(tag);
    event->implicit = implicit;
    event->style = yaml_style_t(style);
}

// Create MAPPING-END.
void yaml_mapping_end_event_initialize(yaml_event_t* event) {
    *event = yaml_event_t{};
    event->typ = yaml_MAPPING_END_EVENT;
}

// Destroy an event object.
void yaml_event_delete(yaml_event_t* event) { *event = yaml_event_t{}; }

}  // namespace gopp::yaml
