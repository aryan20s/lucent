#pragma once

#include <optional>
#include <string>

namespace lucent::win {

class GeminiWinHttp {
public:
    // Path to `lucent.cfg` right next to the running executable (e.g. <exe_dir>\lucent.cfg)
    static std::wstring config_file_path();

    // Reads the Gemini API token from `lucent.cfg` next to the app
    static std::string api_key_from_config();
    static bool has_api_key();

    // Sends a POST JSON request to Google Gemini API (Decisions or Hydrogen) via native WinHTTP
    // Authenticates with the `x-goog-api-key` header and returns body only on HTTP 2xx.
    static std::optional<std::string> post_json(const std::string& full_url, const std::string& json_body);
};

} // namespace lucent::win
