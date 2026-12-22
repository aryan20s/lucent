#include "lucent/guard_engine.hpp"
#include "lucent/text_util.hpp"
#include "lucent/activity.hpp"
#include "lucent/sqlite_store.hpp"

#include <algorithm>
#include <cctype>

namespace lucent {

namespace {

bool contains_any(const std::string& haystack, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (n && *n && haystack.find(n) != std::string::npos) return true;
    }
    return false;
}

std::string format_min_ratio(int64_t used_s, int64_t limit_s) {
    const int64_t um = used_s / 60;
    const int64_t lm = std::max<int64_t>(1, limit_s / 60);
    return std::to_string(um) + " / " + std::to_string(lm) + " min";
}

} // namespace

int UsageCheckins::marks_reached(int64_t used_sec, int every_sec, int limit_sec) noexcept {
    if (every_sec <= 0 || limit_sec <= 0 || used_sec <= 0) return 0;
    const int64_t below_limit = (static_cast<int64_t>(limit_sec) - 1) / every_sec;
    return static_cast<int>(std::min<int64_t>(used_sec / every_sec, below_limit));
}

std::vector<MeterSegment> compute_meter_segments(int64_t used_sec,
                                                 int64_t limit_sec,
                                                 int step_sec,
                                                 int max_segments) {
    if (limit_sec <= 0) {
        return {MeterSegment{0, 1, 1.0f, 1.0f}};
    }
    const int64_t limit = limit_sec;
    const int64_t used = std::clamp<int64_t>(used_sec, 0, limit);
    const int64_t cap = std::max(1, max_segments);
    int64_t step = (step_sec > 0 && static_cast<int64_t>(step_sec) < limit)
        ? static_cast<int64_t>(step_sec)
        : limit;
    if ((limit + step - 1) / step > cap) step = limit;
    const int n = static_cast<int>((limit + step - 1) / step);
    std::vector<MeterSegment> out;
    out.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const int64_t s0 = static_cast<int64_t>(i) * step;
        const int64_t s1 = std::min(limit, s0 + step);
        const int64_t len = std::max<int64_t>(1, s1 - s0);
        const float w = static_cast<float>(len) / static_cast<float>(limit);
        const float f = std::clamp(static_cast<float>(used - s0) / static_cast<float>(len), 0.0f, 1.0f);
        out.push_back(MeterSegment{s0, s1, w, f});
    }
    return out;
}

int UsageCheckins::due(const CategoryRule& svc, int64_t used_sec, const std::string& day_bucket) {
    const int marks = marks_reached(used_sec, svc.checkin_every_sec, svc.daily_limit_sec);
    auto [it, first_look] = seen_.try_emplace(svc.id);
    Seen& s = it->second;
    if (first_look || s.day != day_bucket || s.every_sec != svc.checkin_every_sec) {
        s.day = day_bucket;
        s.every_sec = svc.checkin_every_sec;
        s.answered = marks;
        return 0;
    }
    return marks > s.answered ? marks : 0;
}

void UsageCheckins::acknowledge(const std::string& service_id, int mark) {
    if (auto it = seen_.find(service_id); it != seen_.end()) {
        it->second.answered = std::max(it->second.answered, mark);
    }
}

GuardPrompt GuardEngine::checkin_prompt(const CategoryRule& svc, int64_t used_sec) {
    GuardPrompt p{};
    p.checkin = true;
    p.title = svc.name;
    const int64_t limit = std::max(0, svc.daily_limit_sec);
    p.meta = format_min_ratio(used_sec, limit);
    const int64_t left = std::max<int64_t>(0, limit / 60 - used_sec / 60);
    p.message = (left == 1) ? "1 minute left today." : (std::to_string(left) + " minutes left today.");
    p.meter_used_sec = std::clamp<int64_t>(used_sec, 0, limit);
    p.meter_limit_sec = limit;
    p.meter_step_sec = std::max(0, svc.checkin_every_sec);
    return p;
}

