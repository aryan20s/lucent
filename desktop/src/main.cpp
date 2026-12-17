#include "app_window.hpp"

#include <windows.h>

#include <string>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR pCmdLine, int nCmdShow) {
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

    lucent::win::AppWindow app(/*use_memory_db=*/!qa_dir.empty());
    if (!app.create(hInstance, qa_dir.empty() ? nCmdShow : SW_SHOWNORMAL)) {
        return 1;
    }

    if (!qa_dir.empty()) {
        return app.run_visual_qa(qa_dir) ? 0 : 2;
    }
    return app.run();
}
