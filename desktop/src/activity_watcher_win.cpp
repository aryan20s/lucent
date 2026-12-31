#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <tlhelp32.h>

#include "activity_watcher_win.hpp"
#include "lucent/activity.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/loopback_http.hpp"
#include "lucent/text_util.hpp"
#include "platform_win.hpp"
#include "terminals_win.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <unordered_map>

namespace lucent::win {

std::atomic<ActivityWatcherWin*> ActivityWatcherWin::s_instance_{nullptr};

namespace {

std::string json_extract_str(const std::string& body, const std::string& key) {
    return text::json_string(body, key).value_or(std::string());
}

bool json_extract_bool(const std::string& body, const std::string& key, bool fallback) {
    return text::json_bool(body, key).value_or(fallback);
}

// The card fields both the block shield and the check-in send, so content.js draws one layout
void append_prompt_json(std::string& out, const GuardPrompt& p) {
    out += ",\"title\":\"";
    out += GeminiClient::json_escape(p.title);
    out += "\",\"meta\":\"";
    out += GeminiClient::json_escape(p.meta);
    out += "\",\"message\":\"";
    out += GeminiClient::json_escape(p.message);
    out += "\",\"meterUsedSec\":";
    out += std::to_string(p.meter_used_sec);
    out += ",\"meterLimitSec\":";
    out += std::to_string(p.meter_limit_sec);
    out += ",\"meterStepSec\":";
    out += std::to_string(p.meter_step_sec);
}

// The process at the other end of an accepted loopback connection, or 0.
DWORD client_process(SOCKET cli) {
    sockaddr_in peer{};
    int len = sizeof(peer);
    if (getpeername(cli, reinterpret_cast<sockaddr*>(&peer), &len) != 0) return 0;
    ULONG size = 0;
    GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
    for (int attempt = 0; attempt < 3 && size > 0; ++attempt) { // the table may grow between the two calls
        std::vector<DWORD> buf(size / sizeof(DWORD) + 256);
        size = static_cast<ULONG>(buf.size() * sizeof(DWORD));
        const DWORD rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
        if (rc == ERROR_INSUFFICIENT_BUFFER) continue;
        if (rc != NO_ERROR) return 0;
        const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i) {
            const auto& row = table->table[i];
            if (static_cast<u_short>(row.dwLocalPort) == peer.sin_port && row.dwLocalAddr == peer.sin_addr.s_addr &&
                static_cast<u_short>(row.dwRemotePort) == htons(ActivityWatcherWin::kDefaultPort)) {
                return row.dwOwningPid;
            }
        }
        return 0;
    }
    return 0;
}

} // namespace

uint64_t ActivityWatcherWin::process_created(DWORD pid) {
    HANDLE proc = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!proc) return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool ok = GetProcessTimes(proc, &created, &exited, &kernel, &user) != FALSE;
    CloseHandle(proc);
    return ok ? (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime : 0;
}

// Browsers run many processes: the one that owns a socket is not always the one that owns the window.
// Both lead up to the same first process of that executable.
ActivityWatcherWin::ProcessKey ActivityWatcherWin::browser_root(DWORD pid) {
    ProcessKey key{pid, process_created(pid)};
    if (key.created == 0) return {};
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return key;
    struct Entry {
        DWORD parent = 0;
        std::wstring exe;
    };
    std::unordered_map<DWORD, Entry> all;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
        all[pe.th32ProcessID] = Entry{pe.th32ParentProcessID, pe.szExeFile};
    }
    CloseHandle(snap);
    const auto self = all.find(pid);
    if (self == all.end()) return key;
    const std::wstring exe = self->second.exe;
    for (int depth = 0; depth < 16; ++depth) {
        const auto parent = all.find(all[key.pid].parent);
        if (parent == all.end() || _wcsicmp(parent->second.exe.c_str(), exe.c_str()) != 0) break;
        const uint64_t created = process_created(parent->first);
        if (created == 0 || created > key.created) break; // the parent is gone and its id was used again
        key = ProcessKey{parent->first, created};
    }
    return key;
}

void ActivityWatcherWin::remember_extension_browser(DWORD pid) {
    const ProcessKey self{pid, process_created(pid)};
    if (self.created == 0 || self == sender_) return;
    const ProcessKey root = browser_root(pid);
    if (root.pid == 0) return;
    sender_ = self;
    sender_root_ = root;
    std::lock_guard<std::mutex> lock(browser_mu_);
    std::erase(ext_browsers_, root);
    std::erase_if(ext_browsers_, [](const ProcessKey& k) { return process_created(k.pid) != k.created; }); // closed
    ext_browsers_.push_back(root);
}

