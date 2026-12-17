#include "lucent/text_util.hpp"

#include <cctype>
#include <cstdlib>

namespace lucent::text {

namespace {

bool is_space(char c) {
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

// Reads 4 hex digits at raw[pos..pos+3].
std::optional<uint32_t> read_hex4(std::string_view raw, size_t pos) {
    if (pos + 4 > raw.size()) return std::nullopt;
    uint32_t v = 0;
    for (size_t k = 0; k < 4; ++k) {
        const int h = hex_val(raw[pos + k]);
        if (h < 0) return std::nullopt;
        v = (v << 4) | static_cast<uint32_t>(h);
    }
    return v;
}

} // namespace

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim_ascii(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && is_space(s[a])) ++a;
    size_t b = s.size();
    while (b > a && is_space(s[b - 1])) --b;
    return std::string(s.substr(a, b - a));
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

size_t json_string_end(std::string_view json, size_t open_quote) {
    for (size_t i = open_quote + 1; i < json.size(); ++i) {
        if (json[i] == '\\') {
            ++i;
        } else if (json[i] == '"') {
            return i;
        }
    }
    return std::string_view::npos;
}

std::string json_unescape(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '\\' || i + 1 >= raw.size()) {
            out.push_back(raw[i]);
            continue;
        }
        const char n = raw[++i];
        switch (n) {
        case '"':  out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/':  out.push_back('/'); break;
        case 'b':  out.push_back('\b'); break;
        case 'f':  out.push_back('\f'); break;
        case 'n':  out.push_back('\n'); break;
        case 'r':  out.push_back('\r'); break;
        case 't':  out.push_back('\t'); break;
        case 'u': {
            const auto hi = read_hex4(raw, i + 1);
            if (!hi) {
                out.push_back('\\');
                out.push_back('u');
                break;
            }
            i += 4;
            uint32_t cp = *hi;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                // High surrogate: combine with a following \uDC00-\uDFFF low surrogate
                if (i + 2 < raw.size() && raw[i + 1] == '\\' && raw[i + 2] == 'u') {
                    const auto lo = read_hex4(raw, i + 3);
                    if (lo && *lo >= 0xDC00 && *lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (*lo - 0xDC00);
                        i += 6;
                    }
                }
            }
            append_utf8(out, cp); // lone surrogates become U+FFFD
            break;
        }
        default:
            out.push_back(n);
            break;
        }
    }
    return out;
}

size_t json_value_start(std::string_view json, std::string_view key, bool top_level_only) {
    int depth = 0;
    for (size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        } else if (c == '"') {
            const size_t end = json_string_end(json, i);
            if (end == std::string_view::npos) return std::string_view::npos;
            const bool name_match = (end - i - 1 == key.size()) && json.compare(i + 1, key.size(), key) == 0;
            size_t j = end + 1;
            while (j < json.size() && is_space(json[j])) ++j;
            if (j < json.size() && json[j] == ':') {
                if (name_match && (!top_level_only || depth == 1)) {
                    ++j;
                    while (j < json.size() && is_space(json[j])) ++j;
                    return j < json.size() ? j : std::string_view::npos;
                }
            }
            i = end;
        }
    }
    return std::string_view::npos;
}

std::optional<std::string> json_string(std::string_view json, std::string_view key, bool top_level_only) {
    const size_t start = json_value_start(json, key, top_level_only);
    if (start == std::string_view::npos || json[start] != '"') return std::nullopt;
    const size_t end = json_string_end(json, start);
    if (end == std::string_view::npos) return std::nullopt;
    return json_unescape(json.substr(start + 1, end - start - 1));
}

std::optional<double> json_number(std::string_view json, std::string_view key, bool top_level_only) {
    const size_t start = json_value_start(json, key, top_level_only);
    if (start == std::string_view::npos) return std::nullopt;
    const char c = json[start];
    if (!(std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '.')) return std::nullopt;
    size_t end = start;
    while (end < json.size() && end - start < 40 &&
           (std::isdigit(static_cast<unsigned char>(json[end])) || json[end] == '-' || json[end] == '+' ||
            json[end] == '.' || json[end] == 'e' || json[end] == 'E')) {
        ++end;
    }
    const std::string num(json.substr(start, end - start));
    char* parse_end = nullptr;
    const double v = std::strtod(num.c_str(), &parse_end);
    if (parse_end == num.c_str()) return std::nullopt;
    return v;
}

std::optional<bool> json_bool(std::string_view json, std::string_view key, bool top_level_only) {
    const size_t start = json_value_start(json, key, top_level_only);
    if (start == std::string_view::npos) return std::nullopt;
    if (json.compare(start, 4, "true") == 0) return true;
    if (json.compare(start, 5, "false") == 0) return false;
    return std::nullopt;
}

std::optional<std::string> json_object(std::string_view json, std::string_view key) {
    const size_t start = json_value_start(json, key);
    if (start == std::string_view::npos || json[start] != '{') return std::nullopt;
    int depth = 0;
    for (size_t i = start; i < json.size(); ++i) {
        if (json[i] == '"') {
            const size_t end = json_string_end(json, i);
            if (end == std::string_view::npos) return std::nullopt;
            i = end;
        } else if (json[i] == '{') {
            ++depth;
        } else if (json[i] == '}') {
            if (--depth == 0) return std::string(json.substr(start, i - start + 1));
        }
    }
    return std::nullopt;
}

} // namespace lucent::text
