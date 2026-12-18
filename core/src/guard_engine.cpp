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

std::string strip_exe_suffix(std::string s) {
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".exe") == 0) {
        s.resize(s.size() - 4);
    }
    return s;
}

std::string normalize_token(std::string tok) {
    tok = text::to_lower_ascii(std::move(tok));
    // Strip http:// or https:// and www.
    if (tok.rfind("https://", 0) == 0) tok = tok.substr(8);
    else if (tok.rfind("http://", 0) == 0) tok = tok.substr(7);
    if (tok.rfind("www.", 0) == 0) tok = tok.substr(4);
    while (!tok.empty() && (tok.front() == '/' || tok.front() == '.' || tok.front() == '(' || tok.front() == '"')) {
        tok.erase(tok.begin());
    }
    while (!tok.empty() && (tok.back() == '/' || tok.back() == ')' || tok.back() == '"' || tok.back() == ',' || tok.back() == ';')) {
        tok.pop_back();
    }
    return tok;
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

int UsageCheckins::due(const ServiceGroup& svc, int64_t used_sec, const std::string& day_bucket) {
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

GuardPrompt GuardEngine::checkin_prompt(const ServiceGroup& svc, int64_t used_sec) {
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
    const auto with_note = [&](std::string m) {
        if (!muted_note.empty()) m += (m.empty() ? "" : " ") + muted_note;
        return m;
    };
    if (dec.source == "quota") {
        if (dec.quota_limit_sec <= 0) {
            p.message = with_note("Always blocked by its service limit.");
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

std::vector<std::string> GuardEngine::parse_token_list(const std::string& raw) {
    std::vector<std::string> tokens;
    std::string cur;
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        // Split on commas, semicolons, pipes, whitespace, or UTF-8 middle dot (0xC2 0xB7)
        const bool is_middot = (c == 0xC2 && i + 1 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xB7);
        if (is_middot) {
            ++i;
        }
        if (is_middot || c == ',' || c == ';' || c == '|' || std::isspace(c)) {
            const std::string norm = normalize_token(cur);
            if (norm.size() >= 2 && norm != "on-task" && norm != "free" && norm != "android") {
                tokens.push_back(norm);
            }
            cur.clear();
        } else {
            cur.push_back(static_cast<char>(c));
        }
    }
    const std::string norm = normalize_token(cur);
    if (norm.size() >= 2 && norm != "on-task" && norm != "free" && norm != "android") {
        tokens.push_back(norm);
    }
    return tokens;
}

std::vector<std::string> GuardEngine::parse_service_tokens(const ServiceGroup& group) {
    auto tokens = parse_token_list(group.links_summary);
    if (tokens.empty() && !group.name.empty()) {
        tokens = parse_token_list(group.name);
    }
    return tokens;
}

bool GuardEngine::matches_token_list(const std::string& raw, const GuardTarget& target) {
    const auto tokens = parse_token_list(raw);
    if (tokens.empty()) return false;

    const std::string exe = text::to_lower_ascii(target.app_exe);
    const std::string exe_base = strip_exe_suffix(exe);
    const std::string dom = text::to_lower_ascii(target.domain);
    const std::string url = text::to_lower_ascii(target.url);
    const std::string title = text::to_lower_ascii(target.window_title);

    for (const auto& tok : tokens) {
        if (tok.empty()) continue;
        // URL path pattern (e.g., "youtube.com/shorts" or "instagram.com/reels")
        if (tok.find('/') != std::string::npos) {
            if ((!url.empty() && url.find(tok) != std::string::npos) ||
                (!title.empty() && title.find(tok) != std::string::npos)) {
                return true;
            }
            // Match "shorts" in YouTube title if pattern is youtube.com/shorts
            if (tok.find("shorts") != std::string::npos &&
                (dom.find("youtube") != std::string::npos || title.find("youtube") != std::string::npos) &&
                title.find("shorts") != std::string::npos) {
                return true;
            }
            continue;
        }
        // Executable pattern (e.g., "discord.exe" or "discord")
        const std::string tok_base = strip_exe_suffix(tok);
        if (!exe.empty() && (exe == tok || exe_base == tok_base)) {
            return true;
        }
        // Domain match (e.g., "x.com" matches "x.com" or "mobile.x.com")
        if (!dom.empty()) {
            if (dom == tok) return true;
            if (dom.size() > tok.size() + 1 &&
                dom.compare(dom.size() - tok.size(), tok.size(), tok) == 0 &&
                dom[dom.size() - tok.size() - 1] == '.') {
                return true;
            }
            if (tok.find('.') == std::string::npos && dom.find(tok) != std::string::npos) {
                return true;
            }
        }
        // URL substring match
        if (!url.empty() && url.find(tok) != std::string::npos) {
            return true;
        }
        // Window title match (avoid 2-char accidental collisions; require >= 3 chars or domain token)
        if (!title.empty() && (tok.size() >= 4 || tok.find('.') != std::string::npos)) {
            if (title.find(tok) != std::string::npos) {
                return true;
            }
            if (tok.find('.') != std::string::npos) {
                // Match domain stem like "reddit" from "reddit.com" in browser title
                const std::string stem = tok.substr(0, tok.find('.'));
                if (stem.size() >= 4 && title.find(stem) != std::string::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool GuardEngine::matches_service(const ServiceGroup& group, const GuardTarget& target) {
    if (!group.links_summary.empty()) {
        if (matches_token_list(group.links_summary, target)) return true;
    }
    if (parse_token_list(group.links_summary).empty() && !group.name.empty()) {
        return matches_token_list(group.name, target);
    }
    return false;
}

std::optional<ServiceGroup> GuardEngine::find_matching_service(const std::vector<ServiceGroup>& services,
                                                               const GuardTarget& target) {
    for (const auto& svc : services) {
        if (matches_service(svc, target)) {
            return svc;
        }
    }
    return std::nullopt;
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
    return contains_any(e, {"calc", "calculator", "outlook", "thunderbird", "phoneexperiencehost", "notepad.exe"}) ||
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
                                    const std::vector<ServiceGroup>& services,
                                    const std::unordered_map<std::string, int64_t>& used_sec_by_service,
                                    const std::vector<CategoryRule>& user_rules,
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

    // 1b. Per-Block App Whitelist (runs ahead of Service Quotas, Drift rules, and Tier 3/4 AI).
    // A browser executable never whitelists the whole web: pages are judged one by one.
    // Domain, URL and title entries (e.g. "wikipedia.org") still apply to browser pages.
    if (session.active && session.running && !session.allowed_apps.empty()) {
        GuardTarget wl_target = enriched;
        if (browser) wl_target.app_exe.clear();
        if (matches_token_list(session.allowed_apps, wl_target)) {
            out.verdict = GuardVerdict::Allow;
            out.confidence = 1.0f;
            out.source = "task-whitelist";
            out.reason = "Allowed by task whitelist";
            return out;
        }
    }

    // 1c. Browser UI pages without web content (new tab, add-ons, settings)
    if (browser && enriched.url.empty() && ActivityTracker::is_browser_internal_title(enriched.window_title)) {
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

    // 3. Tier 0: Match against user's real Daily Service Quotas
    if (auto svc = find_matching_service(services, enriched)) {
        int64_t used_s = 0;
        if (auto it = used_sec_by_service.find(svc->id); it != used_sec_by_service.end()) {
            used_s = it->second;
        }
        out.matched_service_id = svc->id;
        out.matched_service_name = svc->name;
        out.quota_used_sec = used_s;
        out.quota_limit_sec = svc->daily_limit_sec;

        const bool on_task_exempt = svc->exempt_when_on_task && cached.has_value() && cached->verdict == GuardVerdict::Allow;
        if (svc->daily_limit_sec <= 0 && !on_task_exempt) {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "quota";
            out.reason = svc->name + " is blocked (0 min limit)";
            return out;
        }
        if (used_s >= svc->daily_limit_sec && !on_task_exempt) {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "quota";
            out.reason = svc->name + " daily limit reached (" + format_min_ratio(used_s, svc->daily_limit_sec) + ")";
            return out;
        }
        if (strict_block_active && !on_task_exempt) {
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
            enriched.app_exe, enriched.window_title, enriched.domain, enriched.url, false, user_rules);
        if (cls.category == "Mindless Drift") {
            out.verdict = GuardVerdict::Block;
            out.confidence = 1.0f;
            out.source = "tier0-drift";
            out.reason = "Mindless Drift blocked during " + session.title + " (" + strictness_label(session.strictness) + ")";
            return out;
        }
        // Built-in "Work" sites (Wikipedia, GitHub, ...) host off-task pages too, so web pages go to
        // Tier 3 for a relevance check. User-defined rules and desktop Work apps still allow locally.
        const bool web = is_web_target(enriched);
        if ((cls.category == "Work" && (!web || cls.user_rule)) || cls.category == "System") {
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
        out.reason = "Allowed locally (" + cls.category + "; no matching service limit)";
        return out;
    }

    // 5. No active strict block and no exceeded service limit
    const ClassifiedActivity cls = ActivityTracker::classify(
        enriched.app_exe, enriched.window_title, enriched.domain, enriched.url, false, user_rules);
    out.verdict = GuardVerdict::Allow;
    out.confidence = 1.0f;
    out.source = "local-allow";
    out.reason = "Allowed (" + cls.category + " — no matching service limit or strict block)";
    return out;
}

std::optional<UsageSpan> GuardEngine::tick_usage_span(int64_t now_epoch_s,
                                                      const std::string& day_bucket,
                                                      const std::string& device_id,
                                                      const std::optional<ServiceGroup>& matched_service,
                                                      bool is_afk,
                                                      bool contextual_exempt) {
    if (now_epoch_s <= 0) return std::nullopt;

    if (!matched_service.has_value() || is_afk) {
        return finalize_open_span(now_epoch_s);
    }

    if (has_open_span_) {
        const bool same_svc = (open_span_.service_id == matched_service->id &&
                               open_span_.day_bucket == day_bucket &&
                               open_span_.contextual_exempt == contextual_exempt);
        const int64_t gap = now_epoch_s - open_span_.end_epoch_s;
        if (same_svc && gap >= 0 && gap <= 10) {
            if (now_epoch_s > open_span_.end_epoch_s) {
                open_span_.end_epoch_s = now_epoch_s;
                span_dirty_ = true;
            }
            return std::nullopt;
        }
        auto finished = finalize_open_span(now_epoch_s);
        has_open_span_ = true;
        open_span_ = UsageSpan{};
        open_span_.span_id = SqliteStore::generate_id("sp");
        open_span_.service_id = matched_service->id;
        open_span_.device_id = device_id;
        open_span_.day_bucket = day_bucket;
        open_span_.start_epoch_s = now_epoch_s;
        open_span_.end_epoch_s = now_epoch_s + 1;
        open_span_.contextual_exempt = contextual_exempt;
        flushed_end_epoch_s_ = now_epoch_s;
        span_dirty_ = true;
        return finished;
    }

    has_open_span_ = true;
    open_span_ = UsageSpan{};
    open_span_.span_id = SqliteStore::generate_id("sp");
    open_span_.service_id = matched_service->id;
    open_span_.device_id = device_id;
    open_span_.day_bucket = day_bucket;
    open_span_.start_epoch_s = now_epoch_s;
    open_span_.end_epoch_s = now_epoch_s + 1;
    open_span_.contextual_exempt = contextual_exempt;
    flushed_end_epoch_s_ = now_epoch_s;
    span_dirty_ = true;
    return std::nullopt;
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

GuardTarget GuardEngine::target_from_query(const std::string& raw) {
    GuardTarget tgt{};
    const std::string lower = text::to_lower_ascii(raw);
    if (lower.find("://") != std::string::npos) {
        tgt.url = raw;
        tgt.domain = ActivityTracker::extract_domain_from_url(raw);
        tgt.window_title = raw;
    } else if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".exe") == 0) {
        tgt.app_exe = raw;
        tgt.window_title = raw;
    } else {
        tgt.window_title = raw;
        tgt.domain = ActivityTracker::extract_domain_from_url(raw);
        if (tgt.domain.empty()) tgt.app_exe = raw;
    }
    return tgt;
}
} // namespace lucent
