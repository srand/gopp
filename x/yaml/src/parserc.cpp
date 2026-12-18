// After go.yaml.in/yaml/v3 v3.0.5's parserc.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
#include "yamlh.hpp"

namespace gopp::yaml {

// The parser implements the following grammar:
//
// stream               ::= STREAM-START implicit_document? explicit_document* STREAM-END
// implicit_document    ::= block_node DOCUMENT-END*
// explicit_document    ::= DIRECTIVE* DOCUMENT-START block_node? DOCUMENT-END*
// block_node_or_indentless_sequence    ::=
//                          ALIAS
//                          | properties (block_content | indentless_block_sequence)?
//                          | block_content
//                          | indentless_block_sequence
// block_node           ::= ALIAS
//                          | properties block_content?
//                          | block_content
// flow_node            ::= ALIAS
//                          | properties flow_content?
//                          | flow_content
// properties           ::= TAG ANCHOR? | ANCHOR TAG?
// block_content        ::= block_collection | flow_collection | SCALAR
// flow_content         ::= flow_collection | SCALAR
// block_collection     ::= block_sequence | block_mapping
// flow_collection      ::= flow_sequence | flow_mapping
// block_sequence       ::= BLOCK-SEQUENCE-START (BLOCK-ENTRY block_node?)* BLOCK-END
// indentless_sequence  ::= (BLOCK-ENTRY block_node?)+
// block_mapping        ::= BLOCK-MAPPING_START
//                          ((KEY block_node_or_indentless_sequence?)?
//                          (VALUE block_node_or_indentless_sequence?)?)*
//                          BLOCK-END
// flow_sequence        ::= FLOW-SEQUENCE-START
//                          (flow_sequence_entry FLOW-ENTRY)*
//                          flow_sequence_entry?
//                          FLOW-SEQUENCE-END
// flow_sequence_entry  ::= flow_node | KEY flow_node? (VALUE flow_node?)?
// flow_mapping         ::= FLOW-MAPPING-START
//                          (flow_mapping_entry FLOW-ENTRY)*
//                          flow_mapping_entry?
//                          FLOW-MAPPING-END
// flow_mapping_entry   ::= flow_node | KEY flow_node? (VALUE flow_node?)?

// A token returned by peek_token points into parser->tokens, which the next
// peek_token may move: read what is needed from it before peeking again.

static void yaml_parser_unfold_comments(yaml_parser_t* parser, yaml_token_t* token);
static bool yaml_parser_state_machine(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_stream_start(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_document_start(yaml_parser_t* parser, yaml_event_t* event, bool implicit);
static bool yaml_parser_parse_document_content(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_document_end(yaml_parser_t* parser, yaml_event_t* event);
static void yaml_parser_set_event_comments(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_node(yaml_parser_t* parser, yaml_event_t* event, bool block, bool indentless_sequence);
static bool yaml_parser_parse_block_sequence_entry(yaml_parser_t* parser, yaml_event_t* event, bool first);
static bool yaml_parser_parse_indentless_sequence_entry(yaml_parser_t* parser, yaml_event_t* event);
static void yaml_parser_split_stem_comment(yaml_parser_t* parser, int stem_len);
static bool yaml_parser_parse_block_mapping_key(yaml_parser_t* parser, yaml_event_t* event, bool first);
static bool yaml_parser_parse_block_mapping_value(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_flow_sequence_entry(yaml_parser_t* parser, yaml_event_t* event, bool first);
static bool yaml_parser_parse_flow_sequence_entry_mapping_key(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_flow_sequence_entry_mapping_value(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_flow_sequence_entry_mapping_end(yaml_parser_t* parser, yaml_event_t* event);
static bool yaml_parser_parse_flow_mapping_key(yaml_parser_t* parser, yaml_event_t* event, bool first);
static bool yaml_parser_parse_flow_mapping_value(yaml_parser_t* parser, yaml_event_t* event, bool empty);
static bool yaml_parser_process_empty_scalar(yaml_parser_t* parser, yaml_event_t* event, yaml_mark_t mark);
static bool yaml_parser_process_directives(yaml_parser_t* parser,
                                           std::optional<yaml_version_directive_t>* version_directive_ref,
                                           std::vector<yaml_tag_directive_t>* tag_directives_ref);
static bool yaml_parser_append_tag_directive(yaml_parser_t* parser, const yaml_tag_directive_t& value, bool allow_duplicates,
                                             yaml_mark_t mark);

// Pops the top of a stack.
template <typename T>
static T pop(std::vector<T>& stack) {
    T v = stack.back();
    stack.pop_back();
    return v;
}

// Peek the next token in the token queue.
static yaml_token_t* peek_token(yaml_parser_t* parser) {
    if (parser->token_available || yaml_parser_fetch_more_tokens(parser)) {
        yaml_token_t* token = &parser->tokens[parser->tokens_head];
        yaml_parser_unfold_comments(parser, token);
        return token;
    }
    return nullptr;
}

// yaml_parser_unfold_comments walks through the comments queue and joins all
// comments behind the position of the provided token into the respective
// top-level comment slices in the parser.
static void yaml_parser_unfold_comments(yaml_parser_t* parser, yaml_token_t* token) {
    while (static_cast<std::size_t>(parser->comments_head) < parser->comments.size() &&
           token->start_mark.index >= parser->comments[parser->comments_head].token_mark.index) {
        yaml_comment_t* comment = &parser->comments[parser->comments_head];
        if (comment->head.size() > 0) {
            if (token->typ == yaml_BLOCK_END_TOKEN) {
                // No heads on ends, so keep comment.head for a follow up token.
                break;
            }
            if (parser->head_comment.size() > 0) parser->head_comment.push_back('\n');
            parser->head_comment.append(comment->head);
        }
        if (comment->foot.size() > 0) {
            if (parser->foot_comment.size() > 0) parser->foot_comment.push_back('\n');
            parser->foot_comment.append(comment->foot);
        }
        if (comment->line.size() > 0) {
            if (parser->line_comment.size() > 0) parser->line_comment.push_back('\n');
            parser->line_comment.append(comment->line);
        }
        *comment = yaml_comment_t{};
        parser->comments_head++;
    }
}

// Remove the next token from the queue (must be called after peek_token).
static void skip_token(yaml_parser_t* parser) {
    parser->token_available = false;
    parser->tokens_parsed++;
    parser->stream_end_produced = parser->tokens[parser->tokens_head].typ == yaml_STREAM_END_TOKEN;
    parser->tokens_head++;
}

// Get the next event.
bool yaml_parser_parse(yaml_parser_t* parser, yaml_event_t* event) {
    // Erase the event object.
    *event = yaml_event_t{};

    // No events after the end of the stream or error.
    if (parser->stream_end_produced || parser->error != yaml_NO_ERROR || parser->state == yaml_PARSE_END_STATE) {
        return true;
    }

    // Generate the next event.
    return yaml_parser_state_machine(parser, event);
}

// Set parser error.
static bool yaml_parser_set_parser_error(yaml_parser_t* parser, std::string problem, yaml_mark_t problem_mark) {
    parser->error = yaml_PARSER_ERROR;
    parser->problem = std::move(problem);
    parser->problem_mark = problem_mark;
    return false;
}

static bool yaml_parser_set_parser_error_context(yaml_parser_t* parser, std::string context, yaml_mark_t context_mark,
                                                 std::string problem, yaml_mark_t problem_mark) {
    parser->error = yaml_PARSER_ERROR;
    parser->context = std::move(context);
    parser->context_mark = context_mark;
    parser->problem = std::move(problem);
    parser->problem_mark = problem_mark;
    return false;
}

// State dispatcher.
static bool yaml_parser_state_machine(yaml_parser_t* parser, yaml_event_t* event) {
    // trace("yaml_parser_state_machine", "state:", parser.state.String())

    switch (parser->state) {
    case yaml_PARSE_STREAM_START_STATE: return yaml_parser_parse_stream_start(parser, event);

    case yaml_PARSE_IMPLICIT_DOCUMENT_START_STATE: return yaml_parser_parse_document_start(parser, event, true);

    case yaml_PARSE_DOCUMENT_START_STATE: return yaml_parser_parse_document_start(parser, event, false);

    case yaml_PARSE_DOCUMENT_CONTENT_STATE: return yaml_parser_parse_document_content(parser, event);

    case yaml_PARSE_DOCUMENT_END_STATE: return yaml_parser_parse_document_end(parser, event);

    case yaml_PARSE_BLOCK_NODE_STATE: return yaml_parser_parse_node(parser, event, true, false);

    case yaml_PARSE_BLOCK_NODE_OR_INDENTLESS_SEQUENCE_STATE: return yaml_parser_parse_node(parser, event, true, true);

    case yaml_PARSE_FLOW_NODE_STATE: return yaml_parser_parse_node(parser, event, false, false);

    case yaml_PARSE_BLOCK_SEQUENCE_FIRST_ENTRY_STATE: return yaml_parser_parse_block_sequence_entry(parser, event, true);

    case yaml_PARSE_BLOCK_SEQUENCE_ENTRY_STATE: return yaml_parser_parse_block_sequence_entry(parser, event, false);

    case yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE: return yaml_parser_parse_indentless_sequence_entry(parser, event);

    case yaml_PARSE_BLOCK_MAPPING_FIRST_KEY_STATE: return yaml_parser_parse_block_mapping_key(parser, event, true);

    case yaml_PARSE_BLOCK_MAPPING_KEY_STATE: return yaml_parser_parse_block_mapping_key(parser, event, false);

    case yaml_PARSE_BLOCK_MAPPING_VALUE_STATE: return yaml_parser_parse_block_mapping_value(parser, event);

    case yaml_PARSE_FLOW_SEQUENCE_FIRST_ENTRY_STATE: return yaml_parser_parse_flow_sequence_entry(parser, event, true);

    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_STATE: return yaml_parser_parse_flow_sequence_entry(parser, event, false);

    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_KEY_STATE:
        return yaml_parser_parse_flow_sequence_entry_mapping_key(parser, event);

    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE_STATE:
        return yaml_parser_parse_flow_sequence_entry_mapping_value(parser, event);

    case yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_END_STATE:
        return yaml_parser_parse_flow_sequence_entry_mapping_end(parser, event);

    case yaml_PARSE_FLOW_MAPPING_FIRST_KEY_STATE: return yaml_parser_parse_flow_mapping_key(parser, event, true);

    case yaml_PARSE_FLOW_MAPPING_KEY_STATE: return yaml_parser_parse_flow_mapping_key(parser, event, false);

    case yaml_PARSE_FLOW_MAPPING_VALUE_STATE: return yaml_parser_parse_flow_mapping_value(parser, event, false);

    case yaml_PARSE_FLOW_MAPPING_EMPTY_VALUE_STATE: return yaml_parser_parse_flow_mapping_value(parser, event, true);

    default: panic("invalid parser state");
    }
}

// Parse the production:
//
//	stream   ::= STREAM-START implicit_document? explicit_document* STREAM-END
//	             ************
static bool yaml_parser_parse_stream_start(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    if (token->typ != yaml_STREAM_START_TOKEN) {
        return yaml_parser_set_parser_error(parser, "did not find expected <stream-start>", token->start_mark);
    }
    parser->state = yaml_PARSE_IMPLICIT_DOCUMENT_START_STATE;
    *event = yaml_event_t{};
    event->typ = yaml_STREAM_START_EVENT;
    event->start_mark = token->start_mark;
    event->end_mark = token->end_mark;
    event->encoding = token->encoding;
    skip_token(parser);
    return true;
}

// Parse the productions:
//
//	implicit_document    ::= block_node DOCUMENT-END*
//	                         *
//	explicit_document    ::= DIRECTIVE* DOCUMENT-START block_node? DOCUMENT-END*
//	                         *************************
static bool yaml_parser_parse_document_start(yaml_parser_t* parser, yaml_event_t* event, bool implicit) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    // Parse extra document end indicators.
    if (!implicit) {
        while (token->typ == yaml_DOCUMENT_END_TOKEN) {
            skip_token(parser);
            token = peek_token(parser);
            if (token == nullptr) return false;
        }
    }

    if (implicit && token->typ != yaml_VERSION_DIRECTIVE_TOKEN && token->typ != yaml_TAG_DIRECTIVE_TOKEN &&
        token->typ != yaml_DOCUMENT_START_TOKEN && token->typ != yaml_STREAM_END_TOKEN) {
        // Parse an implicit document.
        if (!yaml_parser_process_directives(parser, nullptr, nullptr)) return false;
        // The directives' peek may have moved the queue.
        token = &parser->tokens[parser->tokens_head];
        parser->states.push_back(yaml_PARSE_DOCUMENT_END_STATE);
        parser->state = yaml_PARSE_BLOCK_NODE_STATE;

        std::string head_comment;
        if (parser->head_comment.size() > 0) {
            // [Go] Scan the header comment backwards, and if an empty line is found, break
            //      the header so the part before the last empty line goes into the
            //      document header, while the bottom of it goes into a follow up event.
            for (int i = static_cast<int>(parser->head_comment.size()) - 1; i > 0; i--) {
                if (parser->head_comment[i] == '\n') {
                    if (i == static_cast<int>(parser->head_comment.size()) - 1) {
                        head_comment = parser->head_comment.substr(0, i);
                        parser->head_comment = parser->head_comment.substr(i + 1);
                        break;
                    } else if (parser->head_comment[i - 1] == '\n') {
                        head_comment = parser->head_comment.substr(0, i - 1);
                        parser->head_comment = parser->head_comment.substr(i + 1);
                        break;
                    }
                }
            }
        }

        *event = yaml_event_t{};
        event->typ = yaml_DOCUMENT_START_EVENT;
        event->start_mark = token->start_mark;
        event->end_mark = token->end_mark;
        event->head_comment = std::move(head_comment);

    } else if (token->typ != yaml_STREAM_END_TOKEN) {
        // Parse an explicit document.
        std::optional<yaml_version_directive_t> version_directive;
        std::vector<yaml_tag_directive_t> tag_directives;
        yaml_mark_t start_mark = token->start_mark;
        if (!yaml_parser_process_directives(parser, &version_directive, &tag_directives)) return false;
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_DOCUMENT_START_TOKEN) {
            yaml_parser_set_parser_error(parser, "did not find expected <document start>", token->start_mark);
            return false;
        }
        parser->states.push_back(yaml_PARSE_DOCUMENT_END_STATE);
        parser->state = yaml_PARSE_DOCUMENT_CONTENT_STATE;
        yaml_mark_t end_mark = token->end_mark;

        *event = yaml_event_t{};
        event->typ = yaml_DOCUMENT_START_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->version_directive = version_directive;
        event->tag_directives = std::move(tag_directives);
        event->implicit = false;
        skip_token(parser);

    } else {
        // Parse the stream end.
        parser->state = yaml_PARSE_END_STATE;
        *event = yaml_event_t{};
        event->typ = yaml_STREAM_END_EVENT;
        event->start_mark = token->start_mark;
        event->end_mark = token->end_mark;
        skip_token(parser);
    }

    return true;
}

// Parse the productions:
//
//	explicit_document    ::= DIRECTIVE* DOCUMENT-START block_node? DOCUMENT-END*
//	                                                   ***********
static bool yaml_parser_parse_document_content(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    if (token->typ == yaml_VERSION_DIRECTIVE_TOKEN || token->typ == yaml_TAG_DIRECTIVE_TOKEN ||
        token->typ == yaml_DOCUMENT_START_TOKEN || token->typ == yaml_DOCUMENT_END_TOKEN ||
        token->typ == yaml_STREAM_END_TOKEN) {
        parser->state = pop(parser->states);
        return yaml_parser_process_empty_scalar(parser, event, token->start_mark);
    }
    return yaml_parser_parse_node(parser, event, true, false);
}

// Parse the productions:
//
//	implicit_document    ::= block_node DOCUMENT-END*
//	                                    *************
//	explicit_document    ::= DIRECTIVE* DOCUMENT-START block_node? DOCUMENT-END*
static bool yaml_parser_parse_document_end(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    yaml_mark_t start_mark = token->start_mark;
    yaml_mark_t end_mark = token->start_mark;

    bool implicit = true;
    if (token->typ == yaml_DOCUMENT_END_TOKEN) {
        end_mark = token->end_mark;
        skip_token(parser);
        implicit = false;
    }

    parser->tag_directives.clear();

    parser->state = yaml_PARSE_DOCUMENT_START_STATE;
    *event = yaml_event_t{};
    event->typ = yaml_DOCUMENT_END_EVENT;
    event->start_mark = start_mark;
    event->end_mark = end_mark;
    event->implicit = implicit;
    yaml_parser_set_event_comments(parser, event);
    if (event->head_comment.size() > 0 && event->foot_comment.size() == 0) {
        event->foot_comment = std::move(event->head_comment);
        event->head_comment.clear();
    }
    return true;
}

static void yaml_parser_set_event_comments(yaml_parser_t* parser, yaml_event_t* event) {
    event->head_comment = std::move(parser->head_comment);
    event->line_comment = std::move(parser->line_comment);
    event->foot_comment = std::move(parser->foot_comment);
    parser->head_comment.clear();
    parser->line_comment.clear();
    parser->foot_comment.clear();
    parser->tail_comment.clear();
    parser->stem_comment.clear();
}

// Parse the productions:
//
//	block_node_or_indentless_sequence    ::=
//	                         ALIAS
//	                         *****
//	                         | properties (block_content | indentless_block_sequence)?
//	                           **********  *
//	                         | block_content | indentless_block_sequence
//	                           *
//	block_node           ::= ALIAS
//	                         *****
//	                         | properties block_content?
//	                           ********** *
//	                         | block_content
//	                           *
//	flow_node            ::= ALIAS
//	                         *****
//	                         | properties flow_content?
//	                           ********** *
//	                         | flow_content
//	                           *
//	properties           ::= TAG ANCHOR? | ANCHOR TAG?
//	                         *************************
//	block_content        ::= block_collection | flow_collection | SCALAR
//	                                                              ******
//	flow_content         ::= flow_collection | SCALAR
//	                                           ******
static bool yaml_parser_parse_node(yaml_parser_t* parser, yaml_event_t* event, bool block, bool indentless_sequence) {
    // defer trace("yaml_parser_parse_node", "block:", block, "indentless_sequence:", indentless_sequence)()

    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    if (token->typ == yaml_ALIAS_TOKEN) {
        parser->state = pop(parser->states);
        *event = yaml_event_t{};
        event->typ = yaml_ALIAS_EVENT;
        event->start_mark = token->start_mark;
        event->end_mark = token->end_mark;
        event->anchor = token->value;
        yaml_parser_set_event_comments(parser, event);
        skip_token(parser);
        return true;
    }

    yaml_mark_t start_mark = token->start_mark;
    yaml_mark_t end_mark = token->start_mark;

    bool tag_token = false;
    std::string tag_handle, tag_suffix, anchor;
    yaml_mark_t tag_mark;
    if (token->typ == yaml_ANCHOR_TOKEN) {
        anchor = token->value;
        start_mark = token->start_mark;
        end_mark = token->end_mark;
        skip_token(parser);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ == yaml_TAG_TOKEN) {
            tag_token = true;
            tag_handle = token->value;
            tag_suffix = token->suffix;
            tag_mark = token->start_mark;
            end_mark = token->end_mark;
            skip_token(parser);
            token = peek_token(parser);
            if (token == nullptr) return false;
        }
    } else if (token->typ == yaml_TAG_TOKEN) {
        tag_token = true;
        tag_handle = token->value;
        tag_suffix = token->suffix;
        start_mark = token->start_mark;
        tag_mark = token->start_mark;
        end_mark = token->end_mark;
        skip_token(parser);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ == yaml_ANCHOR_TOKEN) {
            anchor = token->value;
            end_mark = token->end_mark;
            skip_token(parser);
            token = peek_token(parser);
            if (token == nullptr) return false;
        }
    }

    std::string tag;
    if (tag_token) {
        if (tag_handle.size() == 0) {
            tag = std::move(tag_suffix);
            tag_suffix.clear();
        } else {
            for (std::size_t i = 0; i < parser->tag_directives.size(); i++) {
                if (parser->tag_directives[i].handle == tag_handle) {
                    tag = parser->tag_directives[i].prefix;
                    tag.append(tag_suffix);
                    break;
                }
            }
            if (tag.size() == 0) {
                yaml_parser_set_parser_error_context(parser, "while parsing a node", start_mark, "found undefined tag handle",
                                                     tag_mark);
                return false;
            }
        }
    }

    bool implicit = tag.size() == 0;
    if (indentless_sequence && token->typ == yaml_BLOCK_ENTRY_TOKEN) {
        end_mark = token->end_mark;
        parser->state = yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE;
        *event = yaml_event_t{};
        event->typ = yaml_SEQUENCE_START_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->implicit = implicit;
        event->style = yaml_style_t(yaml_BLOCK_SEQUENCE_STYLE);
        return true;
    }
    if (token->typ == yaml_SCALAR_TOKEN) {
        bool plain_implicit = false, quoted_implicit = false;
        end_mark = token->end_mark;
        if ((tag.size() == 0 && token->style == yaml_PLAIN_SCALAR_STYLE) || (tag.size() == 1 && tag[0] == '!')) {
            plain_implicit = true;
        } else if (tag.size() == 0) {
            quoted_implicit = true;
        }
        parser->state = pop(parser->states);

        *event = yaml_event_t{};
        event->typ = yaml_SCALAR_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->value = token->value;
        event->implicit = plain_implicit;
        event->quoted_implicit = quoted_implicit;
        event->style = yaml_style_t(token->style);
        yaml_parser_set_event_comments(parser, event);
        skip_token(parser);
        return true;
    }
    if (token->typ == yaml_FLOW_SEQUENCE_START_TOKEN) {
        // [Go] Some of the events below can be merged as they differ only on style.
        end_mark = token->end_mark;
        parser->state = yaml_PARSE_FLOW_SEQUENCE_FIRST_ENTRY_STATE;
        *event = yaml_event_t{};
        event->typ = yaml_SEQUENCE_START_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->implicit = implicit;
        event->style = yaml_style_t(yaml_FLOW_SEQUENCE_STYLE);
        yaml_parser_set_event_comments(parser, event);
        return true;
    }
    if (token->typ == yaml_FLOW_MAPPING_START_TOKEN) {
        end_mark = token->end_mark;
        parser->state = yaml_PARSE_FLOW_MAPPING_FIRST_KEY_STATE;
        *event = yaml_event_t{};
        event->typ = yaml_MAPPING_START_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->implicit = implicit;
        event->style = yaml_style_t(yaml_FLOW_MAPPING_STYLE);
        yaml_parser_set_event_comments(parser, event);
        return true;
    }
    if (block && token->typ == yaml_BLOCK_SEQUENCE_START_TOKEN) {
        end_mark = token->end_mark;
        parser->state = yaml_PARSE_BLOCK_SEQUENCE_FIRST_ENTRY_STATE;
        *event = yaml_event_t{};
        event->typ = yaml_SEQUENCE_START_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->implicit = implicit;
        event->style = yaml_style_t(yaml_BLOCK_SEQUENCE_STYLE);
        if (!parser->stem_comment.empty()) {
            event->head_comment = std::move(parser->stem_comment);
            parser->stem_comment.clear();
        }
        return true;
    }
    if (block && token->typ == yaml_BLOCK_MAPPING_START_TOKEN) {
        end_mark = token->end_mark;
        parser->state = yaml_PARSE_BLOCK_MAPPING_FIRST_KEY_STATE;
        *event = yaml_event_t{};
        event->typ = yaml_MAPPING_START_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->implicit = implicit;
        event->style = yaml_style_t(yaml_BLOCK_MAPPING_STYLE);
        if (!parser->stem_comment.empty()) {
            event->head_comment = std::move(parser->stem_comment);
            parser->stem_comment.clear();
        }
        return true;
    }
    if (anchor.size() > 0 || tag.size() > 0) {
        parser->state = pop(parser->states);

        *event = yaml_event_t{};
        event->typ = yaml_SCALAR_EVENT;
        event->start_mark = start_mark;
        event->end_mark = end_mark;
        event->anchor = std::move(anchor);
        event->tag = std::move(tag);
        event->implicit = implicit;
        event->quoted_implicit = false;
        event->style = yaml_style_t(yaml_PLAIN_SCALAR_STYLE);
        return true;
    }

    std::string context = "while parsing a flow node";
    if (block) context = "while parsing a block node";
    yaml_parser_set_parser_error_context(parser, context, start_mark, "did not find expected node content", token->start_mark);
    return false;
}

// Parse the productions:
//
//	block_sequence ::= BLOCK-SEQUENCE-START (BLOCK-ENTRY block_node?)* BLOCK-END
//	                   ********************  *********** *             *********
static bool yaml_parser_parse_block_sequence_entry(yaml_parser_t* parser, yaml_event_t* event, bool first) {
    if (first) {
        yaml_token_t* token = peek_token(parser);
        if (token == nullptr) return false;
        parser->marks.push_back(token->start_mark);
        skip_token(parser);
    }

    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    if (token->typ == yaml_BLOCK_ENTRY_TOKEN) {
        yaml_mark_t mark = token->end_mark;
        int prior_head_len = static_cast<int>(parser->head_comment.size());
        skip_token(parser);
        yaml_parser_split_stem_comment(parser, prior_head_len);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_BLOCK_ENTRY_TOKEN && token->typ != yaml_BLOCK_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_BLOCK_SEQUENCE_ENTRY_STATE);
            return yaml_parser_parse_node(parser, event, true, false);
        } else {
            parser->state = yaml_PARSE_BLOCK_SEQUENCE_ENTRY_STATE;
            return yaml_parser_process_empty_scalar(parser, event, mark);
        }
    }
    if (token->typ == yaml_BLOCK_END_TOKEN) {
        parser->state = pop(parser->states);
        parser->marks.pop_back();

        *event = yaml_event_t{};
        event->typ = yaml_SEQUENCE_END_EVENT;
        event->start_mark = token->start_mark;
        event->end_mark = token->end_mark;

        skip_token(parser);
        return true;
    }

    yaml_mark_t context_mark = pop(parser->marks);
    return yaml_parser_set_parser_error_context(parser, "while parsing a block collection", context_mark,
                                                "did not find expected '-' indicator", token->start_mark);
}

// Parse the productions:
//
//	indentless_sequence  ::= (BLOCK-ENTRY block_node?)+
//	                          *********** *
static bool yaml_parser_parse_indentless_sequence_entry(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    if (token->typ == yaml_BLOCK_ENTRY_TOKEN) {
        yaml_mark_t mark = token->end_mark;
        int prior_head_len = static_cast<int>(parser->head_comment.size());
        skip_token(parser);
        yaml_parser_split_stem_comment(parser, prior_head_len);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_BLOCK_ENTRY_TOKEN && token->typ != yaml_KEY_TOKEN && token->typ != yaml_VALUE_TOKEN &&
            token->typ != yaml_BLOCK_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE);
            return yaml_parser_parse_node(parser, event, true, false);
        }
        parser->state = yaml_PARSE_INDENTLESS_SEQUENCE_ENTRY_STATE;
        return yaml_parser_process_empty_scalar(parser, event, mark);
    }
    parser->state = pop(parser->states);

