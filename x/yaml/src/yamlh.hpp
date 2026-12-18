// The libyaml port's types and helpers: go.yaml.in/yaml/v3 v3.0.5's
// yamlh.go, yamlprivateh.go and the declarations of apic.go, readerc.go,
// scannerc.go, parserc.go, emitterc.go and writerc.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
//
// The names are Go's, which are libyaml's. Go's []byte is std::string here
// (nil and empty are the same: the code only tests lengths), Go's int is
// int, and a buffer's bytes are read with at(), which reads them unsigned
// and panics past the end, as Go's index would.
#pragma once

#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/string.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gopp::yaml {

// A byte of b, unsigned; an index out of range panics, as in Go.
inline std::uint8_t at(const std::string& b, int i) {
    if (static_cast<std::size_t>(i) >= b.size()) [[unlikely]]
        panic("runtime error: index out of range");
    return static_cast<std::uint8_t>(b[static_cast<std::size_t>(i)]);
}

// The version directive data.
struct yaml_version_directive_t {
    std::int8_t major = 0;  // The major version number.
    std::int8_t minor = 0;  // The minor version number.
};

// The tag directive data.
struct yaml_tag_directive_t {
    std::string handle;  // The tag handle.
    std::string prefix;  // The tag prefix.
};

enum yaml_encoding_t : int {
    yaml_ANY_ENCODING,      // Let the parser choose the encoding.
    yaml_UTF8_ENCODING,     // The default UTF-8 encoding.
    yaml_UTF16LE_ENCODING,  // The UTF-16-LE encoding with BOM.
    yaml_UTF16BE_ENCODING,  // The UTF-16-BE encoding with BOM.
};

enum yaml_break_t : int {
    yaml_ANY_BREAK,   // Let the parser choose the break type.
    yaml_CR_BREAK,    // Use CR for line breaks (Mac style).
    yaml_LN_BREAK,    // Use LN for line breaks (Unix style).
    yaml_CRLN_BREAK,  // Use CR LN for line breaks (DOS style).
};

enum yaml_error_type_t : int {
    yaml_NO_ERROR,        // No error is produced.
    yaml_MEMORY_ERROR,    // Cannot allocate or reallocate a block of memory.
    yaml_READER_ERROR,    // Cannot read or decode the input stream.
    yaml_SCANNER_ERROR,   // Cannot scan the input stream.
    yaml_PARSER_ERROR,    // Cannot parse the input stream.
    yaml_COMPOSER_ERROR,  // Cannot compose a YAML document.
    yaml_WRITER_ERROR,    // Cannot write to the output stream.
    yaml_EMITTER_ERROR,   // Cannot emit a YAML stream.
};

// The pointer position.
struct yaml_mark_t {
    int index = 0;   // The position index.
    int line = 0;    // The position line.
    int column = 0;  // The position column.
};

using yaml_style_t = std::int8_t;

enum yaml_scalar_style_t : yaml_style_t {
    yaml_ANY_SCALAR_STYLE = 0,                 // Let the emitter choose the style.
    yaml_PLAIN_SCALAR_STYLE = 1 << 1,          // The plain scalar style.
    yaml_SINGLE_QUOTED_SCALAR_STYLE = 1 << 2,  // The single-quoted scalar style.
    yaml_DOUBLE_QUOTED_SCALAR_STYLE = 1 << 3,  // The double-quoted scalar style.
    yaml_LITERAL_SCALAR_STYLE = 1 << 4,        // The literal scalar style.
    yaml_FOLDED_SCALAR_STYLE = 1 << 5,         // The folded scalar style.
};

enum yaml_sequence_style_t : yaml_style_t {
    yaml_ANY_SEQUENCE_STYLE,    // Let the emitter choose the style.
    yaml_BLOCK_SEQUENCE_STYLE,  // The block sequence style.
    yaml_FLOW_SEQUENCE_STYLE,   // The flow sequence style.
};

enum yaml_mapping_style_t : yaml_style_t {
    yaml_ANY_MAPPING_STYLE,    // Let the emitter choose the style.
    yaml_BLOCK_MAPPING_STYLE,  // The block mapping style.
    yaml_FLOW_MAPPING_STYLE,   // The flow mapping style.
};

enum yaml_token_type_t : int {
    yaml_NO_TOKEN,  // An empty token.

