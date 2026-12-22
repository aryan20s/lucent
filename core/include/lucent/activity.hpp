#pragma once

#include "lucent/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lucent {

struct ClassifiedActivity {
    std::string category = "Uncategorized";
    LifeBucket bucket = LifeBucket::Rest; // Uncategorized time counts toward no bucket
};

struct ActivitySample {
    int64_t now_epoch_s = 0;
    std::string day_bucket;
    std::string app_exe;
    std::string window_title;
    std::string domain; // Optional (from browser watcher or title extraction)
    std::string url;    // Optional (from browser watcher)
    bool is_afk = false;
};

// Pure portable C++20 activity tracking core:
//  - Sensitivity / privacy redaction (password managers & private/incognito browsing)
//  - Browser exe detection & URL/title domain extraction
//  - Rule-based categorization (every category comes from an editable CategoryRule)
//  - In-memory interval coalescing (0 SQLite writes per second while in the same window!)
//  - ActivitySummary aggregation (Top Apps, Top Domains, Category breakdown, Timeline)
class ActivityTracker {
public:
    static bool is_browser_exe(const std::string& app_exe);
    static bool is_sensitive_window(const std::string& app_exe, const std::string& window_title, const std::string& url = "");
    static std::string extract_domain_from_url(const std::string& url);
    static std::string infer_domain_from_title(const std::string& app_exe, const std::string& window_title);
    // Page title without the trailing browser name ("Thermodynamics - Wikipedia — Zen Browser" ->
    // "Thermodynamics - Wikipedia") and without a leading unread counter ("(3) Inbox" -> "Inbox").
    // A title that is only a browser name becomes empty.
    static std::string clean_browser_title(const std::string& window_title);
    // Browser UI pages with no web content (new tab, add-ons, settings...), judged from a cleaned title.
    static bool is_browser_internal_title(const std::string& cleaned_title);

    // The first rule, in list order, that matches a window or page; null when none does.
    static const CategoryRule* find_rule(const std::vector<CategoryRule>& rules,
                                         const std::string& app_exe,
                                         const std::string& window_title,
                                         const std::string& domain,
                                         const std::string& url);

    static ClassifiedActivity classify(const std::string& app_exe,
                                       const std::string& window_title,
                                       const std::string& domain,
                                       const std::string& url,
                                       bool is_afk,
                                       const std::vector<CategoryRule>& rules);

    // Feeds a live sample (typically once per second or on window switch).
    // Returns a finalized ActivityEvent ONLY when the active window/domain/AFK state changed
    // (so caller persists on switch: one replaced within its first second has no length, and is only
    // returned to be removed when it was already stored; and periodically upserts `current_event()` in a batched transaction).
    std::optional<ActivityEvent> on_sample(const ActivitySample& sample,
                                           const std::vector<CategoryRule>& user_rules);

    // Finalizes and clears the in-memory open event (for sleep/suspend or clean shutdown).
    std::optional<ActivityEvent> finalize_current(int64_t now_epoch_s);

    // Direct mutable access to the current open event (so SqliteStore can upsert it in-place and store `id`).
    ActivityEvent* current_event_mut() noexcept { return has_current_ ? &current_ : nullptr; }
    const ActivityEvent* current_event() const noexcept { return has_current_ ? &current_ : nullptr; }
    bool is_dirty() const noexcept { return dirty_; }
    void mark_clean() noexcept { dirty_ = false; }

    // Events as they were recorded until each second was counted once: where they overlap, the one started
    // last keeps the time (the user had switched to it). Pieces of one window that touch become one event.
    // Takes events of one device in any order; returns them by start.
    static std::vector<ActivityEvent> without_overlaps(std::vector<ActivityEvent> events);

    // Aggregates stored events (+ optional live in-memory event) into a UI-ready summary.
    static ActivitySummary summarize(const std::vector<ActivityEvent>& events,
                                     const ActivityEvent* live_event = nullptr,
                                     size_t max_items = 12);

    // Computes non-punitive, zero-fake-data Productivity & Progress stats from real sessions, activity, milestones & quotas.
    static ProgressSummary compute_progress(int64_t now_epoch_s,
                                            int reset_hour_local,
                                            const ProgressOptions& opts,
                                            const std::vector<SessionLog>& sessions_60d,
                                            const std::vector<ActivityEvent>& activity_60d,
                                            const std::vector<MilestoneEvent>& milestones_60d = {},
                                            const std::vector<CategoryRule>& rules = {},
                                            const std::vector<UsageSpan>& usage_spans_60d = {},
                                            const ActivityEvent* live_activity = nullptr,
                                            int64_t active_session_elapsed_sec = 0);

private:
    bool has_current_ = false;
    bool dirty_ = false;
    ActivityEvent current_{};
};

} // namespace lucent
