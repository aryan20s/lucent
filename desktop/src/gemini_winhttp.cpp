#include "gemini_winhttp.hpp"
#include "lucent/gemini_client.hpp"

#include <windows.h>
#include <winhttp.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace lucent::win {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

} // namespace

std::wstring GeminiWinHttp::config_file_path() {
    std::vector<wchar_t> buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return L"lucent.cfg";
        if (n < buf.size() - 1) {
            std::filesystem::path exe_path(std::wstring(buf.data(), n));
            return (exe_path.parent_path() / L"lucent.cfg").wstring();
        }
        buf.resize(buf.size() * 2, L'\0');
    }
}

std::string GeminiWinHttp::api_key_from_config() {
    const std::filesystem::path cfg_path(config_file_path());
    std::ifstream ifs(cfg_path, std::ios::binary);
    if (!ifs.is_open()) return {};

    std::string contents;
    char chunk[4096]{};
    constexpr size_t kMaxConfigBytes = 65536;
    while (ifs && contents.size() < kMaxConfigBytes) {
        ifs.read(chunk, static_cast<std::streamsize>(sizeof(chunk)));
        const std::streamsize got = ifs.gcount();
        if (got <= 0) break;
        contents.append(chunk, static_cast<size_t>(got));
    }
    return lucent::GeminiClient::parse_api_key_from_config(contents);
}

bool GeminiWinHttp::has_api_key() {
    return !api_key_from_config().empty();
}

std::optional<std::string> GeminiWinHttp::post_json(const std::string& full_url, const std::string& json_body) {
    const std::string key = api_key_from_config();
    if (key.empty()) return std::nullopt;

    const std::wstring wurl = utf8_to_wide(full_url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        return std::nullopt;
    }

    HINTERNET hSession = WinHttpOpen(L"Lucent/0.2", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return std::nullopt;
    WinHttpSetTimeouts(hSession, 4000, 4000, 8000, 12000);

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return std::nullopt;
    }

    HINTERNET hReq = WinHttpOpenRequest(
        hConn, L"POST", path, nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        return std::nullopt;
    }

    const std::wstring hdrs = L"Content-Type: application/json\r\nx-goog-api-key: " + utf8_to_wide(key) + L"\r\n";
    BOOL ok = WinHttpSendRequest(
        hReq, hdrs.c_str(), static_cast<DWORD>(hdrs.size()),
        const_cast<char*>(json_body.data()),
        static_cast<DWORD>(json_body.size()),
        static_cast<DWORD>(json_body.size()), 0);

    std::optional<std::string> result;
    if (ok && WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status_code = 0;
        DWORD status_sz = sizeof(status_code);
        const bool got_status = WinHttpQueryHeaders(
            hReq,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status_code,
            &status_sz,
            WINHTTP_NO_HEADER_INDEX) != FALSE;

        if (got_status && status_code >= 200 && status_code < 300) {
            std::string body;
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                std::vector<char> chunk(avail);
                DWORD read = 0;
                if (WinHttpReadData(hReq, chunk.data(), avail, &read) && read > 0) {
                    body.append(chunk.data(), read);
                }
            }
            if (!body.empty()) {
                result = std::move(body);
            }
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return result;
}

} // namespace lucent::win