    yaml_STREAM_START_TOKEN,  // A STREAM-START token.
    yaml_STREAM_END_TOKEN,    // A STREAM-END token.

    yaml_VERSION_DIRECTIVE_TOKEN,  // A VERSION-DIRECTIVE token.
    yaml_TAG_DIRECTIVE_TOKEN,      // A TAG-DIRECTIVE token.
    yaml_DOCUMENT_START_TOKEN,     // A DOCUMENT-START token.
    yaml_DOCUMENT_END_TOKEN,       // A DOCUMENT-END token.

    yaml_BLOCK_SEQUENCE_START_TOKEN,  // A BLOCK-SEQUENCE-START token.
    yaml_BLOCK_MAPPING_START_TOKEN,   // A BLOCK-SEQUENCE-END token.
    yaml_BLOCK_END_TOKEN,             // A BLOCK-END token.

    yaml_FLOW_SEQUENCE_START_TOKEN,  // A FLOW-SEQUENCE-START token.
    yaml_FLOW_SEQUENCE_END_TOKEN,    // A FLOW-SEQUENCE-END token.
    yaml_FLOW_MAPPING_START_TOKEN,   // A FLOW-MAPPING-START token.
    yaml_FLOW_MAPPING_END_TOKEN,     // A FLOW-MAPPING-END token.

    yaml_BLOCK_ENTRY_TOKEN,  // A BLOCK-ENTRY token.
    yaml_FLOW_ENTRY_TOKEN,   // A FLOW-ENTRY token.
    yaml_KEY_TOKEN,          // A KEY token.
    yaml_VALUE_TOKEN,        // A VALUE token.

    yaml_ALIAS_TOKEN,   // An ALIAS token.
    yaml_ANCHOR_TOKEN,  // An ANCHOR token.
    yaml_TAG_TOKEN,     // A TAG token.
    yaml_SCALAR_TOKEN,  // A SCALAR token.
};

std::string_view String(yaml_token_type_t tt);

// The token structure.
struct yaml_token_t {
    // The token type.
    yaml_token_type_t typ = yaml_NO_TOKEN;

    // The start/end of the token.
    yaml_mark_t start_mark, end_mark;

    // The stream encoding (for yaml_STREAM_START_TOKEN).
    yaml_encoding_t encoding = yaml_ANY_ENCODING;

    // The alias/anchor/scalar value or tag/tag directive handle
    // (for yaml_ALIAS_TOKEN, yaml_ANCHOR_TOKEN, yaml_SCALAR_TOKEN, yaml_TAG_TOKEN, yaml_TAG_DIRECTIVE_TOKEN).
    std::string value;

    // The tag suffix (for yaml_TAG_TOKEN).
    std::string suffix;

    // The tag directive prefix (for yaml_TAG_DIRECTIVE_TOKEN).
    std::string prefix;

    // The scalar style (for yaml_SCALAR_TOKEN).
    yaml_scalar_style_t style = yaml_ANY_SCALAR_STYLE;

    // The version directive major/minor (for yaml_VERSION_DIRECTIVE_TOKEN).
    std::int8_t major = 0, minor = 0;
};

enum yaml_event_type_t : std::int8_t {
    yaml_NO_EVENT,  // An empty event.

    yaml_STREAM_START_EVENT,    // A STREAM-START event.
    yaml_STREAM_END_EVENT,      // A STREAM-END event.
    yaml_DOCUMENT_START_EVENT,  // A DOCUMENT-START event.
    yaml_DOCUMENT_END_EVENT,    // A DOCUMENT-END event.
    yaml_ALIAS_EVENT,           // An ALIAS event.
    yaml_SCALAR_EVENT,          // A SCALAR event.
    yaml_SEQUENCE_START_EVENT,  // A SEQUENCE-START event.
    yaml_SEQUENCE_END_EVENT,    // A SEQUENCE-END event.
    yaml_MAPPING_START_EVENT,   // A MAPPING-START event.
    yaml_MAPPING_END_EVENT,     // A MAPPING-END event.
    yaml_TAIL_COMMENT_EVENT,
};

std::string String(yaml_event_type_t e);

// The event structure.
struct yaml_event_t {
    // The event type.
    yaml_event_type_t typ = yaml_NO_EVENT;

    // The start and end of the event.
    yaml_mark_t start_mark, end_mark;

