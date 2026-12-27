#include "lucent/loopback_http.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cstdlib>

namespace lucent::loopback {

bool parse_request(std::string_view raw, Request& out) {
    const size_t head_end = raw.find("\r\n\r\n");
    if (head_end == std::string_view::npos) return false;
    out = Request{};
    const std::string_view head = raw.substr(0, head_end);
    size_t eol = std::min(head.find("\r\n"), head.size());
    const std::string_view line = head.substr(0, eol);
    const size_t sp1 = line.find(' ');
    const size_t sp2 = (sp1 == std::string_view::npos) ? sp1 : line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos) return false;
    out.method = line.substr(0, sp1);
    out.path = line.substr(sp1 + 1, sp2 - sp1 - 1);

    while (eol < head.size()) {
        const size_t start = eol + 2;
        eol = std::min(head.find("\r\n", start), head.size());
        const std::string_view h = head.substr(start, eol - start);
        const size_t colon = h.find(':');
        if (colon == std::string_view::npos) continue;
        const std::string name = text::to_lower_ascii(std::string(h.substr(0, colon)));
        const std::string value = text::trim_ascii(h.substr(colon + 1));
        if (name == "host") out.host = text::to_lower_ascii(value);
        else if (name == "origin") out.origin = text::to_lower_ascii(value);
        else if (name == kExtensionHeader) out.extension_header = true;
        else if (name == "content-length") out.content_length = std::strtoul(value.c_str(), nullptr, 10);
    }
    out.body = raw.substr(head_end + 4);
    return true;
}

bool is_extension_origin(std::string_view origin) noexcept {
    const size_t scheme = origin.find("://");
    constexpr std::string_view kSuffix = "-extension";
    return scheme != std::string_view::npos && scheme > kSuffix.size() &&
           origin.substr(scheme - kSuffix.size(), kSuffix.size()) == kSuffix;
}

bool from_extension(const Request& r, int port) {
    if (r.host != "127.0.0.1:" + std::to_string(port)) return false;
    if (is_extension_origin(r.origin)) return true;
    return r.extension_header && (r.origin.empty() || r.origin == "null");
}

} // namespace lucent::loopback
