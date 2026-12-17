#pragma once

// Shared ASCII / UTF-8 / minimal-JSON helpers. Single home for logic that used to be
// copy-pasted across core, desktop and the JNI layer.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lucent::text {

std::string to_lower_ascii(std::string s);
std::string trim_ascii(std::string_view s);

// Appends `cp` to `out` as UTF-8. Invalid code points become U+FFFD.
void append_utf8(std::string& out, uint32_t cp);

// --- Minimal JSON readers -------------------------------------------------------------
// Not a general parser: just enough to pull scalar fields out of small, trusted payloads
// (browser extension, ActivityWatch exports, Gemini responses). All lookups are string-aware,
// so a key name appearing inside some other string value is never mistaken for a key.

// Index of the closing quote of the JSON string literal opened at `open_quote`, or npos.
size_t json_string_end(std::string_view json, size_t open_quote);

// Decodes the body of a JSON string literal (without its quotes). Handles every JSON escape,
// including \uXXXX and UTF-16 surrogate pairs, emitting UTF-8.
std::string json_unescape(std::string_view raw);

// Index of the first non-space character of the value bound to `"key"`, or npos.
// top_level_only restricts matches to keys of the outermost object.
size_t json_value_start(std::string_view json, std::string_view key, bool top_level_only = false);

std::optional<std::string> json_string(std::string_view json, std::string_view key, bool top_level_only = false);
std::optional<double> json_number(std::string_view json, std::string_view key, bool top_level_only = false);
std::optional<bool> json_bool(std::string_view json, std::string_view key, bool top_level_only = false);

// Balanced `{...}` object bound to `"key"`.
std::optional<std::string> json_object(std::string_view json, std::string_view key);

} // namespace lucent::text
