#pragma once

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>

// Brings Lucent back after it was closed. The work is done by a second lucent.exe without a window that only
// sleeps: one watches the running app, one waits for the time a quit was meant to last.
namespace lucent::win::reopen {

// Arguments of a Lucent that was brought back: it starts in the tray and never shows a running copy.
inline constexpr const wchar_t* kTrayFlag = L"--tray";

// Runs a helper when the command line asks for one (its exit code); nothing for a normal start.
std::optional<int> run_helper(const std::wstring& cmd);
// How often in a row Lucent was brought back less than a minute after it started.
int quick_restarts(const std::wstring& cmd);

// Reopens Lucent in the tray at `epoch_s`, unless it was opened before.
bool wait_until(int64_t epoch_s);
// Lucent is open: a helper still waiting is not needed any more.
void announce_opened();

// Reopens Lucent when its process ends in any way but a normal exit.
class Watcher {
public:
    Watcher() = default;
    ~Watcher() { stop(); }
    Watcher(const Watcher&) = delete;
    Watcher& operator=(const Watcher&) = delete;

    void start(int quick_restarts);
    void stop();

private:
    HANDLE stop_ = nullptr;
};

} // namespace lucent::win::reopen