GuardPrompt GuardEngine::block_prompt(const GuardDecision& dec, const std::string& title, const ActiveSession& session,
                                      int checkin_every_sec, const std::string& muted_note) {
    GuardPrompt p{};
    p.title = title;
    // A service matched only by a window title says so: that is the match a user may not expect
    std::string title_note;
    if ((dec.source == "quota" || dec.source == "quota-focus") && dec.service_match.kind == MatchKind::Title) {
        title_note = "Counted by its window title (\xE2\x80\x9C" + dec.service_match.text + "\xE2\x80\x9D).";
    }
    const auto with_note = [&](std::string m) {
        if (!title_note.empty()) m += (m.empty() ? "" : " ") + title_note;
        if (!muted_note.empty()) m += (m.empty() ? "" : " ") + muted_note;
        return m;
    };
    if (dec.source == "quota") {
        if (dec.quota_limit_sec <= 0) {
            p.message = with_note("Always blocked by its limit.");
        } else {
            p.meta = format_min_ratio(dec.quota_used_sec, dec.quota_limit_sec);
            p.message = with_note("Daily limit reached.");
            p.meter_used_sec = std::clamp<int64_t>(dec.quota_used_sec, 0, dec.quota_limit_sec);
            p.meter_limit_sec = dec.quota_limit_sec;
            p.meter_step_sec = std::max(0, checkin_every_sec);
        }
        return p;
    }
    // Focus-block reasons: the strictness goes on the title line unless the reason already names it
    const std::string level = strictness_label(session.strictness);
    if (session.active && dec.reason.find(level) == std::string::npos) p.meta = level;
    p.message = with_note(dec.reason);
    return p;
}

std::optional<MatchedService> GuardEngine::find_matching_service(const std::vector<CategoryRule>& rules,
                                                                 const GuardTarget& target) {
    return rule_match::find(rules, target);
}

bool GuardEngine::is_system_safe_app(const std::string& app_exe) {
    const std::string e = text::to_lower_ascii(app_exe);
    return contains_any(e, {"lucent.exe", "explorer.exe", "taskmgr.exe", "searchhost.exe",
                            "shellexperiencehost.exe", "startmenuexperiencehost.exe",
                            "lockapp.exe", "dwm.exe", "csrss.exe", "applicationframehost.exe",
                            "systemsettings.exe"});
}

bool GuardEngine::is_utility_target(const GuardTarget& target) {
    const std::string e = text::to_lower_ascii(target.app_exe);
    const std::string d = text::to_lower_ascii(target.domain);
    const std::string t = text::to_lower_ascii(target.window_title);
    // Android names mail, maps, calendar and banking apps by package
    for (const char* id : {"com.google.android.gm", "com.google.android.apps.maps", "com.google.android.calendar",
                           "com.samsung.android.email.provider", "com.yahoo.mobile.client.android.mail",
                           "ch.protonmail.android"}) {
        if (target.package == id) return true;
    }
    return contains_any(e, {"calc", "calculator", "outlook", "thunderbird", "phoneexperiencehost", "notepad.exe",
                            "bank", "paypal"}) ||
           contains_any(d, {"mail.google.com", "calendar.google.com", "maps.google.com",
                            "outlook.live.com", "outlook.office.com", "bank", "chase.com", "paypal.com"}) ||
           contains_any(t, {"maps", "calendar", "inbox", "banking", "calculator", "transit"});
}

bool GuardEngine::is_browser_target(const GuardTarget& target) {
    const std::string e = text::to_lower_ascii(target.app_exe);
    return e == "browser" || ActivityTracker::is_browser_exe(e);
}

bool GuardEngine::is_web_target(const GuardTarget& target) {
    if (!target.url.empty() || !target.domain.empty()) return true;
    return is_browser_target(target);
}

std::string GuardEngine::session_context_cluster(const ActiveSession& session) {
    if (!session.active) return "general";
    if (!session.context_cluster.empty()) return session.context_cluster;
    return !session.title.empty() ? session.title : "general";
}

std::string GuardEngine::build_cache_target(const GuardTarget& target) {
    if (!target.url.empty()) {
        std::string u = target.url;
        const size_t hash = u.find('#');
        if (hash != std::string::npos) u.resize(hash);
        return target.window_title.empty() ? u : (u + " " + target.window_title);
    }
    if (!target.domain.empty()) {
        return target.window_title.empty() ? target.domain : (target.domain + " " + target.window_title);
    }
    if (!target.window_title.empty()) {
        return target.window_title;
    }
    return target.app_exe;
}