    *event = yaml_event_t{};
    event->typ = yaml_SEQUENCE_END_EVENT;
    event->start_mark = token->start_mark;
    event->end_mark = token->start_mark;  // [Go] Shouldn't this be token.end_mark?
    return true;
}

// Split stem comment from head comment.
//
// When a sequence or map is found under a sequence entry, the former head comment
// is assigned to the underlying sequence or map as a whole, not the individual
// sequence or map entry as would be expected otherwise. To handle this case the
// previous head comment is moved aside as the stem comment.
static void yaml_parser_split_stem_comment(yaml_parser_t* parser, int stem_len) {
    if (stem_len == 0) return;

    yaml_token_t* token = peek_token(parser);
    if (token == nullptr || (token->typ != yaml_BLOCK_SEQUENCE_START_TOKEN && token->typ != yaml_BLOCK_MAPPING_START_TOKEN)) {
        return;
    }

    parser->stem_comment = parser->head_comment.substr(0, stem_len);
    if (static_cast<int>(parser->head_comment.size()) == stem_len) {
        parser->head_comment.clear();
    } else {
        // Copy suffix to prevent very strange bugs if someone ever appends
        // further bytes to the prefix in the stem_comment slice above.
        parser->head_comment = parser->head_comment.substr(stem_len + 1);
    }
}

