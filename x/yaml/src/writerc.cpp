// After go.yaml.in/yaml/v3 v3.0.5's writerc.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
#include "yamlh.hpp"

namespace gopp::yaml {

// Set the writer error and return false.
static bool yaml_emitter_set_writer_error(yaml_emitter_t* emitter, std::string problem) {
    emitter->error = yaml_WRITER_ERROR;
    emitter->problem = std::move(problem);
    return false;
}

// Flush the output buffer.
bool yaml_emitter_flush(yaml_emitter_t* emitter) {
    if (emitter->write_handler == nullptr) panic("write handler not set");

    // Check if the buffer is empty.
    if (emitter->buffer_pos == 0) return true;

    if (error err = emitter->write_handler(
            emitter, std::string_view(emitter->buffer.data(), static_cast<std::size_t>(emitter->buffer_pos)))) {
        return yaml_emitter_set_writer_error(emitter, "write error: " + std::string(err.Error().view()));
    }
    emitter->buffer_pos = 0;
    return true;
}

}  // namespace gopp::yaml
