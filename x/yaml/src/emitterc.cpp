// After go.yaml.in/yaml/v3 v3.0.5's emitterc.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
#include "yamlh.hpp"

#include <format>
#include <utility>

namespace gopp::yaml {

static bool yaml_emitter_need_more_events(yaml_emitter_t* emitter);
static bool yaml_emitter_analyze_event(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_state_machine(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_stream_start(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_document_start(yaml_emitter_t* emitter, yaml_event_t* event, bool first);
static bool yaml_emitter_emit_document_content(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_document_end(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_flow_sequence_item(yaml_emitter_t* emitter, yaml_event_t* event, bool first, bool trail);
static bool yaml_emitter_emit_flow_mapping_key(yaml_emitter_t* emitter, yaml_event_t* event, bool first, bool trail);
static bool yaml_emitter_emit_flow_mapping_value(yaml_emitter_t* emitter, yaml_event_t* event, bool simple);
static bool yaml_emitter_emit_block_sequence_item(yaml_emitter_t* emitter, yaml_event_t* event, bool first);
static bool yaml_emitter_emit_block_mapping_key(yaml_emitter_t* emitter, yaml_event_t* event, bool first);
static bool yaml_emitter_emit_block_mapping_value(yaml_emitter_t* emitter, yaml_event_t* event, bool simple);
static bool yaml_emitter_emit_node(yaml_emitter_t* emitter, yaml_event_t* event, bool root, bool sequence, bool mapping,
                                   bool simple_key);
static bool yaml_emitter_emit_alias(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_scalar(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_sequence_start(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_emit_mapping_start(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_check_empty_document(yaml_emitter_t* emitter);
static bool yaml_emitter_check_empty_sequence(yaml_emitter_t* emitter);
static bool yaml_emitter_check_empty_mapping(yaml_emitter_t* emitter);
static bool yaml_emitter_check_simple_key(yaml_emitter_t* emitter);
static bool yaml_emitter_select_scalar_style(yaml_emitter_t* emitter, yaml_event_t* event);
static bool yaml_emitter_process_anchor(yaml_emitter_t* emitter);
static bool yaml_emitter_process_tag(yaml_emitter_t* emitter);
static bool yaml_emitter_process_scalar(yaml_emitter_t* emitter);
static bool yaml_emitter_process_head_comment(yaml_emitter_t* emitter);
static bool yaml_emitter_process_line_comment(yaml_emitter_t* emitter);
static bool yaml_emitter_process_line_comment_linebreak(yaml_emitter_t* emitter, bool linebreak);
static bool yaml_emitter_process_foot_comment(yaml_emitter_t* emitter);
static bool yaml_emitter_analyze_version_directive(yaml_emitter_t* emitter, const yaml_version_directive_t& version_directive);
static bool yaml_emitter_analyze_tag_directive(yaml_emitter_t* emitter, const yaml_tag_directive_t* tag_directive);
static bool yaml_emitter_analyze_anchor(yaml_emitter_t* emitter, const std::string& anchor, bool alias);
static bool yaml_emitter_analyze_tag(yaml_emitter_t* emitter, const std::string& tag);
static bool yaml_emitter_analyze_scalar(yaml_emitter_t* emitter, const std::string& value);
static bool yaml_emitter_write_bom(yaml_emitter_t* emitter);
static bool yaml_emitter_write_indent(yaml_emitter_t* emitter);
static bool yaml_emitter_write_indicator(yaml_emitter_t* emitter, const std::string& indicator, bool need_whitespace,
                                         bool is_whitespace, bool is_indention);
static bool yaml_emitter_write_anchor(yaml_emitter_t* emitter, const std::string& value);
static bool yaml_emitter_write_tag_handle(yaml_emitter_t* emitter, const std::string& value);
static bool yaml_emitter_write_tag_content(yaml_emitter_t* emitter, const std::string& value, bool need_whitespace);
static bool yaml_emitter_write_plain_scalar(yaml_emitter_t* emitter, const std::string& value, bool allow_breaks);
static bool yaml_emitter_write_single_quoted_scalar(yaml_emitter_t* emitter, const std::string& value, bool allow_breaks);
static bool yaml_emitter_write_double_quoted_scalar(yaml_emitter_t* emitter, const std::string& value, bool allow_breaks);
static bool yaml_emitter_write_block_scalar_hints(yaml_emitter_t* emitter, const std::string& value);
static bool yaml_emitter_write_literal_scalar(yaml_emitter_t* emitter, const std::string& value);
static bool yaml_emitter_write_folded_scalar(yaml_emitter_t* emitter, const std::string& value);
static bool yaml_emitter_write_comment(yaml_emitter_t* emitter, const std::string& comment);

// Pops the top of a stack.
template <typename T>
static T pop(std::vector<T>& stack) {
    T v = stack.back();
    stack.pop_back();
    return v;
}

// Flush the buffer if needed.
static bool flush(yaml_emitter_t* emitter) {
    if (static_cast<std::size_t>(emitter->buffer_pos + 5) >= emitter->buffer.size()) return yaml_emitter_flush(emitter);
    return true;
}

// Put a character to the output buffer.
static bool put(yaml_emitter_t* emitter, std::uint8_t value) {
    if (static_cast<std::size_t>(emitter->buffer_pos + 5) >= emitter->buffer.size() && !yaml_emitter_flush(emitter)) {
        return false;
    }
    emitter->buffer[emitter->buffer_pos] = static_cast<char>(value);
    emitter->buffer_pos++;
    emitter->column++;
    return true;
}

// Put a line break to the output buffer.
static bool put_break(yaml_emitter_t* emitter) {
    if (static_cast<std::size_t>(emitter->buffer_pos + 5) >= emitter->buffer.size() && !yaml_emitter_flush(emitter)) {
        return false;
    }
    switch (emitter->line_break) {
    case yaml_CR_BREAK:
        emitter->buffer[emitter->buffer_pos] = '\r';
        emitter->buffer_pos += 1;
        break;
    case yaml_LN_BREAK:
        emitter->buffer[emitter->buffer_pos] = '\n';
        emitter->buffer_pos += 1;
        break;
    case yaml_CRLN_BREAK:
        emitter->buffer[emitter->buffer_pos + 0] = '\r';
        emitter->buffer[emitter->buffer_pos + 1] = '\n';
        emitter->buffer_pos += 2;
        break;
    default: panic("unknown line break setting");
    }
    if (emitter->column == 0) emitter->space_above = true;
    emitter->column = 0;
    emitter->line++;
    // [Go] Do this here and below and drop from everywhere else (see commented lines).
    emitter->indention = true;
    return true;
}

// Copy a character from a string into buffer.
static bool write(yaml_emitter_t* emitter, const std::string& s, int* i) {
    if (static_cast<std::size_t>(emitter->buffer_pos + 5) >= emitter->buffer.size() && !yaml_emitter_flush(emitter)) {
        return false;
    }
    int p = emitter->buffer_pos;
    int w = width(at(s, *i));
    switch (w) {
    case 4: emitter->buffer[p + 3] = static_cast<char>(at(s, *i + 3)); [[fallthrough]];
    case 3: emitter->buffer[p + 2] = static_cast<char>(at(s, *i + 2)); [[fallthrough]];
    case 2: emitter->buffer[p + 1] = static_cast<char>(at(s, *i + 1)); [[fallthrough]];
    case 1: emitter->buffer[p + 0] = static_cast<char>(at(s, *i + 0)); break;
    default: panic("unknown character width");
    }
    emitter->column++;
    emitter->buffer_pos += w;
    *i += w;
    return true;
}

// Write a whole string into buffer.
static bool write_all(yaml_emitter_t* emitter, const std::string& s) {
    for (int i = 0; i < static_cast<int>(s.size());) {
        if (!write(emitter, s, &i)) return false;
    }
    return true;
}

// Copy a line break character from a string into buffer.
static bool write_break(yaml_emitter_t* emitter, const std::string& s, int* i) {
    if (at(s, *i) == '\n') {
        if (!put_break(emitter)) return false;
        (*i)++;
    } else {
        if (!write(emitter, s, i)) return false;
        if (emitter->column == 0) emitter->space_above = true;
        emitter->column = 0;
        emitter->line++;
        // [Go] Do this here and above and drop from everywhere else (see commented lines).
        emitter->indention = true;
    }
    return true;
}

// Set an emitter error and return false.
static bool yaml_emitter_set_emitter_error(yaml_emitter_t* emitter, std::string problem) {
    emitter->error = yaml_EMITTER_ERROR;
    emitter->problem = std::move(problem);
    return false;
}

// Emit an event.
bool yaml_emitter_emit(yaml_emitter_t* emitter, yaml_event_t* event) {
    emitter->events.push_back(*event);
    while (!yaml_emitter_need_more_events(emitter)) {
        // The queue doesn't grow while the event is processed, so the
        // pointer stays valid.
        yaml_event_t* event = &emitter->events[emitter->events_head];
        if (!yaml_emitter_analyze_event(emitter, event)) return false;
        if (!yaml_emitter_state_machine(emitter, event)) return false;
        yaml_event_delete(event);
        emitter->events_head++;
    }
    return true;
}

// Check if we need to accumulate more events before emitting.
//
// We accumulate extra
//   - 1 event for DOCUMENT-START
//   - 2 events for SEQUENCE-START
//   - 3 events for MAPPING-START
static bool yaml_emitter_need_more_events(yaml_emitter_t* emitter) {
    int nevents = static_cast<int>(emitter->events.size());
    if (emitter->events_head == nevents) return true;
    int accumulate = 0;
    switch (emitter->events[emitter->events_head].typ) {
    case yaml_DOCUMENT_START_EVENT: accumulate = 1; break;
    case yaml_SEQUENCE_START_EVENT: accumulate = 2; break;
    case yaml_MAPPING_START_EVENT: accumulate = 3; break;
    default: return false;
    }
    if (nevents - emitter->events_head > accumulate) return false;
    int level = 0;
    for (int i = emitter->events_head; i < nevents; i++) {
        switch (emitter->events[i].typ) {
        case yaml_STREAM_START_EVENT:
        case yaml_DOCUMENT_START_EVENT:
        case yaml_SEQUENCE_START_EVENT:
        case yaml_MAPPING_START_EVENT: level++; break;
        case yaml_STREAM_END_EVENT:
        case yaml_DOCUMENT_END_EVENT:
        case yaml_SEQUENCE_END_EVENT:
        case yaml_MAPPING_END_EVENT: level--; break;
        default: break;
        }
        if (level == 0) return false;
    }
    return true;
}

// Append a directive to the directives stack.
static bool yaml_emitter_append_tag_directive(yaml_emitter_t* emitter, const yaml_tag_directive_t* value, bool allow_duplicates) {
    for (std::size_t i = 0; i < emitter->tag_directives.size(); i++) {
        if (value->handle == emitter->tag_directives[i].handle) {
            if (allow_duplicates) return true;
            return yaml_emitter_set_emitter_error(emitter, "duplicate %TAG directive");
        }
    }

    // [Go] Do we actually need to copy this given garbage collection
    // and the lack of deallocating destructors?
    emitter->tag_directives.push_back(*value);
    return true;
}

// Increase the indentation level.
static bool yaml_emitter_increase_indent_compact(yaml_emitter_t* emitter, bool flow, bool indentless, bool compact_seq) {
    emitter->indents.push_back(emitter->indent);
    if (emitter->indent < 0) {
        if (flow) {
            emitter->indent = emitter->best_indent;
        } else {
            emitter->indent = 0;
        }
    } else if (!indentless) {
        // [Go] This was changed so that indentations are more regular.
        if (emitter->states.back() == yaml_EMIT_BLOCK_SEQUENCE_ITEM_STATE) {
            // The first indent inside a sequence will just skip the "- " indicator.
            emitter->indent += 2;
        } else {
            // Everything else aligns to the chosen indentation.
            emitter->indent = emitter->best_indent * ((emitter->indent + emitter->best_indent) / emitter->best_indent);
            if (compact_seq) {
                // The value compact_seq passed in is almost always set to `false` when this function is called,
                // except when we are dealing with sequence nodes. So this gets triggered to subtract 2 only when we
                // are increasing the indent to account for sequence nodes, which will be correct because we need to
                // subtract 2 to account for the - at the beginning of the sequence node.
                emitter->indent = emitter->indent - 2;
            }
        }
    }
    return true;
}

// State dispatcher.
static bool yaml_emitter_state_machine(yaml_emitter_t* emitter, yaml_event_t* event) {
    switch (emitter->state) {
    default: break;  // Go's empty default case: on to the panic below.
    case yaml_EMIT_STREAM_START_STATE: return yaml_emitter_emit_stream_start(emitter, event);

    case yaml_EMIT_FIRST_DOCUMENT_START_STATE: return yaml_emitter_emit_document_start(emitter, event, true);

    case yaml_EMIT_DOCUMENT_START_STATE: return yaml_emitter_emit_document_start(emitter, event, false);

    case yaml_EMIT_DOCUMENT_CONTENT_STATE: return yaml_emitter_emit_document_content(emitter, event);

    case yaml_EMIT_DOCUMENT_END_STATE: return yaml_emitter_emit_document_end(emitter, event);

    case yaml_EMIT_FLOW_SEQUENCE_FIRST_ITEM_STATE: return yaml_emitter_emit_flow_sequence_item(emitter, event, true, false);

    case yaml_EMIT_FLOW_SEQUENCE_TRAIL_ITEM_STATE: return yaml_emitter_emit_flow_sequence_item(emitter, event, false, true);

    case yaml_EMIT_FLOW_SEQUENCE_ITEM_STATE: return yaml_emitter_emit_flow_sequence_item(emitter, event, false, false);

    case yaml_EMIT_FLOW_MAPPING_FIRST_KEY_STATE: return yaml_emitter_emit_flow_mapping_key(emitter, event, true, false);

    case yaml_EMIT_FLOW_MAPPING_TRAIL_KEY_STATE: return yaml_emitter_emit_flow_mapping_key(emitter, event, false, true);

    case yaml_EMIT_FLOW_MAPPING_KEY_STATE: return yaml_emitter_emit_flow_mapping_key(emitter, event, false, false);

    case yaml_EMIT_FLOW_MAPPING_SIMPLE_VALUE_STATE: return yaml_emitter_emit_flow_mapping_value(emitter, event, true);

    case yaml_EMIT_FLOW_MAPPING_VALUE_STATE: return yaml_emitter_emit_flow_mapping_value(emitter, event, false);

    case yaml_EMIT_BLOCK_SEQUENCE_FIRST_ITEM_STATE: return yaml_emitter_emit_block_sequence_item(emitter, event, true);

    case yaml_EMIT_BLOCK_SEQUENCE_ITEM_STATE: return yaml_emitter_emit_block_sequence_item(emitter, event, false);

    case yaml_EMIT_BLOCK_MAPPING_FIRST_KEY_STATE: return yaml_emitter_emit_block_mapping_key(emitter, event, true);

    case yaml_EMIT_BLOCK_MAPPING_KEY_STATE: return yaml_emitter_emit_block_mapping_key(emitter, event, false);

    case yaml_EMIT_BLOCK_MAPPING_SIMPLE_VALUE_STATE: return yaml_emitter_emit_block_mapping_value(emitter, event, true);

    case yaml_EMIT_BLOCK_MAPPING_VALUE_STATE: return yaml_emitter_emit_block_mapping_value(emitter, event, false);

    case yaml_EMIT_END_STATE: return yaml_emitter_set_emitter_error(emitter, "expected nothing after STREAM-END");
    }
    panic("invalid emitter state");
}

// Expect STREAM-START.
static bool yaml_emitter_emit_stream_start(yaml_emitter_t* emitter, yaml_event_t* event) {
    if (event->typ != yaml_STREAM_START_EVENT) return yaml_emitter_set_emitter_error(emitter, "expected STREAM-START");
    if (emitter->encoding == yaml_ANY_ENCODING) {
        emitter->encoding = event->encoding;
        if (emitter->encoding == yaml_ANY_ENCODING) emitter->encoding = yaml_UTF8_ENCODING;
    }
    if (emitter->best_indent < 2 || emitter->best_indent > 9) emitter->best_indent = 2;
    if (emitter->best_width >= 0 && emitter->best_width <= emitter->best_indent * 2) emitter->best_width = 80;
    if (emitter->best_width < 0) emitter->best_width = (1u << 31) - 1;
    if (emitter->line_break == yaml_ANY_BREAK) emitter->line_break = yaml_LN_BREAK;

    emitter->indent = -1;
    emitter->line = 0;
    emitter->column = 0;
    emitter->whitespace = true;
    emitter->indention = true;
    emitter->space_above = true;
    emitter->foot_indent = -1;

    if (emitter->encoding != yaml_UTF8_ENCODING) {
        if (!yaml_emitter_write_bom(emitter)) return false;
    }
    emitter->state = yaml_EMIT_FIRST_DOCUMENT_START_STATE;
    return true;
}

// Expect DOCUMENT-START or STREAM-END.
static bool yaml_emitter_emit_document_start(yaml_emitter_t* emitter, yaml_event_t* event, bool first) {
    if (event->typ == yaml_DOCUMENT_START_EVENT) {
        if (event->version_directive.has_value()) {
            if (!yaml_emitter_analyze_version_directive(emitter, *event->version_directive)) return false;
        }

        for (std::size_t i = 0; i < event->tag_directives.size(); i++) {
            yaml_tag_directive_t* tag_directive = &event->tag_directives[i];
            if (!yaml_emitter_analyze_tag_directive(emitter, tag_directive)) return false;
            if (!yaml_emitter_append_tag_directive(emitter, tag_directive, false)) return false;
        }

        for (std::size_t i = 0; i < default_tag_directives.size(); i++) {
            const yaml_tag_directive_t* tag_directive = &default_tag_directives[i];
            if (!yaml_emitter_append_tag_directive(emitter, tag_directive, true)) return false;
        }

        bool implicit = event->implicit;
        if (!first || emitter->canonical) implicit = false;

        if (emitter->open_ended && (event->version_directive.has_value() || event->tag_directives.size() > 0)) {
            if (!yaml_emitter_write_indicator(emitter, "...", true, false, false)) return false;
            if (!yaml_emitter_write_indent(emitter)) return false;
        }

        if (event->version_directive.has_value()) {
            implicit = false;
            if (!yaml_emitter_write_indicator(emitter, "%YAML", true, false, false)) return false;
            if (!yaml_emitter_write_indicator(emitter, "1.1", true, false, false)) return false;
            if (!yaml_emitter_write_indent(emitter)) return false;
        }

        if (event->tag_directives.size() > 0) {
            implicit = false;
            for (std::size_t i = 0; i < event->tag_directives.size(); i++) {
                yaml_tag_directive_t* tag_directive = &event->tag_directives[i];
                if (!yaml_emitter_write_indicator(emitter, "%TAG", true, false, false)) return false;
                if (!yaml_emitter_write_tag_handle(emitter, tag_directive->handle)) return false;
                if (!yaml_emitter_write_tag_content(emitter, tag_directive->prefix, true)) return false;
                if (!yaml_emitter_write_indent(emitter)) return false;
            }
        }

        if (yaml_emitter_check_empty_document(emitter)) implicit = false;
        if (!implicit) {
            if (!yaml_emitter_write_indent(emitter)) return false;
            if (!yaml_emitter_write_indicator(emitter, "---", true, false, false)) return false;
            if (emitter->canonical || true) {
                if (!yaml_emitter_write_indent(emitter)) return false;
            }
        }

        if (emitter->head_comment.size() > 0) {
            if (!yaml_emitter_process_head_comment(emitter)) return false;
            if (!put_break(emitter)) return false;
        }

        emitter->state = yaml_EMIT_DOCUMENT_CONTENT_STATE;
        return true;
    }

    if (event->typ == yaml_STREAM_END_EVENT) {
        if (emitter->open_ended) {
            if (!yaml_emitter_write_indicator(emitter, "...", true, false, false)) return false;
            if (!yaml_emitter_write_indent(emitter)) return false;
        }
        if (!yaml_emitter_flush(emitter)) return false;
        emitter->state = yaml_EMIT_END_STATE;
        return true;
    }

    return yaml_emitter_set_emitter_error(emitter, "expected DOCUMENT-START or STREAM-END");
}

// yaml_emitter_increase_indent preserves the original signature and delegates to
// yaml_emitter_increase_indent_compact without compact-sequence indentation
static bool yaml_emitter_increase_indent(yaml_emitter_t* emitter, bool flow, bool indentless) {
    return yaml_emitter_increase_indent_compact(emitter, flow, indentless, false);
}

// yaml_emitter_process_line_comment preserves the original signature and delegates to
// yaml_emitter_process_line_comment_linebreak passing false for linebreak
static bool yaml_emitter_process_line_comment(yaml_emitter_t* emitter) {
    return yaml_emitter_process_line_comment_linebreak(emitter, false);
}

// Expect the root node.
static bool yaml_emitter_emit_document_content(yaml_emitter_t* emitter, yaml_event_t* event) {
    emitter->states.push_back(yaml_EMIT_DOCUMENT_END_STATE);

    if (!yaml_emitter_process_head_comment(emitter)) return false;
    if (!yaml_emitter_emit_node(emitter, event, true, false, false, false)) return false;
    if (!yaml_emitter_process_line_comment(emitter)) return false;
    if (!yaml_emitter_process_foot_comment(emitter)) return false;
    return true;
}

// Expect DOCUMENT-END.
static bool yaml_emitter_emit_document_end(yaml_emitter_t* emitter, yaml_event_t* event) {
    if (event->typ != yaml_DOCUMENT_END_EVENT) return yaml_emitter_set_emitter_error(emitter, "expected DOCUMENT-END");
    // [Go] Force document foot separation.
    emitter->foot_indent = 0;
    if (!yaml_emitter_process_foot_comment(emitter)) return false;
    emitter->foot_indent = -1;
    if (!yaml_emitter_write_indent(emitter)) return false;
    if (!event->implicit) {
        // [Go] Allocate the slice elsewhere.
        if (!yaml_emitter_write_indicator(emitter, "...", true, false, false)) return false;
        if (!yaml_emitter_write_indent(emitter)) return false;
    }
    if (!yaml_emitter_flush(emitter)) return false;
    emitter->state = yaml_EMIT_DOCUMENT_START_STATE;
    emitter->tag_directives.clear();
    return true;
}

// Expect a flow item node.
static bool yaml_emitter_emit_flow_sequence_item(yaml_emitter_t* emitter, yaml_event_t* event, bool first, bool trail) {
    if (first) {
        if (!yaml_emitter_write_indicator(emitter, "[", true, true, false)) return false;
        if (!yaml_emitter_increase_indent(emitter, true, false)) return false;
        emitter->flow_level++;
    }

    if (event->typ == yaml_SEQUENCE_END_EVENT) {
        if (emitter->canonical && !first && !trail) {
            if (!yaml_emitter_write_indicator(emitter, ",", false, false, false)) return false;
        }
        emitter->flow_level--;
        emitter->indent = pop(emitter->indents);
        if (emitter->column == 0 || (emitter->canonical && !first)) {
            if (!yaml_emitter_write_indent(emitter)) return false;
        }
        if (!yaml_emitter_write_indicator(emitter, "]", false, false, false)) return false;
        if (!yaml_emitter_process_line_comment(emitter)) return false;
        if (!yaml_emitter_process_foot_comment(emitter)) return false;
        emitter->state = pop(emitter->states);

        return true;
    }

    if (!first && !trail) {
        if (!yaml_emitter_write_indicator(emitter, ",", false, false, false)) return false;
    }

    if (!yaml_emitter_process_head_comment(emitter)) return false;
    if (emitter->column == 0) {
        if (!yaml_emitter_write_indent(emitter)) return false;
    }

    if (emitter->canonical || emitter->column > emitter->best_width) {
        if (!yaml_emitter_write_indent(emitter)) return false;
    }
    if (emitter->line_comment.size() + emitter->foot_comment.size() + emitter->tail_comment.size() > 0) {
        emitter->states.push_back(yaml_EMIT_FLOW_SEQUENCE_TRAIL_ITEM_STATE);
    } else {
        emitter->states.push_back(yaml_EMIT_FLOW_SEQUENCE_ITEM_STATE);
    }
    if (!yaml_emitter_emit_node(emitter, event, false, true, false, false)) return false;
    if (emitter->line_comment.size() + emitter->foot_comment.size() + emitter->tail_comment.size() > 0) {
        if (!yaml_emitter_write_indicator(emitter, ",", false, false, false)) return false;
    }
    if (!yaml_emitter_process_line_comment(emitter)) return false;
    if (!yaml_emitter_process_foot_comment(emitter)) return false;
    return true;
}

// Expect a flow key node.
static bool yaml_emitter_emit_flow_mapping_key(yaml_emitter_t* emitter, yaml_event_t* event, bool first, bool trail) {
    if (first) {
        if (!yaml_emitter_write_indicator(emitter, "{", true, true, false)) return false;
        if (!yaml_emitter_increase_indent(emitter, true, false)) return false;
        emitter->flow_level++;
    }

    if (event->typ == yaml_MAPPING_END_EVENT) {
        if ((emitter->canonical ||
             emitter->head_comment.size() + emitter->foot_comment.size() + emitter->tail_comment.size() > 0) &&
            !first && !trail) {
            if (!yaml_emitter_write_indicator(emitter, ",", false, false, false)) return false;
        }
        if (!yaml_emitter_process_head_comment(emitter)) return false;
        emitter->flow_level--;
        emitter->indent = pop(emitter->indents);
        if (emitter->canonical && !first) {
            if (!yaml_emitter_write_indent(emitter)) return false;
        }
        if (!yaml_emitter_write_indicator(emitter, "}", false, false, false)) return false;
        if (!yaml_emitter_process_line_comment(emitter)) return false;
        if (!yaml_emitter_process_foot_comment(emitter)) return false;
        emitter->state = pop(emitter->states);
        return true;
    }

    if (!first && !trail) {
        if (!yaml_emitter_write_indicator(emitter, ",", false, false, false)) return false;
    }

    if (!yaml_emitter_process_head_comment(emitter)) return false;

    if (emitter->column == 0) {
        if (!yaml_emitter_write_indent(emitter)) return false;
    }

    if (emitter->canonical || emitter->column > emitter->best_width) {
        if (!yaml_emitter_write_indent(emitter)) return false;
    }

    if (!emitter->canonical && yaml_emitter_check_simple_key(emitter)) {
        emitter->states.push_back(yaml_EMIT_FLOW_MAPPING_SIMPLE_VALUE_STATE);
        return yaml_emitter_emit_node(emitter, event, false, false, true, true);
    }
    if (!yaml_emitter_write_indicator(emitter, "?", true, false, false)) return false;
    emitter->states.push_back(yaml_EMIT_FLOW_MAPPING_VALUE_STATE);
    return yaml_emitter_emit_node(emitter, event, false, false, true, false);
}

// Expect a flow value node.
static bool yaml_emitter_emit_flow_mapping_value(yaml_emitter_t* emitter, yaml_event_t* event, bool simple) {
    if (simple) {
        if (!yaml_emitter_write_indicator(emitter, ":", false, false, false)) return false;
    } else {
        if (emitter->canonical || emitter->column > emitter->best_width) {
            if (!yaml_emitter_write_indent(emitter)) return false;
        }
        if (!yaml_emitter_write_indicator(emitter, ":", true, false, false)) return false;
    }
    if (emitter->line_comment.size() + emitter->foot_comment.size() + emitter->tail_comment.size() > 0) {
        emitter->states.push_back(yaml_EMIT_FLOW_MAPPING_TRAIL_KEY_STATE);
    } else {
        emitter->states.push_back(yaml_EMIT_FLOW_MAPPING_KEY_STATE);
    }
    if (!yaml_emitter_emit_node(emitter, event, false, false, true, false)) return false;
    if (emitter->line_comment.size() + emitter->foot_comment.size() + emitter->tail_comment.size() > 0) {
        if (!yaml_emitter_write_indicator(emitter, ",", false, false, false)) return false;
    }
    if (!yaml_emitter_process_line_comment(emitter)) return false;
    if (!yaml_emitter_process_foot_comment(emitter)) return false;
    return true;
}

// Expect a block item node.
static bool yaml_emitter_emit_block_sequence_item(yaml_emitter_t* emitter, yaml_event_t* event, bool first) {
    if (first) {
        // emitter.mapping context tells us if we are currently in a mapping context.
        // emiiter.column tells us which column we are in in the yaml output. 0 is the first char of the column.
        // emitter.indentation tells us if the last character was an indentation character.
        // emitter.compact_sequence_indent tells us if '- ' is considered part of the indentation for sequence elements.
        // So, `seq` means that we are in a mapping context, and we are either at the first char of the column or
        //  the last character was not an indentation character, and we consider '- ' part of the indentation
        //  for sequence elements.
        bool seq = emitter->mapping_context && (emitter->column == 0 || !emitter->indention) && emitter->compact_sequence_indent;
        if (!yaml_emitter_increase_indent_compact(emitter, false, false, seq)) return false;
    }
    if (event->typ == yaml_SEQUENCE_END_EVENT) {
        emitter->indent = pop(emitter->indents);
        emitter->state = pop(emitter->states);
        return true;
    }
    if (!yaml_emitter_process_head_comment(emitter)) return false;
    if (!yaml_emitter_write_indent(emitter)) return false;
    if (!yaml_emitter_write_indicator(emitter, "-", true, false, true)) return false;
    emitter->states.push_back(yaml_EMIT_BLOCK_SEQUENCE_ITEM_STATE);
    if (!yaml_emitter_emit_node(emitter, event, false, true, false, false)) return false;
    if (!yaml_emitter_process_line_comment(emitter)) return false;
    if (!yaml_emitter_process_foot_comment(emitter)) return false;
    return true;
}

// Expect a block key node.
static bool yaml_emitter_emit_block_mapping_key(yaml_emitter_t* emitter, yaml_event_t* event, bool first) {
    if (first) {
        if (!yaml_emitter_increase_indent(emitter, false, false)) return false;
    }
    if (!yaml_emitter_process_head_comment(emitter)) return false;
    if (event->typ == yaml_MAPPING_END_EVENT) {
        emitter->indent = pop(emitter->indents);
        emitter->state = pop(emitter->states);
        return true;
    }
    if (!yaml_emitter_write_indent(emitter)) return false;
    if (emitter->line_comment.size() > 0) {
        // [Go] A line comment was provided for the key. That's unusual as the
        //      scanner associates line comments with the value. Either way,
        //      save the line comment and render it appropriately later.
        emitter->key_line_comment = std::move(emitter->line_comment);
        emitter->line_comment.clear();
    }
    if (yaml_emitter_check_simple_key(emitter)) {
        emitter->states.push_back(yaml_EMIT_BLOCK_MAPPING_SIMPLE_VALUE_STATE);
        return yaml_emitter_emit_node(emitter, event, false, false, true, true);
    }
    if (!yaml_emitter_write_indicator(emitter, "?", true, false, true)) return false;
    emitter->states.push_back(yaml_EMIT_BLOCK_MAPPING_VALUE_STATE);
    return yaml_emitter_emit_node(emitter, event, false, false, true, false);
}

// Expect a block value node.
static bool yaml_emitter_emit_block_mapping_value(yaml_emitter_t* emitter, yaml_event_t* event, bool simple) {
    if (simple) {
        if (!yaml_emitter_write_indicator(emitter, ":", false, false, false)) return false;
    } else {
        if (!yaml_emitter_write_indent(emitter)) return false;
        if (!yaml_emitter_write_indicator(emitter, ":", true, false, true)) return false;
    }
    if (emitter->key_line_comment.size() > 0) {
        // [Go] Line comments are generally associated with the value, but when there's
        //      no value on the same line as a mapping key they end up attached to the
        //      key itself.
        if (event->typ == yaml_SCALAR_EVENT) {
            if (emitter->line_comment.size() == 0) {
                // A scalar is coming and it has no line comments by itself yet,
                // so just let it handle the line comment as usual. If it has a
                // line comment, we can't have both so the one from the key is lost.
                emitter->line_comment = std::move(emitter->key_line_comment);
                emitter->key_line_comment.clear();
            }
        } else if (event->sequence_style() != yaml_FLOW_SEQUENCE_STYLE &&
                   (event->typ == yaml_MAPPING_START_EVENT || event->typ == yaml_SEQUENCE_START_EVENT)) {
            // An indented block follows, so write the comment right now.
            std::swap(emitter->line_comment, emitter->key_line_comment);
            if (!yaml_emitter_process_line_comment(emitter)) return false;
            std::swap(emitter->line_comment, emitter->key_line_comment);
        }
    }
    emitter->states.push_back(yaml_EMIT_BLOCK_MAPPING_KEY_STATE);
    if (!yaml_emitter_emit_node(emitter, event, false, false, true, false)) return false;
    if (!yaml_emitter_process_line_comment(emitter)) return false;
    if (!yaml_emitter_process_foot_comment(emitter)) return false;
    return true;
}

[[maybe_unused]] static bool yaml_emitter_silent_nil_event(yaml_emitter_t* emitter, yaml_event_t* event) {
    return event->typ == yaml_SCALAR_EVENT && event->implicit && !emitter->canonical && emitter->scalar_data.value.size() == 0;
}

// Expect a node.
static bool yaml_emitter_emit_node(yaml_emitter_t* emitter, yaml_event_t* event, bool root, bool sequence, bool mapping,
                                   bool simple_key) {
    emitter->root_context = root;
    emitter->sequence_context = sequence;
    emitter->mapping_context = mapping;
    emitter->simple_key_context = simple_key;

    switch (event->typ) {
    case yaml_ALIAS_EVENT: return yaml_emitter_emit_alias(emitter, event);
    case yaml_SCALAR_EVENT: return yaml_emitter_emit_scalar(emitter, event);
    case yaml_SEQUENCE_START_EVENT: return yaml_emitter_emit_sequence_start(emitter, event);
    case yaml_MAPPING_START_EVENT: return yaml_emitter_emit_mapping_start(emitter, event);
    default:
        return yaml_emitter_set_emitter_error(
            emitter, std::format("expected SCALAR, SEQUENCE-START, MAPPING-START, or ALIAS, but got {}", String(event->typ)));
    }
}

// Expect ALIAS.
static bool yaml_emitter_emit_alias(yaml_emitter_t* emitter, yaml_event_t* event) {
    if (!yaml_emitter_process_anchor(emitter)) return false;
    emitter->state = pop(emitter->states);
    return true;
}

// Expect SCALAR.
static bool yaml_emitter_emit_scalar(yaml_emitter_t* emitter, yaml_event_t* event) {
    if (!yaml_emitter_select_scalar_style(emitter, event)) return false;
    if (!yaml_emitter_process_anchor(emitter)) return false;
    if (!yaml_emitter_process_tag(emitter)) return false;
    if (!yaml_emitter_increase_indent(emitter, true, false)) return false;
    if (!yaml_emitter_process_scalar(emitter)) return false;
    emitter->indent = pop(emitter->indents);
    emitter->state = pop(emitter->states);
    return true;
}

// Expect SEQUENCE-START.
static bool yaml_emitter_emit_sequence_start(yaml_emitter_t* emitter, yaml_event_t* event) {
    if (!yaml_emitter_process_anchor(emitter)) return false;
    if (!yaml_emitter_process_tag(emitter)) return false;
    if (emitter->flow_level > 0 || emitter->canonical || event->sequence_style() == yaml_FLOW_SEQUENCE_STYLE ||
        yaml_emitter_check_empty_sequence(emitter)) {
        emitter->state = yaml_EMIT_FLOW_SEQUENCE_FIRST_ITEM_STATE;
    } else {
        emitter->state = yaml_EMIT_BLOCK_SEQUENCE_FIRST_ITEM_STATE;
    }
    return true;
}

// Expect MAPPING-START.
static bool yaml_emitter_emit_mapping_start(yaml_emitter_t* emitter, yaml_event_t* event) {
    if (!yaml_emitter_process_anchor(emitter)) return false;
    if (!yaml_emitter_process_tag(emitter)) return false;
    if (emitter->flow_level > 0 || emitter->canonical || event->mapping_style() == yaml_FLOW_MAPPING_STYLE ||
        yaml_emitter_check_empty_mapping(emitter)) {
        emitter->state = yaml_EMIT_FLOW_MAPPING_FIRST_KEY_STATE;
    } else {
        emitter->state = yaml_EMIT_BLOCK_MAPPING_FIRST_KEY_STATE;
    }
    return true;
}

// Check if the document content is an empty scalar.
static bool yaml_emitter_check_empty_document(yaml_emitter_t* emitter) {
    return false;  // [Go] Huh?
}

// Check if the next events represent an empty sequence.
static bool yaml_emitter_check_empty_sequence(yaml_emitter_t* emitter) {
    if (static_cast<int>(emitter->events.size()) - emitter->events_head < 2) return false;
    return emitter->events[emitter->events_head].typ == yaml_SEQUENCE_START_EVENT &&
           emitter->events[emitter->events_head + 1].typ == yaml_SEQUENCE_END_EVENT;
}

// Check if the next events represent an empty mapping.
static bool yaml_emitter_check_empty_mapping(yaml_emitter_t* emitter) {
    if (static_cast<int>(emitter->events.size()) - emitter->events_head < 2) return false;
    return emitter->events[emitter->events_head].typ == yaml_MAPPING_START_EVENT &&
           emitter->events[emitter->events_head + 1].typ == yaml_MAPPING_END_EVENT;
}

// Check if the next node can be expressed as a simple key.
static bool yaml_emitter_check_simple_key(yaml_emitter_t* emitter) {
    std::size_t length = 0;
    switch (emitter->events[emitter->events_head].typ) {
    case yaml_ALIAS_EVENT: length += emitter->anchor_data.anchor.size(); break;
    case yaml_SCALAR_EVENT:
        if (emitter->scalar_data.multiline) return false;
        length += emitter->anchor_data.anchor.size() + emitter->tag_data.handle.size() + emitter->tag_data.suffix.size() +
                  emitter->scalar_data.value.size();
        break;
    case yaml_SEQUENCE_START_EVENT:
        if (!yaml_emitter_check_empty_sequence(emitter)) return false;
        length += emitter->anchor_data.anchor.size() + emitter->tag_data.handle.size() + emitter->tag_data.suffix.size();
        break;
    case yaml_MAPPING_START_EVENT:
        if (!yaml_emitter_check_empty_mapping(emitter)) return false;
        length += emitter->anchor_data.anchor.size() + emitter->tag_data.handle.size() + emitter->tag_data.suffix.size();
        break;
    default: return false;
    }
    return length <= 128;
}

// Determine an acceptable scalar style.
static bool yaml_emitter_select_scalar_style(yaml_emitter_t* emitter, yaml_event_t* event) {
    bool no_tag = emitter->tag_data.handle.size() == 0 && emitter->tag_data.suffix.size() == 0;
    if (no_tag && !event->implicit && !event->quoted_implicit) {
        return yaml_emitter_set_emitter_error(emitter, "neither tag nor implicit flags are specified");
    }

    yaml_scalar_style_t style = event->scalar_style();
    if (style == yaml_ANY_SCALAR_STYLE) style = yaml_PLAIN_SCALAR_STYLE;
    if (emitter->canonical) style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
    if (emitter->simple_key_context && emitter->scalar_data.multiline) style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;

    if (style == yaml_PLAIN_SCALAR_STYLE) {
        if ((emitter->flow_level > 0 && !emitter->scalar_data.flow_plain_allowed) ||
            (emitter->flow_level == 0 && !emitter->scalar_data.block_plain_allowed)) {
            style = yaml_SINGLE_QUOTED_SCALAR_STYLE;
        }
        if (emitter->scalar_data.value.size() == 0 && (emitter->flow_level > 0 || emitter->simple_key_context)) {
            style = yaml_SINGLE_QUOTED_SCALAR_STYLE;
        }
        if (no_tag && !event->implicit) style = yaml_SINGLE_QUOTED_SCALAR_STYLE;
    }
    if (style == yaml_SINGLE_QUOTED_SCALAR_STYLE) {
        if (!emitter->scalar_data.single_quoted_allowed) style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
    }
    if (style == yaml_LITERAL_SCALAR_STYLE || style == yaml_FOLDED_SCALAR_STYLE) {
        if (!emitter->scalar_data.block_allowed || emitter->flow_level > 0 || emitter->simple_key_context) {
            style = yaml_DOUBLE_QUOTED_SCALAR_STYLE;
        }
    }

    if (no_tag && !event->quoted_implicit && style != yaml_PLAIN_SCALAR_STYLE) emitter->tag_data.handle = "!";
    emitter->scalar_data.style = style;
    return true;
}

// Write an anchor.
static bool yaml_emitter_process_anchor(yaml_emitter_t* emitter) {
    if (emitter->anchor_data.anchor.empty()) return true;
    std::string c = "&";
    if (emitter->anchor_data.alias) c[0] = '*';
    if (!yaml_emitter_write_indicator(emitter, c, true, false, false)) return false;
    return yaml_emitter_write_anchor(emitter, emitter->anchor_data.anchor);
}

// Write a tag.
static bool yaml_emitter_process_tag(yaml_emitter_t* emitter) {
    if (emitter->tag_data.handle.size() == 0 && emitter->tag_data.suffix.size() == 0) return true;
    if (emitter->tag_data.handle.size() > 0) {
        if (!yaml_emitter_write_tag_handle(emitter, emitter->tag_data.handle)) return false;
        if (emitter->tag_data.suffix.size() > 0) {
            if (!yaml_emitter_write_tag_content(emitter, emitter->tag_data.suffix, false)) return false;
        }
    } else {
        // [Go] Allocate these slices elsewhere.
        if (!yaml_emitter_write_indicator(emitter, "!<", true, false, false)) return false;
        if (!yaml_emitter_write_tag_content(emitter, emitter->tag_data.suffix, false)) return false;
        if (!yaml_emitter_write_indicator(emitter, ">", false, false, false)) return false;
    }
    return true;
}

// Write a scalar.
static bool yaml_emitter_process_scalar(yaml_emitter_t* emitter) {
    switch (emitter->scalar_data.style) {
    case yaml_PLAIN_SCALAR_STYLE:
        return yaml_emitter_write_plain_scalar(emitter, emitter->scalar_data.value, !emitter->simple_key_context);

    case yaml_SINGLE_QUOTED_SCALAR_STYLE:
        return yaml_emitter_write_single_quoted_scalar(emitter, emitter->scalar_data.value, !emitter->simple_key_context);

    case yaml_DOUBLE_QUOTED_SCALAR_STYLE:
        return yaml_emitter_write_double_quoted_scalar(emitter, emitter->scalar_data.value, !emitter->simple_key_context);

    case yaml_LITERAL_SCALAR_STYLE: return yaml_emitter_write_literal_scalar(emitter, emitter->scalar_data.value);

    case yaml_FOLDED_SCALAR_STYLE: return yaml_emitter_write_folded_scalar(emitter, emitter->scalar_data.value);

    default: break;
    }
    panic("unknown scalar style");
}

// Write a head comment.
static bool yaml_emitter_process_head_comment(yaml_emitter_t* emitter) {
    if (emitter->tail_comment.size() > 0) {
        if (!yaml_emitter_write_indent(emitter)) return false;
        if (!yaml_emitter_write_comment(emitter, emitter->tail_comment)) return false;
        emitter->tail_comment.clear();
        emitter->foot_indent = emitter->indent;
        if (emitter->foot_indent < 0) emitter->foot_indent = 0;
    }

    if (emitter->head_comment.size() == 0) return true;
    if (!yaml_emitter_write_indent(emitter)) return false;
    if (!yaml_emitter_write_comment(emitter, emitter->head_comment)) return false;
    emitter->head_comment.clear();
    return true;
}

// Write an line comment.
static bool yaml_emitter_process_line_comment_linebreak(yaml_emitter_t* emitter, bool linebreak) {
    if (emitter->line_comment.size() == 0) {
        // The next 3 lines are needed to resolve an issue with leading newlines
        // See https://github.com/go-yaml/yaml/issues/755
        // When linebreak is set to true, put_break will be called and will add
        // the needed newline.
        if (linebreak && !put_break(emitter)) return false;
        return true;
    }
    if (!emitter->whitespace) {
        if (!put(emitter, ' ')) return false;
    }
    if (!yaml_emitter_write_comment(emitter, emitter->line_comment)) return false;
    emitter->line_comment.clear();
    return true;
}

// Write a foot comment.
static bool yaml_emitter_process_foot_comment(yaml_emitter_t* emitter) {
    if (emitter->foot_comment.size() == 0) return true;
    if (!yaml_emitter_write_indent(emitter)) return false;
    if (!yaml_emitter_write_comment(emitter, emitter->foot_comment)) return false;
    emitter->foot_comment.clear();
    emitter->foot_indent = emitter->indent;
    if (emitter->foot_indent < 0) emitter->foot_indent = 0;
    return true;
}

// Check if a %YAML directive is valid.
static bool yaml_emitter_analyze_version_directive(yaml_emitter_t* emitter, const yaml_version_directive_t& version_directive) {
    if (version_directive.major != 1 || version_directive.minor != 1) {
        return yaml_emitter_set_emitter_error(emitter, "incompatible %YAML directive");
    }
    return true;
}

// Check if a %TAG directive is valid.
static bool yaml_emitter_analyze_tag_directive(yaml_emitter_t* emitter, const yaml_tag_directive_t* tag_directive) {
    const std::string& handle = tag_directive->handle;
    const std::string& prefix = tag_directive->prefix;
    if (handle.size() == 0) return yaml_emitter_set_emitter_error(emitter, "tag handle must not be empty");
    if (at(handle, 0) != '!') return yaml_emitter_set_emitter_error(emitter, "tag handle must start with '!'");
    if (at(handle, static_cast<int>(handle.size()) - 1) != '!') {
        return yaml_emitter_set_emitter_error(emitter, "tag handle must end with '!'");
    }
    for (int i = 1; i < static_cast<int>(handle.size()) - 1; i += width(at(handle, i))) {
        if (!is_alpha(handle, i)) {
            return yaml_emitter_set_emitter_error(emitter, "tag handle must contain alphanumerical characters only");
        }
    }
    if (prefix.size() == 0) return yaml_emitter_set_emitter_error(emitter, "tag prefix must not be empty");
    return true;
}

// Check if an anchor is valid.
static bool yaml_emitter_analyze_anchor(yaml_emitter_t* emitter, const std::string& anchor, bool alias) {
    if (anchor.size() == 0) {
        std::string problem = "anchor value must not be empty";
        if (alias) problem = "alias value must not be empty";
        return yaml_emitter_set_emitter_error(emitter, problem);
    }
    for (int i = 0; i < static_cast<int>(anchor.size()); i += width(at(anchor, i))) {
        if (!is_alpha(anchor, i)) {
            std::string problem = "anchor value must contain alphanumerical characters only";
            if (alias) problem = "alias value must contain alphanumerical characters only";
            return yaml_emitter_set_emitter_error(emitter, problem);
        }
    }
    emitter->anchor_data.anchor = anchor;
    emitter->anchor_data.alias = alias;
    return true;
}

// Check if a tag is valid.
static bool yaml_emitter_analyze_tag(yaml_emitter_t* emitter, const std::string& tag) {
    if (tag.size() == 0) return yaml_emitter_set_emitter_error(emitter, "tag value must not be empty");
    for (std::size_t i = 0; i < emitter->tag_directives.size(); i++) {
        yaml_tag_directive_t* tag_directive = &emitter->tag_directives[i];
        if (tag.starts_with(tag_directive->prefix)) {
            emitter->tag_data.handle = tag_directive->handle;
            emitter->tag_data.suffix = tag.substr(tag_directive->prefix.size());
            return true;
        }
    }
    emitter->tag_data.suffix = tag;
    return true;
}

// Check if a scalar is valid.
static bool yaml_emitter_analyze_scalar(yaml_emitter_t* emitter, const std::string& value) {
    bool block_indicators = false;
    bool flow_indicators = false;
    bool line_breaks = false;
    bool special_characters = false;
    bool tab_characters = false;

    bool leading_space = false;
    bool leading_break = false;
    bool trailing_space = false;
    bool trailing_break = false;
    bool break_space = false;
    bool space_break = false;

    bool preceded_by_whitespace = false;
    bool followed_by_whitespace = false;
    bool previous_space = false;
    bool previous_break = false;

    emitter->scalar_data.value = value;

    if (value.size() == 0) {
        emitter->scalar_data.multiline = false;
        emitter->scalar_data.flow_plain_allowed = false;
        emitter->scalar_data.block_plain_allowed = true;
        emitter->scalar_data.single_quoted_allowed = true;
        emitter->scalar_data.block_allowed = false;
        return true;
    }

    if (value.size() >= 3 && ((value[0] == '-' && value[1] == '-' && value[2] == '-') ||
                              (value[0] == '.' && value[1] == '.' && value[2] == '.'))) {
        block_indicators = true;
        flow_indicators = true;
    }

    int n = static_cast<int>(value.size());
    preceded_by_whitespace = true;
    for (int i = 0, w = 0; i < n; i += w) {
        w = width(at(value, i));
        followed_by_whitespace = i + w >= n || is_blank(value, i + w);

        if (i == 0) {
            switch (at(value, i)) {
            case '#':
            case ',':
            case '[':
            case ']':
            case '{':
            case '}':
            case '&':
            case '*':
            case '!':
            case '|':
            case '>':
            case '\'':
            case '"':
            case '%':
            case '@':
            case '`':
                flow_indicators = true;
                block_indicators = true;
                break;
            case '?':
            case ':':
                flow_indicators = true;
                if (followed_by_whitespace) block_indicators = true;
                break;
            case '-':
                if (followed_by_whitespace) {
                    flow_indicators = true;
                    block_indicators = true;
                }
                break;
            default: break;
            }
        } else {
            switch (at(value, i)) {
            case ',':
            case '?':
            case '[':
            case ']':
            case '{':
            case '}': flow_indicators = true; break;
            case ':':
                flow_indicators = true;
                if (followed_by_whitespace) block_indicators = true;
                break;
            case '#':
                if (preceded_by_whitespace) {
                    flow_indicators = true;
                    block_indicators = true;
                }
                break;
            default: break;
            }
        }

        if (at(value, i) == '\t') {
            tab_characters = true;
        } else if (!is_printable(value, i) || (!is_ascii(value, i) && !emitter->unicode)) {
            special_characters = true;
        }
        if (is_space(value, i)) {
            if (i == 0) leading_space = true;
            if (i + width(at(value, i)) == n) trailing_space = true;
            if (previous_break) break_space = true;
            previous_space = true;
            previous_break = false;
        } else if (is_break(value, i)) {
            line_breaks = true;
            if (i == 0) leading_break = true;
            if (i + width(at(value, i)) == n) trailing_break = true;
            if (previous_space) space_break = true;
            previous_space = false;
            previous_break = true;
        } else {
            previous_space = false;
            previous_break = false;
        }

        // [Go]: Why 'z'? Couldn't be the end of the string as that's the loop condition.
        preceded_by_whitespace = is_blankz(value, i);
    }

    emitter->scalar_data.multiline = line_breaks;
    emitter->scalar_data.flow_plain_allowed = true;
    emitter->scalar_data.block_plain_allowed = true;
    emitter->scalar_data.single_quoted_allowed = true;
    emitter->scalar_data.block_allowed = true;

    if (leading_space || leading_break || trailing_space || trailing_break) {
        emitter->scalar_data.flow_plain_allowed = false;
        emitter->scalar_data.block_plain_allowed = false;
    }
    if (trailing_space) emitter->scalar_data.block_allowed = false;
    if (break_space) {
        emitter->scalar_data.flow_plain_allowed = false;
        emitter->scalar_data.block_plain_allowed = false;
        emitter->scalar_data.single_quoted_allowed = false;
    }
    if (space_break || tab_characters || special_characters) {
        emitter->scalar_data.flow_plain_allowed = false;
        emitter->scalar_data.block_plain_allowed = false;
        emitter->scalar_data.single_quoted_allowed = false;
    }
    if (space_break || special_characters) emitter->scalar_data.block_allowed = false;
    if (line_breaks) {
        emitter->scalar_data.flow_plain_allowed = false;
        emitter->scalar_data.block_plain_allowed = false;
    }
    if (flow_indicators) emitter->scalar_data.flow_plain_allowed = false;
    if (block_indicators) emitter->scalar_data.block_plain_allowed = false;
    return true;
}

// Check if the event data is valid.
static bool yaml_emitter_analyze_event(yaml_emitter_t* emitter, yaml_event_t* event) {
    emitter->anchor_data.anchor.clear();
    emitter->tag_data.handle.clear();
    emitter->tag_data.suffix.clear();
    emitter->scalar_data.value.clear();

    if (event->head_comment.size() > 0) emitter->head_comment = event->head_comment;
    if (event->line_comment.size() > 0) emitter->line_comment = event->line_comment;
    if (event->foot_comment.size() > 0) emitter->foot_comment = event->foot_comment;
    if (event->tail_comment.size() > 0) emitter->tail_comment = event->tail_comment;

    switch (event->typ) {
    case yaml_ALIAS_EVENT:
        if (!yaml_emitter_analyze_anchor(emitter, event->anchor, true)) return false;
        break;

    case yaml_SCALAR_EVENT:
        if (event->anchor.size() > 0) {
            if (!yaml_emitter_analyze_anchor(emitter, event->anchor, false)) return false;
        }
        if (event->tag.size() > 0 && (emitter->canonical || (!event->implicit && !event->quoted_implicit))) {
            if (!yaml_emitter_analyze_tag(emitter, event->tag)) return false;
        }
        if (!yaml_emitter_analyze_scalar(emitter, event->value)) return false;
        break;

    case yaml_SEQUENCE_START_EVENT:
        if (event->anchor.size() > 0) {
            if (!yaml_emitter_analyze_anchor(emitter, event->anchor, false)) return false;
        }
        if (event->tag.size() > 0 && (emitter->canonical || !event->implicit)) {
            if (!yaml_emitter_analyze_tag(emitter, event->tag)) return false;
        }
        break;

    case yaml_MAPPING_START_EVENT:
        if (event->anchor.size() > 0) {
            if (!yaml_emitter_analyze_anchor(emitter, event->anchor, false)) return false;
        }
        if (event->tag.size() > 0 && (emitter->canonical || !event->implicit)) {
            if (!yaml_emitter_analyze_tag(emitter, event->tag)) return false;
        }
        break;

    default: break;
    }
    return true;
}

// Write the BOM character.
static bool yaml_emitter_write_bom(yaml_emitter_t* emitter) {
    if (!flush(emitter)) return false;
    int pos = emitter->buffer_pos;
    emitter->buffer[pos + 0] = '\xEF';
    emitter->buffer[pos + 1] = '\xBB';
    emitter->buffer[pos + 2] = '\xBF';
    emitter->buffer_pos += 3;
    return true;
}

static bool yaml_emitter_write_indent(yaml_emitter_t* emitter) {
    int indent = emitter->indent;
    if (indent < 0) indent = 0;
    if (!emitter->indention || emitter->column > indent || (emitter->column == indent && !emitter->whitespace)) {
        if (!put_break(emitter)) return false;
    }
    if (emitter->foot_indent == indent) {
        if (!put_break(emitter)) return false;
    }
    while (emitter->column < indent) {
        if (!put(emitter, ' ')) return false;
    }
    emitter->whitespace = true;
    // emitter.indention = true
    emitter->space_above = false;
    emitter->foot_indent = -1;
    return true;
}

static bool yaml_emitter_write_indicator(yaml_emitter_t* emitter, const std::string& indicator, bool need_whitespace,
                                         bool is_whitespace, bool is_indention) {
    if (need_whitespace && !emitter->whitespace) {
        if (!put(emitter, ' ')) return false;
    }
    if (!write_all(emitter, indicator)) return false;
    emitter->whitespace = is_whitespace;
    emitter->indention = (emitter->indention && is_indention);
    emitter->open_ended = false;
    return true;
}

static bool yaml_emitter_write_anchor(yaml_emitter_t* emitter, const std::string& value) {
    if (!write_all(emitter, value)) return false;
    emitter->whitespace = false;
    emitter->indention = false;
    return true;
}

static bool yaml_emitter_write_tag_handle(yaml_emitter_t* emitter, const std::string& value) {
    if (!emitter->whitespace) {
        if (!put(emitter, ' ')) return false;
    }
    if (!write_all(emitter, value)) return false;
    emitter->whitespace = false;
    emitter->indention = false;
    return true;
}

static bool yaml_emitter_write_tag_content(yaml_emitter_t* emitter, const std::string& value, bool need_whitespace) {
    if (need_whitespace && !emitter->whitespace) {
        if (!put(emitter, ' ')) return false;
    }
    for (int i = 0; i < static_cast<int>(value.size());) {
        bool must_write = false;
        switch (at(value, i)) {
        case ';':
        case '/':
        case '?':
        case ':':
        case '@':
        case '&':
        case '=':
        case '+':
        case '$':
        case ',':
        case '_':
        case '.':
        case '~':
        case '*':
        case '\'':
        case '(':
        case ')':
        case '[':
        case ']': must_write = true; break;
        default: must_write = is_alpha(value, i); break;
        }
        if (must_write) {
            if (!write(emitter, value, &i)) return false;
        } else {
            int w = width(at(value, i));
            for (int k = 0; k < w; k++) {
                std::uint8_t octet = at(value, i);
                i++;
                if (!put(emitter, '%')) return false;

                std::uint8_t c = octet >> 4;
                if (c < 10) {
                    c += '0';
                } else {
                    c += 'A' - 10;
                }
                if (!put(emitter, c)) return false;

                c = octet & 0x0f;
                if (c < 10) {
                    c += '0';
                } else {
                    c += 'A' - 10;
                }
                if (!put(emitter, c)) return false;
            }
        }
    }
    emitter->whitespace = false;
    emitter->indention = false;
    return true;
}

static bool yaml_emitter_write_plain_scalar(yaml_emitter_t* emitter, const std::string& value, bool allow_breaks) {
    if (value.size() > 0 && !emitter->whitespace) {
        if (!put(emitter, ' ')) return false;
    }

    bool spaces = false;
    bool breaks = false;
    for (int i = 0; i < static_cast<int>(value.size());) {
        if (is_space(value, i)) {
            if (allow_breaks && !spaces && emitter->column > emitter->best_width && !is_space(value, i + 1)) {
                if (!yaml_emitter_write_indent(emitter)) return false;
                i += width(at(value, i));
            } else {
                if (!write(emitter, value, &i)) return false;
            }
            spaces = true;
        } else if (is_break(value, i)) {
            if (!breaks && at(value, i) == '\n') {
                if (!put_break(emitter)) return false;
            }
            if (!write_break(emitter, value, &i)) return false;
            // emitter.indention = true
            breaks = true;
        } else {
            if (breaks) {
                if (!yaml_emitter_write_indent(emitter)) return false;
            }
            if (!write(emitter, value, &i)) return false;
            emitter->indention = false;
            spaces = false;
            breaks = false;
        }
    }

    if (value.size() > 0) emitter->whitespace = false;
    emitter->indention = false;
    if (emitter->root_context) emitter->open_ended = true;

    return true;
}

static bool yaml_emitter_write_single_quoted_scalar(yaml_emitter_t* emitter, const std::string& value, bool allow_breaks) {
    if (!yaml_emitter_write_indicator(emitter, "'", true, false, false)) return false;

    int n = static_cast<int>(value.size());
    bool spaces = false;
    bool breaks = false;
    for (int i = 0; i < n;) {
        if (is_space(value, i)) {
            if (allow_breaks && !spaces && emitter->column > emitter->best_width && i > 0 && i < n - 1 &&
                !is_space(value, i + 1)) {
                if (!yaml_emitter_write_indent(emitter)) return false;
                i += width(at(value, i));
            } else {
                if (!write(emitter, value, &i)) return false;
            }
            spaces = true;
        } else if (is_break(value, i)) {
            if (!breaks && at(value, i) == '\n') {
                if (!put_break(emitter)) return false;
            }
            if (!write_break(emitter, value, &i)) return false;
            // emitter.indention = true
            breaks = true;
        } else {
            if (breaks) {
                if (!yaml_emitter_write_indent(emitter)) return false;
            }
            if (at(value, i) == '\'') {
                if (!put(emitter, '\'')) return false;
            }
            if (!write(emitter, value, &i)) return false;
            emitter->indention = false;
            spaces = false;
            breaks = false;
        }
    }
    if (!yaml_emitter_write_indicator(emitter, "'", false, false, false)) return false;
    emitter->whitespace = false;
    emitter->indention = false;
    return true;
}

static bool yaml_emitter_write_double_quoted_scalar(yaml_emitter_t* emitter, const std::string& value, bool allow_breaks) {
    bool spaces = false;
    if (!yaml_emitter_write_indicator(emitter, "\"", true, false, false)) return false;

    int n = static_cast<int>(value.size());
    for (int i = 0; i < n;) {
        if (!is_printable(value, i) || (!emitter->unicode && !is_ascii(value, i)) || is_bom(value, i) || is_break(value, i) ||
            at(value, i) == '"' || at(value, i) == '\\') {
            std::uint8_t octet = at(value, i);

            int w = 0;
            char32_t v = 0;
            if ((octet & 0x80) == 0x00) {
                w = 1;
                v = char32_t(octet & 0x7F);
            } else if ((octet & 0xE0) == 0xC0) {
                w = 2;
                v = char32_t(octet & 0x1F);
            } else if ((octet & 0xF0) == 0xE0) {
                w = 3;
                v = char32_t(octet & 0x0F);
            } else if ((octet & 0xF8) == 0xF0) {
                w = 4;
                v = char32_t(octet & 0x07);
            }
            for (int k = 1; k < w; k++) {
                octet = at(value, i + k);
                v = (v << 6) + (char32_t(octet) & 0x3F);
            }
            i += w;

            if (!put(emitter, '\\')) return false;

            bool ok = false;
            switch (v) {
            case 0x00: ok = put(emitter, '0'); break;
            case 0x07: ok = put(emitter, 'a'); break;
            case 0x08: ok = put(emitter, 'b'); break;
            case 0x09: ok = put(emitter, 't'); break;
            case 0x0A: ok = put(emitter, 'n'); break;
            case 0x0b: ok = put(emitter, 'v'); break;
            case 0x0c: ok = put(emitter, 'f'); break;
            case 0x0d: ok = put(emitter, 'r'); break;
            case 0x1b: ok = put(emitter, 'e'); break;
            case 0x22: ok = put(emitter, '"'); break;
            case 0x5c: ok = put(emitter, '\\'); break;
            case 0x85: ok = put(emitter, 'N'); break;
            case 0xA0: ok = put(emitter, '_'); break;
            case 0x2028: ok = put(emitter, 'L'); break;
            case 0x2029: ok = put(emitter, 'P'); break;
            default:
                if (v <= 0xFF) {
                    ok = put(emitter, 'x');
                    w = 2;
                } else if (v <= 0xFFFF) {
                    ok = put(emitter, 'u');
                    w = 4;
                } else {
                    ok = put(emitter, 'U');
                    w = 8;
                }
                for (int k = (w - 1) * 4; ok && k >= 0; k -= 4) {
                    std::uint8_t digit = std::uint8_t((v >> unsigned(k)) & 0x0F);
                    if (digit < 10) {
                        ok = put(emitter, digit + '0');
                    } else {
                        ok = put(emitter, digit + 'A' - 10);
                    }
                }
            }
            if (!ok) return false;
            spaces = false;
        } else if (is_space(value, i)) {
            if (allow_breaks && !spaces && emitter->column > emitter->best_width && i > 0 && i < n - 1) {
                if (!yaml_emitter_write_indent(emitter)) return false;
                if (is_space(value, i + 1)) {
                    if (!put(emitter, '\\')) return false;
                }
                i += width(at(value, i));
            } else if (!write(emitter, value, &i)) {
                return false;
            }
            spaces = true;
        } else {
            if (!write(emitter, value, &i)) return false;
            spaces = false;
        }
    }
    if (!yaml_emitter_write_indicator(emitter, "\"", false, false, false)) return false;
    emitter->whitespace = false;
    emitter->indention = false;
    return true;
}

static bool yaml_emitter_write_block_scalar_hints(yaml_emitter_t* emitter, const std::string& value) {
    if (is_space(value, 0) || is_break(value, 0)) {
        std::string indent_hint(1, static_cast<char>('0' + emitter->best_indent));
        if (!yaml_emitter_write_indicator(emitter, indent_hint, false, false, false)) return false;
    }

    emitter->open_ended = false;

    char chomp_hint = 0;
    if (value.size() == 0) {
        chomp_hint = '-';
    } else {
        int i = static_cast<int>(value.size()) - 1;
        while ((at(value, i) & 0xC0) == 0x80) i--;
        if (!is_break(value, i)) {
            chomp_hint = '-';
        } else if (i == 0) {
            chomp_hint = '+';
            emitter->open_ended = true;
        } else {
            i--;
            while ((at(value, i) & 0xC0) == 0x80) i--;
            if (is_break(value, i)) {
                chomp_hint = '+';
                emitter->open_ended = true;
            }
        }
    }
    if (chomp_hint != 0) {
        if (!yaml_emitter_write_indicator(emitter, std::string(1, chomp_hint), false, false, false)) return false;
    }
    return true;
}

static bool yaml_emitter_write_literal_scalar(yaml_emitter_t* emitter, const std::string& value) {
    if (!yaml_emitter_write_indicator(emitter, "|", true, false, false)) return false;
    if (!yaml_emitter_write_block_scalar_hints(emitter, value)) return false;
    if (!yaml_emitter_process_line_comment_linebreak(emitter, true)) return false;
    // emitter.indention = true
    emitter->whitespace = true;
    bool breaks = true;
    for (int i = 0; i < static_cast<int>(value.size());) {
        if (is_break(value, i)) {
            if (!write_break(emitter, value, &i)) return false;
            // emitter.indention = true
            breaks = true;
        } else {
            if (breaks) {
                if (!yaml_emitter_write_indent(emitter)) return false;
            }
            if (!write(emitter, value, &i)) return false;
            emitter->indention = false;
            breaks = false;
        }
    }

    return true;
}

static bool yaml_emitter_write_folded_scalar(yaml_emitter_t* emitter, const std::string& value) {
    if (!yaml_emitter_write_indicator(emitter, ">", true, false, false)) return false;
    if (!yaml_emitter_write_block_scalar_hints(emitter, value)) return false;
    if (!yaml_emitter_process_line_comment_linebreak(emitter, true)) return false;

    // emitter.indention = true
    emitter->whitespace = true;

    bool breaks = true;
    bool leading_spaces = true;
    for (int i = 0; i < static_cast<int>(value.size());) {
        if (is_break(value, i)) {
            if (!breaks && !leading_spaces && at(value, i) == '\n') {
                int k = 0;
                while (is_break(value, k)) k += width(at(value, k));
                if (!is_blankz(value, k)) {
                    if (!put_break(emitter)) return false;
                }
            }
            if (!write_break(emitter, value, &i)) return false;
            // emitter.indention = true
            breaks = true;
        } else {
            if (breaks) {
                if (!yaml_emitter_write_indent(emitter)) return false;
                leading_spaces = is_blank(value, i);
            }
            if (!breaks && is_space(value, i) && !is_space(value, i + 1) && emitter->column > emitter->best_width) {
                if (!yaml_emitter_write_indent(emitter)) return false;
                i += width(at(value, i));
            } else {
                if (!write(emitter, value, &i)) return false;
            }
            emitter->indention = false;
            breaks = false;
        }
    }
    return true;
}

static bool yaml_emitter_write_comment(yaml_emitter_t* emitter, const std::string& comment) {
    bool breaks = false;
    bool pound = false;
    for (int i = 0; i < static_cast<int>(comment.size());) {
        if (is_break(comment, i)) {
            if (!write_break(emitter, comment, &i)) return false;
            // emitter.indention = true
            breaks = true;
            pound = false;
        } else {
            if (breaks && !yaml_emitter_write_indent(emitter)) return false;
            if (!pound) {
                if (at(comment, i) != '#' && (!put(emitter, '#') || !put(emitter, ' '))) return false;
                pound = true;
            }
            if (!write(emitter, comment, &i)) return false;
            emitter->indention = false;
            breaks = false;
        }
    }
    if (!breaks && !put_break(emitter)) return false;

    emitter->whitespace = true;
    // emitter.indention = true
    return true;
}

}  // namespace gopp::yaml