// Parse the productions:
//
//	block_mapping        ::= BLOCK-MAPPING_START
//	                         *******************
//	                         ((KEY block_node_or_indentless_sequence?)?
//	                           *** *
//	                         (VALUE block_node_or_indentless_sequence?)?)*
//
//	                         BLOCK-END
//	                         *********
static bool yaml_parser_parse_block_mapping_key(yaml_parser_t* parser, yaml_event_t* event, bool first) {
    if (first) {
        yaml_token_t* token = peek_token(parser);
        if (token == nullptr) return false;
        parser->marks.push_back(token->start_mark);
        skip_token(parser);
    }

    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    // [Go] A tail comment was left from the prior mapping value processed. Emit an event
    //      as it needs to be processed with that value and not the following key.
    if (parser->tail_comment.size() > 0) {
        *event = yaml_event_t{};
        event->typ = yaml_TAIL_COMMENT_EVENT;
        event->start_mark = token->start_mark;
        event->end_mark = token->end_mark;
        event->foot_comment = std::move(parser->tail_comment);
        parser->tail_comment.clear();
        return true;
    }

    if (token->typ == yaml_KEY_TOKEN) {
        yaml_mark_t mark = token->end_mark;
        skip_token(parser);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_KEY_TOKEN && token->typ != yaml_VALUE_TOKEN && token->typ != yaml_BLOCK_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_BLOCK_MAPPING_VALUE_STATE);
            return yaml_parser_parse_node(parser, event, true, true);
        } else {
            parser->state = yaml_PARSE_BLOCK_MAPPING_VALUE_STATE;
            return yaml_parser_process_empty_scalar(parser, event, mark);
        }
    } else if (token->typ == yaml_BLOCK_END_TOKEN) {
        parser->state = pop(parser->states);
        parser->marks.pop_back();
        *event = yaml_event_t{};
        event->typ = yaml_MAPPING_END_EVENT;
        event->start_mark = token->start_mark;
        event->end_mark = token->end_mark;
        yaml_parser_set_event_comments(parser, event);
        skip_token(parser);
        return true;
    }

    yaml_mark_t context_mark = pop(parser->marks);
    return yaml_parser_set_parser_error_context(parser, "while parsing a block mapping", context_mark,
                                                "did not find expected key", token->start_mark);
}

