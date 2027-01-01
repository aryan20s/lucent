#include "lucent/guard_engine.hpp"
#include "lucent/text_util.hpp"
#include "lucent/activity.hpp"
#include "lucent/categories.hpp"
#include "lucent/sqlite_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string_view>
#include <utility>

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
    return std::to_string(um) + " of " + std::to_string(lm) + " min";
}

// Whether one of `words` stands in `s` on its own: "bus" is in "Bus times", not in "business".
bool has_word(const std::string& s, std::initializer_list<std::string_view> words) {
    const std::string lo = text::to_lower_ascii(s);
    const auto part = [&](size_t i) { return i < lo.size() && std::isalnum(static_cast<unsigned char>(lo[i])) != 0; };
    for (const std::string_view w : words) {
        for (size_t at = lo.find(w); at != std::string::npos; at = lo.find(w, at + 1)) {
            if (!(at > 0 && part(at - 1)) && !part(at + w.size())) return true;
        }
    }
    return false;
}

// The host of a page address, without user name or port.
std::string url_host(const std::string& url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return {};
    std::string h = url.substr(scheme + 3, url.find_first_of("/?#", scheme + 3) - (scheme + 3));
    if (const size_t at = h.rfind('@'); at != std::string::npos) h.erase(0, at + 1);
    if (h.empty() || h.front() != '[') h.resize(std::min(h.find(':'), h.size()));
    return text::to_lower_ascii(h);
}

// Pages a focus block has no business judging: this computer and the local network (a router, a dev server),
// sign-in pages, and those Wi-Fi hotspots answer on. Blocking the last would keep the computer offline, and
// with it everything "blocked until Gemini is reachable".
bool is_infrastructure_page(const std::string& url) {
    static const std::unordered_set<std::string> kHosts = {
        "accounts.google.com", "login.microsoftonline.com", "login.microsoft.com", "login.live.com", "appleid.apple.com",
        "captive.apple.com", "msftconnecttest.com", "www.msftconnecttest.com", "detectportal.firefox.com", "neverssl.com",
        "connectivitycheck.gstatic.com"};
    const std::string h = url_host(url);
    if (h.empty()) return false;
    if (kHosts.count(h) > 0 || h == "[::1]" || h.find('.') == std::string::npos) return true; // "localhost", "router"
    for (const char* tail : {".localhost", ".local", ".lan", ".home.arpa", ".internal"}) if (h.ends_with(tail)) return true;
    if (h.find_first_not_of("0123456789.") != std::string::npos) return false; // a name: "10.example.com"
    const int a = std::atoi(h.c_str()), b = std::atoi(h.c_str() + h.find('.') + 1);
    return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) || (a == 169 && b == 254);
}

