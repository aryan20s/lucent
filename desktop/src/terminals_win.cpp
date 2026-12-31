#include "terminals_win.hpp"
#include "platform_win.hpp"

#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <ctime>
#include <unordered_map>

namespace lucent::win {

namespace {

std::vector<terminals::Process> processes() {
    std::vector<terminals::Process> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
        out.push_back({pe.th32ProcessID, pe.th32ParentProcessID, PlatformWin::to_utf8(pe.szExeFile)});
    }
    CloseHandle(snap);
    return out;
}

// An editor or browser opened from a prompt runs beside the terminal, not in it. Asked once for each file.
bool is_console_program(const std::wstring& path) {
    static std::unordered_map<std::wstring, bool> known;
    if (const auto it = known.find(path); it != known.end()) return it->second;
    const DWORD_PTR type = SHGetFileInfoW(path.c_str(), 0, nullptr, 0, SHGFI_EXETYPE);
    const bool console = LOWORD(type) == IMAGE_NT_SIGNATURE && HIWORD(type) == 0; // a window's has the Windows version there
    known.emplace(path, console);
    return console;
}

terminals::Facts facts_of(uint32_t pid) {
    terminals::Facts f;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return f;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(proc, &created, &exited, &kernel, &user)) {
        const uint64_t t = (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        f.started_s = static_cast<int64_t>(t / 10000000ULL) - 11644473600LL;
    }
    std::wstring path(32768, L'\0');
    DWORD n = static_cast<DWORD>(path.size());
    if (QueryFullProcessImageNameW(proc, 0, path.data(), &n)) {
        path.resize(n);
        f.console = is_console_program(path);
    }
    CloseHandle(proc);
    return f;
}

} // namespace

std::string program_in_terminal(DWORD terminal_pid, const terminals::Lists& lists) {
    return terminals::program_in_front(terminals::sessions(processes(), terminal_pid, lists, facts_of), static_cast<int64_t>(std::time(nullptr)));
}

std::vector<OpenTerminal> open_terminals(const terminals::Lists& lists) {
    std::vector<DWORD> pids; // front to back
    EnumWindows([](HWND hwnd, LPARAM out) -> BOOL {
        if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) || GetWindowTextLengthW(hwnd) == 0) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        auto& list = *reinterpret_cast<std::vector<DWORD>*>(out);
        if (std::find(list.begin(), list.end(), pid) == list.end()) list.push_back(pid);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&pids));

    const std::vector<terminals::Process> all = processes();
    std::vector<OpenTerminal> out;
    for (const DWORD pid : pids) {
        const auto p = std::find_if(all.begin(), all.end(), [&](const terminals::Process& x) { return x.pid == pid; });
        if (p != all.end() && terminals::lists_name(lists.terminals, p->exe)) out.push_back({p->exe, terminals::sessions(all, pid, lists, facts_of)});
    }
    return out;
}

} // namespace lucent::win