// Parse the productions:
//
//	block_mapping        ::= BLOCK-MAPPING_START
//
//	                          ((KEY block_node_or_indentless_sequence?)?
//
//	                          (VALUE block_node_or_indentless_sequence?)?)*
//	                           ***** *
//	                          BLOCK-END
static bool yaml_parser_parse_block_mapping_value(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    if (token->typ == yaml_VALUE_TOKEN) {
        yaml_mark_t mark = token->end_mark;
        skip_token(parser);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_KEY_TOKEN && token->typ != yaml_VALUE_TOKEN && token->typ != yaml_BLOCK_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_BLOCK_MAPPING_KEY_STATE);
            return yaml_parser_parse_node(parser, event, true, true);
        }
        parser->state = yaml_PARSE_BLOCK_MAPPING_KEY_STATE;
        return yaml_parser_process_empty_scalar(parser, event, mark);
    }
    parser->state = yaml_PARSE_BLOCK_MAPPING_KEY_STATE;
    return yaml_parser_process_empty_scalar(parser, event, token->start_mark);
}

// Parse the productions:
//
//	flow_sequence        ::= FLOW-SEQUENCE-START
//	                         *******************
//	                         (flow_sequence_entry FLOW-ENTRY)*
//	                          *                   **********
//	                         flow_sequence_entry?
//	                         *
//	                         FLOW-SEQUENCE-END
//	                         *****************
//	flow_sequence_entry  ::= flow_node | KEY flow_node? (VALUE flow_node?)?
//	                         *
static bool yaml_parser_parse_flow_sequence_entry(yaml_parser_t* parser, yaml_event_t* event, bool first) {
    if (first) {
        yaml_token_t* token = peek_token(parser);
        if (token == nullptr) return false;
        parser->marks.push_back(token->start_mark);
        skip_token(parser);
    }
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    if (token->typ != yaml_FLOW_SEQUENCE_END_TOKEN) {
        if (!first) {
            if (token->typ == yaml_FLOW_ENTRY_TOKEN) {
                skip_token(parser);
                token = peek_token(parser);
                if (token == nullptr) return false;
            } else {
                yaml_mark_t context_mark = pop(parser->marks);
                return yaml_parser_set_parser_error_context(parser, "while parsing a flow sequence", context_mark,
                                                            "did not find expected ',' or ']'", token->start_mark);
            }
        }

        if (token->typ == yaml_KEY_TOKEN) {
            parser->state = yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_KEY_STATE;
            *event = yaml_event_t{};
            event->typ = yaml_MAPPING_START_EVENT;
            event->start_mark = token->start_mark;
            event->end_mark = token->end_mark;
            event->implicit = true;
            event->style = yaml_style_t(yaml_FLOW_MAPPING_STYLE);
            skip_token(parser);
            return true;
        } else if (token->typ != yaml_FLOW_SEQUENCE_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_FLOW_SEQUENCE_ENTRY_STATE);
            return yaml_parser_parse_node(parser, event, false, false);
        }
    }

    parser->state = pop(parser->states);
    parser->marks.pop_back();

    *event = yaml_event_t{};
    event->typ = yaml_SEQUENCE_END_EVENT;
    event->start_mark = token->start_mark;
    event->end_mark = token->end_mark;
    yaml_parser_set_event_comments(parser, event);

    skip_token(parser);
    return true;
}

