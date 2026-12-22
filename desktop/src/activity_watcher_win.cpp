#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "activity_watcher_win.hpp"
#include "lucent/activity.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/text_util.hpp"
#include "platform_win.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <string_view>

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

} // namespace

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
    policy_cache_.clear();
    for (const auto& e : policy_.cache_entries) {
        policy_cache_.put(e, nullptr);
    }
}

std::vector<BrowserActionRequest> ActivityWatcherWin::drain_browser_actions() {
    std::lock_guard<std::mutex> lock(action_mu_);
    std::vector<BrowserActionRequest> out(pending_actions_.begin(), pending_actions_.end());
    pending_actions_.clear();
    return out;
}

void ActivityWatcherWin::ingest_browser_heartbeat(const std::string& url,
                                                  const std::string& title,
                                                  bool incognito,
                                                  int64_t now_epoch_s) {
    {
        std::lock_guard<std::mutex> lock(browser_mu_);
        browser_seen_epoch_s_ = now_epoch_s;
        if (!incognito && !ActivityTracker::is_sensitive_window("browser", title, url)) {
            browser_url_ = url;
            browser_domain_ = ActivityTracker::extract_domain_from_url(url);
            browser_title_ = title;
        }
    }
    if (notify_hwnd_ && running_.load()) {
        PostMessageW(notify_hwnd_, notify_msg_, 2, 0);
    }
}

bool ActivityWatcherWin::browser_extension_seen_recently(int64_t now_epoch_s) const {
    std::lock_guard<std::mutex> lock(browser_mu_);
    return browser_seen_epoch_s_ > 0 && (now_epoch_s - browser_seen_epoch_s_) <= 30;
}

LiveWindowSnapshot ActivityWatcherWin::capture_snapshot(int64_t now_epoch_s, int afk_threshold_sec) const {
    LiveWindowSnapshot snap{};
    const uint32_t idle = PlatformWin::idle_seconds();
    snap.is_afk = (idle >= static_cast<uint32_t>(std::max(30, afk_threshold_sec)));
    snap.fg_hwnd = GetForegroundWindow();

    if (snap.is_afk) {
        snap.app_exe = "AFK";
        snap.window_title = "Away from keyboard";
        return snap;
    }

    const ForegroundInfo fg = PlatformWin::active_foreground_info();
    snap.app_exe = fg.exe_name;
    snap.window_title = fg.window_title;

    if (ActivityTracker::is_sensitive_window(snap.app_exe, snap.window_title)) {
        snap.window_title = "Private window";
        return snap;
    }

    if (ActivityTracker::is_browser_exe(snap.app_exe)) {
        std::lock_guard<std::mutex> lock(browser_mu_);
        if (browser_seen_epoch_s_ > 0 && (now_epoch_s - browser_seen_epoch_s_) <= 20 && !browser_domain_.empty()) {
            // The extension only reports http(s) tabs, so its last URL goes stale on internal pages
            // (add-ons, new tab) or tabs it can't see. Pair URL and title only when the focused
            // window is showing that same tab; otherwise judge the window by its own title.
            const std::string win_clean = ActivityTracker::clean_browser_title(snap.window_title);
            const std::string ext_clean = ActivityTracker::clean_browser_title(browser_title_);
            const bool same_tab = (win_clean == ext_clean) ||
                                  (!browser_title_.empty() && snap.window_title.rfind(browser_title_, 0) == 0);
            if (same_tab) {
                snap.domain = browser_domain_;
                snap.url = browser_url_;
                // Use the tab's own title so the desktop and extension compute the same cache key
                if (!browser_title_.empty()) snap.window_title = browser_title_;
                snap.browser_ext_active = true;
            }
        }
    }

    if (snap.domain.empty()) {
        snap.domain = ActivityTracker::infer_domain_from_title(snap.app_exe, snap.window_title);
    }
    return snap;
}