    // The document encoding (for yaml_STREAM_START_EVENT).
    yaml_encoding_t encoding = yaml_ANY_ENCODING;

    // The version directive (for yaml_DOCUMENT_START_EVENT).
    std::optional<yaml_version_directive_t> version_directive;

    // The list of tag directives (for yaml_DOCUMENT_START_EVENT).
    std::vector<yaml_tag_directive_t> tag_directives;

    // The comments
    std::string head_comment;
    std::string line_comment;
    std::string foot_comment;
    std::string tail_comment;

    // The anchor (for yaml_SCALAR_EVENT, yaml_SEQUENCE_START_EVENT, yaml_MAPPING_START_EVENT, yaml_ALIAS_EVENT).
    std::string anchor;

    // The tag (for yaml_SCALAR_EVENT, yaml_SEQUENCE_START_EVENT, yaml_MAPPING_START_EVENT).
    std::string tag;

    // The scalar value (for yaml_SCALAR_EVENT).
    std::string value;

    // Is the document start/end indicator implicit, or the tag optional?
    // (for yaml_DOCUMENT_START_EVENT, yaml_DOCUMENT_END_EVENT, yaml_SEQUENCE_START_EVENT, yaml_MAPPING_START_EVENT, yaml_SCALAR_EVENT).
    bool implicit = false;

    // Is the tag optional for any non-plain style? (for yaml_SCALAR_EVENT).
    bool quoted_implicit = false;

    // The style (for yaml_SCALAR_EVENT, yaml_SEQUENCE_START_EVENT, yaml_MAPPING_START_EVENT).
    yaml_style_t style = 0;

    yaml_scalar_style_t scalar_style() const { return static_cast<yaml_scalar_style_t>(style); }
    yaml_sequence_style_t sequence_style() const { return static_cast<yaml_sequence_style_t>(style); }
    yaml_mapping_style_t mapping_style() const { return static_cast<yaml_mapping_style_t>(style); }
};

// Tags
inline constexpr std::string_view yaml_NULL_TAG = "tag:yaml.org,2002:null";            // The tag !!null with the only possible value: null.
inline constexpr std::string_view yaml_BOOL_TAG = "tag:yaml.org,2002:bool";            // The tag !!bool with the values: true and false.
inline constexpr std::string_view yaml_STR_TAG = "tag:yaml.org,2002:str";              // The tag !!str for string values.
inline constexpr std::string_view yaml_INT_TAG = "tag:yaml.org,2002:int";              // The tag !!int for integer values.
inline constexpr std::string_view yaml_FLOAT_TAG = "tag:yaml.org,2002:float";          // The tag !!float for float values.
inline constexpr std::string_view yaml_TIMESTAMP_TAG = "tag:yaml.org,2002:timestamp";  // The tag !!timestamp for date and time values.

inline constexpr std::string_view yaml_SEQ_TAG = "tag:yaml.org,2002:seq";  // The tag !!seq is used to denote sequences.
inline constexpr std::string_view yaml_MAP_TAG = "tag:yaml.org,2002:map";  // The tag !!map is used to denote mapping.

// Not in original libyaml.
inline constexpr std::string_view yaml_BINARY_TAG = "tag:yaml.org,2002:binary";
inline constexpr std::string_view yaml_MERGE_TAG = "tag:yaml.org,2002:merge";

inline constexpr std::string_view yaml_DEFAULT_SCALAR_TAG = yaml_STR_TAG;    // The default scalar tag is !!str.
inline constexpr std::string_view yaml_DEFAULT_SEQUENCE_TAG = yaml_SEQ_TAG;  // The default sequence tag is !!seq.
inline constexpr std::string_view yaml_DEFAULT_MAPPING_TAG = yaml_MAP_TAG;   // The default mapping tag is !!map.

struct yaml_parser_t;
struct yaml_emitter_t;

// The prototype of a read handler: fills buffer[0, n) and returns the
// number of bytes read, or an error (io::EOF_ at the end).
using yaml_read_handler_t = std::pair<int, error> (*)(yaml_parser_t* parser, char* buffer, int n);

// This structure holds information about a potential simple key.
struct yaml_simple_key_t {
    bool possible = false;   // Is a simple key possible?
    bool required = false;   // Is a simple key required?
    int token_number = 0;    // The number of the token.
    yaml_mark_t mark;        // The position mark.
};