// Parse the productions:
//
//	flow_sequence_entry  ::= flow_node | KEY flow_node? (VALUE flow_node?)?
//	                                     *** *
static bool yaml_parser_parse_flow_sequence_entry_mapping_key(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    if (token->typ != yaml_VALUE_TOKEN && token->typ != yaml_FLOW_ENTRY_TOKEN && token->typ != yaml_FLOW_SEQUENCE_END_TOKEN) {
        parser->states.push_back(yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE_STATE);
        return yaml_parser_parse_node(parser, event, false, false);
    }
    yaml_mark_t mark = token->end_mark;
    skip_token(parser);
    parser->state = yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE_STATE;
    return yaml_parser_process_empty_scalar(parser, event, mark);
}

// Parse the productions:
//
//	flow_sequence_entry  ::= flow_node | KEY flow_node? (VALUE flow_node?)?
//	                                                     ***** *
static bool yaml_parser_parse_flow_sequence_entry_mapping_value(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    // The outer token's mark, kept before the inner peek may move the queue.
    yaml_mark_t token_start_mark = token->start_mark;
    if (token->typ == yaml_VALUE_TOKEN) {
        skip_token(parser);
        yaml_token_t* token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_FLOW_ENTRY_TOKEN && token->typ != yaml_FLOW_SEQUENCE_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_END_STATE);
            return yaml_parser_parse_node(parser, event, false, false);
        }
    }
    parser->state = yaml_PARSE_FLOW_SEQUENCE_ENTRY_MAPPING_END_STATE;
    return yaml_parser_process_empty_scalar(parser, event, token_start_mark);
}