GuardTarget GuardEngine::enrich_target(const GuardTarget& target) {
    GuardTarget enriched = target;
    // Browser windows and extension tabs share one page identity: title without "— Zen Browser" etc.
    if (is_browser_target(enriched)) {
        enriched.window_title = ActivityTracker::clean_browser_title(enriched.window_title);
    }
    // Infer domain from URL or browser title if caller didn't populate it
    if (enriched.domain.empty() && !enriched.url.empty()) {
        enriched.domain = ActivityTracker::extract_domain_from_url(enriched.url);
    }
    if (enriched.domain.empty() && !enriched.window_title.empty()) {
        enriched.domain = ActivityTracker::infer_domain_from_title(enriched.app_exe, enriched.window_title);
        if (enriched.domain.empty() && enriched.window_title.find('.') != std::string::npos) {
            enriched.domain = ActivityTracker::extract_domain_from_url(enriched.window_title);
        }
    }
    return enriched;
}

GuardEntry GuardEngine::resolve_tier3_entry(GuardEntry entry) {
    if (entry.confidence < kTier3UncertainThreshold) {
        entry.verdict = GuardVerdict::Block;
        entry.category = kUncertainCategory;
    }
    return entry;
}

GuardDecision GuardEngine::evaluate(const GuardTarget& target,
                                    const ActiveSession& session,
                                    const std::vector<CategoryRule>& rules,
                                    const std::unordered_map<std::string, int64_t>& used_sec_by_rule,
                                    const DecisionCache& cache,
                                    bool utility_unlocked,
                                    const std::unordered_set<std::string>* offline_blocked) {
    GuardDecision out{};

    // 0. Never block Lucent itself or core OS shell
    if (is_system_safe_app(target.app_exe)) {
        out.verdict = GuardVerdict::Allow;
        out.source = "system";
        out.reason = "Allowed (system application)";
        return out;
    }

    const GuardTarget enriched = enrich_target(target);

    // 1. Utility Access (30 min emergency utility unlock)
    if (utility_unlocked && is_utility_target(enriched)) {
        out.verdict = GuardVerdict::Allow;
        out.source = "utility-unlock";
        out.reason = "Allowed during Utility Access window";
        return out;
    }

    const bool strict_block_active =
        session.active && session.running &&
        (session.strictness == Strictness::L2_Focused || session.strictness == Strictness::L3_Lockdown) &&
        session.bucket == LifeBucket::Work;

    const bool browser = is_browser_target(enriched);
    // The app as activity records it: the package on Android, where a browser's app_exe is "browser"
    const std::string& app = enriched.package.empty() ? enriched.app_exe : enriched.package;

    // 1b. Per-Block App Whitelist (runs ahead of Service Quotas, Drift rules, and Tier 3/4 AI).
    // What it excludes is not blocked by that alone: it is judged below like anything else.
    if (session.active && session.running && rule_match::match_allowed(session.allowed, enriched)) {
        out.verdict = GuardVerdict::Allow;
        out.confidence = 1.0f;
        out.source = "task-whitelist";
        out.reason = "Allowed by task whitelist";
        return out;
    }

    // 1c. Browser UI pages without web content (new tab, add-ons, settings). A limit on the browser
    // app itself still counts there.
    const auto service = find_matching_service(rules, enriched);
    const bool app_limited = service && (service->match.kind == MatchKind::Exe || service->match.kind == MatchKind::Package);
    if (browser && !app_limited && enriched.url.empty() && ActivityTracker::is_browser_internal_title(enriched.window_title)) {
        out.verdict = GuardVerdict::Allow;
        out.confidence = 1.0f;
        out.source = "local-allow";
        out.reason = "Allowed (browser page)";
        return out;
    }

    const std::string ctx = session_context_cluster(session);
    const std::string cache_target = build_cache_target(enriched);
    out.cache_target = cache_target;

    // Nothing identifiable to judge: never look up, check, or cache an empty target
    if (cache_target.empty()) {
        out.verdict = GuardVerdict::Allow;
        out.confidence = 1.0f;
        out.source = "local-allow";
        out.reason = "Allowed (no window details)";
        return out;
    }

    // 2. Check cached / pinned exact-page override first if active
    const auto cached = cache.lookup(ctx, cache_target);
    if (cached.has_value() && cached->pinned) {
        out.verdict = cached->verdict;
        out.confidence = cached->confidence;
        out.source = cached->source.empty() ? "cache" : cached->source;
        out.reason = (cached->verdict == GuardVerdict::Allow)
            ? (out.source == "hydrogen" ? "Allowed on appeal for this page" : "Allowed (pinned for this block)")
            : "Blocked (pinned rule)";
        return out;
    }

    // 3. Tier 0: the matching rule's daily limit
    if (const auto& hit = service) {
        const CategoryRule* svc = &hit->service;
        int64_t used_s = 0;
        if (auto it = used_sec_by_rule.find(svc->id); it != used_sec_by_rule.end()) {
            used_s = it->second;
        }
        out.matched_service_id = svc->id;
        out.matched_service_name = svc->name;
        out.service_match = hit->match;
        out.quota_used_sec = used_s;
        out.quota_limit_sec = svc->daily_limit_sec;

        if (svc->daily_limit_sec <= 0) {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "quota";
            out.reason = svc->name + " is blocked (0 min limit)";
            return out;
        }
        if (used_s >= svc->daily_limit_sec) {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "quota";
            out.reason = svc->name + " daily limit reached (" + format_min_ratio(used_s, svc->daily_limit_sec) + ")";
            return out;
        }
        if (strict_block_active) {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "quota-focus";
            out.reason = svc->name + " blocked during " + session.title + " (" + strictness_label(session.strictness) + ")";
            return out;
        }

        out.verdict = GuardVerdict::Allow;
        out.confidence = 1.0f;
        out.source = "quota";
        out.reason = "Matched " + svc->name + " (" + format_min_ratio(used_s, svc->daily_limit_sec) + " used)";
        return out;
    }

    // 4. Active Focused / Lockdown block enforcement
    if (strict_block_active) {
        if (cached.has_value()) {
            out.verdict = cached->verdict;
            out.confidence = cached->confidence;
            out.source = cached->source.empty() ? "cache" : cached->source;
            if (cached->verdict == GuardVerdict::Block && cached->category == kUncertainCategory) {
                out.reason = "Unclear if this is on task (" +
                             std::to_string(static_cast<int>(cached->confidence * 100.0f)) + "%)";
                return out;
            }
            out.reason = (cached->verdict == GuardVerdict::Allow)
                ? ("Allowed by " + out.source + " (" + std::to_string(static_cast<int>(cached->confidence * 100.0f)) + "%)")
                : ("Blocked by " + out.source + " (" + std::to_string(static_cast<int>(cached->confidence * 100.0f)) + "%)");
            return out;
        }

        const ClassifiedActivity cls = ActivityTracker::classify(
            app, enriched.window_title, enriched.domain, enriched.url, false, rules);
        if (cls.category == "Mindless Drift") {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "tier0-drift";
            out.reason = "Mindless Drift blocked during " + session.title + " (" + strictness_label(session.strictness) + ")";
            return out;
        }
        // A Work rule allows what it names, whole sites included. Pages no rule covers go to Tier 3.
        if (cls.category == "Work" || cls.category == "System") {
            out.verdict = GuardVerdict::Allow;
            out.confidence = 1.0f;
            out.source = "local-allow";
            out.reason = "Allowed (" + cls.category + ")";
            return out;
        }

        // Ambiguous target whose Tier 3 check failed: block until Gemini is reachable (never cached)
        if (offline_blocked && offline_blocked->count(DecisionCache::normalize_key(ctx, cache_target)) > 0) {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "offline";
            out.needs_ai_check = true; // keep retrying so a successful check lifts the block
            out.reason = "Offline \xE2\x80\x94 blocked until Gemini is reachable";
            return out;
        }

        // Ambiguous app/site during Focused/Lockdown: allow locally while flagging optional async Gemini check
        out.verdict = GuardVerdict::Allow;
        out.confidence = 0.5f;
        out.source = "local-allow";
        out.needs_ai_check = true;
        out.reason = "Allowed locally (" + cls.category + "; no matching limit)";
        return out;
    }

    // 5. No active strict block and no exceeded service limit
    const ClassifiedActivity cls = ActivityTracker::classify(
        app, enriched.window_title, enriched.domain, enriched.url, false, rules);
    out.verdict = GuardVerdict::Allow;
    out.confidence = 1.0f;
    out.source = "local-allow";
    out.reason = "Allowed (" + cls.category + " — no matching limit or strict block)";
    return out;
}