// The states of the parser.
enum yaml_parser_state_t : int {
    yaml_PARSE_STREAM_START_STATE,

    yaml_PARSE_IMPLICIT_DOCUMENT_START_STATE,            // Expect the beginning of an implicit document.
    yaml_PARSE_DOCUMENT_START_STATE,                     // Expect DOCUMENT-START.
    yaml_PARSE_DOCUMENT_CONTENT_STATE,                   // Expect the content of a document.
    yaml_PARSE_DOCUMENT_END_STATE,                       // Expect DOCUMENT-END.
    yaml_PARSE_BLOCK_NODE_STATE,                         // Expect a block node.
    yaml_PARSE_BLOCK_NODE_OR_INDENTLESS_SEQUENCE_STATE,  // Expect a block node or indentless sequence.
    yaml_PARSE_FLOW_NODE_STATE,                          // Expect a flow node.
    yaml_PARSE_BLOCK_SEQUENCE_FIRST_ENTRY_STATE,         // Expect the first entry of a block sequence.
    yaml_PARSE_BLOCK_SEQUENCE_ENTRY_STATE,               // Expect an entry of a block sequence.
    yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE,          // Expect an entry of an indentless sequence.
    yaml_PARSE_BLOCK_MAPPING_FIRST_KEY_STATE,            // Expect the first key of a block mapping.
    yaml_PARSE_BLOCK_MAPPING_KEY_STATE,                  // Expect a block mapping key.
    yaml_PARSE_BLOCK_MAPPING_VALUE_STATE,                // Expect a block mapping value.
    yaml_PARSE_FLOW_SEQUENCE_FIRST_ENTRY_STATE,          // Expect the first entry of a flow sequence.
    yaml_PARSE_FLOW_SEQUENCE_ENTRY_STATE,                // Expect an entry of a flow sequence.
    yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_KEY_STATE,    // Expect a key of an ordered mapping.
    yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE_STATE,  // Expect a value of an ordered mapping.
    yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_END_STATE,    // Expect the and of an ordered mapping entry.
    yaml_PARSE_FLOW_MAPPING_FIRST_KEY_STATE,             // Expect the first key of a flow mapping.
    yaml_PARSE_FLOW_MAPPING_KEY_STATE,                   // Expect a key of a flow mapping.
    yaml_PARSE_FLOW_MAPPING_VALUE_STATE,                 // Expect a value of a flow mapping.
    yaml_PARSE_FLOW_MAPPING_EMPTY_VALUE_STATE,           // Expect an empty value of a flow mapping.
    yaml_PARSE_END_STATE,                                // Expect nothing.
};

std::string_view String(yaml_parser_state_t ps);

// This structure holds aliases data.
struct yaml_alias_data_t {
    std::string anchor;  // The anchor.
    int index = 0;       // The node id.
    yaml_mark_t mark;    // The anchor mark.
};

struct yaml_comment_t {
    yaml_mark_t scan_mark;   // Position where scanning for comments started
    yaml_mark_t token_mark;  // Position after which tokens will be associated with this comment
    yaml_mark_t start_mark;  // Position of '#' comment mark
    yaml_mark_t end_mark;    // Position where comment terminated

    std::string head;
    std::string line;
    std::string foot;
};

// The parser structure.
//
// All members are internal. Manage the structure using the
// yaml_parser_ family of functions.
struct yaml_parser_t {
    // Error handling

    yaml_error_type_t error = yaml_NO_ERROR;  // Error type.

    std::string problem;  // Error description.

    // The byte about which the problem occurred.
    int problem_offset = 0;
    int problem_value = 0;
    yaml_mark_t problem_mark;

    // The error context.
    std::string context;
    yaml_mark_t context_mark;

    // Reader stuff

    yaml_read_handler_t read_handler = nullptr;  // Read handler.

    io::Reader* input_reader = nullptr;  // File input data.
    std::string_view input;              // String input data.
    int input_pos = 0;

    bool eof = false;  // EOF flag

    std::string buffer;   // The working buffer.
    int buffer_pos = 0;   // The current position of the buffer.

    int unread = 0;  // The number of unread characters in the buffer.

    int newlines = 0;  // The number of line breaks since last non-break/non-blank character

    std::string raw_buffer;   // The raw buffer.
    int raw_buffer_pos = 0;   // The current position of the buffer.

