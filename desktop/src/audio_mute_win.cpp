#include "audio_mute_win.hpp"
#include "platform_win.hpp"
#include "lucent/text_util.hpp"

#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <utility>

namespace lucent::win {

using Microsoft::WRL::ComPtr;
using lucent::text::to_lower_ascii;

namespace {

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    ScopedComInit() { hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); }
    ~ScopedComInit() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

// Every audio session on the default output, with the process it belongs to.
void for_each_session(const std::function<void(DWORD, ISimpleAudioVolume*)>& fn) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) return;
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) return;
    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))) || !mgr) return;
    ComPtr<IAudioSessionEnumerator> sessions;
    if (FAILED(mgr->GetSessionEnumerator(&sessions)) || !sessions) return;
    int count = 0;
    sessions->GetCount(&count);
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctrl;
        if (FAILED(sessions->GetSession(i, &ctrl)) || !ctrl) continue;
        ComPtr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;
        DWORD pid = 0;
        if (FAILED(ctrl2->GetProcessId(&pid)) || pid == 0) continue;
        ComPtr<ISimpleAudioVolume> vol;
        if (SUCCEEDED(ctrl.As(&vol)) && vol) fn(pid, vol.Get());
    }
}

} // namespace

AppAudioMuter::~AppAudioMuter() {
    unmute_all();
}

std::string AppAudioMuter::exe_name_for_pid(DWORD pid) {
    return to_lower_ascii(PlatformWin::exe_name_for_pid(pid));
}

void AppAudioMuter::on_change(ChangeCallback fn) {
    changed_ = std::move(fn);
}

void AppAudioMuter::restore(const std::vector<std::string>& exes) {
    std::lock_guard<std::mutex> lock(mu_);
    muted_exes_.insert(exes.begin(), exes.end());
}

void AppAudioMuter::notify_changed() {
    if (!changed_) return;
    std::vector<std::string> exes;
    {
        std::lock_guard<std::mutex> lock(mu_);
        exes.assign(muted_exes_.begin(), muted_exes_.end());
    }
    changed_(exes);
}

int AppAudioMuter::mute_app(DWORD pid, const std::string& exe_name) {
    const std::string target_exe = to_lower_ascii(exe_name);
    if (pid == 0 && target_exe.empty()) return 0;

    ScopedComInit com;
    int newly_muted = 0;
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for_each_session([&](DWORD spid, ISimpleAudioVolume* vol) {
            if (!(pid != 0 && spid == pid) && (target_exe.empty() || exe_name_for_pid(spid) != target_exe)) return;
            BOOL already_muted = FALSE;
            if (FAILED(vol->GetMute(&already_muted)) || already_muted || FAILED(vol->SetMute(TRUE, nullptr))) return;
            muted_pids_.insert(spid);
            if (!target_exe.empty()) added = muted_exes_.insert(target_exe).second || added;
            ++newly_muted;
        });
    }
    if (added) notify_changed();
    return newly_muted;
}

void AppAudioMuter::unmute_app(const std::string& exe_name) {
    const std::string target_exe = to_lower_ascii(exe_name);
    const ULONGLONG now_ms = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (muted_exes_.count(target_exe) == 0) return;
        if (const auto it = retry_at_ms_.find(target_exe); it != retry_at_ms_.end() && now_ms < it->second) return;
    }
    unmute({target_exe});
}

void AppAudioMuter::unmute_all() {
    std::unordered_set<std::string> targets;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (muted_pids_.empty() && muted_exes_.empty()) return;
        targets = muted_exes_;
    }
    unmute(targets);
    std::lock_guard<std::mutex> lock(mu_);
    muted_pids_.clear();
}

// Windows keeps an app muted after it closes, and it has no audio session until it plays again. So an app
// with nothing to unmute now stays on the list, and is tried again when it is next in front.
void AppAudioMuter::unmute(const std::unordered_set<std::string>& targets) {
    constexpr ULONGLONG kRetryMs = 5000;
    ScopedComInit com;
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        std::unordered_set<std::string> done;
        for_each_session([&](DWORD spid, ISimpleAudioVolume* vol) {
            const std::string exe = exe_name_for_pid(spid);
            const bool named = targets.count(exe) > 0;
            if (!named && muted_pids_.count(spid) == 0) return;
            if (FAILED(vol->SetMute(FALSE, nullptr))) return;
            muted_pids_.erase(spid);
            if (named) done.insert(exe);
        });
        for (const auto& exe : targets) {
            if (done.count(exe) > 0) {
                retry_at_ms_.erase(exe);
                removed = muted_exes_.erase(exe) > 0 || removed;
            } else {
                retry_at_ms_[exe] = GetTickCount64() + kRetryMs;
            }
        }
    }
    if (removed) notify_changed();
}

bool AppAudioMuter::is_playing(const std::string& exe_name) {
    constexpr ULONGLONG kQuietMs = 20000; // a pause in a film
    const std::string target = to_lower_ascii(exe_name);
    if (target.empty()) return false;
    ScopedComInit com;
    bool heard = false;
    for_each_session([&](DWORD spid, ISimpleAudioVolume* vol) {
        if (heard || exe_name_for_pid(spid) != target) return;
        ComPtr<IAudioSessionControl> ctrl;
        AudioSessionState state = AudioSessionStateInactive;
        if (FAILED(vol->QueryInterface(IID_PPV_ARGS(&ctrl))) || FAILED(ctrl->GetState(&state)) || state != AudioSessionStateActive) return;
        BOOL muted = FALSE;
        float peak = 0.0f;
        ComPtr<IAudioMeterInformation> meter;
        if (SUCCEEDED(ctrl.As(&meter))) meter->GetPeakValue(&peak);
        heard = peak > 0.0001f || (SUCCEEDED(vol->GetMute(&muted)) && muted); // a muted app cannot be heard, but it runs
    });
    const ULONGLONG now_ms = GetTickCount64();
    std::lock_guard<std::mutex> lock(mu_);
    if (heard) heard_ms_[target] = now_ms;
    const auto it = heard_ms_.find(target);
    return it != heard_ms_.end() && now_ms - it->second <= kQuietMs;
}

bool AppAudioMuter::is_muted_by_us(const std::string& exe_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    return muted_exes_.count(to_lower_ascii(exe_name)) > 0;
}

} // namespace lucent::win