// Parse the productions:
//
//	flow_sequence_entry  ::= flow_node | KEY flow_node? (VALUE flow_node?)?
//	                                                                     *
static bool yaml_parser_parse_flow_sequence_entry_mapping_end(yaml_parser_t* parser, yaml_event_t* event) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    parser->state = yaml_PARSE_FLOW_SEQUENCE_ENTRY_STATE;
    *event = yaml_event_t{};
    event->typ = yaml_MAPPING_END_EVENT;
    event->start_mark = token->start_mark;
    event->end_mark = token->start_mark;  // [Go] Shouldn't this be end_mark?
    return true;
}

// Parse the productions:
//
//	flow_mapping         ::= FLOW-MAPPING-START
//	                         ******************
//	                         (flow_mapping_entry FLOW-ENTRY)*
//	                          *                  **********
//	                         flow_mapping_entry?
//	                         ******************
//	                         FLOW-MAPPING-END
//	                         ****************
//	flow_mapping_entry   ::= flow_node | KEY flow_node? (VALUE flow_node?)?
//	                         *           *** *
static bool yaml_parser_parse_flow_mapping_key(yaml_parser_t* parser, yaml_event_t* event, bool first) {
    if (first) {
        yaml_token_t* token = peek_token(parser);
        // Go dereferences token unchecked here (a nil token would panic);
        // the state machine peeked it already, so it is never nil.
        if (token == nullptr) return false;
        parser->marks.push_back(token->start_mark);
        skip_token(parser);
    }

    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    if (token->typ != yaml_FLOW_MAPPING_END_TOKEN) {
        if (!first) {
            if (token->typ == yaml_FLOW_ENTRY_TOKEN) {
                skip_token(parser);
                token = peek_token(parser);
                if (token == nullptr) return false;
            } else {
                yaml_mark_t context_mark = pop(parser->marks);
                return yaml_parser_set_parser_error_context(parser, "while parsing a flow mapping", context_mark,
                                                            "did not find expected ',' or '}'", token->start_mark);
            }
        }

        if (token->typ == yaml_KEY_TOKEN) {
            skip_token(parser);
            token = peek_token(parser);
            if (token == nullptr) return false;
            if (token->typ != yaml_VALUE_TOKEN && token->typ != yaml_FLOW_ENTRY_TOKEN &&
                token->typ != yaml_FLOW_MAPPING_END_TOKEN) {
                parser->states.push_back(yaml_PARSE_FLOW_MAPPING_VALUE_STATE);
                return yaml_parser_parse_node(parser, event, false, false);
            } else {
                parser->state = yaml_PARSE_FLOW_MAPPING_VALUE_STATE;
                return yaml_parser_process_empty_scalar(parser, event, token->start_mark);
            }
        } else if (token->typ != yaml_FLOW_MAPPING_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_FLOW_MAPPING_EMPTY_VALUE_STATE);
            return yaml_parser_parse_node(parser, event, false, false);
        }
    }

    parser->state = pop(parser->states);
    parser->marks.pop_back();
    *event = yaml_event_t{};
    event->typ = yaml_MAPPING_END_EVENT;
    event->start_mark = token->start_mark;
    event->end_mark = token->end_mark;
    yaml_parser_set_event_comments(parser, event);
    skip_token(parser);
    return true;
}