    yaml_encoding_t encoding = yaml_ANY_ENCODING;  // The input encoding.

    int offset = 0;    // The offset of the current position (in bytes).
    yaml_mark_t mark;  // The mark of the current position.

    // Comments

    std::string head_comment;  // The current head comments
    std::string line_comment;  // The current line comments
    std::string foot_comment;  // The current foot comments
    std::string tail_comment;  // Foot comment that happens at the end of a block.
    std::string stem_comment;  // Comment in item preceding a nested structure (list inside list item, etc)

    std::vector<yaml_comment_t> comments;  // The folded comments for all parsed tokens
    int comments_head = 0;

    // Scanner stuff

    bool stream_start_produced = false;  // Have we started to scan the input stream?
    bool stream_end_produced = false;    // Have we reached the end of the input stream?

    int flow_level = 0;  // The number of unclosed '[' and '{' indicators.

    std::vector<yaml_token_t> tokens;  // The tokens queue.
    int tokens_head = 0;               // The head of the tokens queue.
    int tokens_parsed = 0;             // The number of tokens fetched from the queue.
    bool token_available = false;      // Does the tokens queue contain a token ready for dequeueing.

    int indent = 0;            // The current indentation level.
    std::vector<int> indents;  // The indentation levels stack.

    bool simple_key_allowed = false;                    // May a simple key occur at the current position?
    std::vector<yaml_simple_key_t> simple_keys;         // The stack of simple keys.
    std::unordered_map<int, int> simple_keys_by_tok;    // possible simple_key indexes indexed by token_number

    // Parser stuff

    yaml_parser_state_t state = yaml_PARSE_STREAM_START_STATE;  // The current parser state.
    std::vector<yaml_parser_state_t> states;                    // The parser states stack.
    std::vector<yaml_mark_t> marks;                             // The stack of marks.
    std::vector<yaml_tag_directive_t> tag_directives;           // The list of TAG directives.

    // Dumper stuff

    std::vector<yaml_alias_data_t> aliases;  // The alias data.
};

// The prototype of a write handler: writes buffer, or returns an error.
using yaml_write_handler_t = error (*)(yaml_emitter_t* emitter, std::string_view buffer);

enum yaml_emitter_state_t : int {
    // Expect STREAM-START.
    yaml_EMIT_STREAM_START_STATE,

    yaml_EMIT_FIRST_DOCUMENT_START_STATE,        // Expect the first DOCUMENT-START or STREAM-END.
    yaml_EMIT_DOCUMENT_START_STATE,              // Expect DOCUMENT-START or STREAM-END.
    yaml_EMIT_DOCUMENT_CONTENT_STATE,            // Expect the content of a document.
    yaml_EMIT_DOCUMENT_END_STATE,                // Expect DOCUMENT-END.
    yaml_EMIT_FLOW_SEQUENCE_FIRST_ITEM_STATE,    // Expect the first item of a flow sequence.
    yaml_EMIT_FLOW_SEQUENCE_TRAIL_ITEM_STATE,    // Expect the next item of a flow sequence, with the comma already written out
    yaml_EMIT_FLOW_SEQUENCE_ITEM_STATE,          // Expect an item of a flow sequence.
    yaml_EMIT_FLOW_MAPPING_FIRST_KEY_STATE,      // Expect the first key of a flow mapping.
    yaml_EMIT_FLOW_MAPPING_TRAIL_KEY_STATE,      // Expect the next key of a flow mapping, with the comma already written out
    yaml_EMIT_FLOW_MAPPING_KEY_STATE,            // Expect a key of a flow mapping.
    yaml_EMIT_FLOW_MAPPING_SIMPLE_VALUE_STATE,   // Expect a value for a simple key of a flow mapping.
    yaml_EMIT_FLOW_MAPPING_VALUE_STATE,          // Expect a value of a flow mapping.
    yaml_EMIT_BLOCK_SEQUENCE_FIRST_ITEM_STATE,   // Expect the first item of a block sequence.
    yaml_EMIT_BLOCK_SEQUENCE_ITEM_STATE,         // Expect an item of a block sequence.
    yaml_EMIT_BLOCK_MAPPING_FIRST_KEY_STATE,     // Expect the first key of a block mapping.
    yaml_EMIT_BLOCK_MAPPING_KEY_STATE,           // Expect the key of a block mapping.
    yaml_EMIT_BLOCK_MAPPING_SIMPLE_VALUE_STATE,  // Expect a value for a simple key of a block mapping.
    yaml_EMIT_BLOCK_MAPPING_VALUE_STATE,         // Expect a value of a block mapping.
    yaml_EMIT_END_STATE,                         // Expect nothing.
};

