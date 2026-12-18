// After go.yaml.in/yaml/v3 v3.0.5's scannerc.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
//
// The scanner: it turns the input stream into tokens (see scannerc.go's
// introduction for the token grammar). read and read_line append to their
// string in place, where Go returns the grown slice; Go's deferred line
// comment scan in yaml_parser_fetch_next_token runs after the dispatch
// (yaml_parser_fetch_next_token_kind). trace, a debugging aid, is left out.
#include "yamlh.hpp"

#include <format>

namespace gopp::yaml {

// The byte at the current position plus k, unsigned.
static inline std::uint8_t B(yaml_parser_t* parser, int k = 0) { return at(parser->buffer, parser->buffer_pos + k); }

// Ensure that the buffer contains the required number of characters.
// Return true on success, false on failure (reader error or memory error).
[[maybe_unused]] static bool cache(yaml_parser_t* parser, int length) {
    // [Go] This was inlined: !cache(A, B) -> unread < B && !update(A, B)
    return parser->unread >= length || yaml_parser_update_buffer(parser, length);
}

// Advance the buffer pointer.
static void skip(yaml_parser_t* parser) {
    if (!is_blank(parser->buffer, parser->buffer_pos)) parser->newlines = 0;
    parser->mark.index++;
    parser->mark.column++;
    parser->unread--;
    parser->buffer_pos += width(at(parser->buffer, parser->buffer_pos));
}

static void skip_line(yaml_parser_t* parser) {
    if (is_crlf(parser->buffer, parser->buffer_pos)) {
        parser->mark.index += 2;
        parser->mark.column = 0;
        parser->mark.line++;
        parser->unread -= 2;
        parser->buffer_pos += 2;
        parser->newlines++;
    } else if (is_break(parser->buffer, parser->buffer_pos)) {
        parser->mark.index++;
        parser->mark.column = 0;
        parser->mark.line++;
        parser->unread--;
        parser->buffer_pos += width(at(parser->buffer, parser->buffer_pos));
        parser->newlines++;
    }
}

// Copy a character to a string buffer and advance pointers.
static void read(yaml_parser_t* parser, std::string& s) {
    if (!is_blank(parser->buffer, parser->buffer_pos)) parser->newlines = 0;
    int w = width(at(parser->buffer, parser->buffer_pos));
    if (w == 0) panic("invalid character sequence");
    if (parser->buffer_pos + w > int(parser->buffer.size())) panic("runtime error: slice bounds out of range");
    s.append(parser->buffer, std::size_t(parser->buffer_pos), std::size_t(w));
    parser->buffer_pos += w;
    parser->mark.index++;
    parser->mark.column++;
    parser->unread--;
}

// Copy a line break character to a string buffer and advance pointers.
static void read_line(yaml_parser_t* parser, std::string& s) {
    const std::string& buf = parser->buffer;
    int pos = parser->buffer_pos;
    if (at(buf, pos) == '\r' && at(buf, pos + 1) == '\n') {
        // CR LF . LF
        s.push_back('\n');
        parser->buffer_pos += 2;
        parser->mark.index++;
        parser->unread--;
    } else if (at(buf, pos) == '\r' || at(buf, pos) == '\n') {
        // CR|LF . LF
        s.push_back('\n');
        parser->buffer_pos += 1;
    } else if (at(buf, pos) == 0xC2 && at(buf, pos + 1) == 0x85) {
        // NEL . LF
        s.push_back('\n');
        parser->buffer_pos += 2;
    } else if (at(buf, pos) == 0xE2 && at(buf, pos + 1) == 0x80 && (at(buf, pos + 2) == 0xA8 || at(buf, pos + 2) == 0xA9)) {
        // LS|PS . LS|PS
        s.append(buf, std::size_t(parser->buffer_pos), std::size_t(pos + 3 - parser->buffer_pos));
        parser->buffer_pos += 3;
    } else {
        return;
    }
    parser->mark.index++;
    parser->mark.column = 0;
    parser->mark.line++;
    parser->unread--;
    parser->newlines++;
}

// Get the next token.
bool yaml_parser_scan(yaml_parser_t* parser, yaml_token_t* token) {
    // Erase the token object.
    *token = yaml_token_t{};  // [Go] Is this necessary?

    // No tokens after STREAM-END or error.
    if (parser->stream_end_produced || parser->error != yaml_NO_ERROR) return true;

    // Ensure that the tokens queue contains enough tokens.
    if (!parser->token_available) {
        if (!yaml_parser_fetch_more_tokens(parser)) return false;
    }

    // Fetch the next token from the queue.
    *token = parser->tokens[std::size_t(parser->tokens_head)];
    parser->tokens_head++;
    parser->tokens_parsed++;
    parser->token_available = false;

    if (token->typ == yaml_STREAM_END_TOKEN) parser->stream_end_produced = true;
    return true;
}

// Set the scanner error and return false.
static bool yaml_parser_set_scanner_error(yaml_parser_t* parser, std::string context, yaml_mark_t context_mark,
                                          std::string problem) {
    parser->error = yaml_SCANNER_ERROR;
    parser->context = std::move(context);
    parser->context_mark = context_mark;
    parser->problem = std::move(problem);
    parser->problem_mark = parser->mark;
    return false;
}

static bool yaml_parser_set_scanner_tag_error(yaml_parser_t* parser, bool directive, yaml_mark_t context_mark,
                                              std::string problem) {
    std::string context = "while parsing a tag";
    if (directive) context = "while parsing a %TAG directive";
    return yaml_parser_set_scanner_error(parser, std::move(context), context_mark, std::move(problem));
}

static bool yaml_parser_fetch_next_token(yaml_parser_t* parser);
static std::pair<bool, bool> yaml_simple_key_is_valid(yaml_parser_t* parser, yaml_simple_key_t* simple_key);
static bool yaml_parser_save_simple_key(yaml_parser_t* parser);
static bool yaml_parser_remove_simple_key(yaml_parser_t* parser);
static bool yaml_parser_increase_flow_level(yaml_parser_t* parser);
static bool yaml_parser_decrease_flow_level(yaml_parser_t* parser);
static bool yaml_parser_roll_indent(yaml_parser_t* parser, int column, int number, yaml_token_type_t typ, yaml_mark_t mark);
static bool yaml_parser_unroll_indent(yaml_parser_t* parser, int column, yaml_mark_t scan_mark);
static bool yaml_parser_fetch_stream_start(yaml_parser_t* parser);
static bool yaml_parser_fetch_stream_end(yaml_parser_t* parser);
static bool yaml_parser_fetch_directive(yaml_parser_t* parser);
static bool yaml_parser_fetch_document_indicator(yaml_parser_t* parser, yaml_token_type_t typ);
static bool yaml_parser_fetch_flow_collection_start(yaml_parser_t* parser, yaml_token_type_t typ);
static bool yaml_parser_fetch_flow_collection_end(yaml_parser_t* parser, yaml_token_type_t typ);
static bool yaml_parser_fetch_flow_entry(yaml_parser_t* parser);
static bool yaml_parser_fetch_block_entry(yaml_parser_t* parser);
static bool yaml_parser_fetch_key(yaml_parser_t* parser);
static bool yaml_parser_fetch_value(yaml_parser_t* parser);
static bool yaml_parser_fetch_anchor(yaml_parser_t* parser, yaml_token_type_t typ);
static bool yaml_parser_fetch_tag(yaml_parser_t* parser);
static bool yaml_parser_fetch_block_scalar(yaml_parser_t* parser, bool literal);
static bool yaml_parser_fetch_flow_scalar(yaml_parser_t* parser, bool single);
static bool yaml_parser_fetch_plain_scalar(yaml_parser_t* parser);
static bool yaml_parser_scan_to_next_token(yaml_parser_t* parser);
static bool yaml_parser_scan_directive(yaml_parser_t* parser, yaml_token_t* token);
static bool yaml_parser_scan_directive_name(yaml_parser_t* parser, yaml_mark_t start_mark, std::string* name);
static bool yaml_parser_scan_version_directive_value(yaml_parser_t* parser, yaml_mark_t start_mark, std::int8_t* major,
                                                     std::int8_t* minor);
static bool yaml_parser_scan_version_directive_number(yaml_parser_t* parser, yaml_mark_t start_mark, std::int8_t* number);
static bool yaml_parser_scan_tag_directive_value(yaml_parser_t* parser, yaml_mark_t start_mark, std::string* handle,
                                                 std::string* prefix);
static bool yaml_parser_scan_anchor(yaml_parser_t* parser, yaml_token_t* token, yaml_token_type_t typ);
static bool yaml_parser_scan_tag(yaml_parser_t* parser, yaml_token_t* token);
static bool yaml_parser_scan_tag_handle(yaml_parser_t* parser, bool directive, yaml_mark_t start_mark, std::string* handle);
static bool yaml_parser_scan_tag_uri(yaml_parser_t* parser, bool directive, const std::string& head, yaml_mark_t start_mark,
                                     std::string* uri);
static bool yaml_parser_scan_uri_escapes(yaml_parser_t* parser, bool directive, yaml_mark_t start_mark, std::string* s);
static bool yaml_parser_scan_block_scalar(yaml_parser_t* parser, yaml_token_t* token, bool literal);
static bool yaml_parser_scan_block_scalar_breaks(yaml_parser_t* parser, int* indent, std::string* breaks,
                                                 yaml_mark_t start_mark, yaml_mark_t* end_mark);
static bool yaml_parser_scan_flow_scalar(yaml_parser_t* parser, yaml_token_t* token, bool single);
static bool yaml_parser_scan_plain_scalar(yaml_parser_t* parser, yaml_token_t* token);
static bool yaml_parser_scan_line_comment(yaml_parser_t* parser, yaml_mark_t token_mark);
static bool yaml_parser_scan_comments(yaml_parser_t* parser, yaml_mark_t scan_mark);

// Ensure that the tokens queue contains at least one token which can be
// returned to the Parser.
bool yaml_parser_fetch_more_tokens(yaml_parser_t* parser) {
    // While we need more tokens to fetch, do it.
    for (;;) {
        // [Go] The comment parsing logic requires a lookahead of two tokens
        // so that foot comments may be parsed in time of associating them
        // with the tokens that are parsed before them, and also for line
        // comments to be transformed into head comments in some edge cases.
        if (parser->tokens_head < int(parser->tokens.size()) - 2) {
            // If a potential simple key is at the head position, we need to fetch
            // the next token to disambiguate it.
            auto it = parser->simple_keys_by_tok.find(parser->tokens_parsed);
            if (it == parser->simple_keys_by_tok.end()) break;
            auto [valid, ok] = yaml_simple_key_is_valid(parser, &parser->simple_keys[std::size_t(it->second)]);
            if (!ok) return false;
            if (!valid) break;
        }
        // Fetch the next token.
        if (!yaml_parser_fetch_next_token(parser)) return false;
    }

    parser->token_available = true;
    return true;
}

// The part of the dispatcher after Go's deferred line comment scan was set
// up: the flow and block indicators, anchors, tags and scalars.
static bool yaml_parser_fetch_next_token_kind(yaml_parser_t* parser) {
    const std::string& buf = parser->buffer;
    int pos = parser->buffer_pos;

    // Is it the flow sequence start indicator?
    if (at(buf, pos) == '[') return yaml_parser_fetch_flow_collection_start(parser, yaml_FLOW_SEQUENCE_START_TOKEN);

    // Is it the flow mapping start indicator?
    if (B(parser) == '{') return yaml_parser_fetch_flow_collection_start(parser, yaml_FLOW_MAPPING_START_TOKEN);

    // Is it the flow sequence end indicator?
    if (B(parser) == ']') return yaml_parser_fetch_flow_collection_end(parser, yaml_FLOW_SEQUENCE_END_TOKEN);

    // Is it the flow mapping end indicator?
    if (B(parser) == '}') return yaml_parser_fetch_flow_collection_end(parser, yaml_FLOW_MAPPING_END_TOKEN);

    // Is it the flow entry indicator?
    if (B(parser) == ',') return yaml_parser_fetch_flow_entry(parser);

    // Is it the block entry indicator?
    if (B(parser) == '-' && is_blankz(parser->buffer, parser->buffer_pos + 1)) return yaml_parser_fetch_block_entry(parser);

    // Is it the key indicator?
    if (B(parser) == '?' && (parser->flow_level > 0 || is_blankz(parser->buffer, parser->buffer_pos + 1)))
        return yaml_parser_fetch_key(parser);

    // Is it the value indicator?
    if (B(parser) == ':' && (parser->flow_level > 0 || is_blankz(parser->buffer, parser->buffer_pos + 1)))
        return yaml_parser_fetch_value(parser);

    // Is it an alias?
    if (B(parser) == '*') return yaml_parser_fetch_anchor(parser, yaml_ALIAS_TOKEN);

    // Is it an anchor?
    if (B(parser) == '&') return yaml_parser_fetch_anchor(parser, yaml_ANCHOR_TOKEN);

    // Is it a tag?
    if (B(parser) == '!') return yaml_parser_fetch_tag(parser);

    // Is it a literal scalar?
    if (B(parser) == '|' && parser->flow_level == 0) return yaml_parser_fetch_block_scalar(parser, true);

    // Is it a folded scalar?
    if (B(parser) == '>' && parser->flow_level == 0) return yaml_parser_fetch_block_scalar(parser, false);

    // Is it a single-quoted scalar?
    if (B(parser) == '\'') return yaml_parser_fetch_flow_scalar(parser, true);

    // Is it a double-quoted scalar?
    if (B(parser) == '"') return yaml_parser_fetch_flow_scalar(parser, false);

    // Is it a plain scalar?
    //
    // A plain scalar may start with any non-blank characters except
    //
    //      '-', '?', ':', ',', '[', ']', '{', '}',
    //      '#', '&', '*', '!', '|', '>', '\'', '\"',
    //      '%', '@', '`'.
    //
    // In the block context (and, for the '-' indicator, in the flow context
    // too), it may also start with the characters
    //
    //      '-', '?', ':'
    //
    // if it is followed by a non-space character.
    //
    // The last rule is more restrictive than the specification requires.
    // [Go] TODO Make this logic more reasonable.
    std::uint8_t c = B(parser);
    if (!(is_blankz(parser->buffer, parser->buffer_pos) || c == '-' || c == '?' || c == ':' || c == ',' || c == '[' ||
          c == ']' || c == '{' || c == '}' || c == '#' || c == '&' || c == '*' || c == '!' || c == '|' || c == '>' ||
          c == '\'' || c == '"' || c == '%' || c == '@' || c == '`') ||
        (c == '-' && !is_blank(parser->buffer, parser->buffer_pos + 1)) ||
        (parser->flow_level == 0 && (c == '?' || c == ':') && !is_blankz(parser->buffer, parser->buffer_pos + 1))) {
        return yaml_parser_fetch_plain_scalar(parser);
    }

    // If we don't determine the token type so far, it is an error.
    return yaml_parser_set_scanner_error(parser, "while scanning for the next token", parser->mark,
                                         "found character that cannot start any token");
}

// The dispatcher for token fetchers.
static bool yaml_parser_fetch_next_token(yaml_parser_t* parser) {
    // Ensure that the buffer is initialized.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    // Check if we just started scanning.  Fetch STREAM-START then.
    if (!parser->stream_start_produced) return yaml_parser_fetch_stream_start(parser);

    yaml_mark_t scan_mark = parser->mark;

    // Eat whitespaces and comments until we reach the next token.
    if (!yaml_parser_scan_to_next_token(parser)) return false;

    // [Go] While unrolling indents, transform the head comments of prior
    // indentation levels observed after scan_start into foot comments at
    // the respective indexes.

    // Check the indentation level against the current column.
    if (!yaml_parser_unroll_indent(parser, parser->mark.column, scan_mark)) return false;

    // Ensure that the buffer contains at least 4 characters.  4 is the length
    // of the longest indicators ('--- ' and '... ').
    if (parser->unread < 4 && !yaml_parser_update_buffer(parser, 4)) return false;

    // Is it the end of the stream?
    if (is_z(parser->buffer, parser->buffer_pos)) return yaml_parser_fetch_stream_end(parser);

    // Is it a directive?
    if (parser->mark.column == 0 && B(parser) == '%') return yaml_parser_fetch_directive(parser);

    const std::string& buf = parser->buffer;
    int pos = parser->buffer_pos;

    // Is it the document start indicator?
    if (parser->mark.column == 0 && at(buf, pos) == '-' && at(buf, pos + 1) == '-' && at(buf, pos + 2) == '-' &&
        is_blankz(buf, pos + 3)) {
        return yaml_parser_fetch_document_indicator(parser, yaml_DOCUMENT_START_TOKEN);
    }

    // Is it the document end indicator?
    if (parser->mark.column == 0 && at(buf, pos) == '.' && at(buf, pos + 1) == '.' && at(buf, pos + 2) == '.' &&
        is_blankz(buf, pos + 3)) {
        return yaml_parser_fetch_document_indicator(parser, yaml_DOCUMENT_END_TOKEN);
    }

    yaml_mark_t comment_mark = parser->mark;
    if (parser->tokens.size() > 0 &&
        ((parser->flow_level == 0 && at(buf, pos) == ':') || (parser->flow_level > 0 && at(buf, pos) == ','))) {
        // Associate any following comments with the prior token.
        comment_mark = parser->tokens.back().start_mark;
    }

    bool ok = yaml_parser_fetch_next_token_kind(parser);

    // [Go] defer func() { ... }()
    if (!ok) return ok;
    if (parser->tokens.size() > 0 && parser->tokens.back().typ == yaml_BLOCK_ENTRY_TOKEN) {
        // Sequence indicators alone have no line comments. It becomes
        // a head comment for whatever follows.
        return ok;
    }
    if (!yaml_parser_scan_line_comment(parser, comment_mark)) return false;
    return ok;
}

static std::pair<bool, bool> yaml_simple_key_is_valid(yaml_parser_t* parser, yaml_simple_key_t* simple_key) {
    if (!simple_key->possible) return {false, true};

    // The 1.2 specification says:
    //
    //     "If the ? indicator is omitted, parsing needs to see past the
    //     implicit key to recognize it as such. To limit the amount of
    //     lookahead required, the “:” indicator must appear at most 1024
    //     Unicode characters beyond the start of the key. In addition, the key
    //     is restricted to a single line."
    //
    if (simple_key->mark.line < parser->mark.line || simple_key->mark.index + 1024 < parser->mark.index) {
        // Check if the potential simple key to be removed is required.
        if (simple_key->required) {
            return {false, yaml_parser_set_scanner_error(parser, "while scanning a simple key", simple_key->mark,
                                                         "could not find expected ':'")};
        }
        simple_key->possible = false;
        return {false, true};
    }
    return {true, true};
}

// Check if a simple key may start at the current position and add it if
// needed.
static bool yaml_parser_save_simple_key(yaml_parser_t* parser) {
    // A simple key is required at the current position if the scanner is in
    // the block context and the current column coincides with the indentation
    // level.

    bool required = parser->flow_level == 0 && parser->indent == parser->mark.column;

    //
    // If the current position may start a simple key, save it.
    //
    if (parser->simple_key_allowed) {
        yaml_simple_key_t simple_key{
            .possible = true,
            .required = required,
            .token_number = parser->tokens_parsed + (int(parser->tokens.size()) - parser->tokens_head),
            .mark = parser->mark,
        };

        if (!yaml_parser_remove_simple_key(parser)) return false;
        parser->simple_keys.back() = simple_key;
        parser->simple_keys_by_tok[simple_key.token_number] = int(parser->simple_keys.size()) - 1;
    }
    return true;
}

// Remove a potential simple key at the current flow level.
static bool yaml_parser_remove_simple_key(yaml_parser_t* parser) {
    std::size_t i = parser->simple_keys.size() - 1;
    if (parser->simple_keys[i].possible) {
        // If the key is required, it is an error.
        if (parser->simple_keys[i].required) {
            return yaml_parser_set_scanner_error(parser, "while scanning a simple key", parser->simple_keys[i].mark,
                                                 "could not find expected ':'");
        }
        // Remove the key from the stack.
        parser->simple_keys[i].possible = false;
        parser->simple_keys_by_tok.erase(parser->simple_keys[i].token_number);
    }
    return true;
}

// max_flow_level limits the flow_level
static constexpr int max_flow_level = 10000;

// Increase the flow level and resize the simple key list if needed.
static bool yaml_parser_increase_flow_level(yaml_parser_t* parser) {
    // Reset the simple key on the next level.
    parser->simple_keys.push_back(yaml_simple_key_t{
        .possible = false,
        .required = false,
        .token_number = parser->tokens_parsed + (int(parser->tokens.size()) - parser->tokens_head),
        .mark = parser->mark,
    });

    // Increase the flow level.
    parser->flow_level++;
    if (parser->flow_level > max_flow_level) {
        return yaml_parser_set_scanner_error(parser, "while increasing flow level", parser->simple_keys.back().mark,
                                             std::format("exceeded max depth of {}", max_flow_level));
    }
    return true;
}

// Decrease the flow level.
static bool yaml_parser_decrease_flow_level(yaml_parser_t* parser) {
    if (parser->flow_level > 0) {
        parser->flow_level--;
        parser->simple_keys_by_tok.erase(parser->simple_keys.back().token_number);
        parser->simple_keys.pop_back();
    }
    return true;
}

// max_indents limits the indents stack size
static constexpr int max_indents = 10000;

// Push the current indentation level to the stack and set the new level
// the current column is greater than the indentation level.  In this case,
// append or insert the specified token into the token queue.
static bool yaml_parser_roll_indent(yaml_parser_t* parser, int column, int number, yaml_token_type_t typ, yaml_mark_t mark) {
    // In the flow context, do nothing.
    if (parser->flow_level > 0) return true;

    if (parser->indent < column) {
        // Push the current indentation level to the stack and set the new
        // indentation level.
        parser->indents.push_back(parser->indent);
        parser->indent = column;
        if (int(parser->indents.size()) > max_indents) {
            return yaml_parser_set_scanner_error(parser, "while increasing indent level", parser->simple_keys.back().mark,
                                                 std::format("exceeded max depth of {}", max_indents));
        }

        // Create a token and insert it into the queue.
        yaml_token_t token;
        token.typ = typ;
        token.start_mark = mark;
        token.end_mark = mark;
        if (number > -1) number -= parser->tokens_parsed;
        yaml_insert_token(parser, number, &token);
    }
    return true;
}

// Pop indentation levels from the indents stack until the current level
// becomes less or equal to the column.  For each indentation level, append
// the BLOCK-END token.
static bool yaml_parser_unroll_indent(yaml_parser_t* parser, int column, yaml_mark_t scan_mark) {
    // In the flow context, do nothing.
    if (parser->flow_level > 0) return true;

    yaml_mark_t block_mark = scan_mark;
    block_mark.index--;

    // Loop through the indentation levels in the stack.
    while (parser->indent > column) {
        // [Go] Reposition the end token before potential following
        //      foot comments of parent blocks. For that, search
        //      backwards for recent comments that were at the same
        //      indent as the block that is ending now.
        int stop_index = block_mark.index;
        for (int i = int(parser->comments.size()) - 1; i >= 0; i--) {
            yaml_comment_t* comment = &parser->comments[std::size_t(i)];

            if (comment->end_mark.index < stop_index) {
                // Don't go back beyond the start of the comment/whitespace scan, unless column < 0.
                // If requested indent column is < 0, then the document is over and everything else
                // is a foot anyway.
                break;
            }
            if (comment->start_mark.column == parser->indent + 1) {
                // This is a good match. But maybe there's a former comment
                // at that same indent level, so keep searching.
                block_mark = comment->start_mark;
            }

            // While the end of the former comment matches with
            // the start of the following one, we know there's
            // nothing in between and scanning is still safe.
            stop_index = comment->scan_mark.index;
        }

        // Create a token and append it to the queue.
        yaml_token_t token;
        token.typ = yaml_BLOCK_END_TOKEN;
        token.start_mark = block_mark;
        token.end_mark = block_mark;
        yaml_insert_token(parser, -1, &token);

        // Pop the indentation level.
        parser->indent = parser->indents.back();
        parser->indents.pop_back();
    }
    return true;
}

// Initialize the scanner and produce the STREAM-START token.
static bool yaml_parser_fetch_stream_start(yaml_parser_t* parser) {
    // Set the initial indentation.
    parser->indent = -1;

    // Initialize the simple key stack.
    parser->simple_keys.push_back(yaml_simple_key_t{});

    parser->simple_keys_by_tok.clear();

    // A simple key is allowed at the beginning of the stream.
    parser->simple_key_allowed = true;

    // We have started.
    parser->stream_start_produced = true;

    // Create the STREAM-START token and append it to the queue.
    yaml_token_t token;
    token.typ = yaml_STREAM_START_TOKEN;
    token.start_mark = parser->mark;
    token.end_mark = parser->mark;
    token.encoding = parser->encoding;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the STREAM-END token and shut down the scanner.
static bool yaml_parser_fetch_stream_end(yaml_parser_t* parser) {
    // Force new line.
    if (parser->mark.column != 0) {
        parser->mark.column = 0;
        parser->mark.line++;
    }

    // Reset the indentation level.
    if (!yaml_parser_unroll_indent(parser, -1, parser->mark)) return false;

    // Reset simple keys.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    parser->simple_key_allowed = false;

    // Create the STREAM-END token and append it to the queue.
    yaml_token_t token;
    token.typ = yaml_STREAM_END_TOKEN;
    token.start_mark = parser->mark;
    token.end_mark = parser->mark;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce a VERSION-DIRECTIVE or TAG-DIRECTIVE token.
static bool yaml_parser_fetch_directive(yaml_parser_t* parser) {
    // Reset the indentation level.
    if (!yaml_parser_unroll_indent(parser, -1, parser->mark)) return false;

    // Reset simple keys.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    parser->simple_key_allowed = false;

    // Create the YAML-DIRECTIVE or TAG-DIRECTIVE token.
    yaml_token_t token;
    if (!yaml_parser_scan_directive(parser, &token)) return false;
    // Append the token to the queue.
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the DOCUMENT-START or DOCUMENT-END token.
static bool yaml_parser_fetch_document_indicator(yaml_parser_t* parser, yaml_token_type_t typ) {
    // Reset the indentation level.
    if (!yaml_parser_unroll_indent(parser, -1, parser->mark)) return false;

    // Reset simple keys.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    parser->simple_key_allowed = false;

    // Consume the token.
    yaml_mark_t start_mark = parser->mark;

    skip(parser);
    skip(parser);
    skip(parser);

    yaml_mark_t end_mark = parser->mark;

    // Create the DOCUMENT-START or DOCUMENT-END token.
    yaml_token_t token;
    token.typ = typ;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    // Append the token to the queue.
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the FLOW-SEQUENCE-START or FLOW-MAPPING-START token.
static bool yaml_parser_fetch_flow_collection_start(yaml_parser_t* parser, yaml_token_type_t typ) {
    // The indicators '[' and '{' may start a simple key.
    if (!yaml_parser_save_simple_key(parser)) return false;

    // Increase the flow level.
    if (!yaml_parser_increase_flow_level(parser)) return false;

    // A simple key may follow the indicators '[' and '{'.
    parser->simple_key_allowed = true;

    // Consume the token.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create the FLOW-SEQUENCE-START of FLOW-MAPPING-START token.
    yaml_token_t token;
    token.typ = typ;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    // Append the token to the queue.
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the FLOW-SEQUENCE-END or FLOW-MAPPING-END token.
static bool yaml_parser_fetch_flow_collection_end(yaml_parser_t* parser, yaml_token_type_t typ) {
    // Reset any potential simple key on the current flow level.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    // Decrease the flow level.
    if (!yaml_parser_decrease_flow_level(parser)) return false;

    // No simple keys after the indicators ']' and '}'.
    parser->simple_key_allowed = false;

    // Consume the token.

    yaml_mark_t start_mark = parser->mark;
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create the FLOW-SEQUENCE-END of FLOW-MAPPING-END token.
    yaml_token_t token;
    token.typ = typ;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    // Append the token to the queue.
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the FLOW-ENTRY token.
static bool yaml_parser_fetch_flow_entry(yaml_parser_t* parser) {
    // Reset any potential simple keys on the current flow level.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    // Simple keys are allowed after ','.
    parser->simple_key_allowed = true;

    // Consume the token.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create the FLOW-ENTRY token and append it to the queue.
    yaml_token_t token;
    token.typ = yaml_FLOW_ENTRY_TOKEN;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the BLOCK-ENTRY token.
static bool yaml_parser_fetch_block_entry(yaml_parser_t* parser) {
    // Check if the scanner is in the block context.
    if (parser->flow_level == 0) {
        // Check if we are allowed to start a new entry.
        if (!parser->simple_key_allowed) {
            return yaml_parser_set_scanner_error(parser, "", parser->mark,
                                                 "block sequence entries are not allowed in this context");
        }
        // Add the BLOCK-SEQUENCE-START token if needed.
        if (!yaml_parser_roll_indent(parser, parser->mark.column, -1, yaml_BLOCK_SEQUENCE_START_TOKEN, parser->mark))
            return false;
    } else {
        // It is an error for the '-' indicator to occur in the flow context,
        // but we let the Parser detect and report about it because the Parser
        // is able to point to the context.
    }

    // Reset any potential simple keys on the current flow level.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    // Simple keys are allowed after '-'.
    parser->simple_key_allowed = true;

    // Consume the token.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create the BLOCK-ENTRY token and append it to the queue.
    yaml_token_t token;
    token.typ = yaml_BLOCK_ENTRY_TOKEN;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the KEY token.
static bool yaml_parser_fetch_key(yaml_parser_t* parser) {
    // In the block context, additional checks are required.
    if (parser->flow_level == 0) {
        // Check if we are allowed to start a new key (not nessesary simple).
        if (!parser->simple_key_allowed) {
            return yaml_parser_set_scanner_error(parser, "", parser->mark, "mapping keys are not allowed in this context");
        }
        // Add the BLOCK-MAPPING-START token if needed.
        if (!yaml_parser_roll_indent(parser, parser->mark.column, -1, yaml_BLOCK_MAPPING_START_TOKEN, parser->mark))
            return false;
    }

    // Reset any potential simple keys on the current flow level.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    // Simple keys are allowed after '?' in the block context.
    parser->simple_key_allowed = parser->flow_level == 0;

    // Consume the token.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create the KEY token and append it to the queue.
    yaml_token_t token;
    token.typ = yaml_KEY_TOKEN;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the VALUE token.
static bool yaml_parser_fetch_value(yaml_parser_t* parser) {
    yaml_simple_key_t* simple_key = &parser->simple_keys.back();

    // Have we found a simple key?
    auto [valid, ok] = yaml_simple_key_is_valid(parser, simple_key);
    if (!ok) {
        return false;

    } else if (valid) {
        // Create the KEY token and insert it into the queue.
        yaml_token_t token;
        token.typ = yaml_KEY_TOKEN;
        token.start_mark = simple_key->mark;
        token.end_mark = simple_key->mark;
        yaml_insert_token(parser, simple_key->token_number - parser->tokens_parsed, &token);

        // In the block context, we may need to add the BLOCK-MAPPING-START token.
        if (!yaml_parser_roll_indent(parser, simple_key->mark.column, simple_key->token_number,
                                     yaml_BLOCK_MAPPING_START_TOKEN, simple_key->mark)) {
            return false;
        }

        // Remove the simple key.
        simple_key->possible = false;
        parser->simple_keys_by_tok.erase(simple_key->token_number);

        // A simple key cannot follow another simple key.
        parser->simple_key_allowed = false;

    } else {
        // The ':' indicator follows a complex key.

        // In the block context, extra checks are required.
        if (parser->flow_level == 0) {
            // Check if we are allowed to start a complex value.
            if (!parser->simple_key_allowed) {
                return yaml_parser_set_scanner_error(parser, "", parser->mark,
                                                     "mapping values are not allowed in this context");
            }

            // Add the BLOCK-MAPPING-START token if needed.
            if (!yaml_parser_roll_indent(parser, parser->mark.column, -1, yaml_BLOCK_MAPPING_START_TOKEN, parser->mark))
                return false;
        }

        // Simple keys after ':' are allowed in the block context.
        parser->simple_key_allowed = parser->flow_level == 0;
    }

    // Consume the token.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create the VALUE token and append it to the queue.
    yaml_token_t token;
    token.typ = yaml_VALUE_TOKEN;
    token.start_mark = start_mark;
    token.end_mark = end_mark;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the ALIAS or ANCHOR token.
static bool yaml_parser_fetch_anchor(yaml_parser_t* parser, yaml_token_type_t typ) {
    // An anchor or an alias could be a simple key.
    if (!yaml_parser_save_simple_key(parser)) return false;

    // A simple key cannot follow an anchor or an alias.
    parser->simple_key_allowed = false;

    // Create the ALIAS or ANCHOR token and append it to the queue.
    yaml_token_t token;
    if (!yaml_parser_scan_anchor(parser, &token, typ)) return false;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the TAG token.
static bool yaml_parser_fetch_tag(yaml_parser_t* parser) {
    // A tag could be a simple key.
    if (!yaml_parser_save_simple_key(parser)) return false;

    // A simple key cannot follow a tag.
    parser->simple_key_allowed = false;

    // Create the TAG token and append it to the queue.
    yaml_token_t token;
    if (!yaml_parser_scan_tag(parser, &token)) return false;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the SCALAR(...,literal) or SCALAR(...,folded) tokens.
static bool yaml_parser_fetch_block_scalar(yaml_parser_t* parser, bool literal) {
    // Remove any potential simple keys.
    if (!yaml_parser_remove_simple_key(parser)) return false;

    // A simple key may follow a block scalar.
    parser->simple_key_allowed = true;

    // Create the SCALAR token and append it to the queue.
    yaml_token_t token;
    if (!yaml_parser_scan_block_scalar(parser, &token, literal)) return false;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the SCALAR(...,single-quoted) or SCALAR(...,double-quoted) tokens.
static bool yaml_parser_fetch_flow_scalar(yaml_parser_t* parser, bool single) {
    // A plain scalar could be a simple key.
    if (!yaml_parser_save_simple_key(parser)) return false;

    // A simple key cannot follow a flow scalar.
    parser->simple_key_allowed = false;

    // Create the SCALAR token and append it to the queue.
    yaml_token_t token;
    if (!yaml_parser_scan_flow_scalar(parser, &token, single)) return false;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Produce the SCALAR(...,plain) token.
static bool yaml_parser_fetch_plain_scalar(yaml_parser_t* parser) {
    // A plain scalar could be a simple key.
    if (!yaml_parser_save_simple_key(parser)) return false;

    // A simple key cannot follow a flow scalar.
    parser->simple_key_allowed = false;

    // Create the SCALAR token and append it to the queue.
    yaml_token_t token;
    if (!yaml_parser_scan_plain_scalar(parser, &token)) return false;
    yaml_insert_token(parser, -1, &token);
    return true;
}

// Eat whitespaces and comments until the next token is found.
static bool yaml_parser_scan_to_next_token(yaml_parser_t* parser) {
    yaml_mark_t scan_mark = parser->mark;

    // Until the next token is not found.
    for (;;) {
        // Allow the BOM mark to start a line.
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        if (parser->mark.column == 0 && is_bom(parser->buffer, parser->buffer_pos)) skip(parser);

        // Eat whitespaces.
        // Tabs are allowed:
        //  - in the flow context
        //  - in the block context, but not at the beginning of the line or
        //  after '-', '?', or ':' (complex value).
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

        while (B(parser) == ' ' || ((parser->flow_level > 0 || !parser->simple_key_allowed) && B(parser) == '\t')) {
            skip(parser);
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }

        // Check if we just had a line comment under a sequence entry that
        // looks more like a header to the following content. Similar to this:
        //
        // - # The comment
        //   - Some data
        //
        // If so, transform the line comment to a head comment and reposition.
        if (parser->comments.size() > 0 && parser->tokens.size() > 1) {
            const yaml_token_t& tokenA = parser->tokens[parser->tokens.size() - 2];
            const yaml_token_t& tokenB = parser->tokens[parser->tokens.size() - 1];
            yaml_comment_t* comment = &parser->comments.back();
            if (tokenA.typ == yaml_BLOCK_SEQUENCE_START_TOKEN && tokenB.typ == yaml_BLOCK_ENTRY_TOKEN &&
                comment->line.size() > 0 && !is_break(parser->buffer, parser->buffer_pos)) {
                // If it was in the prior line, reposition so it becomes a
                // header of the follow up token. Otherwise, keep it in place
                // so it becomes a header of the former.
                comment->head = comment->line;
                comment->line.clear();
                if (comment->start_mark.line == parser->mark.line - 1) comment->token_mark = parser->mark;
            }
        }

        // Eat a comment until a line break.
        if (B(parser) == '#') {
            if (!yaml_parser_scan_comments(parser, scan_mark)) return false;
        }

        // If it is a line break, eat it.
        if (is_break(parser->buffer, parser->buffer_pos)) {
            if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
            skip_line(parser);

            // In the block context, a new line may start a simple key.
            if (parser->flow_level == 0) parser->simple_key_allowed = true;
        } else {
            break;  // We have found a token.
        }
    }

    return true;
}

// Scan a YAML-DIRECTIVE or TAG-DIRECTIVE token.
//
// Scope:
//
//	%YAML    1.1    # a comment \n
//	^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
//	%TAG    !yaml!  tag:yaml.org,2002:  \n
//	^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
static bool yaml_parser_scan_directive(yaml_parser_t* parser, yaml_token_t* token) {
    // Eat '%'.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);

    // Scan the directive name.
    std::string name;
    if (!yaml_parser_scan_directive_name(parser, start_mark, &name)) return false;

    // Is it a YAML directive?
    if (name == "YAML") {
        // Scan the VERSION directive value.
        std::int8_t major = 0, minor = 0;
        if (!yaml_parser_scan_version_directive_value(parser, start_mark, &major, &minor)) return false;
        yaml_mark_t end_mark = parser->mark;

        // Create a VERSION-DIRECTIVE token.
        *token = yaml_token_t{};
        token->typ = yaml_VERSION_DIRECTIVE_TOKEN;
        token->start_mark = start_mark;
        token->end_mark = end_mark;
        token->major = major;
        token->minor = minor;

        // Is it a TAG directive?
    } else if (name == "TAG") {
        // Scan the TAG directive value.
        std::string handle, prefix;
        if (!yaml_parser_scan_tag_directive_value(parser, start_mark, &handle, &prefix)) return false;
        yaml_mark_t end_mark = parser->mark;

        // Create a TAG-DIRECTIVE token.
        *token = yaml_token_t{};
        token->typ = yaml_TAG_DIRECTIVE_TOKEN;
        token->start_mark = start_mark;
        token->end_mark = end_mark;
        token->value = std::move(handle);
        token->prefix = std::move(prefix);

        // Unknown directive.
    } else {
        yaml_parser_set_scanner_error(parser, "while scanning a directive", start_mark, "found unknown directive name");
        return false;
    }

    // Eat the rest of the line including any comments.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    while (is_blank(parser->buffer, parser->buffer_pos)) {
        skip(parser);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    if (B(parser) == '#') {
        // [Go] Discard this inline comment for the time being.
        //if !yaml_parser_scan_line_comment(parser, start_mark) {
        //	return false
        //}
        while (!is_breakz(parser->buffer, parser->buffer_pos)) {
            skip(parser);
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }
    }

    // Check if we are at the end of the line.
    if (!is_breakz(parser->buffer, parser->buffer_pos)) {
        yaml_parser_set_scanner_error(parser, "while scanning a directive", start_mark,
                                      "did not find expected comment or line break");
        return false;
    }

    // Eat a line break.
    if (is_break(parser->buffer, parser->buffer_pos)) {
        if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
        skip_line(parser);
    }

    return true;
}

// Scan the directive name.
//
// Scope:
//
//	%YAML   1.1     # a comment \n
//	 ^^^^
//	%TAG    !yaml!  tag:yaml.org,2002:  \n
//	 ^^^
static bool yaml_parser_scan_directive_name(yaml_parser_t* parser, yaml_mark_t start_mark, std::string* name) {
    // Consume the directive name.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    std::string s;
    while (is_alpha(parser->buffer, parser->buffer_pos)) {
        read(parser, s);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    // Check if the name is empty.
    if (s.size() == 0) {
        yaml_parser_set_scanner_error(parser, "while scanning a directive", start_mark,
                                      "could not find expected directive name");
        return false;
    }

    // Check for an blank character after the name.
    if (!is_blankz(parser->buffer, parser->buffer_pos)) {
        yaml_parser_set_scanner_error(parser, "while scanning a directive", start_mark,
                                      "found unexpected non-alphabetical character");
        return false;
    }
    *name = std::move(s);
    return true;
}

// Scan the value of VERSION-DIRECTIVE.
//
// Scope:
//
//	%YAML   1.1     # a comment \n
//	     ^^^^^^
static bool yaml_parser_scan_version_directive_value(yaml_parser_t* parser, yaml_mark_t start_mark, std::int8_t* major,
                                                     std::int8_t* minor) {
    // Eat whitespaces.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    while (is_blank(parser->buffer, parser->buffer_pos)) {
        skip(parser);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    // Consume the major version number.
    if (!yaml_parser_scan_version_directive_number(parser, start_mark, major)) return false;

    // Eat '.'.
    if (B(parser) != '.') {
        return yaml_parser_set_scanner_error(parser, "while scanning a %YAML directive", start_mark,
                                             "did not find expected digit or '.' character");
    }

    skip(parser);

    // Consume the minor version number.
    if (!yaml_parser_scan_version_directive_number(parser, start_mark, minor)) return false;
    return true;
}

static constexpr int max_number_length = 2;

// Scan the version number of VERSION-DIRECTIVE.
//
// Scope:
//
//	%YAML   1.1     # a comment \n
//	        ^
//	%YAML   1.1     # a comment \n
//	          ^
static bool yaml_parser_scan_version_directive_number(yaml_parser_t* parser, yaml_mark_t start_mark, std::int8_t* number) {
    // Repeat while the next character is digit.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    std::int8_t value = 0, length = 0;
    while (is_digit(parser->buffer, parser->buffer_pos)) {
        // Check if the number is too long.
        length++;
        if (length > max_number_length) {
            return yaml_parser_set_scanner_error(parser, "while scanning a %YAML directive", start_mark,
                                                 "found extremely long version number");
        }
        value = std::int8_t(value * 10 + as_digit(parser->buffer, parser->buffer_pos));
        skip(parser);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    // Check if the number was present.
    if (length == 0) {
        return yaml_parser_set_scanner_error(parser, "while scanning a %YAML directive", start_mark,
                                             "did not find expected version number");
    }
    *number = value;
    return true;
}

// Scan the value of a TAG-DIRECTIVE token.
//
// Scope:
//
//	%TAG    !yaml!  tag:yaml.org,2002:  \n
//	    ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
static bool yaml_parser_scan_tag_directive_value(yaml_parser_t* parser, yaml_mark_t start_mark, std::string* handle,
                                                 std::string* prefix) {
    std::string handle_value, prefix_value;

    // Eat whitespaces.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    while (is_blank(parser->buffer, parser->buffer_pos)) {
        skip(parser);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    // Scan a handle.
    if (!yaml_parser_scan_tag_handle(parser, true, start_mark, &handle_value)) return false;

    // Expect a whitespace.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    if (!is_blank(parser->buffer, parser->buffer_pos)) {
        yaml_parser_set_scanner_error(parser, "while scanning a %TAG directive", start_mark,
                                      "did not find expected whitespace");
        return false;
    }

    // Eat whitespaces.
    while (is_blank(parser->buffer, parser->buffer_pos)) {
        skip(parser);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    // Scan a prefix.
    if (!yaml_parser_scan_tag_uri(parser, true, std::string(), start_mark, &prefix_value)) return false;

    // Expect a whitespace or line break.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    if (!is_blankz(parser->buffer, parser->buffer_pos)) {
        yaml_parser_set_scanner_error(parser, "while scanning a %TAG directive", start_mark,
                                      "did not find expected whitespace or line break");
        return false;
    }

    *handle = std::move(handle_value);
    *prefix = std::move(prefix_value);
    return true;
}

static bool yaml_parser_scan_anchor(yaml_parser_t* parser, yaml_token_t* token, yaml_token_type_t typ) {
    std::string s;

    // Eat the indicator character.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);

    // Consume the value.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    while (is_alpha(parser->buffer, parser->buffer_pos)) {
        read(parser, s);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    yaml_mark_t end_mark = parser->mark;

    /*
     * Check if length of the anchor is greater than 0 and it is followed by
     * a whitespace character or one of the indicators:
     *
     *      '?', ':', ',', ']', '}', '%', '@', '`'.
     */

    std::uint8_t c = B(parser);
    if (s.size() == 0 || !(is_blankz(parser->buffer, parser->buffer_pos) || c == '?' || c == ':' || c == ',' || c == ']' ||
                           c == '}' || c == '%' || c == '@' || c == '`')) {
        std::string context = "while scanning an alias";
        if (typ == yaml_ANCHOR_TOKEN) context = "while scanning an anchor";
        yaml_parser_set_scanner_error(parser, std::move(context), start_mark,
                                      "did not find expected alphabetic or numeric character");
        return false;
    }

    // Create a token.
    *token = yaml_token_t{};
    token->typ = typ;
    token->start_mark = start_mark;
    token->end_mark = end_mark;
    token->value = std::move(s);

    return true;
}

/*
 * Scan a TAG token.
 */

static bool yaml_parser_scan_tag(yaml_parser_t* parser, yaml_token_t* token) {
    std::string handle, suffix;

    yaml_mark_t start_mark = parser->mark;

    // Check if the tag is in the canonical form.
    if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;

    if (B(parser, 1) == '<') {
        // Keep the handle as ''

        // Eat '!<'
        skip(parser);
        skip(parser);

        // Consume the tag value.
        if (!yaml_parser_scan_tag_uri(parser, false, std::string(), start_mark, &suffix)) return false;

        // Check for '>' and eat it.
        if (B(parser) != '>') {
            yaml_parser_set_scanner_error(parser, "while scanning a tag", start_mark, "did not find the expected '>'");
            return false;
        }

        skip(parser);
    } else {
        // The tag has either the '!suffix' or the '!handle!suffix' form.

        // First, try to scan a handle.
        if (!yaml_parser_scan_tag_handle(parser, false, start_mark, &handle)) return false;

        // Check if it is, indeed, handle.
        if (at(handle, 0) == '!' && handle.size() > 1 && handle.back() == '!') {
            // Scan the suffix now.
            if (!yaml_parser_scan_tag_uri(parser, false, std::string(), start_mark, &suffix)) return false;
        } else {
            // It wasn't a handle after all.  Scan the rest of the tag.
            if (!yaml_parser_scan_tag_uri(parser, false, handle, start_mark, &suffix)) return false;

            // Set the handle to '!'.
            handle = "!";

            // A special case: the '!' tag.  Set the handle to '' and the
            // suffix to '!'.
            if (suffix.size() == 0) std::swap(handle, suffix);
        }
    }

    // Check the character which ends the tag.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    if (!is_blankz(parser->buffer, parser->buffer_pos)) {
        yaml_parser_set_scanner_error(parser, "while scanning a tag", start_mark,
                                      "did not find expected whitespace or line break");
        return false;
    }

    yaml_mark_t end_mark = parser->mark;

    // Create a token.
    *token = yaml_token_t{};
    token->typ = yaml_TAG_TOKEN;
    token->start_mark = start_mark;
    token->end_mark = end_mark;
    token->value = std::move(handle);
    token->suffix = std::move(suffix);
    return true;
}

// Scan a tag handle.
static bool yaml_parser_scan_tag_handle(yaml_parser_t* parser, bool directive, yaml_mark_t start_mark, std::string* handle) {
    // Check the initial '!' character.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    if (B(parser) != '!') {
        yaml_parser_set_scanner_tag_error(parser, directive, start_mark, "did not find expected '!'");
        return false;
    }

    std::string s;

    // Copy the '!' character.
    read(parser, s);

    // Copy all subsequent alphabetical and numerical characters.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    while (is_alpha(parser->buffer, parser->buffer_pos)) {
        read(parser, s);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }

    // Check if the trailing character is '!' and copy it.
    if (B(parser) == '!') {
        read(parser, s);
    } else {
        // It's either the '!' tag or not really a tag handle.  If it's a %TAG
        // directive, it's an error.  If it's a tag token, it must be a part of URI.
        if (directive && s != "!") {
            yaml_parser_set_scanner_tag_error(parser, directive, start_mark, "did not find expected '!'");
            return false;
        }
    }

    *handle = std::move(s);
    return true;
}

// Scan a tag.
static bool yaml_parser_scan_tag_uri(yaml_parser_t* parser, bool directive, const std::string& head, yaml_mark_t start_mark,
                                     std::string* uri) {
    //size_t length = head ? strlen((char *)head) : 0
    std::string s;
    bool hasTag = head.size() > 0;

    // Copy the head if needed.
    //
    // Note that we don't copy the leading '!' character.
    if (head.size() > 1) s.append(head, 1);

    // Scan the tag.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    // The set of characters that may appear in URI is as follows:
    //
    //      '0'-'9', 'A'-'Z', 'a'-'z', '_', '-', ';', '/', '?', ':', '@', '&',
    //      '=', '+', '$', ',', '.', '!', '~', '*', '\'', '(', ')', '[', ']',
    //      '%'.
    // [Go] TODO Convert this into more reasonable logic.
    for (;;) {
        std::uint8_t c = B(parser);
        if (!(is_alpha(parser->buffer, parser->buffer_pos) || c == ';' || c == '/' || c == '?' || c == ':' || c == '@' ||
              c == '&' || c == '=' || c == '+' || c == '$' || c == ',' || c == '.' || c == '!' || c == '~' || c == '*' ||
              c == '\'' || c == '(' || c == ')' || c == '[' || c == ']' || c == '%')) {
            break;
        }
        // Check if it is a URI-escape sequence.
        if (c == '%') {
            if (!yaml_parser_scan_uri_escapes(parser, directive, start_mark, &s)) return false;
        } else {
            read(parser, s);
        }
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        hasTag = true;
    }

    if (!hasTag) {
        yaml_parser_set_scanner_tag_error(parser, directive, start_mark, "did not find expected tag URI");
        return false;
    }
    *uri = std::move(s);
    return true;
}

// Decode an URI-escape sequence corresponding to a single UTF-8 character.
static bool yaml_parser_scan_uri_escapes(yaml_parser_t* parser, bool directive, yaml_mark_t start_mark, std::string* s) {
    // Decode the required number of characters.
    int w = 1024;
    while (w > 0) {
        // Check for a URI-escaped octet.
        if (parser->unread < 3 && !yaml_parser_update_buffer(parser, 3)) return false;

        if (!(B(parser) == '%' && is_hex(parser->buffer, parser->buffer_pos + 1) &&
              is_hex(parser->buffer, parser->buffer_pos + 2))) {
            return yaml_parser_set_scanner_tag_error(parser, directive, start_mark, "did not find URI escaped octet");
        }

        // Get the octet.
        std::uint8_t octet = std::uint8_t((as_hex(parser->buffer, parser->buffer_pos + 1) << 4) +
                                          as_hex(parser->buffer, parser->buffer_pos + 2));

        // If it is the leading octet, determine the length of the UTF-8 sequence.
        if (w == 1024) {
            w = width(octet);
            if (w == 0) {
                return yaml_parser_set_scanner_tag_error(parser, directive, start_mark,
                                                         "found an incorrect leading UTF-8 octet");
            }
        } else {
            // Check if the trailing octet is correct.
            if ((octet & 0xC0) != 0x80) {
                return yaml_parser_set_scanner_tag_error(parser, directive, start_mark,
                                                         "found an incorrect trailing UTF-8 octet");
            }
        }

        // Copy the octet and move the pointers.
        s->push_back(static_cast<char>(octet));
        skip(parser);
        skip(parser);
        skip(parser);
        w--;
    }
    return true;
}

// Scan a block scalar.
static bool yaml_parser_scan_block_scalar(yaml_parser_t* parser, yaml_token_t* token, bool literal) {
    // Eat the indicator '|' or '>'.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);

    // Scan the additional block scalar indicators.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

    // Check for a chomping indicator.
    int chomping = 0, increment = 0;
    if (B(parser) == '+' || B(parser) == '-') {
        // Set the chomping method and eat the indicator.
        if (B(parser) == '+') {
            chomping = +1;
        } else {
            chomping = -1;
        }
        skip(parser);

        // Check for an indentation indicator.
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        if (is_digit(parser->buffer, parser->buffer_pos)) {
            // Check that the indentation is greater than 0.
            if (B(parser) == '0') {
                yaml_parser_set_scanner_error(parser, "while scanning a block scalar", start_mark,
                                              "found an indentation indicator equal to 0");
                return false;
            }

            // Get the indentation level and eat the indicator.
            increment = as_digit(parser->buffer, parser->buffer_pos);
            skip(parser);
        }

    } else if (is_digit(parser->buffer, parser->buffer_pos)) {
        // Do the same as above, but in the opposite order.

        if (B(parser) == '0') {
            yaml_parser_set_scanner_error(parser, "while scanning a block scalar", start_mark,
                                          "found an indentation indicator equal to 0");
            return false;
        }
        increment = as_digit(parser->buffer, parser->buffer_pos);
        skip(parser);

        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        if (B(parser) == '+' || B(parser) == '-') {
            if (B(parser) == '+') {
                chomping = +1;
            } else {
                chomping = -1;
            }
            skip(parser);
        }
    }

    // Eat whitespaces and comments to the end of the line.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    while (is_blank(parser->buffer, parser->buffer_pos)) {
        skip(parser);
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    }
    if (B(parser) == '#') {
        if (!yaml_parser_scan_line_comment(parser, start_mark)) return false;
        while (!is_breakz(parser->buffer, parser->buffer_pos)) {
            skip(parser);
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }
    }

    // Check if we are at the end of the line.
    if (!is_breakz(parser->buffer, parser->buffer_pos)) {
        yaml_parser_set_scanner_error(parser, "while scanning a block scalar", start_mark,
                                      "did not find expected comment or line break");
        return false;
    }

    // Eat a line break.
    if (is_break(parser->buffer, parser->buffer_pos)) {
        if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
        skip_line(parser);
    }

    yaml_mark_t end_mark = parser->mark;

    // Set the indentation level if it was specified.
    int indent = 0;
    if (increment > 0) {
        if (parser->indent >= 0) {
            indent = parser->indent + increment;
        } else {
            indent = increment;
        }
    }

    // Scan the leading line breaks and determine the indentation level if needed.
    std::string s, leading_break, trailing_breaks;
    if (!yaml_parser_scan_block_scalar_breaks(parser, &indent, &trailing_breaks, start_mark, &end_mark)) return false;

    // Scan the block scalar content.
    if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
    bool leading_blank = false, trailing_blank = false;
    while (parser->mark.column == indent && !is_z(parser->buffer, parser->buffer_pos)) {
        // We are at the beginning of a non-empty line.

        // Is it a trailing whitespace?
        trailing_blank = is_blank(parser->buffer, parser->buffer_pos);

        // Check if we need to fold the leading line break.
        if (!literal && !leading_blank && !trailing_blank && leading_break.size() > 0 && leading_break[0] == '\n') {
            // Do we need to join the lines by space?
            if (trailing_breaks.size() == 0) s.push_back(' ');
        } else {
            s.append(leading_break);
        }
        leading_break.clear();

        // Append the remaining line breaks.
        s.append(trailing_breaks);
        trailing_breaks.clear();

        // Is it a leading whitespace?
        leading_blank = is_blank(parser->buffer, parser->buffer_pos);

        // Consume the current line.
        while (!is_breakz(parser->buffer, parser->buffer_pos)) {
            read(parser, s);
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }

        // Consume the line break.
        if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;

        read_line(parser, leading_break);

        // Eat the following indentation spaces and line breaks.
        if (!yaml_parser_scan_block_scalar_breaks(parser, &indent, &trailing_breaks, start_mark, &end_mark)) return false;
    }

    // Chomp the tail.
    if (chomping != -1) s.append(leading_break);
    if (chomping == 1) s.append(trailing_breaks);

    // Create a token.
    *token = yaml_token_t{};
    token->typ = yaml_SCALAR_TOKEN;
    token->start_mark = start_mark;
    token->end_mark = end_mark;
    token->value = std::move(s);
    token->style = yaml_LITERAL_SCALAR_STYLE;
    if (!literal) token->style = yaml_FOLDED_SCALAR_STYLE;
    return true;
}

// Scan indentation spaces and line breaks for a block scalar.  Determine the
// indentation level if needed.
static bool yaml_parser_scan_block_scalar_breaks(yaml_parser_t* parser, int* indent, std::string* breaks,
                                                 yaml_mark_t start_mark, yaml_mark_t* end_mark) {
    *end_mark = parser->mark;

    // Eat the indentation spaces and line breaks.
    int max_indent = 0;
    for (;;) {
        // Eat the indentation spaces.
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        while ((*indent == 0 || parser->mark.column < *indent) && is_space(parser->buffer, parser->buffer_pos)) {
            skip(parser);
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }
        if (parser->mark.column > max_indent) max_indent = parser->mark.column;

        // Check for a tab character messing the indentation.
        if ((*indent == 0 || parser->mark.column < *indent) && is_tab(parser->buffer, parser->buffer_pos)) {
            return yaml_parser_set_scanner_error(parser, "while scanning a block scalar", start_mark,
                                                 "found a tab character where an indentation space is expected");
        }

        // Have we found a non-empty line?
        if (!is_break(parser->buffer, parser->buffer_pos)) break;

        // Consume the line break.
        if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
        // [Go] Should really be returning breaks instead.
        read_line(parser, *breaks);
        *end_mark = parser->mark;
    }

    // Determine the indentation level if needed.
    if (*indent == 0) {
        *indent = max_indent;
        if (*indent < parser->indent + 1) *indent = parser->indent + 1;
        if (*indent < 1) *indent = 1;
    }
    return true;
}

// Scan a quoted scalar.
static bool yaml_parser_scan_flow_scalar(yaml_parser_t* parser, yaml_token_t* token, bool single) {
    // Eat the left quote.
    yaml_mark_t start_mark = parser->mark;
    skip(parser);

    // Consume the content of the quoted scalar.
    std::string s, leading_break, trailing_breaks, whitespaces;
    for (;;) {
        // Check that there are no document indicators at the beginning of the line.
        if (parser->unread < 4 && !yaml_parser_update_buffer(parser, 4)) return false;

        if (parser->mark.column == 0 &&
            ((B(parser, 0) == '-' && B(parser, 1) == '-' && B(parser, 2) == '-') ||
             (B(parser, 0) == '.' && B(parser, 1) == '.' && B(parser, 2) == '.')) &&
            is_blankz(parser->buffer, parser->buffer_pos + 3)) {
            yaml_parser_set_scanner_error(parser, "while scanning a quoted scalar", start_mark,
                                          "found unexpected document indicator");
            return false;
        }

        // Check for EOF.
        if (is_z(parser->buffer, parser->buffer_pos)) {
            yaml_parser_set_scanner_error(parser, "while scanning a quoted scalar", start_mark,
                                          "found unexpected end of stream");
            return false;
        }

        // Consume non-blank characters.
        bool leading_blanks = false;
        while (!is_blankz(parser->buffer, parser->buffer_pos)) {
            if (single && B(parser) == '\'' && B(parser, 1) == '\'') {
                // Is is an escaped single quote.
                s.push_back('\'');
                skip(parser);
                skip(parser);

            } else if (single && B(parser) == '\'') {
                // It is a right single quote.
                break;
            } else if (!single && B(parser) == '"') {
                // It is a right double quote.
                break;

            } else if (!single && B(parser) == '\\' && is_break(parser->buffer, parser->buffer_pos + 1)) {
                // It is an escaped line break.
                if (parser->unread < 3 && !yaml_parser_update_buffer(parser, 3)) return false;
                skip(parser);
                skip_line(parser);
                leading_blanks = true;
                break;

            } else if (!single && B(parser) == '\\') {
                // It is an escape sequence.
                int code_length = 0;

                // Check the escape character.
                switch (B(parser, 1)) {
                case '0': s.push_back('\0'); break;
                case 'a': s.push_back('\x07'); break;
                case 'b': s.push_back('\x08'); break;
                case 't':
                case '\t': s.push_back('\x09'); break;
                case 'n': s.push_back('\x0A'); break;
                case 'v': s.push_back('\x0B'); break;
                case 'f': s.push_back('\x0C'); break;
                case 'r': s.push_back('\x0D'); break;
                case 'e': s.push_back('\x1B'); break;
                case ' ': s.push_back('\x20'); break;
                case '"': s.push_back('"'); break;
                case '\'': s.push_back('\''); break;
                case '\\': s.push_back('\\'); break;
                case 'N':  // NEL (#x85)
                    s.append("\xC2\x85");
                    break;
                case '_':  // #xA0
                    s.append("\xC2\xA0");
                    break;
                case 'L':  // LS (#x2028)
                    s.append("\xE2\x80\xA8");
                    break;
                case 'P':  // PS (#x2029)
                    s.append("\xE2\x80\xA9");
                    break;
                case 'x': code_length = 2; break;
                case 'u': code_length = 4; break;
                case 'U': code_length = 8; break;
                default:
                    yaml_parser_set_scanner_error(parser, "while parsing a quoted scalar", start_mark,
                                                  "found unknown escape character");
                    return false;
                }

                skip(parser);
                skip(parser);

                // Consume an arbitrary escape code.
                if (code_length > 0) {
                    long long value = 0;

                    // Scan the character value.
                    if (parser->unread < code_length && !yaml_parser_update_buffer(parser, code_length)) return false;
                    for (int k = 0; k < code_length; k++) {
                        if (!is_hex(parser->buffer, parser->buffer_pos + k)) {
                            yaml_parser_set_scanner_error(parser, "while parsing a quoted scalar", start_mark,
                                                          "did not find expected hexdecimal number");
                            return false;
                        }
                        value = (value << 4) + as_hex(parser->buffer, parser->buffer_pos + k);
                    }

                    // Check the value and write the character.
                    if ((value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF) {
                        yaml_parser_set_scanner_error(parser, "while parsing a quoted scalar", start_mark,
                                                      "found invalid Unicode character escape code");
                        return false;
                    }
                    auto put = [&s](long long b) { s.push_back(static_cast<char>(static_cast<std::uint8_t>(b))); };
                    if (value <= 0x7F) {
                        put(value);
                    } else if (value <= 0x7FF) {
                        put(0xC0 + (value >> 6));
                        put(0x80 + (value & 0x3F));
                    } else if (value <= 0xFFFF) {
                        put(0xE0 + (value >> 12));
                        put(0x80 + ((value >> 6) & 0x3F));
                        put(0x80 + (value & 0x3F));
                    } else {
                        put(0xF0 + (value >> 18));
                        put(0x80 + ((value >> 12) & 0x3F));
                        put(0x80 + ((value >> 6) & 0x3F));
                        put(0x80 + (value & 0x3F));
                    }

                    // Advance the pointer.
                    for (int k = 0; k < code_length; k++) skip(parser);
                }
            } else {
                // It is a non-escaped non-blank character.
                read(parser, s);
            }
            if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
        }

        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

        // Check if we are at the end of the scalar.
        if (single) {
            if (B(parser) == '\'') break;
        } else {
            if (B(parser) == '"') break;
        }

        // Consume blank characters.
        while (is_blank(parser->buffer, parser->buffer_pos) || is_break(parser->buffer, parser->buffer_pos)) {
            if (is_blank(parser->buffer, parser->buffer_pos)) {
                // Consume a space or a tab character.
                if (!leading_blanks) {
                    read(parser, whitespaces);
                } else {
                    skip(parser);
                }
            } else {
                if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;

                // Check if it is a first line break.
                if (!leading_blanks) {
                    whitespaces.clear();
                    read_line(parser, leading_break);
                    leading_blanks = true;
                } else {
                    read_line(parser, trailing_breaks);
                }
            }
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }

        // Join the whitespaces or fold line breaks.
        if (leading_blanks) {
            // Do we need to fold line breaks?
            if (leading_break.size() > 0 && leading_break[0] == '\n') {
                if (trailing_breaks.size() == 0) {
                    s.push_back(' ');
                } else {
                    s.append(trailing_breaks);
                }
            } else {
                s.append(leading_break);
                s.append(trailing_breaks);
            }
            trailing_breaks.clear();
            leading_break.clear();
        } else {
            s.append(whitespaces);
            whitespaces.clear();
        }
    }

    // Eat the right quote.
    skip(parser);
    yaml_mark_t end_mark = parser->mark;

    // Create a token.
    *token = yaml_token_t{};
    token->typ = yaml_SCALAR_TOKEN;
    token->start_mark = start_mark;
    token->end_mark = end_mark;
    token->value = std::move(s);
    token->style = yaml_SINGLE_QUOTED_SCALAR_STYLE;
    if (!single) token->style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
    return true;
}

// Scan a plain scalar.
static bool yaml_parser_scan_plain_scalar(yaml_parser_t* parser, yaml_token_t* token) {
    std::string s, leading_break, trailing_breaks, whitespaces;
    bool leading_blanks = false;
    int indent = parser->indent + 1;

    yaml_mark_t start_mark = parser->mark;
    yaml_mark_t end_mark = parser->mark;

    // Consume the content of the plain scalar.
    for (;;) {
        // Check for a document indicator.
        if (parser->unread < 4 && !yaml_parser_update_buffer(parser, 4)) return false;
        if (parser->mark.column == 0 &&
            ((B(parser, 0) == '-' && B(parser, 1) == '-' && B(parser, 2) == '-') ||
             (B(parser, 0) == '.' && B(parser, 1) == '.' && B(parser, 2) == '.')) &&
            is_blankz(parser->buffer, parser->buffer_pos + 3)) {
            break;
        }

        // Check for a comment.
        if (B(parser) == '#') break;

        // Consume non-blank characters.
        while (!is_blankz(parser->buffer, parser->buffer_pos)) {
            // Check for indicators that may end a plain scalar.
            std::uint8_t c = B(parser);
            if ((c == ':' && is_blankz(parser->buffer, parser->buffer_pos + 1)) ||
                (parser->flow_level > 0 && (c == ',' || c == '?' || c == '[' || c == ']' || c == '{' || c == '}'))) {
                break;
            }

            // Check if we need to join whitespaces and breaks.
            if (leading_blanks || whitespaces.size() > 0) {
                if (leading_blanks) {
                    // Do we need to fold line breaks?
                    if (at(leading_break, 0) == '\n') {
                        if (trailing_breaks.size() == 0) {
                            s.push_back(' ');
                        } else {
                            s.append(trailing_breaks);
                        }
                    } else {
                        s.append(leading_break);
                        s.append(trailing_breaks);
                    }
                    trailing_breaks.clear();
                    leading_break.clear();
                    leading_blanks = false;
                } else {
                    s.append(whitespaces);
                    whitespaces.clear();
                }
            }

            // Copy the character.
            read(parser, s);

            end_mark = parser->mark;
            if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
        }

        // Is it the end?
        if (!(is_blank(parser->buffer, parser->buffer_pos) || is_break(parser->buffer, parser->buffer_pos))) break;

        // Consume blank characters.
        if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;

        while (is_blank(parser->buffer, parser->buffer_pos) || is_break(parser->buffer, parser->buffer_pos)) {
            if (is_blank(parser->buffer, parser->buffer_pos)) {
                // Check for tab characters that abuse indentation.
                if (leading_blanks && parser->mark.column < indent && is_tab(parser->buffer, parser->buffer_pos)) {
                    yaml_parser_set_scanner_error(parser, "while scanning a plain scalar", start_mark,
                                                  "found a tab character that violates indentation");
                    return false;
                }

                // Consume a space or a tab character.
                if (!leading_blanks) {
                    read(parser, whitespaces);
                } else {
                    skip(parser);
                }
            } else {
                if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;

                // Check if it is a first line break.
                if (!leading_blanks) {
                    whitespaces.clear();
                    read_line(parser, leading_break);
                    leading_blanks = true;
                } else {
                    read_line(parser, trailing_breaks);
                }
            }
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
        }

        // Check indentation level.
        if (parser->flow_level == 0 && parser->mark.column < indent) break;
    }

    // Create a token.
    *token = yaml_token_t{};
    token->typ = yaml_SCALAR_TOKEN;
    token->start_mark = start_mark;
    token->end_mark = end_mark;
    token->value = std::move(s);
    token->style = yaml_PLAIN_SCALAR_STYLE;

    // Note that we change the 'simple_key_allowed' flag.
    if (leading_blanks) parser->simple_key_allowed = true;
    return true;
}

static bool yaml_parser_scan_line_comment(yaml_parser_t* parser, yaml_mark_t token_mark) {
    if (parser->newlines > 0) return true;

    yaml_mark_t start_mark;
    std::string text;

    for (int peek = 0; peek < 512; peek++) {
        if (parser->unread < peek + 1 && !yaml_parser_update_buffer(parser, peek + 1)) break;
        if (is_blank(parser->buffer, parser->buffer_pos + peek)) continue;
        if (B(parser, peek) == '#') {
            int seen = parser->mark.index + peek;
            for (;;) {
                if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
                if (is_breakz(parser->buffer, parser->buffer_pos)) {
                    if (parser->mark.index >= seen) break;
                    if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
                    skip_line(parser);
                } else if (parser->mark.index >= seen) {
                    if (text.size() == 0) start_mark = parser->mark;
                    read(parser, text);
                } else {
                    skip(parser);
                }
            }
        }
        break;
    }
    if (text.size() > 0) {
        yaml_comment_t comment;
        comment.token_mark = token_mark;
        comment.start_mark = start_mark;
        comment.line = std::move(text);
        parser->comments.push_back(std::move(comment));
    }
    return true;
}

static bool yaml_parser_scan_comments(yaml_parser_t* parser, yaml_mark_t scan_mark) {
    yaml_token_t token = parser->tokens.back();

    if (token.typ == yaml_FLOW_ENTRY_TOKEN && parser->tokens.size() > 1) token = parser->tokens[parser->tokens.size() - 2];

    yaml_mark_t token_mark = token.start_mark;
    yaml_mark_t start_mark;
    int next_indent = parser->indent;
    if (next_indent < 0) next_indent = 0;

    bool recent_empty = false;
    bool first_empty = parser->newlines <= 1;

    int line = parser->mark.line;
    int column = parser->mark.column;

    std::string text;

    // The foot line is the place where a comment must start to
    // still be considered as a foot of the prior content.
    // If there's some content in the currently parsed line, then
    // the foot is the line below it.
    int foot_line = -1;
    if (scan_mark.line > 0) {
        foot_line = parser->mark.line - parser->newlines + 1;
        if (parser->newlines == 0 && parser->mark.column > 1) foot_line++;
    }

    int peek = 0;
    for (; peek < 512; peek++) {
        if (parser->unread < peek + 1 && !yaml_parser_update_buffer(parser, peek + 1)) break;
        column++;
        if (is_blank(parser->buffer, parser->buffer_pos + peek)) continue;
        std::uint8_t c = B(parser, peek);
        bool close_flow = parser->flow_level > 0 && (c == ']' || c == '}');
        if (close_flow || is_breakz(parser->buffer, parser->buffer_pos + peek)) {
            // Got line break or terminator.
            if (close_flow || !recent_empty) {
                if (close_flow || (first_empty && ((start_mark.line == foot_line && token.typ != yaml_VALUE_TOKEN) ||
                                                   start_mark.column - 1 < next_indent))) {
                    // This is the first empty line and there were no empty lines before,
                    // so this initial part of the comment is a foot of the prior token
                    // instead of being a head for the following one. Split it up.
                    // Alternatively, this might also be the last comment inside a flow
                    // scope, so it must be a footer.
                    if (text.size() > 0) {
                        if (start_mark.column - 1 < next_indent) {
                            // If dedented it's unrelated to the prior token.
                            token_mark = start_mark;
                        }
                        yaml_comment_t comment;
                        comment.scan_mark = scan_mark;
                        comment.token_mark = token_mark;
                        comment.start_mark = start_mark;
                        comment.end_mark = yaml_mark_t{parser->mark.index + peek, line, column};
                        comment.foot = std::move(text);
                        parser->comments.push_back(std::move(comment));
                        scan_mark = yaml_mark_t{parser->mark.index + peek, line, column};
                        token_mark = scan_mark;
                        text.clear();
                    }
                } else {
                    if (text.size() > 0 && B(parser, peek) != 0) text.push_back('\n');
                }
            }
            if (!is_break(parser->buffer, parser->buffer_pos + peek)) break;
            first_empty = false;
            recent_empty = true;
            column = 0;
            line++;
            continue;
        }

        if (text.size() > 0 && (close_flow || (column - 1 < next_indent && column != start_mark.column))) {
            // The comment at the different indentation is a foot of the
            // preceding data rather than a head of the upcoming one.
            yaml_comment_t comment;
            comment.scan_mark = scan_mark;
            comment.token_mark = token_mark;
            comment.start_mark = start_mark;
            comment.end_mark = yaml_mark_t{parser->mark.index + peek, line, column};
            comment.foot = std::move(text);
            parser->comments.push_back(std::move(comment));
            scan_mark = yaml_mark_t{parser->mark.index + peek, line, column};
            token_mark = scan_mark;
            text.clear();
        }

        if (B(parser, peek) != '#') break;

        if (text.size() == 0) {
            start_mark = yaml_mark_t{parser->mark.index + peek, line, column};
        } else {
            text.push_back('\n');
        }

        recent_empty = false;

        // Consume until after the consumed comment line.
        int seen = parser->mark.index + peek;
        for (;;) {
            if (parser->unread < 1 && !yaml_parser_update_buffer(parser, 1)) return false;
            if (is_breakz(parser->buffer, parser->buffer_pos)) {
                if (parser->mark.index >= seen) break;
                if (parser->unread < 2 && !yaml_parser_update_buffer(parser, 2)) return false;
                skip_line(parser);
            } else if (parser->mark.index >= seen) {
                read(parser, text);
            } else {
                skip(parser);
            }
        }

        peek = 0;
        column = 0;
        line = parser->mark.line;
        next_indent = parser->indent;
        if (next_indent < 0) next_indent = 0;
    }

    if (text.size() > 0) {
        yaml_comment_t comment;
        comment.scan_mark = scan_mark;
        comment.token_mark = start_mark;
        comment.start_mark = start_mark;
        comment.end_mark = yaml_mark_t{parser->mark.index + peek - 1, line, column};
        comment.head = std::move(text);
        parser->comments.push_back(std::move(comment));
    }
    return true;
}

}  // namespace gopp::yaml
