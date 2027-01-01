#pragma once

#include "lucent/decision_cache.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/rule_match.hpp"
#include "lucent/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lucent {

struct GuardDecision {
    GuardVerdict verdict = GuardVerdict::Allow;
    float confidence = 1.0f;
    std::string source = "local-allow"; // system | utility-unlock | task-whitelist | quota | quota-focus | tier0-drift | cache | decision-2 | helium | offline | local-allow
    std::string reason;
    std::string matched_service_id;
    std::string matched_service_name;
    RuleMatch service_match;         // which of the service's fields matched, and what it found
    int64_t quota_used_sec = 0;
    int64_t quota_limit_sec = 0;
    bool needs_ai_check = false;
    std::string cache_target; // DecisionCache target for the enriched target (empty before the cache step)
};

// What a Guard card says: the desktop shield and the browser extension's in-tab card draw the same
// thing. Icon + title, a short meta on the title's line, one message line and an optional meter.
struct GuardPrompt {
    bool checkin = false;         // a usage check-in (otherwise a block)
    std::string title;            // "Discord"
    std::string meta;             // "20 / 60 min" or the block's strictness ("Focused"); may be empty
    std::string message;          // "40 minutes left today."
    int64_t meter_used_sec = 0;
    int64_t meter_limit_sec = 0;  // 0: no meter
    int meter_step_sec = 0;       // > 0: one segment per step (the check-in interval)
};

// One segment of a daily-limit progress bar (split by check-in intervals when enabled).
struct MeterSegment {
    int64_t start_sec = 0;
    int64_t end_sec = 0;
    float width_frac = 1.0f; // share of the bar span, in (0, 1]
    float fill_frac = 0.0f;  // progress inside this segment, in [0, 1]
};

// Splits a quota bar into one segment per check-in interval (or a single segment when always
// blocked, check-ins are off / >= limit, or there would be more than `max_segments` segments).
std::vector<MeterSegment> compute_meter_segments(int64_t used_sec,
                                                 int64_t limit_sec,
                                                 int step_sec,
                                                 int max_segments = 24);

// Usage check-ins: a service with a daily limit pauses every `checkin_every_sec` of use and asks
// before going on. Marks fall strictly below the limit, where the Daily Limit block takes over.
class UsageCheckins {
public:
    // Marks passed at `used_sec`: 0 when check-ins are off or the service has no time to use.
    static int marks_reached(int64_t used_sec, int every_sec, int limit_sec) noexcept;

    // The mark waiting for an answer for `svc`, or 0. The first look at a service on a day (or after
    // its interval changes) starts from the marks already passed, so a restart never replays them.
    int due(const CategoryRule& svc, int64_t used_sec, const std::string& day_bucket);
    void acknowledge(const std::string& service_id, int mark);

private:
    struct Seen {
        std::string day;
        int every_sec = 0;
        int answered = 0;
    };
    std::unordered_map<std::string, Seen> seen_;
};

// Turns "still blocked", seen every few seconds, into one record per block: the same thing counts again
// only after it was away for more than a minute.
class BlockLog {
public:
    static constexpr int64_t kGapSec = 60;
    bool is_new(const std::string& key, int64_t now_epoch_s);

private:
    std::unordered_map<std::string, int64_t> seen_;
};

// Pure portable C++20 Phase 5 Guard & Quota Engine:
//  - Matches live foreground apps and pages to the category rules that have a limit (rule_match.hpp)
//  - Coalesces foreground UsageSpans in RAM (0 SQLite writes/sec; flushed on switch or 60s batch)
//  - Evaluates honest multi-tier verdicts: System Safe -> Utility Unlock -> Daily Quotas ->
//    Persistent DecisionCache -> Focused/Lockdown Drift rules -> Optional Async Gemini API
class GuardEngine {
public:
    // The limited rule `target` counts toward, and which field matched.
    static std::optional<MatchedService> find_matching_service(const std::vector<CategoryRule>& rules,
                                                               const GuardTarget& target);

    static bool is_system_safe_app(const std::string& app_exe);
    static bool is_utility_target(const GuardTarget& target);
    static bool is_web_target(const GuardTarget& target);
    // Browser window or extension tab ("browser"), with or without a known URL.
    static bool is_browser_target(const GuardTarget& target);
    static std::string session_context_cluster(const ActiveSession& session);
    static std::string build_cache_target(const GuardTarget& target);
    // Fills in a missing domain from the URL or window title (the form evaluate() keys the cache on).
    static GuardTarget enrich_target(const GuardTarget& target);
    // Interprets free text typed into a rule tester: a URL or bare domain (tested as a page), an
    // "App.exe", on Android a package name ("com.whatsapp"), or else a window title.
    static GuardTarget target_from_query(const std::string& raw, bool android = false);