// The emitter structure.
//
// All members are internal. Manage the structure using the yaml_emitter_
// family of functions.
struct yaml_emitter_t {
    // Error handling

    yaml_error_type_t error = yaml_NO_ERROR;  // Error type.
    std::string problem;                      // Error description.

    // Writer stuff

    yaml_write_handler_t write_handler = nullptr;  // Write handler.

    std::string* output_buffer = nullptr;  // String output data.
    io::Writer* output_writer = nullptr;   // File output data.

    std::string buffer;   // The working buffer.
    int buffer_pos = 0;   // The current position of the buffer.

    std::string raw_buffer;   // The raw buffer.
    int raw_buffer_pos = 0;   // The current position of the buffer.

    yaml_encoding_t encoding = yaml_ANY_ENCODING;  // The stream encoding.

    // Emitter stuff

    bool canonical = false;                 // If the output is in the canonical style?
    int best_indent = 0;                    // The number of indentation spaces.
    int best_width = 0;                     // The preferred width of the output lines.
    bool unicode = false;                   // Allow unescaped non-ASCII characters?
    yaml_break_t line_break = yaml_ANY_BREAK;  // The preferred line break.

    yaml_emitter_state_t state = yaml_EMIT_STREAM_START_STATE;  // The current emitter state.
    std::vector<yaml_emitter_state_t> states;                   // The stack of states.

    std::vector<yaml_event_t> events;  // The event queue.
    int events_head = 0;               // The head of the event queue.

    std::vector<int> indents;  // The stack of indentation levels.

    std::vector<yaml_tag_directive_t> tag_directives;  // The list of tag directives.

    int indent = 0;  // The current indentation level.

    bool compact_sequence_indent = false;  // Is '- ' is considered part of the indentation for sequence elements?

    int flow_level = 0;  // The current flow level.

    bool root_context = false;        // Is it the document root context?
    bool sequence_context = false;    // Is it a sequence context?
    bool mapping_context = false;     // Is it a mapping context?
    bool simple_key_context = false;  // Is it a simple mapping key context?

    int line = 0;             // The current line.
    int column = 0;           // The current column.
    bool whitespace = false;  // If the last character was a whitespace?
    bool indention = false;   // If the last character was an indentation character (' ', '-', '?', ':')?
    bool open_ended = false;  // If an explicit document end is required?

    bool space_above = false;  // Is there's an empty line above?
    int foot_indent = 0;       // The indent used to write the foot comment above, or -1 if none.

    // Anchor analysis.
    struct {
        std::string anchor;  // The anchor value.
        bool alias = false;  // Is it an alias?
    } anchor_data;

    // Tag analysis.
    struct {
        std::string handle;  // The tag handle.
        std::string suffix;  // The tag suffix.
    } tag_data;

    // Scalar analysis.
    struct {
        std::string value;                               // The scalar value.
        bool multiline = false;                          // Does the scalar contain line breaks?
        bool flow_plain_allowed = false;                 // Can the scalar be expessed in the flow plain style?
        bool block_plain_allowed = false;                // Can the scalar be expressed in the block plain style?
        bool single_quoted_allowed = false;              // Can the scalar be expressed in the single quoted style?
        bool block_allowed = false;                      // Can the scalar be expressed in the literal or folded styles?
        yaml_scalar_style_t style = yaml_ANY_SCALAR_STYLE;  // The output style.
    } scalar_data;

    // Comments
    std::string head_comment;
    std::string line_comment;
    std::string foot_comment;
    std::string tail_comment;

    std::string key_line_comment;

    // Dumper stuff

    bool opened = false;  // If the stream was already opened?
    bool closed = false;  // If the stream was already closed?

    int last_anchor_id = 0;  // The last assigned anchor id.
};

// ---------------------------------------------------------------------------
// yamlprivateh.go

// The size of the input raw buffer.
inline constexpr int input_raw_buffer_size = 512;