void ActivityWatcherWin::remember_private_access(bool allowed) {
    std::lock_guard<std::mutex> lock(browser_mu_);
    std::erase(private_browsers_, sender_root_);
    if (allowed && sender_root_.pid != 0) private_browsers_.push_back(sender_root_);
}

bool ActivityWatcherWin::is_extension_browser(DWORD window_pid, bool private_window) const {
    const ProcessKey self{window_pid, process_created(window_pid)};
    if (self.created == 0) return false;
    if (!(self == window_process_)) {
        window_process_ = self;
        window_root_ = browser_root(window_pid);
    }
    std::lock_guard<std::mutex> lock(browser_mu_);
    const auto& known = private_window ? private_browsers_ : ext_browsers_;
    return std::find(known.begin(), known.end(), window_root_) != known.end();
}

ActivityWatcherWin::~ActivityWatcherWin() {
    stop();
}

bool ActivityWatcherWin::start(HWND notify_hwnd, UINT notify_msg, UINT action_msg, bool start_browser_listener) {
    if (running_.load()) return true;

    notify_hwnd_ = notify_hwnd;
    notify_msg_ = notify_msg;
    action_msg_ = action_msg;
    s_instance_.store(this);

    hook_fg_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        nullptr, &ActivityWatcherWin::win_event_proc,
        0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    hook_name_ = SetWinEventHook(
        EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE,
        nullptr, &ActivityWatcherWin::win_event_proc,
        0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    running_.store(true);

    if (start_browser_listener) {
        stop_listener_.store(false);
        listener_thread_ = std::thread(&ActivityWatcherWin::listener_thread_main, this);
    }
    return true;
}

void ActivityWatcherWin::stop() {
    running_.store(false);
    stop_listener_.store(true);

    if (hook_fg_) {
        UnhookWinEvent(hook_fg_);
        hook_fg_ = nullptr;
    }
    if (hook_name_) {
        UnhookWinEvent(hook_name_);
        hook_name_ = nullptr;
    }

    if (listener_thread_.joinable()) {
        listener_thread_.join();
    }
    listener_active_.store(false);
    {
        // Nobody answers the extension now, so its browser is covered like any other window
        std::lock_guard<std::mutex> lock(browser_mu_);
        ext_browsers_.clear();
        private_browsers_.clear();
        browser_seen_epoch_s_ = 0;
    }
    sender_ = ProcessKey{};
    sender_root_ = ProcessKey{};

    ActivityWatcherWin* expected = this;
    s_instance_.compare_exchange_strong(expected, nullptr);
}

void CALLBACK ActivityWatcherWin::win_event_proc(HWINEVENTHOOK /*hook*/, DWORD event, HWND hwnd,
                                                 LONG idObject, LONG idChild,
                                                 DWORD /*dwEventThread*/, DWORD /*dwmsEventTime*/) {
    ActivityWatcherWin* self = s_instance_.load();
    if (!self || !self->notify_hwnd_ || !self->running_.load()) return;

    if (event == EVENT_SYSTEM_FOREGROUND) {
        PostMessageW(self->notify_hwnd_, self->notify_msg_, 0, 0);
    } else if (event == EVENT_OBJECT_NAMECHANGE && idObject == OBJID_WINDOW && idChild == CHILDID_SELF) {
        if (hwnd && hwnd == GetForegroundWindow()) {
            PostMessageW(self->notify_hwnd_, self->notify_msg_, 1, 0);
        }
    }
}

void ActivityWatcherWin::update_guard_policy(BrowserGuardPolicy policy) {
    std::lock_guard<std::mutex> lock(policy_mu_);
    policy_ = std::move(policy);
}

std::vector<BrowserActionRequest> ActivityWatcherWin::drain_browser_actions() {
    std::lock_guard<std::mutex> lock(action_mu_);
    std::vector<BrowserActionRequest> out(pending_actions_.begin(), pending_actions_.end());
    pending_actions_.clear();
    return out;
}

void ActivityWatcherWin::ingest_browser_heartbeat(const std::string& url,
                                                  const std::string& title,
                                                  int64_t now_epoch_s,
                                                  int audible) {
    {
        std::lock_guard<std::mutex> lock(browser_mu_);
        browser_seen_epoch_s_ = now_epoch_s;
        browser_url_ = url;
        browser_domain_ = ActivityTracker::extract_domain_from_url(url);
        browser_title_ = title;
        browser_audible_ = audible;
    }
    if (notify_hwnd_ && running_.load()) {
        PostMessageW(notify_hwnd_, notify_msg_, 2, 0);
    }
}

bool ActivityWatcherWin::browser_extension_seen_recently(int64_t now_epoch_s) const {
    std::lock_guard<std::mutex> lock(browser_mu_);
    return browser_seen_epoch_s_ > 0 && (now_epoch_s - browser_seen_epoch_s_) <= kReportFreshSec;
}

LiveWindowSnapshot ActivityWatcherWin::capture_snapshot(int64_t now_epoch_s, int afk_threshold_sec,
                                                        HWND window) const {
    LiveWindowSnapshot snap{};
    const uint32_t idle = PlatformWin::idle_seconds();
    snap.is_afk = (idle >= static_cast<uint32_t>(std::max(30, afk_threshold_sec)));
    snap.fg_hwnd = window ? window : GetForegroundWindow();

    if (snap.is_afk) {
        snap.app_exe = "AFK";
        snap.window_title = "Away from keyboard";
        return snap;
    }

    const ForegroundInfo fg = PlatformWin::window_info(snap.fg_hwnd);
    snap.app_exe = fg.exe_name;
    snap.window_title = fg.window_title;
    if (terminals::lists_name(terminals_.terminals, snap.app_exe)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(snap.fg_hwnd, &pid);
        const ProcessKey key{pid, process_created(pid)};
        const uint64_t ms = GetTickCount64();
        if (!(key == in_terminal_.terminal) || ms - in_terminal_.looked_ms >= 2000) in_terminal_ = {key, ms, program_in_terminal(pid, terminals_)};
        snap.program = in_terminal_.program;
    }
    if (ActivityTracker::is_browser_exe(snap.app_exe)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(snap.fg_hwnd, &pid);
        snap.ext_browser = is_extension_browser(pid, ActivityTracker::is_private_browser_title(snap.window_title));
    }

    if (ActivityTracker::is_browser_exe(snap.app_exe)) {
        std::lock_guard<std::mutex> lock(browser_mu_);
        if (browser_seen_epoch_s_ > 0 && (now_epoch_s - browser_seen_epoch_s_) <= kReportFreshSec && !browser_domain_.empty()) {
            // The extension only reports http(s) tabs, so its last URL goes stale on internal pages
            // (add-ons, new tab) or tabs it can't see. Pair URL and title only when the focused
            // window is showing that same tab; otherwise judge the window by its own title.
            if (ActivityTracker::same_page_title(snap.window_title, browser_title_)) {
                snap.domain = browser_domain_;
                snap.url = browser_url_;
                snap.tab_audible = browser_audible_;
                // Use the tab's own title so the desktop and extension compute the same cache key
                if (!browser_title_.empty()) snap.window_title = browser_title_;
            }
        }
    }

    return snap;
}

std::string ActivityWatcherWin::evaluate_browser_tab_json(const std::string& url,
                                                          const std::string& title,
                                                          GuardDecision& dec,
                                                          std::string& label) const {
    if (url.empty()) {
        return "{\"ok\":true,\"blocked\":false}";
    }

    std::lock_guard<std::mutex> lock(policy_mu_);
    if (!policy_.enforcement_enabled) {
        return "{\"ok\":true,\"blocked\":false}";
    }

    GuardTarget tgt{};
    tgt.app_exe = "browser";
    tgt.url = url;
    tgt.domain = ActivityTracker::extract_domain_from_url(url);
    tgt.window_title = title;

    static const DecisionCache kNoVerdicts;
    dec = GuardEngine::evaluate(
        tgt, policy_.session, policy_.category_rules, policy_.used_sec_by_service,
        policy_.cache ? *policy_.cache : kNoVerdicts, policy_.utility_unlocked, &policy_.offline_blocked);

    if (dec.verdict != GuardVerdict::Block) {
        // A usage check-in for this tab's service: shown in the tab, which keeps playing
        if (GuardEngine::allowed_within_limit(dec) && policy_.checkin_mark > 0 &&
            dec.matched_service_id == policy_.checkin_service_id) {
            const auto svc = std::find_if(policy_.category_rules.begin(), policy_.category_rules.end(),
                                          [&](const CategoryRule& g) { return g.id == dec.matched_service_id; });
            if (svc != policy_.category_rules.end()) {
                std::string out = "{\"ok\":true,\"blocked\":false,\"checkin\":true";
                append_prompt_json(out, GuardEngine::checkin_prompt(*svc, dec.quota_used_sec));
                out += ",\"serviceId\":\"";
                out += GeminiClient::json_escape(svc->id);
                out += "\",\"mark\":";
                out += std::to_string(policy_.checkin_mark);
                out += "}";
                return out;
            }
        }
        return "{\"ok\":true,\"blocked\":false}";
    }

    int checkin_every = 0;
    for (const auto& g : policy_.category_rules) {
        if (g.id == dec.matched_service_id) checkin_every = g.checkin_every_sec;
    }
    const std::string target_lbl = !dec.matched_service_name.empty()
        ? dec.matched_service_name
        : (!tgt.domain.empty() ? tgt.domain : "Blocked Site");
    label = target_lbl;
    const std::string ctx = GuardEngine::session_context_cluster(policy_.session);
    // The engine's key, so an appeal pin from the tab lifts exactly what evaluate() blocked
    const std::string cache_tgt = !dec.cache_target.empty()
        ? dec.cache_target
        : GuardEngine::build_cache_target(GuardEngine::enrich_target(tgt));
    const bool appeal_enabled = policy_.session.active || (dec.source == "quota");

    std::string out;
    out.reserve(512);
    out += "{\"ok\":true,\"blocked\":true";
    // The extension mutes every blocked tab
    append_prompt_json(out, GuardEngine::block_prompt(dec, target_lbl, policy_.session, checkin_every, "Tab is muted."));
    out += ",\"target\":\"";
    out += GeminiClient::json_escape(target_lbl);
    out += "\",\"appealEnabled\":";
    out += (appeal_enabled ? "true" : "false");
    out += ",\"context\":\"";
    out += GeminiClient::json_escape(ctx);
    out += "\",\"cacheTarget\":\"";
    out += GeminiClient::json_escape(cache_tgt);
    out += "\",\"url\":\"";
    out += GeminiClient::json_escape(url);
    out += "\",\"domain\":\"";
    out += GeminiClient::json_escape(tgt.domain);
    out += "\",\"windowTitle\":\"";
    out += GeminiClient::json_escape(title);
    out += "\",\"taskId\":\"";
    out += GeminiClient::json_escape(policy_.session.task_id);
    out += "\"}";
    return out;
}

void ActivityWatcherWin::queue_action(BrowserActionRequest act) {
    {
        std::lock_guard<std::mutex> lock(action_mu_);
        pending_actions_.push_back(std::move(act));
    }
    if (notify_hwnd_ && action_msg_ != 0 && running_.load()) {
        PostMessageW(notify_hwnd_, action_msg_, 0, 0);
    }
}

std::string ActivityWatcherWin::handle_api_request(const std::string& path, const std::string& body) {
    if (path == "/api/v1/browser-heartbeat") {
        // Off until the user allows the extension in private windows; those it cannot see are judged by their title
        remember_private_access(json_extract_bool(body, "privateAccess", false));
        const bool is_active = json_extract_bool(body, "active", true);
        const std::string url = json_extract_str(body, "url");
        const std::string title = json_extract_str(body, "title");
        if (is_active) {
            // Versions before 0.7.0 do not report sound
            const int audible = body.find("\"audible\"") == std::string::npos ? -1 : json_extract_bool(body, "audible", false) ? 1 : 0;
            ingest_browser_heartbeat(url, title, static_cast<int64_t>(std::time(nullptr)), audible);
        }
        GuardDecision dec{};
        std::string label;
        const std::string verdict = evaluate_browser_tab_json(url, title, dec, label);
        if (is_active && (dec.needs_ai_check || !label.empty())) {
            BrowserActionRequest note{};
            note.url = url;
            note.domain = ActivityTracker::extract_domain_from_url(url);
            note.window_title = title;
            note.target_label = label;
            note.cache_target = dec.cache_target;
            note.source = dec.source;
            note.reason = dec.reason;
            if (!label.empty()) {
                note.action = "blocked";
                queue_action(note);
            }
            if (dec.needs_ai_check) {
                note.action = "ai_check";
                queue_action(std::move(note));
            }
        }
        return verdict;
    }

    if (path == "/api/v1/browser-action") {
        BrowserActionRequest act{};
        act.action = json_extract_str(body, "action");
        const bool checkin = act.action == "checkin_keep" || act.action == "checkin_close";
        if (!checkin && act.action != "appeal" && act.action != "emergency_exit") return "{\"ok\":false}";
        act.context = json_extract_str(body, "context");
        act.cache_target = json_extract_str(body, "cacheTarget");
        act.url = json_extract_str(body, "url");
        act.domain = json_extract_str(body, "domain");
        act.window_title = json_extract_str(body, "windowTitle");
        act.target_label = json_extract_str(body, "target");
        act.task_id = json_extract_str(body, "taskId");
        act.service_id = json_extract_str(body, "serviceId");
        act.checkin_mark = static_cast<int>(text::json_number(body, "mark").value_or(0.0));
        // An answered check-in stops showing at once, before the app thread syncs the policy again
        if (checkin && !act.service_id.empty()) {
            std::lock_guard<std::mutex> plock(policy_mu_);
            if (policy_.checkin_service_id == act.service_id && act.checkin_mark >= policy_.checkin_mark) {
                policy_.checkin_service_id.clear();
                policy_.checkin_mark = 0;
            }
        }
        queue_action(std::move(act));
    }
    return "{\"ok\":true}";
}

// One request per connection. Pages can reach this port too, so anything but the extension is refused
// before its body is looked at, and gets no CORS header.
void ActivityWatcherWin::serve_client(uintptr_t client_socket) {
    const SOCKET cli = static_cast<SOCKET>(client_socket);
    const auto reply = [&](const std::string& head, const std::string& body) {
        const std::string full = "HTTP/1.1 " + head + "Content-Length: " + std::to_string(body.size()) +
                                 "\r\nConnection: close\r\n\r\n" + body;
        send(cli, full.data(), static_cast<int>(full.size()), 0);
    };
    DWORD rcv_to = 500;
    setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));

    constexpr size_t kMaxRequest = 64 * 1024;
    const ULONGLONG deadline = GetTickCount64() + 2000;
    std::string raw;
    loopback::Request req;
    bool have_head = false;
    char buf[8192];
    while (raw.size() < kMaxRequest && GetTickCount64() < deadline) {
        const int n = recv(cli, buf, static_cast<int>(sizeof(buf)), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        have_head = loopback::parse_request(raw, req);
        if (have_head && req.body.size() >= req.content_length) break;
    }
    if (!have_head || req.body.size() < req.content_length) {
        reply("400 Bad Request\r\n", "");
        return;
    }

    std::string cors;
    if (loopback::is_extension_origin(req.origin)) {
        cors = "Access-Control-Allow-Origin: " + req.origin + "\r\nVary: Origin\r\n";
    }
    if (req.method == "OPTIONS" && loopback::from_extension(req, kDefaultPort)) {
        reply("204 No Content\r\n" + cors +
              "Access-Control-Allow-Methods: POST, OPTIONS\r\n"
              "Access-Control-Allow-Headers: Content-Type, " + loopback::kExtensionHeader + "\r\n", "");
        return;
    }
    if (req.method != "POST" || !loopback::from_extension(req, kDefaultPort)) {
        reply("403 Forbidden\r\n", "");
        return;
    }
    remember_extension_browser(client_process(cli));
    reply("200 OK\r\nContent-Type: application/json\r\n" + cors, handle_api_request(req.path, req.body));
}

void ActivityWatcherWin::listener_thread_main() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;

    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) {
        WSACleanup();
        return;
    }

    BOOL reuse = TRUE;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kDefaultPort);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(srv, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(srv, 8) == SOCKET_ERROR) {
        closesocket(srv);
        WSACleanup();
        return;
    }

    listener_active_.store(true);

    while (!stop_listener_.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 250000;

        const int sel = select(0, &rfds, nullptr, nullptr, &tv);
        if (sel <= 0 || !FD_ISSET(srv, &rfds)) continue;

        SOCKET cli = accept(srv, nullptr, nullptr);
        if (cli == INVALID_SOCKET) continue;

        serve_client(static_cast<uintptr_t>(cli));
        closesocket(cli);
    }

    listener_active_.store(false);
    closesocket(srv);
    WSACleanup();
}

} // namespace lucent::win
