#pragma once

#include <string>
#include <string_view>

namespace lucent::loopback {

// The browser extension sends this header (any value). A web page cannot add it without a CORS
// preflight, which only extensions pass.
inline constexpr const char* kExtensionHeader = "x-lucent-extension";

struct Request {
    std::string method;
    std::string path;
    std::string host;
    std::string origin;
    bool extension_header = false;
    size_t content_length = 0;
    std::string body;
};

// Reads the request line, the headers above and whatever body has arrived. False until the blank line
// after the headers is there, or when the request line is malformed.
bool parse_request(std::string_view raw, Request& out);

// "chrome-extension://<id>", "moz-extension://<id>": set by the browser, never by a page.
bool is_extension_origin(std::string_view origin) noexcept;

// Whether a request comes from a browser extension rather than a web page or a script: addressed to
// 127.0.0.1 itself (not to a site's name pointed at it), from an extension origin, or with the
// extension header and no page origin. Which extension it is cannot be told: ids differ per install.
bool from_extension(const Request& r, int port);

} // namespace lucent::loopback