    // What an appeal granted once lasts for: the running block, or without one the day until its reset.
    static std::string once_scope(const ActiveSession& session, const std::string& day_bucket);
    // What an approved appeal allows: the page, or the app whatever its window shows.
    static std::string appeal_target(const GuardTarget& target, const std::string& cache_target);
    // What an appeal allowed for good before pages were listed with the block moves from the cache to the running
    // block's whitelist, where it can be seen and taken out. True when it did.
    static bool list_approval(SqliteStore& db, DecisionCache& cache, const ActiveSession& session, const GuardTarget& target);
    // Tier 3 results below this confidence block by default; the user can appeal to Tier 4.
    static constexpr float kTier3UncertainThreshold = 0.70f;
    static constexpr const char* kUncertainCategory = "uncertain";

    // Blocks an uncertain Tier 3 entry (confidence < kTier3UncertainThreshold), whichever way it leaned.
    static GuardEntry resolve_tier3_entry(GuardEntry entry);

    // `offline_blocked` holds DecisionCache::normalize_key(context, cache_target) keys whose Tier 3
    // check failed. Those targets block (in memory only) until a later check succeeds.
    static GuardDecision evaluate(const GuardTarget& target,
                                  const ActiveSession& session,
                                  const std::vector<CategoryRule>& rules,
                                  const std::unordered_map<std::string, int64_t>& used_sec_by_rule,
                                  const DecisionCache& cache,
                                  bool utility_unlocked,
                                  const std::unordered_set<std::string>* offline_blocked = nullptr);

    // Whether `dec` lets through something whose daily limit is running, so its check-ins apply.
    static bool allowed_within_limit(const GuardDecision& dec) noexcept {
        return dec.verdict == GuardVerdict::Allow && !dec.matched_service_id.empty();
    }
    // Whether the rule behind `dec` names the app of `target` (exe or package) rather than a page or title.
    static bool decided_by_app_rule(const GuardDecision& dec, const std::vector<CategoryRule>& rules, const GuardTarget& target);

    // Card text for a usage check-in at `used_sec`.
    static GuardPrompt checkin_prompt(const CategoryRule& svc, int64_t used_sec);
    // Card text for a blocked target. `muted_note` ("Sound is muted.") follows the message when set;
    // `checkin_every_sec` splits a reached limit's meter into the same segments its check-ins used.
    static GuardPrompt block_prompt(const GuardDecision& dec, const std::string& title, const ActiveSession& session,
                                    int checkin_every_sec, const std::string& muted_note);

    // Coalesces foreground service usage into UsageSpans in RAM. `app` is the exe or package the
    // time is spent in; a span records why it counted, so a change of app or matched rule starts a
    // new one. Returns a finalized span ONLY when switching off a tracked service, changing why it
    // counts, or across day boundaries. Going away is noticed late: `idle_sec` before it are given back.
    std::optional<UsageSpan> tick_usage_span(int64_t now_epoch_s,
                                             const std::string& day_bucket,
                                             const std::string& device_id,
                                             const std::optional<MatchedService>& matched,
                                             const std::string& app,
                                             bool is_afk,
                                             bool contextual_exempt,
                                             int64_t idle_sec = 0);

    std::optional<UsageSpan> finalize_open_span(int64_t now_epoch_s, int64_t idle_sec = 0);

    const UsageSpan* open_span() const noexcept { return has_open_span_ ? &open_span_ : nullptr; }
    bool is_span_dirty() const noexcept { return span_dirty_; }
    void mark_span_clean() noexcept {
        span_dirty_ = false;
        if (has_open_span_) flushed_end_epoch_s_ = open_span_.end_epoch_s;
    }

    // Unflushed live seconds for a given service (added to cached DB seconds without hitting SQLite).
    int64_t open_span_extra_seconds(const std::string& service_id, const std::string& day_bucket) const noexcept;

private:
    bool has_open_span_ = false;
    bool span_dirty_ = false;
    int64_t flushed_end_epoch_s_ = 0;
    UsageSpan open_span_{};
};

} // namespace lucent