// What the block itself opens when it starts: its page (and what lies under it), app, file or package.
bool is_launch_target(const std::string& launch_target, const GuardTarget& t) {
    std::string want = text::to_lower_ascii(text::trim_ascii(launch_target));
    std::erase(want, '"');
    if (want.empty()) return false;
    if (want.starts_with("http://") || want.starts_with("https://")) {
        const auto plain = [](std::string u) {
            u.erase(0, u.find("://") == std::string::npos ? 0 : u.find("://") + 3);
            if (u.starts_with("www.")) u.erase(0, 4);
            u.resize(std::min(u.find('#'), u.size()));
            while (!u.empty() && u.back() == '/') u.pop_back();
            return u;
        };
        const std::string page = plain(want), at = plain(text::to_lower_ascii(t.url));
        if (at.empty() || !at.starts_with(page)) return false;
        // A bare site opens only its front page: it must not let the whole site through
        return at.size() == page.size() || (page.find('/') != std::string::npos && std::string_view("/?&").find(at[page.size()]) != std::string_view::npos);
    }
    if (!t.package.empty()) return want == text::to_lower_ascii(t.package);
    if (const size_t args = want.find(".exe "); args != std::string::npos) want.resize(args + 4);
    const std::string file = want.substr(want.find_last_of("\\/") + 1);
    if (file.ends_with(".exe")) return !GuardEngine::is_browser_target(t) && (file == text::to_lower_ascii(t.app_exe) || file == text::to_lower_ascii(t.terminal));
    return file.size() > 4 && file.find('.') != std::string::npos && text::to_lower_ascii(t.window_title).find(file) != std::string::npos;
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
    if (dec.source == "quota" && dec.service_match.kind == MatchKind::Title) {
        title_note = "Counted by its window title (\xE2\x80\x9C" + dec.service_match.text + "\xE2\x80\x9D).";
    }
    const auto with_note = [&](std::string m) {
        for (const std::string& note : {title_note, muted_note}) {
            if (note.empty()) continue;
            // Reasons are written without a full stop: they get one before another sentence
            if (!m.empty()) m += std::string_view(".!?").find(m.back()) == std::string_view::npos ? ". " : " ";
            m += note;
        }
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

bool GuardEngine::decided_by_app_rule(const GuardDecision& dec, const std::vector<CategoryRule>& rules, const GuardTarget& target) {
    RuleMatch m = dec.service_match; // a limit on the browser may count a page that has a rule of its own
    if (dec.source == "tier0-drift" || !m) rule_match::first_rule(rules, target, &m);
    return m.kind == MatchKind::Exe || m.kind == MatchKind::Package;
}

bool GuardEngine::is_system_safe_app(const std::string& app_exe) {
    static const std::unordered_set<std::string> kAlso = {
        "dwm.exe", "csrss.exe", "applicationframehost.exe",
        // Sign-in prompts, typing aids, accessibility and screenshots
        "logonui.exe", "consent.exe", "credentialuibroker.exe", "textinputhost.exe", "tabtip.exe", "osk.exe", "magnify.exe",
        "msiexec.exe", "openwith.exe", "pickerhost.exe", "searchapp.exe", "sechealthui.exe", "securityhealthhost.exe", "werfault.exe",
        "narrator.exe", "voiceaccess.exe", "livecaptions.exe", "snippingtool.exe", "screenclippinghost.exe", "screensketch.exe",
        // Password managers: being locked out of one locks out of everything else
        "1password.exe", "bitwarden.exe", "keepass.exe", "keepassxc.exe", "lastpass.exe", "dashlane.exe", "enpass.exe",
        "nordpass.exe", "proton pass.exe", "protonpass.exe", "com.x8bit.bitwarden", "com.onepassword.android",
        "com.agilebits.onepassword", "com.lastpass.lpandroid", "com.dashlane", "proton.android.pass", "com.kunzisoft.keepass.free",
        "com.kunzisoft.keepass.libre", "keepass2android.keepass2android", "io.enpass.app", "com.nordpass.android.app.password.manager"};
    return ActivityTracker::is_shell_exe(app_exe) || kAlso.count(text::to_lower_ascii(app_exe)) > 0;
}

// What may be needed in an emergency, told by app or site, or by a word: too much is let through rather
// than too little.
bool GuardEngine::is_utility_target(const GuardTarget& target) {
    for (const std::string* s : {&target.window_title, &target.url, &target.domain}) {
        if (text::to_lower_ascii(*s).find("maps") != std::string::npos || has_word(*s, {"metro", "bus", "buses"})) return true;
    }
    if (has_word(target.window_title, {"calendar", "inbox", "banking", "transit", "emergency", "hospital", "ambulance", "pharmacy"})) return true;
    if (is_web_target(target)) {
        const std::string host = text::to_lower_ascii(target.domain);
        if (host.empty()) return false;
        const auto on = [&](std::string_view site) {
            return host == site || (host.size() > site.size() && host.ends_with(site) && host[host.size() - site.size() - 1] == '.');
        };
        for (const char* site : {"mail.google.com", "outlook.live.com", "outlook.office.com", "outlook.office365.com",
                                 "mail.yahoo.com", "mail.proton.me", "calendar.google.com", "calendar.proton.me",
                                 "openstreetmap.org", "citymapper.com",
                                 "moovitapp.com", "transitapp.com", "chase.com", "paypal.com"}) {
            if (on(site)) return true;
        }
        // "hdfcbank.com", "bankofamerica.com": a name in the address that starts or ends with "bank"
        for (size_t at = 0; at < host.size();) {
            const size_t dot = std::min(host.find('.', at), host.size());
            const std::string_view label = std::string_view(host).substr(at, dot - at);
            if (dot < host.size() && (label.starts_with("bank") || label.ends_with("bank"))) return true;
            at = dot + 1;
        }
        return false;
    }
    const std::string app = text::to_lower_ascii(!target.package.empty() ? target.package : target.app_exe);
    if (!target.package.empty()) {
        // Android names mail, maps, calendar and banking apps by package
        return contains_any(app, {"com.google.android.gm", ".maps", ".calendar", ".email", "android.mail", "protonmail",
                                  "outlook", "thunderbird", "calculator", "citymapper", "moovit", "transit", "com.waze",
                                  "bank", "paypal"});
    }
    static const std::unordered_set<std::string> kApps = {
        "calc.exe", "calculator.exe", "calculatorapp.exe", "win32calc.exe", "outlook.exe", "olk.exe", "hxoutlook.exe",
        "hxcalendarappimm.exe", "thunderbird.exe", "phoneexperiencehost.exe", "notepad.exe", "maps.exe"};
    return kApps.count(app) > 0 || contains_any(app, {"bank", "paypal"});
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
    // Two apps can show the same title ("Settings"): a verdict is of one app's window
    if (!target.window_title.empty()) {
        return (is_browser_target(target) || target.app_exe.empty()) ? target.window_title : target.app_exe + " | " + target.window_title;
    }
    return target.app_exe;
}

std::string GuardEngine::once_scope(const ActiveSession& session, const std::string& day_bucket) {
    return session.active ? "block:" + std::to_string(session.started_epoch_s) : "day:" + day_bucket;
}

std::string GuardEngine::appeal_target(const GuardTarget& target, const std::string& cache_target) {
    const std::string& app = !target.package.empty() ? target.package : target.app_exe;
    return is_web_target(target) || app.empty() ? cache_target : app;
}

bool GuardEngine::list_approval(SqliteStore& db, DecisionCache& cache, const ActiveSession& session, const GuardTarget& target) {
    if (!session.active || session.task_id.empty()) return false;
    const GuardTarget t = enrich_target(target);
    const std::string ctx = session_context_cluster(session), key = build_cache_target(t);
    const std::string wide = t.url.empty() ? appeal_target(t, key) : DecisionCache::page_of(key);
    const auto e = cache.lookup(ctx, wide);
    if (!e || !e->pinned || e->verdict != GuardVerdict::Allow || !e->once.empty() || (e->source != "helium" && e->source != "hydrogen") ||
        !db.allow_for_task(session.task_id, t)) return false;
    const std::string page = DecisionCache::normalize_key(ctx, wide);
    for (const GuardEntry& x : cache.list_entries(cache.size())) { // with every title the page was approved under
        if (x.pinned && DecisionCache::normalize_key(x.context_cluster, DecisionCache::page_of(x.target)) == page) cache.remove(x.context_cluster, x.target, &db);
    }
    return true;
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
    }
    return enriched;
}

bool BlockLog::is_new(const std::string& key, int64_t now_epoch_s) {
    std::erase_if(seen_, [&](const auto& kv) { return now_epoch_s - kv.second > kGapSec; });
    return !std::exchange(seen_[key], now_epoch_s);
}

GuardEntry GuardEngine::resolve_tier3_entry(GuardEntry entry) {
    if (entry.confidence < kTier3UncertainThreshold) {
        entry.verdict = GuardVerdict::Block;
        entry.category = kUncertainCategory;
    }
    return entry;
}

// Asked in this order; the first that knows decides:
//   always allowed (Windows itself, Utility Access, the block's whitelist, the browser's own pages)
//   an approved appeal
//   the daily limit
//   outside a guarding block: allowed
//   what the block opens itself, and sign-in and local pages
//   the saved verdict, drift, the block's own kind of app or site
//   Gemini, allowed while it is asked and blocked while it cannot be
GuardDecision GuardEngine::evaluate(const GuardTarget& target,
                                    const ActiveSession& session,
                                    const std::vector<CategoryRule>& rules,
                                    const std::unordered_map<std::string, int64_t>& used_sec_by_rule,
                                    const DecisionCache& cache,
                                    bool utility_unlocked,
                                    const std::unordered_set<std::string>* offline_blocked) {
    GuardDecision out{};
    const auto decide = [&out](GuardVerdict v, std::string source, std::string reason, float confidence = 1.0f) {
        out.verdict = v;
        out.source = std::move(source);
        out.reason = std::move(reason);
        out.confidence = confidence;
        return out;
    };
    constexpr GuardVerdict kAllow = GuardVerdict::Allow, kBlock = GuardVerdict::Block;
    const auto percent = [](float c) { return " (" + std::to_string(static_cast<int>(c * 100.0f)) + "%)"; };

    if (is_system_safe_app(target.app_exe)) return decide(kAllow, "system", "Allowed (system application)");
    const GuardTarget t = enrich_target(target);
    if (utility_unlocked && is_utility_target(t)) return decide(kAllow, "utility-unlock", "Allowed during Utility Access window");

    const bool guarding = session_guards(session);
    // What the whitelist excludes is not blocked by that alone: it is judged below like anything else
    if (session.active && (session.running || guarding) && rule_match::match_allowed(session.allowed, t)) {
        return decide(kAllow, "task-whitelist", "Allowed by task whitelist");
    }

    // New tab, add-ons, settings. A limit on the browser app itself still counts there.
    const auto service = find_matching_service(rules, t);
    const bool app_limited = service && (service->match.kind == MatchKind::Exe || service->match.kind == MatchKind::Package);
    if (is_browser_target(t) && !app_limited && t.url.empty() && ActivityTracker::is_browser_internal_title(t.window_title)) {
        return decide(kAllow, "local-allow", "Allowed (browser page)");
    }

    // Nothing identifiable to judge: never look up, check, or cache an empty target
    const std::string ctx = session_context_cluster(session);
    out.cache_target = build_cache_target(t);
    if (out.cache_target.empty()) return decide(kAllow, "local-allow", "Allowed (no window details)");

    const auto cached = cache.lookup(ctx, out.cache_target);
    // An appeal is approved for the page: its title may change (a counter, a playing song) without undoing it
    // So may an app's window, which an appeal allows whatever it shows
    const std::string wider = t.url.empty() ? appeal_target(t, out.cache_target) : DecisionCache::page_of(out.cache_target);
    const auto pinned = (cached && cached->pinned) || wider == out.cache_target ? cached : cache.lookup(ctx, wider);
    if (pinned && pinned->pinned) {
        const std::string source = pinned->source.empty() ? "cache" : pinned->source;
        return decide(pinned->verdict, source, pinned->verdict == kBlock ? "Blocked (pinned rule)"
                                             : source == "helium" || source == "hydrogen" /* approved before the model changed */ ? (is_web_target(t) ? "Allowed on appeal for this page" : "Allowed on appeal") : "Allowed (pinned for this block)", pinned->confidence);
    }

    if (service) {
        const CategoryRule& svc = service->service;
        const auto used = used_sec_by_rule.find(svc.id);
        out.matched_service_id = svc.id;
        out.matched_service_name = svc.name;
        out.service_match = service->match;
        out.quota_used_sec = used != used_sec_by_rule.end() ? used->second : 0;
        out.quota_limit_sec = svc.daily_limit_sec;
        const std::string ratio = format_min_ratio(out.quota_used_sec, svc.daily_limit_sec);
        if (svc.daily_limit_sec <= 0) return decide(kBlock, "quota", svc.name + " is blocked (0 min limit)");
        if (out.quota_used_sec >= svc.daily_limit_sec) return decide(kBlock, "quota", svc.name + " daily limit reached (" + ratio + ")");
        if (!guarding) return decide(kAllow, "quota", "Matched " + svc.name + " (" + ratio + " used)");
    }

    // The app as activity records it: the package on Android, where a browser's app_exe is "browser"
    const ClassifiedActivity cls = ActivityTracker::classify(rule_match::activity_app(t), t.window_title, t.domain, t.url, false, rules);
    if (!guarding) return decide(kAllow, "local-allow", "Allowed (" + cls.category + ", no matching limit or strict block)");

    if (is_launch_target(session.launch_target, t)) return decide(kAllow, "local-allow", "Allowed (opened by this block)");
    if (is_infrastructure_page(t.url)) return decide(kAllow, "local-allow", "Allowed (sign-in or local page)");

    if (cached) {
        const std::string source = cached->source.empty() ? "cache" : cached->source;
        return decide(cached->verdict, source,
                      (cached->verdict == kAllow ? "Allowed by " + source
                       : cached->category == kUncertainCategory ? std::string("Unclear if this is on task") : std::string("Not on task")) + percent(cached->confidence),
                      cached->confidence);
    }

    // A limit names a whole site and matches before the drift rules, so those are looked at on their own
    const bool drift = cls.category == categories::kDrift || (service && std::any_of(rules.begin(), rules.end(), [&](const CategoryRule& r) {
        if (r.category != categories::kDrift) return false;
        const RuleMatch m = rule_match::match(r.rules, t);
        return m && (m.inner || !service->match.inner); // not the browser's own rule, for a page that has one
    }));
    if (drift) return decide(kBlock, "tier0-drift", "Mindless Drift blocked during " + session.title + " (" + strictness_label(session.strictness) + ")");

    // A rule for the browser itself says nothing about the page in it, so that is checked like any other
    RuleMatch by;
    rule_match::first_rule(rules, t, &by);
    const bool whole_browser = is_browser_target(t) && by && !by.inner;
    // A rule of the block's own kind allows what it names, whole sites included, unless it has a limit
    const bool own_kind = session.bucket == LifeBucket::Work ? cls.category == "Work" : (cls.category != "Uncategorized" && cls.bucket == session.bucket);
    if (!whole_browser && (cls.category == "System" || (own_kind && !service))) return decide(kAllow, "local-allow", "Allowed (" + cls.category + ")");

    out.needs_ai_check = true; // while blocked too, so the first check that succeeds lifts it
    if (offline_blocked && offline_blocked->count(DecisionCache::normalize_key(ctx, out.cache_target)) > 0) {
        return decide(kBlock, "offline", "Offline \xE2\x80\x94 blocked until Gemini is reachable");
    }
    return decide(kAllow, "local-allow", "Allowed locally (" + cls.category + (service ? "; within its daily limit)" : "; no matching limit)"), 0.5f);
}

std::optional<UsageSpan> GuardEngine::tick_usage_span(int64_t now_epoch_s,
                                                      const std::string& day_bucket,
                                                      const std::string& device_id,
                                                      const std::optional<MatchedService>& matched,
                                                      const std::string& app,
                                                      bool is_afk,
                                                      bool contextual_exempt,
                                                      int64_t idle_sec) {
    if (now_epoch_s <= 0) return std::nullopt;

    if (!matched.has_value() || is_afk) {
        return finalize_open_span(now_epoch_s, is_afk ? idle_sec : 0);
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

std::optional<UsageSpan> GuardEngine::finalize_open_span(int64_t now_epoch_s, int64_t idle_sec) {
    if (!has_open_span_) return std::nullopt;
    if (now_epoch_s > open_span_.end_epoch_s && (now_epoch_s - open_span_.end_epoch_s) <= 10) {
        open_span_.end_epoch_s = now_epoch_s;
    }
    // Part of it may be stored already, so a second stays to put in its place
    if (idle_sec > 0) open_span_.end_epoch_s = std::clamp(now_epoch_s - idle_sec, open_span_.start_epoch_s + 1, std::max(open_span_.start_epoch_s + 1, open_span_.end_epoch_s));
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
