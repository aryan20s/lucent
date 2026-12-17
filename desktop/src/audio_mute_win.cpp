#include "audio_mute_win.hpp"
#include "platform_win.hpp"

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace lucent::win {

using Microsoft::WRL::ComPtr;

namespace {

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    ScopedComInit() { hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); }
    ~ScopedComInit() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

} // namespace

AppAudioMuter::~AppAudioMuter() {
    unmute_all();
}

std::string AppAudioMuter::to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string AppAudioMuter::exe_name_for_pid(DWORD pid) {
    if (pid == 0) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t buf[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    std::string out;
    if (QueryFullProcessImageNameW(proc, 0, buf, &sz)) {
        std::filesystem::path p(buf);
        out = to_lower_ascii(PlatformWin::to_utf8(p.filename().wstring()));
    }
    CloseHandle(proc);
    return out;
}

int AppAudioMuter::mute_app(DWORD pid, const std::string& exe_name) {
    const std::string target_exe = to_lower_ascii(exe_name);
    if (pid == 0 && target_exe.empty()) return 0;

    ScopedComInit com;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return 0;
    }

    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
        return 0;
    }

    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))) || !mgr) {
        return 0;
    }

    ComPtr<IAudioSessionEnumerator> sessions;
    if (FAILED(mgr->GetSessionEnumerator(&sessions)) || !sessions) return 0;

    int count = 0;
    sessions->GetCount(&count);
    int newly_muted = 0;

    std::lock_guard<std::mutex> lock(mu_);
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctrl;
        if (FAILED(sessions->GetSession(i, &ctrl)) || !ctrl) continue;

        ComPtr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

        DWORD spid = 0;
        if (FAILED(ctrl2->GetProcessId(&spid)) || spid == 0) continue;

        bool match = (pid != 0 && spid == pid);
        std::string sp_exe;
        if (!match && !target_exe.empty()) {
            sp_exe = exe_name_for_pid(spid);
            match = (!sp_exe.empty() && sp_exe == target_exe);
        }
        if (!match) continue;

        ComPtr<ISimpleAudioVolume> vol;
        if (FAILED(ctrl.As(&vol)) || !vol) continue;

        BOOL already_muted = FALSE;
        if (SUCCEEDED(vol->GetMute(&already_muted)) && !already_muted) {
            if (SUCCEEDED(vol->SetMute(TRUE, nullptr))) {
                muted_pids_.insert(spid);
                if (!target_exe.empty()) muted_exes_.insert(target_exe);
                ++newly_muted;
            }
        }
    }
    return newly_muted;
}

void AppAudioMuter::unmute_app(const std::string& exe_name) {
    const std::string target_exe = to_lower_ascii(exe_name);
    if (target_exe.empty()) return;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (muted_exes_.find(target_exe) == muted_exes_.end()) return;
    }

    ScopedComInit com;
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

    std::lock_guard<std::mutex> lock(mu_);
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctrl;
        if (FAILED(sessions->GetSession(i, &ctrl)) || !ctrl) continue;
        ComPtr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

        DWORD spid = 0;
        if (FAILED(ctrl2->GetProcessId(&spid)) || spid == 0) continue;

        const std::string sp_exe = exe_name_for_pid(spid);
        if (sp_exe == target_exe || muted_pids_.count(spid) > 0) {
            ComPtr<ISimpleAudioVolume> vol;
            if (SUCCEEDED(ctrl.As(&vol)) && vol) {
                vol->SetMute(FALSE, nullptr);
            }
            muted_pids_.erase(spid);
        }
    }
    muted_exes_.erase(target_exe);
}

void AppAudioMuter::unmute_all() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (muted_pids_.empty() && muted_exes_.empty()) return;
    }

    ScopedComInit com;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        ComPtr<IMMDevice> device;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && device) {
            ComPtr<IAudioSessionManager2> mgr;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))) && mgr) {
                ComPtr<IAudioSessionEnumerator> sessions;
                if (SUCCEEDED(mgr->GetSessionEnumerator(&sessions)) && sessions) {
                    int count = 0;
                    sessions->GetCount(&count);
                    std::lock_guard<std::mutex> lock(mu_);
                    for (int i = 0; i < count; ++i) {
                        ComPtr<IAudioSessionControl> ctrl;
                        if (FAILED(sessions->GetSession(i, &ctrl)) || !ctrl) continue;
                        ComPtr<IAudioSessionControl2> ctrl2;
                        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;
                        DWORD spid = 0;
                        if (FAILED(ctrl2->GetProcessId(&spid)) || spid == 0) continue;
                        const bool hit = (muted_pids_.count(spid) > 0) ||
                                         (!muted_exes_.empty() && muted_exes_.count(exe_name_for_pid(spid)) > 0);
                        if (hit) {
                            ComPtr<ISimpleAudioVolume> vol;
                            if (SUCCEEDED(ctrl.As(&vol)) && vol) {
                                vol->SetMute(FALSE, nullptr);
                            }
                        }
                    }
                    muted_pids_.clear();
                    muted_exes_.clear();
                    return;
                }
            }
        }
    }

    std::lock_guard<std::mutex> lock(mu_);
    muted_pids_.clear();
    muted_exes_.clear();
}

bool AppAudioMuter::is_muted_by_us(const std::string& exe_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    return muted_exes_.count(to_lower_ascii(exe_name)) > 0;
}

} // namespace lucent::win