// Parse the productions:
//
//	flow_mapping_entry   ::= flow_node | KEY flow_node? (VALUE flow_node?)?
//	                                  *                  ***** *
static bool yaml_parser_parse_flow_mapping_value(yaml_parser_t* parser, yaml_event_t* event, bool empty) {
    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;
    if (empty) {
        parser->state = yaml_PARSE_FLOW_MAPPING_KEY_STATE;
        return yaml_parser_process_empty_scalar(parser, event, token->start_mark);
    }
    if (token->typ == yaml_VALUE_TOKEN) {
        skip_token(parser);
        token = peek_token(parser);
        if (token == nullptr) return false;
        if (token->typ != yaml_FLOW_ENTRY_TOKEN && token->typ != yaml_FLOW_MAPPING_END_TOKEN) {
            parser->states.push_back(yaml_PARSE_FLOW_MAPPING_KEY_STATE);
            return yaml_parser_parse_node(parser, event, false, false);
        }
    }
    parser->state = yaml_PARSE_FLOW_MAPPING_KEY_STATE;
    return yaml_parser_process_empty_scalar(parser, event, token->start_mark);
}

// Generate an empty scalar event.
static bool yaml_parser_process_empty_scalar(yaml_parser_t* parser, yaml_event_t* event, yaml_mark_t mark) {
    *event = yaml_event_t{};
    event->typ = yaml_SCALAR_EVENT;
    event->start_mark = mark;
    event->end_mark = mark;
    event->value.clear();  // Empty
    event->implicit = true;
    event->style = yaml_style_t(yaml_PLAIN_SCALAR_STYLE);
    return true;
}