std::string ActivityWatcherWin::evaluate_browser_tab_json(const std::string& url,
                                                          const std::string& title,
                                                          bool incognito) const {
    if (incognito || url.empty()) {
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

    const GuardDecision dec = GuardEngine::evaluate(
        tgt, policy_.session, policy_.category_rules, policy_.used_sec_by_service,
        policy_cache_, policy_.utility_unlocked, &policy_.offline_blocked);

    if (dec.verdict != GuardVerdict::Block) {
        // A usage check-in for this tab's service: shown in the tab, which keeps playing
        if (dec.verdict == GuardVerdict::Allow && dec.source == "quota" && policy_.checkin_mark > 0 &&
            !dec.matched_service_id.empty() && dec.matched_service_id == policy_.checkin_service_id) {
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

std::string ActivityWatcherWin::handle_http_request(const std::string& req_text) {
    const size_t body_pos = req_text.find("\r\n\r\n");
    const std::string body = (body_pos != std::string::npos) ? req_text.substr(body_pos + 4) : std::string();

    if (req_text.find("POST /api/v1/browser-heartbeat") != std::string::npos) {
        const bool incog = json_extract_bool(body, "incognito", false);
        const bool is_active = json_extract_bool(body, "active", true);
        const std::string url = json_extract_str(body, "url");
        const std::string title = json_extract_str(body, "title");
        if (is_active) {
            ingest_browser_heartbeat(url, title, incog, static_cast<int64_t>(std::time(nullptr)));
        }
        return evaluate_browser_tab_json(url, title, incog);
    }

    if (req_text.find("POST /api/v1/browser-action") != std::string::npos) {
        BrowserActionRequest act{};
        act.action = json_extract_str(body, "action");
        act.context = json_extract_str(body, "context");
        act.cache_target = json_extract_str(body, "cacheTarget");
        act.url = json_extract_str(body, "url");
        act.domain = json_extract_str(body, "domain");
        act.window_title = json_extract_str(body, "windowTitle");
        act.target_label = json_extract_str(body, "target");
        act.task_id = json_extract_str(body, "taskId");
        act.service_id = json_extract_str(body, "serviceId");
        act.checkin_mark = static_cast<int>(text::json_number(body, "mark").value_or(0.0));
        if (!act.action.empty()) {
            // An answered check-in stops showing at once, before the app thread syncs the policy again
            if ((act.action == "checkin_keep" || act.action == "checkin_close") && !act.service_id.empty()) {
                std::lock_guard<std::mutex> plock(policy_mu_);
                if (policy_.checkin_service_id == act.service_id && act.checkin_mark >= policy_.checkin_mark) {
                    policy_.checkin_service_id.clear();
                    policy_.checkin_mark = 0;
                }
            }
            // Immediately apply allow_once into our local policy_cache_ so the very next heartbeat allows cleanly
            if (act.action == "allow_once" && !act.cache_target.empty()) {
                std::lock_guard<std::mutex> plock(policy_mu_);
                GuardEntry pin{};
                pin.context_cluster = act.context.empty() ? "general" : act.context;
                pin.target = act.cache_target;
                pin.verdict = GuardVerdict::Allow;
                pin.confidence = 1.0f;
                pin.source = "cache";
                pin.category = "on_task_override";
                pin.pinned = true;
                policy_cache_.put(pin, nullptr);
            }
            {
                std::lock_guard<std::mutex> alock(action_mu_);
                pending_actions_.push_back(std::move(act));
            }
            if (notify_hwnd_ && action_msg_ != 0 && running_.load()) {
                PostMessageW(notify_hwnd_, action_msg_, 0, 0);
            }
        }
        return "{\"ok\":true}";
    }

    return "{\"ok\":true}";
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

        DWORD rcv_to = 500;
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));

        char buf[8192]{};
        const int n = recv(cli, buf, static_cast<int>(sizeof(buf) - 1), 0);
        if (n > 0) {
            std::string req(buf, static_cast<size_t>(n));
            if (req.rfind("OPTIONS ", 0) == 0) {
                static constexpr std::string_view kCorsResp =
                    "HTTP/1.1 204 No Content\r\n"
                    "Access-Control-Allow-Origin: *\r\n"
                    "Access-Control-Allow-Methods: POST, OPTIONS\r\n"
                    "Access-Control-Allow-Headers: Content-Type\r\n"
                    "Connection: close\r\n\r\n";
                send(cli, kCorsResp.data(), static_cast<int>(kCorsResp.size()), 0);
            } else {
                const std::string json_resp = handle_http_request(req);
                std::string full;
                full.reserve(160 + json_resp.size());
                full += "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: ";
                full += std::to_string(json_resp.size());
                full += "\r\nAccess-Control-Allow-Origin: *\r\n"
                        "Connection: close\r\n\r\n";
                full += json_resp;
                send(cli, full.data(), static_cast<int>(full.size()), 0);
            }
        }
        closesocket(cli);
    }

    listener_active_.store(false);
    closesocket(srv);
    WSACleanup();
}

} // namespace lucent::win
