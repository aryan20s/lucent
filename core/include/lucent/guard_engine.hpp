#pragma once

#include "lucent/decision_cache.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lucent {

struct GuardTarget {
    std::string app_exe;
    std::string window_title;
    std::string domain;
    std::string url;
};

struct GuardDecision {
    GuardVerdict verdict = GuardVerdict::Allow;
    float confidence = 1.0f;
    std::string source = "local-allow"; // system | utility-unlock | task-whitelist | quota | quota-focus | tier0-drift | cache | decision-2 | hydrogen | offline | local-allow
    std::string reason;
    std::string matched_service_id;
    std::string matched_service_name;
    int64_t quota_used_sec = 0;
    int64_t quota_limit_sec = 0;
    bool needs_ai_check = false;
    std::string cache_target; // DecisionCache target for the enriched target (empty before the cache step)
};

// Pure portable C++20 Phase 5 Guard & Quota Engine:
//  - Parses ServiceGroup link patterns & matches live foreground apps/domains/titles
//  - Coalesces foreground UsageSpans in RAM (0 SQLite writes/sec; flushed on switch or 60s batch)
//  - Evaluates honest multi-tier verdicts: System Safe -> Utility Unlock -> Daily Quotas ->
//    Persistent DecisionCache -> Focused/Lockdown Drift rules -> Optional Async Gemini API
class GuardEngine {
public:
    static std::vector<std::string> parse_token_list(const std::string& raw);
    static bool matches_token_list(const std::string& raw, const GuardTarget& target);
    static std::vector<std::string> parse_service_tokens(const ServiceGroup& group);
    static bool matches_service(const ServiceGroup& group, const GuardTarget& target);
    static std::optional<ServiceGroup> find_matching_service(const std::vector<ServiceGroup>& services,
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
    // Interprets free text typed into a rule tester: a URL, an "app.exe", or a domain/title.
    static GuardTarget target_from_query(const std::string& raw);

    // Tier 3 results below this confidence block by default; the user can appeal to Tier 4.
    static constexpr float kTier3UncertainThreshold = 0.70f;
    static constexpr const char* kUncertainCategory = "uncertain";

    // Blocks an uncertain Tier 3 entry (confidence < kTier3UncertainThreshold), whichever way it leaned.
    static GuardEntry resolve_tier3_entry(GuardEntry entry);

    // `offline_blocked` holds DecisionCache::normalize_key(context, cache_target) keys whose Tier 3
    // check failed. Those targets block (in memory only) until a later check succeeds.
    static GuardDecision evaluate(const GuardTarget& target,
                                  const ActiveSession& session,
                                  const std::vector<ServiceGroup>& services,
                                  const std::unordered_map<std::string, int64_t>& used_sec_by_service,
                                  const std::vector<CategoryRule>& user_rules,
                                  const DecisionCache& cache,
                                  bool utility_unlocked,
                                  const std::unordered_set<std::string>* offline_blocked = nullptr);

    // Coalesces foreground service usage into UsageSpans in RAM.
    // Returns a finalized span ONLY when switching off a tracked service or across day boundaries.
    std::optional<UsageSpan> tick_usage_span(int64_t now_epoch_s,
                                             const std::string& day_bucket,
                                             const std::string& device_id,
                                             const std::optional<ServiceGroup>& matched_service,
                                             bool is_afk,
                                             bool contextual_exempt);

    std::optional<UsageSpan> finalize_open_span(int64_t now_epoch_s);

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
