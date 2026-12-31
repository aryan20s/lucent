#pragma once

#include "lucent/decision_cache.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/terminals.hpp"
#include "lucent/types.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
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
    std::string program;          // what runs in it, when it is a terminal: "claude.exe"
    std::string window_title;
    std::string domain;
    std::string url;
    bool is_afk = false;
    int tab_audible = -1;         // whether the tab at `url` plays sound; -1 when its extension does not say
    bool ext_browser = false;     // a browser whose extension reports to Lucent, whatever tab it shows

    // What is judged: a program goes before the terminal it runs in.
    GuardTarget target() const { return {program.empty() ? app_exe : program, window_title, domain, url, {}, program.empty() ? std::string() : app_exe}; }
};

struct BrowserGuardPolicy {
    bool enforcement_enabled = true;
    bool utility_unlocked = false;
    ActiveSession session{};
    std::vector<CategoryRule> category_rules; // with their daily limits
    std::unordered_map<std::string, int64_t> used_sec_by_service;
    std::shared_ptr<const DecisionCache> cache;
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
    std::string action;       // "appeal" | "emergency_exit" | "checkin_keep" | "checkin_close", or from the
                              // watcher itself "ai_check": the reported tab needs a Tier 3 check, and
                              // "blocked": the tab in front is blocked (source and reason say why)
    std::string context;
    std::string cache_target;
    std::string url;
    std::string domain;
    std::string window_title;
    std::string target_label;
    std::string task_id;
    std::string service_id;   // check-in answers
    int checkin_mark = 0;
    std::string source;       // "blocked"
    std::string reason;
};

// Phase 4 & 5 Native Windows Watchers:
//  - Event-driven Window Watcher via SetWinEventHook (EVENT_SYSTEM_FOREGROUND + title change)
//  - AFK / Idle Watcher via GetLastInputInfo
//  - Two-way local loopback HTTP server on 127.0.0.1:56100 for the Manifest V3 Browser Extension:
//      * POST /api/v1/browser-heartbeat -> ingests tab activity AND returns per-tab Guard verdict
//      * POST /api/v1/browser-action    -> handles in-tab Appeal / Emergency Exit / check-in answers
//    Only a browser extension is answered (loopback_http.hpp), never a web page.
class ActivityWatcherWin {
public:
    static constexpr uint16_t kDefaultPort = 56100;
    // The extension reports every 5 s from a visible page, and from any other tab by an alarm that
    // packed Chrome builds run at most every 30 s.
    static constexpr int64_t kReportFreshSec = 45;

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

    // Drains pending actions posted from the browser extension.
    std::vector<BrowserActionRequest> drain_browser_actions();

    // Captures app + title + browser tab URL/domain (if a browser) + AFK status of `window`, or of the
    // foreground window when null. Call it on the UI thread.
    LiveWindowSnapshot capture_snapshot(int64_t now_epoch_s, int afk_threshold_sec, HWND window = nullptr) const;

    // The apps whose windows are looked into for the program running there. UI thread.
    void set_terminals(terminals::Lists lists) { terminals_ = std::move(lists); in_terminal_ = {}; }

    // For unit/QA injection or direct browser heartbeat update
    void ingest_browser_heartbeat(const std::string& url, const std::string& title, int64_t now_epoch_s, int audible = -1);

private:
    static void CALLBACK win_event_proc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                        LONG idObject, LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);
    // A browser is known by its first process, for as long as that runs.
    struct ProcessKey {
        DWORD pid = 0;
        uint64_t created = 0;
        bool operator==(const ProcessKey&) const = default;
    };
    static uint64_t process_created(DWORD pid);
    static ProcessKey browser_root(DWORD pid);

    void listener_thread_main();
    void serve_client(uintptr_t client_socket);
    void remember_extension_browser(DWORD pid);
    void remember_private_access(bool allowed);
    // Whether the extension reports this browser's tabs: its private ones only once the user allowed that.
    bool is_extension_browser(DWORD window_pid, bool private_window) const;
    void queue_action(BrowserActionRequest act);
    std::string handle_api_request(const std::string& path, const std::string& body);
    // The extension's answer for one tab. `dec` receives the decision behind it, and `label` the blocked
    // tab's name as its card shows it.
    std::string evaluate_browser_tab_json(const std::string& url, const std::string& title,
                                          GuardDecision& dec, std::string& label) const;

    static std::atomic<ActivityWatcherWin*> s_instance_;

    HWND notify_hwnd_ = nullptr;
    UINT notify_msg_ = 0;
    UINT action_msg_ = 0;
    HWINEVENTHOOK hook_fg_ = nullptr;
    HWINEVENTHOOK hook_name_ = nullptr;

    terminals::Lists terminals_{};
    struct InTerminal {
        ProcessKey terminal{};
        uint64_t looked_ms = 0;
        std::string program;
    };
    mutable InTerminal in_terminal_{}; // UI thread: looked up again every 2 s, not for every change of title

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_listener_{false};
    std::atomic<bool> listener_active_{false};
    std::thread listener_thread_;

    mutable std::mutex browser_mu_;
    std::string browser_url_;
    std::string browser_domain_;
    std::string browser_title_;
    int64_t browser_seen_epoch_s_ = 0;
    int browser_audible_ = -1; // see LiveWindowSnapshot::tab_audible
    std::vector<ProcessKey> ext_browsers_;
    std::vector<ProcessKey> private_browsers_; // those whose private tabs are reported too

    ProcessKey sender_{};                    // listener thread: the process last looked up, and that it is known
    ProcessKey sender_root_{};
    mutable ProcessKey window_process_{};    // UI thread: the same for windows
    mutable ProcessKey window_root_{};

    mutable std::mutex policy_mu_;
    BrowserGuardPolicy policy_{};

    mutable std::mutex action_mu_;
    std::deque<BrowserActionRequest> pending_actions_;
};

} // namespace lucent::win