const std::vector<yaml_tag_directive_t> default_tag_directives = {
    {"!", "!"},
    {"!!", "tag:yaml.org,2002:"},
};

// Parse directives.
static bool yaml_parser_process_directives(yaml_parser_t* parser,
                                           std::optional<yaml_version_directive_t>* version_directive_ref,
                                           std::vector<yaml_tag_directive_t>* tag_directives_ref) {
    std::optional<yaml_version_directive_t> version_directive;
    std::vector<yaml_tag_directive_t> tag_directives;

    yaml_token_t* token = peek_token(parser);
    if (token == nullptr) return false;

    while (token->typ == yaml_VERSION_DIRECTIVE_TOKEN || token->typ == yaml_TAG_DIRECTIVE_TOKEN) {
        if (token->typ == yaml_VERSION_DIRECTIVE_TOKEN) {
            if (version_directive.has_value()) {
                yaml_parser_set_parser_error(parser, "found duplicate %YAML directive", token->start_mark);
                return false;
            }
            if (token->major != 1 || token->minor != 1) {
                yaml_parser_set_parser_error(parser, "found incompatible YAML document", token->start_mark);
                return false;
            }
            version_directive = yaml_version_directive_t{token->major, token->minor};
        } else if (token->typ == yaml_TAG_DIRECTIVE_TOKEN) {
            yaml_tag_directive_t value{token->value, token->prefix};
            if (!yaml_parser_append_tag_directive(parser, value, false, token->start_mark)) return false;
            tag_directives.push_back(std::move(value));
        }

        skip_token(parser);
        token = peek_token(parser);
        if (token == nullptr) return false;
    }

    for (std::size_t i = 0; i < default_tag_directives.size(); i++) {
        if (!yaml_parser_append_tag_directive(parser, default_tag_directives[i], true, token->start_mark)) return false;
    }

    if (version_directive_ref != nullptr) *version_directive_ref = version_directive;
    if (tag_directives_ref != nullptr) *tag_directives_ref = std::move(tag_directives);
    return true;
}

// Append a tag directive to the directives stack.
static bool yaml_parser_append_tag_directive(yaml_parser_t* parser, const yaml_tag_directive_t& value, bool allow_duplicates,
                                             yaml_mark_t mark) {
    for (std::size_t i = 0; i < parser->tag_directives.size(); i++) {
        if (value.handle == parser->tag_directives[i].handle) {
            if (allow_duplicates) return true;
            return yaml_parser_set_parser_error(parser, "found duplicate %TAG directive", mark);
        }
    }

    // [Go] I suspect the copy is unnecessary. This was likely done
    // because there was no way to track ownership of the data.
    parser->tag_directives.push_back(value);
    return true;
}

}  // namespace gopp::yaml
