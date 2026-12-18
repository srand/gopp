// After go.yaml.in/yaml/v3 v3.0.5's readerc.go.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Copyright (c) 2006-2010 Kirill Simonov
// MIT License (x/yaml/LICENSE).
//
// Go's buffers have a fixed capacity (input_buffer_size and
// input_raw_buffer_size, from yaml_parser_initialize) that the reader fills
// by reslicing; here they are resized to those sizes instead.
#include "yamlh.hpp"

#include <algorithm>
#include <cstring>

namespace gopp::yaml {

// Set the reader error and return 0.
static bool yaml_parser_set_reader_error(yaml_parser_t* parser, std::string problem, int offset, int value) {
    parser->error = yaml_READER_ERROR;
    parser->problem = std::move(problem);
    parser->problem_offset = offset;
    parser->problem_value = value;
    return false;
}

// Byte order marks.
static constexpr std::string_view bom_UTF8 = "\xef\xbb\xbf";
static constexpr std::string_view bom_UTF16LE = "\xff\xfe";
static constexpr std::string_view bom_UTF16BE = "\xfe\xff";

static bool yaml_parser_update_raw_buffer(yaml_parser_t* parser);

// Determine the input stream encoding by checking the BOM symbol. If no BOM is
// found, the UTF-8 encoding is assumed. Return 1 on success, 0 on failure.
static bool yaml_parser_determine_encoding(yaml_parser_t* parser) {
    // Ensure that we had enough bytes in the raw buffer.
    while (!parser->eof && int(parser->raw_buffer.size()) - parser->raw_buffer_pos < 3) {
        if (!yaml_parser_update_raw_buffer(parser)) return false;
    }

    // Determine the encoding.
    const std::string& buf = parser->raw_buffer;
    int pos = parser->raw_buffer_pos;
    int avail = int(buf.size()) - pos;
    if (avail >= 2 && buf[pos] == bom_UTF16LE[0] && buf[pos + 1] == bom_UTF16LE[1]) {
        parser->encoding = yaml_UTF16LE_ENCODING;
        parser->raw_buffer_pos += 2;
        parser->offset += 2;
    } else if (avail >= 2 && buf[pos] == bom_UTF16BE[0] && buf[pos + 1] == bom_UTF16BE[1]) {
        parser->encoding = yaml_UTF16BE_ENCODING;
        parser->raw_buffer_pos += 2;
        parser->offset += 2;
    } else if (avail >= 3 && buf[pos] == bom_UTF8[0] && buf[pos + 1] == bom_UTF8[1] && buf[pos + 2] == bom_UTF8[2]) {
        parser->encoding = yaml_UTF8_ENCODING;
        parser->raw_buffer_pos += 3;
        parser->offset += 3;
    } else {
        parser->encoding = yaml_UTF8_ENCODING;
    }
    return true;
}

// Update the raw buffer.
static bool yaml_parser_update_raw_buffer(yaml_parser_t* parser) {
    // Return if the raw buffer is full.
    if (parser->raw_buffer_pos == 0 && int(parser->raw_buffer.size()) >= input_raw_buffer_size) return true;

    // Return on EOF.
    if (parser->eof) return true;

    // Move the remaining bytes in the raw buffer to the beginning.
    if (parser->raw_buffer_pos > 0 && parser->raw_buffer_pos < int(parser->raw_buffer.size())) {
        std::memmove(parser->raw_buffer.data(), parser->raw_buffer.data() + parser->raw_buffer_pos,
                     parser->raw_buffer.size() - std::size_t(parser->raw_buffer_pos));
    }
    parser->raw_buffer.resize(parser->raw_buffer.size() - std::size_t(parser->raw_buffer_pos));
    parser->raw_buffer_pos = 0;

    // Call the read handler to fill the buffer.
    std::size_t len = parser->raw_buffer.size();
    std::size_t room = len < std::size_t(input_raw_buffer_size) ? std::size_t(input_raw_buffer_size) - len : 0;
    parser->raw_buffer.resize(len + room);
    auto [size_read, err] = parser->read_handler(parser, parser->raw_buffer.data() + len, int(room));
    if (size_read < 0) size_read = 0;
    parser->raw_buffer.resize(len + std::size_t(size_read));
    if (err == io::EOF_) {
        parser->eof = true;
    } else if (err) {
        return yaml_parser_set_reader_error(parser, "input error: " + std::string(err.Error()), parser->offset, -1);
    }
    return true;
}

// Ensure that the buffer contains at least `length` characters.
// Return true on success, false on failure.
//
// The length is supposed to be significantly less that the buffer size.
bool yaml_parser_update_buffer(yaml_parser_t* parser, int length) {
    if (parser->read_handler == nullptr) panic("read handler must be set");

    // [Go] This function was changed to guarantee the requested length size at EOF.
    // The fact we need to do this is pretty awful, but the description above implies
    // for that to be the case, and there are tests

    // If the EOF flag is set and the raw buffer is empty, do nothing.
    //
    // [Go] ACTUALLY! Read the documentation of this function above.
    // This is just broken. To return true, we need to have the
    // given length in the buffer. Not doing that means every single
    // check that calls this function to make sure the buffer has a
    // given length is Go) panicking; or C) accessing invalid memory.

    // Return if the buffer contains enough characters.
    if (parser->unread >= length) return true;

    // Determine the input encoding if it is not known yet.
    if (parser->encoding == yaml_ANY_ENCODING) {
        if (!yaml_parser_determine_encoding(parser)) return false;
    }

    // Move the unread characters to the beginning of the buffer.
    int buffer_len = int(parser->buffer.size());
    if (parser->buffer_pos > 0 && parser->buffer_pos < buffer_len) {
        std::memmove(parser->buffer.data(), parser->buffer.data() + parser->buffer_pos,
                     std::size_t(buffer_len - parser->buffer_pos));
        buffer_len -= parser->buffer_pos;
        parser->buffer_pos = 0;
    } else if (parser->buffer_pos == buffer_len) {
        buffer_len = 0;
        parser->buffer_pos = 0;
    }

    // Open the whole buffer for writing, and cut it before returning.
    parser->buffer.resize(std::max(parser->buffer.size(), std::size_t(input_buffer_size)));
    auto put = [parser](int i, int v) {
        if (std::size_t(i) >= parser->buffer.size()) panic("runtime error: index out of range");
        parser->buffer[std::size_t(i)] = static_cast<char>(static_cast<std::uint8_t>(v));
    };

    // Fill the buffer until it has enough characters.
    bool first = true;
    while (parser->unread < length) {
        // Fill the raw buffer if necessary.
        if (!first || parser->raw_buffer_pos == int(parser->raw_buffer.size())) {
            if (!yaml_parser_update_raw_buffer(parser)) {
                parser->buffer.resize(std::size_t(buffer_len));
                return false;
            }
        }
        first = false;

        // Decode the raw buffer.
        while (parser->raw_buffer_pos != int(parser->raw_buffer.size())) {
            int value = 0;
            int width = 0;

            int raw_unread = int(parser->raw_buffer.size()) - parser->raw_buffer_pos;

            // Decode the next character.
            switch (parser->encoding) {
            case yaml_UTF8_ENCODING: {
                // Decode a UTF-8 character.  Check RFC 3629
                // (http://www.ietf.org/rfc/rfc3629.txt) for more details.
                //
                // The following table (taken from the RFC) is used for
                // decoding.
                //
                //    Char. number range |        UTF-8 octet sequence
                //      (hexadecimal)    |              (binary)
                //   --------------------+------------------------------------
                //   0000 0000-0000 007F | 0xxxxxxx
                //   0000 0080-0000 07FF | 110xxxxx 10xxxxxx
                //   0000 0800-0000 FFFF | 1110xxxx 10xxxxxx 10xxxxxx
                //   0001 0000-0010 FFFF | 11110xxx 10xxxxxx 10xxxxxx 10xxxxxx
                //
                // Additionally, the characters in the range 0xD800-0xDFFF
                // are prohibited as they are reserved for use with UTF-16
                // surrogate pairs.

                // Determine the length of the UTF-8 sequence.
                std::uint8_t octet = at(parser->raw_buffer, parser->raw_buffer_pos);
                if ((octet & 0x80) == 0x00) {
                    width = 1;
                } else if ((octet & 0xE0) == 0xC0) {
                    width = 2;
                } else if ((octet & 0xF0) == 0xE0) {
                    width = 3;
                } else if ((octet & 0xF8) == 0xF0) {
                    width = 4;
                } else {
                    // The leading octet is invalid.
                    return yaml_parser_set_reader_error(parser, "invalid leading UTF-8 octet", parser->offset, int(octet));
                }

                // Check if the raw buffer contains an incomplete character.
                if (width > raw_unread) {
                    if (parser->eof) {
                        return yaml_parser_set_reader_error(parser, "incomplete UTF-8 octet sequence", parser->offset, -1);
                    }
                    goto inner_done;
                }

                // Decode the leading octet.
                if ((octet & 0x80) == 0x00) {
                    value = octet & 0x7F;
                } else if ((octet & 0xE0) == 0xC0) {
                    value = octet & 0x1F;
                } else if ((octet & 0xF0) == 0xE0) {
                    value = octet & 0x0F;
                } else if ((octet & 0xF8) == 0xF0) {
                    value = octet & 0x07;
                } else {
                    value = 0;
                }

                // Check and decode the trailing octets.
                for (int k = 1; k < width; k++) {
                    octet = at(parser->raw_buffer, parser->raw_buffer_pos + k);

                    // Check if the octet is valid.
                    if ((octet & 0xC0) != 0x80) {
                        return yaml_parser_set_reader_error(parser, "invalid trailing UTF-8 octet", parser->offset + k,
                                                            int(octet));
                    }

                    // Decode the octet.
                    value = (value << 6) + (octet & 0x3F);
                }

                // Check the length of the sequence against the value.
                if (width == 1) {
                } else if (width == 2 && value >= 0x80) {
                } else if (width == 3 && value >= 0x800) {
                } else if (width == 4 && value >= 0x10000) {
                } else {
                    return yaml_parser_set_reader_error(parser, "invalid length of a UTF-8 sequence", parser->offset, -1);
                }

                // Check the range of the value.
                if ((value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF) {
                    return yaml_parser_set_reader_error(parser, "invalid Unicode character", parser->offset, value);
                }
                break;
            }

            case yaml_UTF16LE_ENCODING:
            case yaml_UTF16BE_ENCODING: {
                int low, high;
                if (parser->encoding == yaml_UTF16LE_ENCODING) {
                    low = 0, high = 1;
                } else {
                    low = 1, high = 0;
                }

                // The UTF-16 encoding is not as simple as one might
                // naively think.  Check RFC 2781
                // (http://www.ietf.org/rfc/rfc2781.txt).
                //
                // Normally, two subsequent bytes describe a Unicode
                // character.  However a special technique (called a
                // surrogate pair) is used for specifying character
                // values larger than 0xFFFF.
                //
                // A surrogate pair consists of two pseudo-characters:
                //      high surrogate area (0xD800-0xDBFF)
                //      low surrogate area (0xDC00-0xDFFF)
                //
                // The following formulas are used for decoding
                // and encoding characters using surrogate pairs:
                //
                //  U  = U' + 0x10000   (0x01 00 00 <= U <= 0x10 FF FF)
                //  U' = yyyyyyyyyyxxxxxxxxxx   (0 <= U' <= 0x0F FF FF)
                //  W1 = 110110yyyyyyyyyy
                //  W2 = 110111xxxxxxxxxx
                //
                // where U is the character value, W1 is the high surrogate
                // area, W2 is the low surrogate area.

                // Check for incomplete UTF-16 character.
                if (raw_unread < 2) {
                    if (parser->eof) {
                        return yaml_parser_set_reader_error(parser, "incomplete UTF-16 character", parser->offset, -1);
                    }
                    goto inner_done;
                }

                // Get the character.
                value = int(at(parser->raw_buffer, parser->raw_buffer_pos + low)) +
                        (int(at(parser->raw_buffer, parser->raw_buffer_pos + high)) << 8);

                // Check for unexpected low surrogate area.
                if ((value & 0xFC00) == 0xDC00) {
                    return yaml_parser_set_reader_error(parser, "unexpected low surrogate area", parser->offset, value);
                }

                // Check for a high surrogate area.
                if ((value & 0xFC00) == 0xD800) {
                    width = 4;

                    // Check for incomplete surrogate pair.
                    if (raw_unread < 4) {
                        if (parser->eof) {
                            return yaml_parser_set_reader_error(parser, "incomplete UTF-16 surrogate pair", parser->offset,
                                                                -1);
                        }
                        goto inner_done;
                    }

                    // Get the next character.
                    int value2 = int(at(parser->raw_buffer, parser->raw_buffer_pos + low + 2)) +
                                 (int(at(parser->raw_buffer, parser->raw_buffer_pos + high + 2)) << 8);

                    // Check for a low surrogate area.
                    if ((value2 & 0xFC00) != 0xDC00) {
                        return yaml_parser_set_reader_error(parser, "expected low surrogate area", parser->offset + 2,
                                                            value2);
                    }

                    // Generate the value of the surrogate pair.
                    value = 0x10000 + ((value & 0x3FF) << 10) + (value2 & 0x3FF);
                } else {
                    width = 2;
                }
                break;
            }

            default:
                panic("impossible");
            }

            // Check if the character is in the allowed range:
            //      #x9 | #xA | #xD | [#x20-#x7E]               (8 bit)
            //      | #x85 | [#xA0-#xD7FF] | [#xE000-#xFFFD]    (16 bit)
            //      | [#x10000-#x10FFFF]                        (32 bit)
            if (value == 0x09) {
            } else if (value == 0x0A) {
            } else if (value == 0x0D) {
            } else if (value >= 0x20 && value <= 0x7E) {
            } else if (value == 0x85) {
            } else if (value >= 0xA0 && value <= 0xD7FF) {
            } else if (value >= 0xE000 && value <= 0xFFFD) {
            } else if (value >= 0x10000 && value <= 0x10FFFF) {
            } else {
                return yaml_parser_set_reader_error(parser, "control characters are not allowed", parser->offset, value);
            }

            // Move the raw pointers.
            parser->raw_buffer_pos += width;
            parser->offset += width;

            // Finally put the character into the buffer.
            if (value <= 0x7F) {
                // 0000 0000-0000 007F . 0xxxxxxx
                put(buffer_len + 0, value);
                buffer_len += 1;
            } else if (value <= 0x7FF) {
                // 0000 0080-0000 07FF . 110xxxxx 10xxxxxx
                put(buffer_len + 0, 0xC0 + (value >> 6));
                put(buffer_len + 1, 0x80 + (value & 0x3F));
                buffer_len += 2;
            } else if (value <= 0xFFFF) {
                // 0000 0800-0000 FFFF . 1110xxxx 10xxxxxx 10xxxxxx
                put(buffer_len + 0, 0xE0 + (value >> 12));
                put(buffer_len + 1, 0x80 + ((value >> 6) & 0x3F));
                put(buffer_len + 2, 0x80 + (value & 0x3F));
                buffer_len += 3;
            } else {
                // 0001 0000-0010 FFFF . 11110xxx 10xxxxxx 10xxxxxx 10xxxxxx
                put(buffer_len + 0, 0xF0 + (value >> 18));
                put(buffer_len + 1, 0x80 + ((value >> 12) & 0x3F));
                put(buffer_len + 2, 0x80 + ((value >> 6) & 0x3F));
                put(buffer_len + 3, 0x80 + (value & 0x3F));
                buffer_len += 4;
            }

            parser->unread++;
        }
    inner_done:

        // On EOF, put NUL into the buffer and return.
        if (parser->eof) {
            put(buffer_len, 0);
            buffer_len++;
            parser->unread++;
            break;
        }
    }
    // [Go] Read the documentation of this function above. To return true,
    // we need to have the given length in the buffer. Not doing that means
    // every single check that calls this function to make sure the buffer
    // has a given length is Go) panicking; or C) accessing invalid memory.
    // This happens here due to the EOF above breaking early.
    while (buffer_len < length) {
        put(buffer_len, 0);
        buffer_len++;
    }
    parser->buffer.resize(std::size_t(buffer_len));
    return true;
}

}  // namespace gopp::yaml
