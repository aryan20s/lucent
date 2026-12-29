#include "reopen_win.hpp"

#include <filesystem>
#include <sstream>
#include <vector>

namespace lucent::win::reopen {

namespace {

constexpr const wchar_t* kOpenedEvent = L"Local\\Lucent.Opened";
constexpr int kMaxQuickRestarts = 3;        // then something is broken: stay closed
constexpr uint64_t kQuickMs = 60 * 1000;

std::wstring own_path() {
    std::vector<wchar_t> buf(32768);
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    return std::wstring(buf.data(), n);
}

bool launch(const std::wstring& args) {
    const std::wstring exe = own_path();
    if (exe.empty()) return false;
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    const std::wstring dir = std::filesystem::path(exe).parent_path().wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_FORCEOFFFEEDBACK;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Through a process that ends at once: ending Lucent with everything it started leaves the helper alone.
bool launch_helper(const std::wstring& args) {
    return launch(L"--spawn --helper " + args);
}

int watch(DWORD pid, const std::wstring& stop_name, int quick) {
    HANDLE app = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, stop_name.c_str());
    if (!app || !stop) return 0; // closed again already
    const uint64_t from = GetTickCount64();
    const HANDLE either[] = {stop, app};
    if (WaitForMultipleObjects(2, either, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return 0;
    DWORD code = 0;
    if (!GetExitCodeProcess(app, &code) || code == 0) return 0; // quit
    quick = GetTickCount64() - from < kQuickMs ? quick + 1 : 0;
    CloseHandle(app);
    CloseHandle(stop);
    if (quick > kMaxQuickRestarts) return 0;
    Sleep(500);
    if (GetSystemMetrics(SM_SHUTTINGDOWN)) return 0;
    return launch(std::wstring(kTrayFlag) + L" --quick " + std::to_wstring(quick)) ? 0 : 1;
}

int wait(int64_t epoch_s) {
    HANDLE opened = CreateEventW(nullptr, /*manual=*/TRUE, FALSE, kOpenedEvent);
    HANDLE timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
    if (!opened || !timer) return 1;
    LARGE_INTEGER due{}; // a point in time, so sleep and clock changes do not move it
    due.QuadPart = (epoch_s + 11644473600LL) * 10000000LL;
    if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) return 1;
    const HANDLE either[] = {opened, timer};
    if (WaitForMultipleObjects(2, either, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return 0;
    CloseHandle(opened);
    return launch(kTrayFlag) ? 0 : 1;
}

} // namespace

std::optional<int> run_helper(const std::wstring& cmd) {
    std::wistringstream in(cmd);
    std::wstring word;
    in >> word;
    if (word == L"--spawn") {
        std::wstring rest;
        std::getline(in >> std::ws, rest);
        return launch(rest) ? 0 : 1;
    }
    if (word != L"--helper") return std::nullopt;
    in >> word;
    if (word == L"watch") {
        DWORD pid = 0;
        std::wstring stop_name;
        int quick = 0;
        return in >> pid >> stop_name >> quick ? watch(pid, stop_name, quick) : 1;
    }
    int64_t at = 0;
    return word == L"wait" && in >> at ? wait(at) : 1;
}

int quick_restarts(const std::wstring& cmd) {
    const std::wstring flag = L"--quick ";
    const size_t pos = cmd.find(flag);
    int n = 0;
    if (pos != std::wstring::npos) std::wistringstream(cmd.substr(pos + flag.size())) >> n;
    return n;
}

bool wait_until(int64_t epoch_s) {
    return launch_helper(L"wait " + std::to_wstring(epoch_s));
}

bool start_again(bool to_tray) {
    return launch(to_tray ? kTrayFlag : L"--again");
}

namespace {

// When the file at this program's path was written, or 0. A file still being written cannot be opened.
uint64_t version_on_disk() {
    const HANDLE f = CreateFileW(own_path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 0;
    FILETIME w{};
    LARGE_INTEGER size{};
    const bool ok = GetFileTime(f, nullptr, nullptr, &w) && GetFileSizeEx(f, &size) && size.QuadPart > 0;
    CloseHandle(f);
    return ok ? (static_cast<uint64_t>(w.dwHighDateTime) << 32) | w.dwLowDateTime : 0;
}

} // namespace

NewVersion::NewVersion() : at_start_(version_on_disk()), seen_(at_start_) {}

bool NewVersion::check() {
    if (ready_ || at_start_ == 0) return false;
    const uint64_t now = version_on_disk();
    if (now == 0 || now == at_start_) { quiet_ = 0; return false; }
    if (now != seen_) { seen_ = now; quiet_ = 0; return false; }
    if (++quiet_ < 5) return false;
    ready_ = true;
    return true;
}

void announce_opened() {
    if (HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, kOpenedEvent)) {
        SetEvent(e);
        CloseHandle(e);
    }
}

void Watcher::start(int quick) {
    if (stop_) return;
    const std::wstring name = L"Local\\Lucent.StopWatching." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    stop_ = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    if (stop_ && !launch_helper(L"watch " + std::to_wstring(GetCurrentProcessId()) + L" " + name + L" " + std::to_wstring(quick))) stop();
}

void Watcher::stop() {
    if (!stop_) return;
    SetEvent(stop_);
    CloseHandle(stop_);
    stop_ = nullptr;
}

} // namespace lucent::win::reopen
