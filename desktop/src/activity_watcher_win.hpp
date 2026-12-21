#pragma once

#include "lucent/decision_cache.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/types.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lucent::win {

struct LiveWindowSnapshot {
    HWND fg_hwnd = nullptr;
    std::string app_exe;
    std::string window_title;
    std::string domain;
    std::string url;
    bool is_afk = false;
    bool browser_ext_active = false;
};

struct BrowserGuardPolicy {
    bool enforcement_enabled = true;
    bool utility_unlocked = false;
    ActiveSession session{};
    std::vector<ServiceGroup> services;
    std::unordered_map<std::string, int64_t> used_sec_by_service;
    std::vector<CategoryRule> category_rules;
    std::vector<GuardEntry> cache_entries;
    std::unordered_set<std::string> offline_blocked;
    std::string checkin_service_id; // usage check-in waiting for an answer, shown in the service's tabs
    int checkin_mark = 0;

    BrowserGuardPolicy() = default;
    BrowserGuardPolicy(const BrowserGuardPolicy&) = default;
    BrowserGuardPolicy& operator=(const BrowserGuardPolicy&) = default;
    BrowserGuardPolicy(BrowserGuardPolicy&&) noexcept = default;
    BrowserGuardPolicy& operator=(BrowserGuardPolicy&&) noexcept = default;
    ~BrowserGuardPolicy() = default;
};

struct BrowserActionRequest {
    std::string action;       // "allow_once" | "appeal" | "emergency_exit" | "checkin_keep" | "checkin_close"
    std::string context;
    std::string cache_target;
    std::string url;
    std::string domain;
    std::string window_title;
    std::string target_label;
    std::string task_id;
    std::string service_id;   // check-in answers
    int checkin_mark = 0;
};

// Phase 4 & 5 Native Windows Watchers:
//  - Event-driven Window Watcher via SetWinEventHook (EVENT_SYSTEM_FOREGROUND + title change)
//  - AFK / Idle Watcher via GetLastInputInfo
//  - Two-way local loopback HTTP server on 127.0.0.1:56100 for the Manifest V3 Browser Extension:
//      * POST /api/v1/browser-heartbeat -> ingests tab activity AND returns per-tab Guard verdict
//      * POST /api/v1/browser-action    -> handles in-tab Allow Once / Emergency Exit / check-in answers
class ActivityWatcherWin {
public:
    static constexpr uint16_t kDefaultPort = 56100;

    ActivityWatcherWin() = default;
    ~ActivityWatcherWin();

    ActivityWatcherWin(const ActivityWatcherWin&) = delete;
    ActivityWatcherWin& operator=(const ActivityWatcherWin&) = delete;

    // Starts WinEventHooks (on calling UI thread) and optional loopback browser receiver thread.
    bool start(HWND notify_hwnd, UINT notify_msg, UINT action_msg = 0, bool start_browser_listener = true);
    void stop();

    bool is_running() const noexcept { return running_.load(); }
    bool browser_listener_active() const noexcept { return listener_active_.load(); }
    bool browser_extension_seen_recently(int64_t now_epoch_s) const;

    // Updates the thread-safe snapshot of Guard policy evaluated for incoming browser heartbeats.
    void update_guard_policy(BrowserGuardPolicy policy);

    // Drains pending actions posted from the browser extension (Allow Once / Emergency Exit).
    std::vector<BrowserActionRequest> drain_browser_actions();

    // Captures current foreground app + title + browser tab URL/domain (if browser is active) + AFK status.
    LiveWindowSnapshot capture_snapshot(int64_t now_epoch_s, int afk_threshold_sec) const;

    // For unit/QA injection or direct browser heartbeat update
    void ingest_browser_heartbeat(const std::string& url, const std::string& title, bool incognito, int64_t now_epoch_s);

private:
    static void CALLBACK win_event_proc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                        LONG idObject, LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);
    void listener_thread_main();
    std::string handle_http_request(const std::string& req_text);
    std::string evaluate_browser_tab_json(const std::string& url, const std::string& title, bool incognito) const;

    static std::atomic<ActivityWatcherWin*> s_instance_;

    HWND notify_hwnd_ = nullptr;
    UINT notify_msg_ = 0;
    UINT action_msg_ = 0;
    HWINEVENTHOOK hook_fg_ = nullptr;
    HWINEVENTHOOK hook_name_ = nullptr;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_listener_{false};
    std::atomic<bool> listener_active_{false};
    std::thread listener_thread_;

    mutable std::mutex browser_mu_;
    std::string browser_url_;
    std::string browser_domain_;
    std::string browser_title_;
    int64_t browser_seen_epoch_s_ = 0;

    mutable std::mutex policy_mu_;
    BrowserGuardPolicy policy_{};
    DecisionCache policy_cache_{};

    mutable std::mutex action_mu_;
    std::deque<BrowserActionRequest> pending_actions_;
};

} // namespace lucent::win
