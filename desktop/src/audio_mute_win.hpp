#pragma once

#include <windows.h>

#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lucent::win {

// 100% native Windows Core Audio (IAudioSessionManager2 / ISimpleAudioVolume) per-app muter.
// Mutes all active audio sessions belonging to a blocked app (matching PID or executable name,
// so multi-process apps like Electron/Discord are muted reliably) and restores only sessions
// that Lucent itself muted.
class AppAudioMuter {
public:
    AppAudioMuter() = default;
    ~AppAudioMuter();

    AppAudioMuter(const AppAudioMuter&) = delete;
    AppAudioMuter& operator=(const AppAudioMuter&) = delete;

    // Mutes audio sessions matching `pid` or `exe_name` (case-insensitive). Returns count newly muted.
    int mute_app(DWORD pid, const std::string& exe_name);

    // Unmutes sessions previously muted by Lucent matching `exe_name` (case-insensitive).
    void unmute_app(const std::string& exe_name);

    // Restores all sessions muted by Lucent (called on Emergency Exit, Guard disable, or app shutdown).
    void unmute_all();

    bool is_muted_by_us(const std::string& exe_name) const;

    // Whether the app has made a sound in the last 20 s, muted or not.
    bool is_playing(const std::string& exe_name);

    // Told the muted apps whenever the list changes, so it can be stored; restore() takes them back after
    // a copy of Lucent that was killed.
    using ChangeCallback = std::function<void(const std::vector<std::string>&)>;
    void on_change(ChangeCallback fn);
    void restore(const std::vector<std::string>& exes);

private:
    void unmute(const std::unordered_set<std::string>& targets);
    void notify_changed();
    static std::string exe_name_for_pid(DWORD pid);

    mutable std::mutex mu_;
    std::unordered_set<std::string> muted_exes_;
    std::unordered_set<DWORD> muted_pids_;
    std::unordered_map<std::string, ULONGLONG> heard_ms_; // when is_playing() last heard an app
    std::unordered_map<std::string, ULONGLONG> retry_at_ms_; // apps that had nothing to unmute
    ChangeCallback changed_;
};

} // namespace lucent::win
