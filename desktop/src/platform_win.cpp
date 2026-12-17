#include "platform_win.hpp"

#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cstring>
#include <filesystem>

namespace lucent::win {

std::wstring PlatformWin::to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string PlatformWin::to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string PlatformWin::default_db_path() {
    PWSTR local_app = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app)) && local_app) {
        dir = std::filesystem::path(local_app) / L"Lucent";
        CoTaskMemFree(local_app);
    } else {
        dir = std::filesystem::current_path() / L"lucent_data";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return to_utf8((dir / L"lucent.db").wstring());
}

bool PlatformWin::launch_target(const std::string& target_utf8) {
    if (target_utf8.empty()) return false;
    std::wstring target = to_wide(target_utf8);
    while (!target.empty() && (target.front() == L' ' || target.front() == L'\t')) target.erase(target.begin());
    while (!target.empty() && (target.back() == L' ' || target.back() == L'\t')) target.pop_back();
    if (target.empty()) return false;

    std::wstring file = target;
    std::wstring params;
    if (target.find(L"://") == std::wstring::npos && target.front() != L'"') {
        const size_t exe_pos = target.find(L".exe ");
        if (exe_pos != std::wstring::npos) {
            file = target.substr(0, exe_pos + 4);
            params = target.substr(exe_pos + 5);
        }
    }

    HINSTANCE res = ShellExecuteW(
        nullptr,
        L"open",
        file.c_str(),
        params.empty() ? nullptr : params.c_str(),
        nullptr,
        SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

std::wstring PlatformWin::browse_file_dialog(HWND owner) {
    wchar_t file_buf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"All Files (*.*)\0*.*\0Applications (*.exe)\0*.exe\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        return std::wstring(file_buf);
    }
    return {};
}

std::wstring PlatformWin::browse_open_json_dialog(HWND owner) {
    wchar_t file_buf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"ActivityWatch / JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        return std::wstring(file_buf);
    }
    return {};
}

std::wstring PlatformWin::browse_save_activity_dialog(HWND owner, bool& out_is_csv) {
    wchar_t file_buf[MAX_PATH * 2] = L"lucent-activity.json";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"JSON File (*.json)\0*.json\0CSV Spreadsheet (*.csv)\0*.csv\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.lpstrDefExt = L"json";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        std::wstring path(file_buf);
        out_is_csv = (ofn.nFilterIndex == 2) ||
                     (path.size() >= 4 && _wcsicmp(path.c_str() + path.size() - 4, L".csv") == 0);
        return path;
    }
    out_is_csv = false;
    return {};
}

bool PlatformWin::copy_to_clipboard(HWND owner, const std::string& utf8) {
    const std::wstring w = to_wide(utf8);
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();
    const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) {
        CloseClipboard();
        return false;
    }
    if (void* ptr = GlobalLock(mem)) {
        std::memcpy(ptr, w.c_str(), bytes);
        GlobalUnlock(mem);
    }
    SetClipboardData(CF_UNICODETEXT, mem);
    CloseClipboard();
    return true;
}

std::wstring PlatformWin::paste_from_clipboard(HWND owner) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
    if (!OpenClipboard(owner)) return {};
    std::wstring out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* txt = static_cast<const wchar_t*>(GlobalLock(h))) {
            out = txt;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    // Strip newlines for single-line input fields
    std::wstring clean;
    for (wchar_t c : out) {
        if (c >= 32 && c != 127) clean.push_back(c);
    }
    return clean;
}

ForegroundInfo PlatformWin::active_foreground_info() {
    ForegroundInfo info{};
    HWND fg = GetForegroundWindow();
    if (!fg) return info;

    wchar_t title[256]{};
    const int tlen = GetWindowTextW(fg, title, 255);
    if (tlen > 0) {
        info.window_title = to_utf8(std::wstring(title, static_cast<size_t>(tlen)));
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    info.exe_name = exe_name_for_pid(pid);
    return info;
}

std::string PlatformWin::exe_name_for_pid(DWORD pid) {
    if (pid == 0) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    std::string out;
    wchar_t path_buf[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    if (QueryFullProcessImageNameW(proc, 0, path_buf, &sz)) {
        out = to_utf8(std::filesystem::path(path_buf).filename().wstring());
    }
    CloseHandle(proc);
    return out;
}

bool PlatformWin::is_exclusive_fullscreen() {
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        return state == QUNS_RUNNING_D3D_FULL_SCREEN;
    }
    return false;
}

void PlatformWin::breakthrough_exclusive_fullscreen() {
    AllowSetForegroundWindow(ASFW_ANY);
    HWND fg = GetForegroundWindow();
    if (fg && IsWindow(fg)) {
        ShowWindowAsync(fg, SW_MINIMIZE);
    }
}

RECT PlatformWin::active_monitor_rect(bool work_area) {
    HMONITOR mon = nullptr;
    HWND fg = GetForegroundWindow();
    if (fg && IsWindow(fg)) {
        mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    }
    if (!mon) {
        POINT pt{};
        GetCursorPos(&pt);
        mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        return work_area ? mi.rcWork : mi.rcMonitor;
    }
    RECT fallback{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    return fallback;
}

uint32_t PlatformWin::idle_seconds() {
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) return 0;
    const DWORD now = GetTickCount();
    const DWORD elapsed_ms = now - lii.dwTime;
    return static_cast<uint32_t>(elapsed_ms / 1000);
}

} // namespace lucent::win
