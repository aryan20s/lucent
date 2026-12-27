#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace lucent::win {

struct ForegroundInfo {
    std::string exe_name;
    std::string window_title;
};

// Windows Phase 1 native platform helpers (zero DLL injection, zero kernel drivers).
struct PlatformWin {
    // Returns %LOCALAPPDATA%\Lucent\lucent.db (creating parent folder if needed).
    static std::string default_db_path();

    // UTF-8 <-> UTF-16 helpers
    static std::wstring to_wide(const std::string& utf8);
    static std::string to_utf8(const std::wstring& wide);

    // 1-Click Auto-Launch: opens URLs, steam:// URIs, files, folders, or executables via ShellExecuteW.
    static bool launch_target(const std::string& target_utf8);

    // Native Windows file pickers
    static std::wstring browse_file_dialog(HWND owner);

    // Native Windows clipboard helpers
    static bool copy_to_clipboard(HWND owner, const std::string& utf8);
    static std::wstring paste_from_clipboard(HWND owner);

    // Image file name (e.g. "chrome.exe", original case) of a process, or "" if inaccessible.
    static std::string exe_name_for_pid(DWORD pid);

    // Real live foreground window title + process executable name
    static ForegroundInfo active_foreground_info();
    static ForegroundInfo window_info(HWND hwnd);
    // Brings our window to the front although another program has the focus. Windows refuses that to a
    // program the user is not in, so only call it for something the user just clicked elsewhere.
    static void bring_forward(HWND hwnd);

    // Detects true legacy Exclusive Fullscreen (DX9/DX11/OpenGL) via SHQueryUserNotificationState.
    static bool is_exclusive_fullscreen();

    // Cleanly minimizes an Exclusive Fullscreen foreground window so our topmost reminder is visible.
    static void breakthrough_exclusive_fullscreen();

    // Returns the work/monitor rect of the monitor where the foreground window (or cursor) currently lives.
    static RECT active_monitor_rect(bool work_area = false);

    // Returns seconds since last mouse/keyboard input via GetLastInputInfo.
    static uint32_t idle_seconds();
};

} // namespace lucent::win
