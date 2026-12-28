#include "app_window.hpp"
#include "reopen_win.hpp"

#include <windows.h>

#include <optional>
#include <string>

namespace {

// Held for the life of the process, so two copies never write to the same database.
class SingleInstance {
public:
    // `quiet`: brought back on its own, so a copy that already runs is left as it is.
    explicit SingleInstance(bool quiet) : mutex_(CreateMutexW(nullptr, FALSE, L"Local\\Lucent.SingleInstance")) {
        // Access denied means a copy with higher rights owns it; any other failure must not block startup.
        if (!mutex_) {
            primary_ = GetLastError() != ERROR_ACCESS_DENIED;
            if (!primary_ && !quiet) lucent::win::AppWindow::activate_running_instance();
            return;
        }
        // The other copy may still be starting (no window yet) or shutting down (mutex about to be freed).
        constexpr int kAttempts = 50;
        for (int i = 0; i < kAttempts; ++i) {
            const DWORD r = WaitForSingleObject(mutex_, i == 0 ? 0 : 100);
            if (r != WAIT_TIMEOUT) {
                owned_ = r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
                primary_ = true;
                return;
            }
            if (!quiet && lucent::win::AppWindow::activate_running_instance()) return;
        }
    }
    ~SingleInstance() {
        if (owned_) ReleaseMutex(mutex_);
        if (mutex_) CloseHandle(mutex_);
    }
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool primary() const noexcept { return primary_; }

private:
    HANDLE mutex_ = nullptr;
    bool owned_ = false;
    bool primary_ = false;
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR pCmdLine, int nCmdShow) {
    if (const auto code = lucent::win::reopen::run_helper(pCmdLine ? pCmdLine : L"")) return *code;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring cmd = pCmdLine ? std::wstring(pCmdLine) : std::wstring();

    const std::wstring bench_flag = L"--bench ";
    const size_t bpos = cmd.find(bench_flag);
    if (bpos != std::wstring::npos) {
        std::wstring out_file = cmd.substr(bpos + bench_flag.size());
        while (!out_file.empty() && (out_file.front() == L' ' || out_file.front() == L'"')) out_file.erase(out_file.begin());
        while (!out_file.empty() && (out_file.back() == L' ' || out_file.back() == L'"')) out_file.pop_back();
        lucent::win::AppWindow app(/*use_memory_db=*/true);
        if (!app.create(hInstance, SW_SHOWNORMAL)) return 1;
        return app.run_gpu_benchmark(out_file) ? 0 : 2;
    }

    std::wstring qa_dir;
    const std::wstring flag = L"--qa-shots ";
    const size_t pos = cmd.find(flag);
    if (pos != std::wstring::npos) {
        qa_dir = cmd.substr(pos + flag.size());
        while (!qa_dir.empty() && (qa_dir.front() == L' ' || qa_dir.front() == L'"')) qa_dir.erase(qa_dir.begin());
        while (!qa_dir.empty() && (qa_dir.back() == L' ' || qa_dir.back() == L'"')) qa_dir.pop_back();
    }

    // Declared before the app, so the mutex is released only after the database is closed.
    std::optional<SingleInstance> instance;
    const bool to_tray = cmd.find(lucent::win::reopen::kTrayFlag) != std::wstring::npos;
    if (qa_dir.empty() && !instance.emplace(to_tray).primary()) return 0;
    if (qa_dir.empty()) lucent::win::reopen::announce_opened();

    lucent::win::AppWindow app(/*use_memory_db=*/!qa_dir.empty());
    while (!app.database_open()) { // running on would lose everything the user does
        if (MessageBoxW(nullptr, app.database_problem().c_str(), L"Lucent", MB_RETRYCANCEL | MB_ICONERROR | MB_SETFOREGROUND) != IDRETRY) return 1;
        app.retry_database();
    }
    if (!app.create(hInstance, qa_dir.empty() ? (to_tray ? SW_HIDE : nCmdShow) : SW_SHOWNORMAL)) {
        return 1;
    }

    if (!qa_dir.empty()) {
        return app.run_visual_qa(qa_dir) ? 0 : 2;
    }
    app.keep_open(lucent::win::reopen::quick_restarts(cmd));
    return app.run();
}
