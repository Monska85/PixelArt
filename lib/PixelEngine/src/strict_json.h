// SPDX-License-Identifier: GPL-3.0-or-later

// Strict JSON check run before ArduinoJson parses a file. ArduinoJson accepts
// more than RFC 8259 (comments, single quotes, unquoted keys, a leading +, and
// more), and the format requires strict JSON, so this scan rejects the rest.
// Also the parsing steps shared by the animation, playlist and schedule loaders.

#pragma once

#include <ArduinoJson.h>

#include <cstddef>
#include <initializer_list>
#include <string>

namespace pixelart
{

// Checks that `json` is one strict JSON value (RFC 8259) in valid UTF-8
// (RFC 3629) and nothing else: no byte order mark, no data after the value, no
// raw control character in a string, no invalid escape, and no U+0000 in a
// string, raw or written as \u0000. Containers may nest `max_depth` levels
// deep, at most 32. Runs in linear time and allocates nothing. On failure it
// returns false and sets `reason` and `offset` (the byte where it was found).
// When `nodes` is given, it receives the number of JSON nodes as written: every
// value (object, array, string, number, true, false, null) and every object key.
bool check_strict_json(const char *json, size_t length, int max_depth, const char *&reason, size_t &offset,
                       size_t *nodes = nullptr);

// The steps both loaders start with: the size limit, the strict check above
// and the parse, with the same nesting limit. On failure it returns false and
// sets the code and message of the one diagnostic to report at the root:
// `out_of_memory` when the parsed document does not fit in memory. `nodes`, when
// given, receives the node count of check_strict_json().
bool parse_document(const char *json, size_t length, size_t max_size, int max_depth, JsonDocument &doc,
                    const char *&code, std::string &message, size_t *nodes = nullptr);

// True when `key` is one of `allowed`.
bool is_allowed_key(JsonString key, std::initializer_list<const char *> allowed);

// Number of code points of a UTF-8 string: the bytes that are not continuation bytes.
size_t utf8_code_points(const char *text);

} // namespace pixelart