// The size of the input buffer.
// It should be possible to decode the whole raw buffer.
inline constexpr int input_buffer_size = input_raw_buffer_size * 3;

// The size of the output buffer.
inline constexpr int output_buffer_size = 128;

// The size of the output raw buffer.
// It should be possible to encode the whole output buffer.
inline constexpr int output_raw_buffer_size = (output_buffer_size * 2 + 2);

// The size of other stacks and queues.
inline constexpr int initial_stack_size = 16;
inline constexpr int initial_queue_size = 16;
inline constexpr int initial_string_size = 16;

// Check if the character at the specified position is an alphabetical
// character, a digit, '_', or '-'.
inline bool is_alpha(const std::string& b, int i) {
    auto c = at(b, i);
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-';
}

// Check if the character at the specified position is a digit.
inline bool is_digit(const std::string& b, int i) {
    auto c = at(b, i);
    return c >= '0' && c <= '9';
}

// Get the value of a digit.
inline int as_digit(const std::string& b, int i) { return int(at(b, i)) - '0'; }

// Check if the character at the specified position is a hex-digit.
inline bool is_hex(const std::string& b, int i) {
    auto c = at(b, i);
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

// Get the value of a hex-digit.
inline int as_hex(const std::string& b, int i) {
    auto bi = at(b, i);
    if (bi >= 'A' && bi <= 'F') return int(bi) - 'A' + 10;
    if (bi >= 'a' && bi <= 'f') return int(bi) - 'a' + 10;
    return int(bi) - '0';
}

// Check if the character is ASCII.
inline bool is_ascii(const std::string& b, int i) { return at(b, i) <= 0x7F; }

// Check if the character at the start of the buffer can be printed unescaped.
inline bool is_printable(const std::string& b, int i) {
    auto c = at(b, i);
    return ((c == 0x0A) ||                                   // . == #x0A
            (c >= 0x20 && c <= 0x7E) ||                      // #x20 <= . <= #x7E
            (c == 0xC2 && at(b, i + 1) >= 0xA0) ||           // #0xA0 <= . <= #xD7FF
            (c > 0xC2 && c < 0xED) ||                        //
            (c == 0xED && at(b, i + 1) < 0xA0) ||            //
            (c == 0xEE) ||                                   //
            (c == 0xEF &&                                    // #xE000 <= . <= #xFFFD
             !(at(b, i + 1) == 0xBB && at(b, i + 2) == 0xBF) &&  // && . != #xFEFF
             !(at(b, i + 1) == 0xBF && (at(b, i + 2) == 0xBE || at(b, i + 2) == 0xBF))));
}

// Check if the character at the specified position is NUL.
inline bool is_z(const std::string& b, int i) { return at(b, i) == 0x00; }

// Check if the beginning of the buffer is a BOM.
inline bool is_bom(const std::string& b, int) { return at(b, 0) == 0xEF && at(b, 1) == 0xBB && at(b, 2) == 0xBF; }

// Check if the character at the specified position is space.
inline bool is_space(const std::string& b, int i) { return at(b, i) == ' '; }

// Check if the character at the specified position is tab.
inline bool is_tab(const std::string& b, int i) { return at(b, i) == '\t'; }

// Check if the character at the specified position is blank (space or tab).
inline bool is_blank(const std::string& b, int i) {
    auto c = at(b, i);
    return c == ' ' || c == '\t';
}

// Check if the character at the specified position is a line break.
inline bool is_break(const std::string& b, int i) {
    auto c = at(b, i);
    return (c == '\r' ||                                                       // CR (#xD)
            c == '\n' ||                                                       // LF (#xA)
            (c == 0xC2 && at(b, i + 1) == 0x85) ||                             // NEL (#x85)
            (c == 0xE2 && at(b, i + 1) == 0x80 && at(b, i + 2) == 0xA8) ||     // LS (#x2028)
            (c == 0xE2 && at(b, i + 1) == 0x80 && at(b, i + 2) == 0xA9));      // PS (#x2029)
}

inline bool is_crlf(const std::string& b, int i) { return at(b, i) == '\r' && at(b, i + 1) == '\n'; }

// Check if the character is a line break or NUL.
inline bool is_breakz(const std::string& b, int i) { return is_break(b, i) || at(b, i) == 0; }

// Check if the character is a line break, space, or NUL.
inline bool is_spacez(const std::string& b, int i) { return at(b, i) == ' ' || is_breakz(b, i); }

// Check if the character is a line break, space, tab, or NUL.
inline bool is_blankz(const std::string& b, int i) {
    auto c = at(b, i);
    return c == ' ' || c == '\t' || is_breakz(b, i);
}

// Determine the width of the character.
inline int width(std::uint8_t b) {
    // Don't replace these by a switch without first
    // confirming that it is being inlined.
    if ((b & 0x80) == 0x00) return 1;
    if ((b & 0xE0) == 0xC0) return 2;
    if ((b & 0xF0) == 0xE0) return 3;
    if ((b & 0xF8) == 0xF0) return 4;
    return 0;
}

// ---------------------------------------------------------------------------
// apic.go

void yaml_insert_token(yaml_parser_t* parser, int pos, yaml_token_t* token);
bool yaml_parser_initialize(yaml_parser_t* parser);
void yaml_parser_delete(yaml_parser_t* parser);
void yaml_parser_set_input_string(yaml_parser_t* parser, std::string_view input);
void yaml_parser_set_input_reader(yaml_parser_t* parser, io::Reader* r);
void yaml_parser_set_encoding(yaml_parser_t* parser, yaml_encoding_t encoding);
void yaml_emitter_initialize(yaml_emitter_t* emitter);
void yaml_emitter_delete(yaml_emitter_t* emitter);
void yaml_emitter_set_output_string(yaml_emitter_t* emitter, std::string* output_buffer);
void yaml_emitter_set_output_writer(yaml_emitter_t* emitter, io::Writer* w);
void yaml_emitter_set_encoding(yaml_emitter_t* emitter, yaml_encoding_t encoding);
void yaml_emitter_set_canonical(yaml_emitter_t* emitter, bool canonical);
void yaml_emitter_set_indent(yaml_emitter_t* emitter, int indent);
void yaml_emitter_set_width(yaml_emitter_t* emitter, int width);
void yaml_emitter_set_unicode(yaml_emitter_t* emitter, bool unicode);
void yaml_emitter_set_break(yaml_emitter_t* emitter, yaml_break_t line_break);
void yaml_stream_start_event_initialize(yaml_event_t* event, yaml_encoding_t encoding);
void yaml_stream_end_event_initialize(yaml_event_t* event);
void yaml_document_start_event_initialize(yaml_event_t* event, std::optional<yaml_version_directive_t> version_directive,
                                          std::vector<yaml_tag_directive_t> tag_directives, bool implicit);
void yaml_document_end_event_initialize(yaml_event_t* event, bool implicit);
bool yaml_alias_event_initialize(yaml_event_t* event, std::string anchor);
bool yaml_scalar_event_initialize(yaml_event_t* event, std::string anchor, std::string tag, std::string value,
                                  bool plain_implicit, bool quoted_implicit, yaml_scalar_style_t style);
bool yaml_sequence_start_event_initialize(yaml_event_t* event, std::string anchor, std::string tag, bool implicit,
                                          yaml_sequence_style_t style);
bool yaml_sequence_end_event_initialize(yaml_event_t* event);
void yaml_mapping_start_event_initialize(yaml_event_t* event, std::string anchor, std::string tag, bool implicit,
                                         yaml_mapping_style_t style);
void yaml_mapping_end_event_initialize(yaml_event_t* event);
void yaml_event_delete(yaml_event_t* event);

// ---------------------------------------------------------------------------
// readerc.go

bool yaml_parser_update_buffer(yaml_parser_t* parser, int length);

// ---------------------------------------------------------------------------
// scannerc.go

bool yaml_parser_fetch_more_tokens(yaml_parser_t* parser);
bool yaml_parser_scan(yaml_parser_t* parser, yaml_token_t* token);

// ---------------------------------------------------------------------------
// parserc.go

bool yaml_parser_parse(yaml_parser_t* parser, yaml_event_t* event);

// The default %TAG directives: ! and !!. The emitter uses them too.
extern const std::vector<yaml_tag_directive_t> default_tag_directives;

// ---------------------------------------------------------------------------
// emitterc.go

bool yaml_emitter_emit(yaml_emitter_t* emitter, yaml_event_t* event);

// ---------------------------------------------------------------------------
// writerc.go

bool yaml_emitter_flush(yaml_emitter_t* emitter);

}  // namespace gopp::yaml
