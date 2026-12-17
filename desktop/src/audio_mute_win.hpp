#pragma once

#include <windows.h>

#include <mutex>
#include <string>
#include <unordered_set>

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

private:
    static std::string to_lower_ascii(std::string s);
    static std::string exe_name_for_pid(DWORD pid);

    mutable std::mutex mu_;
    std::unordered_set<std::string> muted_exes_;
    std::unordered_set<DWORD> muted_pids_;
};

} // namespace lucent::win