std::optional<UsageSpan> GuardEngine::tick_usage_span(int64_t now_epoch_s,
                                                      const std::string& day_bucket,
                                                      const std::string& device_id,
                                                      const std::optional<MatchedService>& matched,
                                                      const std::string& app,
                                                      bool is_afk,
                                                      bool contextual_exempt) {
    if (now_epoch_s <= 0) return std::nullopt;

    if (!matched.has_value() || is_afk) {
        return finalize_open_span(now_epoch_s);
    }

    const std::string kind(match_kind_key(matched->match.kind));
    std::optional<UsageSpan> finished;
    if (has_open_span_) {
        const bool same_span = (open_span_.service_id == matched->service.id &&
                                open_span_.day_bucket == day_bucket &&
                                open_span_.contextual_exempt == contextual_exempt &&
                                open_span_.match_kind == kind &&
                                open_span_.match_text == matched->match.text &&
                                open_span_.match_app == app);
        const int64_t gap = now_epoch_s - open_span_.end_epoch_s;
        if (same_span && now_epoch_s >= open_span_.start_epoch_s && gap <= 10) {
            if (now_epoch_s > open_span_.end_epoch_s) {
                open_span_.end_epoch_s = now_epoch_s;
                span_dirty_ = true;
            }
            return std::nullopt;
        }
        finished = finalize_open_span(now_epoch_s);
    }

    has_open_span_ = true;
    open_span_ = UsageSpan{};
    open_span_.span_id = SqliteStore::generate_id("sp");
    open_span_.service_id = matched->service.id;
    open_span_.device_id = device_id;
    open_span_.day_bucket = day_bucket;
    open_span_.start_epoch_s = now_epoch_s;
    open_span_.end_epoch_s = now_epoch_s + 1;
    open_span_.contextual_exempt = contextual_exempt;
    open_span_.match_kind = kind;
    open_span_.match_text = matched->match.text;
    open_span_.match_app = app;
    flushed_end_epoch_s_ = now_epoch_s;
    span_dirty_ = true;
    return finished;
}

