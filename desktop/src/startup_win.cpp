#include "startup_win.hpp"
#include "reopen_win.hpp"

#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace lucent::win::startup {

namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr const wchar_t* kTaskName = L"Lucent";

struct Bstr {
    BSTR s;
    explicit Bstr(const std::wstring& v) : s(SysAllocString(v.c_str())) {}
    ~Bstr() { SysFreeString(s); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    operator BSTR() const { return s; }
};

struct Com {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Com() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

std::wstring own_path() {
    std::vector<wchar_t> buf(32768);
    return std::wstring(buf.data(), GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size())));
}

std::wstring user_name() {
    const auto var = [](const wchar_t* name) {
        wchar_t v[512]{};
        return std::wstring(v, std::min<DWORD>(GetEnvironmentVariableW(name, v, 512), 511));
    };
    return var(L"USERDOMAIN") + L"\\" + var(L"USERNAME");
}

std::wstring escaped(const std::wstring& s) {
    std::wstring out;
    for (const wchar_t c : s) {
        if (c == L'&') out += L"&amp;";
        else if (c == L'<') out += L"&lt;";
        else if (c == L'>') out += L"&gt;";
        else out += c;
    }
    return out;
}

// Runs on battery too, for as long as it likes, and with the priority of any program
std::wstring task_xml() {
    const std::wstring user = escaped(user_name()), exe = own_path();
    return L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
           L"<RegistrationInfo><Description>Starts Lucent when you sign in. Turn it off in Lucent, Settings.</Description></RegistrationInfo>"
           L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + user + L"</UserId></LogonTrigger></Triggers>"
           L"<Principals><Principal id=\"Author\"><UserId>" + user + L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>"
           L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
           L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority></Settings>"
           L"<Actions Context=\"Author\"><Exec><Command>" + escaped(exe) + L"</Command><Arguments>" + reopen::kTrayFlag + L"</Arguments>"
           L"<WorkingDirectory>" + escaped(fs::path(exe).parent_path().wstring()) + L"</WorkingDirectory></Exec></Actions></Task>";
}

ComPtr<ITaskFolder> task_folder() {
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> folder;
    VARIANT none{};
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service)))) return nullptr;
    if (FAILED(service->Connect(none, none, none, none)) || FAILED(service->GetFolder(Bstr(L"\\"), &folder))) return nullptr;
    return folder;
}

// The task is there, on, and starts this very program
bool task_on(ITaskFolder* folder) {
    ComPtr<IRegisteredTask> task;
    VARIANT_BOOL on = VARIANT_FALSE;
    BSTR xml = nullptr;
    if (!folder || FAILED(folder->GetTask(Bstr(kTaskName), &task)) || FAILED(task->get_Enabled(&on)) || FAILED(task->get_Xml(&xml))) return false;
    const bool ours = std::wstring(xml, SysStringLen(xml)).find(L"<Command>" + escaped(own_path()) + L"</Command>") != std::wstring::npos;
    SysFreeString(xml);
    return on == VARIANT_TRUE && ours;
}

// Shortcuts to this program in the user's Startup folder
std::vector<fs::path> shortcuts() {
    std::vector<fs::path> out;
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &dir))) return out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (_wcsicmp(e.path().extension().c_str(), L".lnk") != 0) continue;
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        wchar_t target[MAX_PATH * 4]{};
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&file)) ||
            FAILED(file->Load(e.path().c_str(), STGM_READ)) || FAILED(link->GetPath(target, static_cast<int>(std::size(target)), nullptr, 0))) continue;
        std::error_code same;
        if (fs::equivalent(target, own_path(), same) && !same) out.push_back(e.path());
    }
    CoTaskMemFree(dir);
    return out;
}

} // namespace

bool enabled() {
    const Com com;
    return task_on(task_folder().Get()) || !shortcuts().empty();
}

bool set(bool on) {
    const Com com;
    const auto folder = task_folder();
    if (on) {
        if (!folder) return false;
        ComPtr<IRegisteredTask> made;
        VARIANT none{};
        return SUCCEEDED(folder->RegisterTask(Bstr(kTaskName), Bstr(task_xml()), TASK_CREATE_OR_UPDATE, none, none, TASK_LOGON_INTERACTIVE_TOKEN, none, &made));
    }
    if (task_on(folder.Get()) && FAILED(folder->DeleteTask(Bstr(kTaskName), 0))) return false;
    bool ok = true;
    for (const auto& s : shortcuts()) { // the user made it: into the Recycle Bin
        const std::wstring from = s.wstring() + L'\0';
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NO_UI;
        ok = SHFileOperationW(&op) == 0 && ok;
    }
    return ok;
}

} // namespace lucent::win::startup