std::optional<UsageSpan> GuardEngine::finalize_open_span(int64_t now_epoch_s) {
    if (!has_open_span_) return std::nullopt;
    if (now_epoch_s > open_span_.end_epoch_s && (now_epoch_s - open_span_.end_epoch_s) <= 10) {
        open_span_.end_epoch_s = now_epoch_s;
    }
    UsageSpan finished = open_span_;
    has_open_span_ = false;
    span_dirty_ = false;
    flushed_end_epoch_s_ = 0;
    open_span_ = UsageSpan{};
    if (finished.end_epoch_s > finished.start_epoch_s) {
        return finished;
    }
    return std::nullopt;
}

int64_t GuardEngine::open_span_extra_seconds(const std::string& service_id, const std::string& day_bucket) const noexcept {
    if (!has_open_span_ || open_span_.contextual_exempt) return 0;
    if (open_span_.service_id != service_id || open_span_.day_bucket != day_bucket) return 0;
    return std::max<int64_t>(0, open_span_.end_epoch_s - flushed_end_epoch_s_);
}

GuardTarget GuardEngine::target_from_query(const std::string& raw, bool android) {
    GuardTarget tgt{};
    const std::string q = text::trim_ascii(raw);
    const std::string lower = text::to_lower_ascii(q);
    const bool one_word = q.find_first_of(" \t") == std::string::npos;
    if (lower.find("://") != std::string::npos) {
        tgt.url = q;
        tgt.domain = ActivityTracker::extract_domain_from_url(q);
    } else if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".exe") == 0) {
        tgt.app_exe = q;
    } else if (one_word && rule_match::looks_like_domain(q.substr(0, q.find('/')))) {
        // A bare domain or domain/path is tested as the page it names, so URL rules apply
        tgt.url = "https://" + q;
        tgt.domain = ActivityTracker::extract_domain_from_url(tgt.url);
        tgt.window_title = q;
    } else if (android && one_word && q.find('.') != std::string::npos) {
        tgt.app_exe = q;
        tgt.package = q;
    } else {
        tgt.window_title = q;
        tgt.app_exe = q;
    }
    return tgt;
}
} // namespace lucent
