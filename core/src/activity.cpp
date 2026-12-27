#include "lucent/activity.hpp"
#include "lucent/rule_match.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace lucent {

namespace {

bool contains_any(const std::string& haystack, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (n && *n && haystack.find(n) != std::string::npos) return true;
    }
    return false;
}

std::string strip_www(std::string d) {
    if (d.rfind("www.", 0) == 0 && d.size() > 4) {
        return d.substr(4);
    }
    return d;
}

using text::to_lower_ascii;

std::string trim_copy(const std::string& s) {
    return text::trim_ascii(s);
}

} // namespace

bool ActivityTracker::is_browser_exe(const std::string& app_exe) {
    static const std::unordered_set<std::string> kBrowsers = {
        "chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe", "vivaldi.exe", "arc.exe", "zen.exe",
        "waterfox.exe", "librewolf.exe", "chromium.exe", "floorp.exe", "thorium.exe", "helium.exe"};
    return kBrowsers.count(to_lower_ascii(app_exe)) > 0;
}

bool ActivityTracker::is_shell_exe(const std::string& app_exe) {
    static const std::unordered_set<std::string> kShell = {
        "lucent.exe", "explorer.exe", "searchhost.exe", "shellexperiencehost.exe", "startmenuexperiencehost.exe",
        "taskmgr.exe", "lockapp.exe", "systemsettings.exe"};
    return kShell.count(to_lower_ascii(app_exe)) > 0;
}

std::string ActivityTracker::extract_domain_from_url(const std::string& url) {
    if (url.empty()) return {};
    std::string u = trim_copy(url);
    const size_t scheme = u.find("://");
    size_t start = (scheme != std::string::npos) ? (scheme + 3) : 0;
    size_t end = u.find_first_of("/:?#", start);
    std::string host = to_lower_ascii(u.substr(start, end == std::string::npos ? std::string::npos : end - start));
    // Strip user@ if present
    if (const size_t at = host.rfind('@'); at != std::string::npos) {
        host = host.substr(at + 1);
    }
    if (host.empty() || host.find('.') == std::string::npos) {
        if (host == "localhost") return host;
        return {};
    }
    return strip_www(host);
}

std::string ActivityTracker::clean_browser_title(const std::string& window_title) {
    static const char* kBrowserNames[] = {
        "zen browser", "zen", "mozilla firefox", "firefox", "google chrome", "chrome", "chromium",
        "microsoft edge", "edge", "brave", "vivaldi", "opera", "librewolf", "waterfox", "arc",
        "floorp", "ablaze floorp", "thorium", "helium"};
    // " — " (em dash), " – " (en dash), " - "
    static const char* kSeparators[] = {" \xE2\x80\x94 ", " \xE2\x80\x93 ", " - "};

    const auto is_browser_name = [](std::string s) {
        // Edge writes "Microsoft\u200B Edge"; drop zero-width spaces before comparing
        for (size_t p; (p = s.find("\xE2\x80\x8B")) != std::string::npos;) s.erase(p, 3);
        s = to_lower_ascii(trim_copy(s));
        for (const std::string_view mark : {" (incognito)", " (private)", " (inprivate)", " private browsing", " (private browsing)"}) {
            if (s.ends_with(mark)) s.resize(s.size() - mark.size());
        }
        for (const char* n : kBrowserNames) {
            if (s == n) return true;
        }
        return false;
    };

    std::string t = trim_copy(window_title);
    if (is_browser_name(t)) return {};

    size_t cut = std::string::npos;
    size_t sep_len = 0;
    for (const char* sep : kSeparators) {
        const size_t p = t.rfind(sep);
        if (p != std::string::npos && (cut == std::string::npos || p > cut)) {
            cut = p;
            sep_len = std::char_traits<char>::length(sep);
        }
    }
    if (cut != std::string::npos && is_browser_name(t.substr(cut + sep_len))) {
        t = trim_copy(t.substr(0, cut));
        constexpr std::string_view kEdgePrivate = " - [InPrivate]";
        if (t.ends_with(kEdgePrivate)) t = trim_copy(t.substr(0, t.size() - kEdgePrivate.size()));
    }

    // Leading unread counter: "(3) Inbox" / "(12) YouTube"
    if (t.size() > 3 && t.front() == '(') {
        size_t i = 1;
        while (i < t.size() && std::isdigit(static_cast<unsigned char>(t[i]))) ++i;
        if (i > 1 && i + 1 < t.size() && t[i] == ')' && t[i + 1] == ' ') {
            t = trim_copy(t.substr(i + 2));
        }
    }
    return t;
}

bool ActivityTracker::same_page_title(const std::string& window_title, const std::string& page_title) {
    std::string win = clean_browser_title(window_title);
    const std::string page = clean_browser_title(page_title);
    if (win == page || (!page_title.empty() && window_title.rfind(page_title, 0) == 0)) return true;
    // Windows and browsers cut very long titles short, so one may be only the start of the other
    for (const char* dots : {"\xE2\x80\xA6", "..."}) {
        if (win.ends_with(dots)) win.resize(win.size() - std::char_traits<char>::length(dots));
    }
    constexpr size_t kLong = 200;
    const size_t n = std::min(win.size(), page.size());
    return n >= kLong && win.compare(0, n, page, 0, n) == 0;
}

bool ActivityTracker::is_private_browser_title(const std::string& window_title) {
    const std::string t = to_lower_ascii(window_title);
    if (t.find("[inprivate]") != std::string::npos) return true;
    size_t tail = 0; // after the last separator: "Page - Google Chrome (Incognito)"
    for (const char* sep : {" \xE2\x80\x94 ", " \xE2\x80\x93 ", " - "}) {
        const size_t p = t.rfind(sep);
        if (p != std::string::npos) tail = std::max(tail, p);
    }
    return contains_any(t.substr(tail), {"inprivate", "incognito", "private browsing"});
}

bool ActivityTracker::is_browser_internal_title(const std::string& cleaned_title) {
    const std::string t = to_lower_ascii(trim_copy(cleaned_title));
    if (t.empty()) return true;
    if (t.rfind("about:", 0) == 0 || t.rfind("chrome://", 0) == 0 || t.rfind("edge://", 0) == 0 ||
        t.rfind("brave://", 0) == 0 || t.rfind("vivaldi://", 0) == 0 || t.rfind("opera://", 0) == 0) {
        return true;
    }
    static const char* kInternal[] = {
        "new tab", "new private tab", "new incognito tab", "new inprivate tab", "add-ons manager", "extensions", "settings", "preferences",
        "downloads", "history", "library", "bookmarks", "bookmarks manager", "passwords",
        "password manager", "advanced preferences", "firefox view", "start page", "speed dial"};
    for (const char* n : kInternal) {
        if (t == n) return true;
    }
    return false;
}

std::string ActivityTracker::infer_domain_from_title(const std::string& app_exe, const std::string& window_title) {
    if (!is_browser_exe(app_exe)) return {};
    const std::string t = to_lower_ascii(clean_browser_title(window_title));
    if (t.empty()) return {};

    // Sites sign their titles at the end ("Lecture 1 - YouTube"). A name anywhere else is what the page is about.
    size_t cut = 0;
    bool slash = false;
    for (const char* sep : {" \xE2\x80\x94 ", " \xE2\x80\x93 ", " - ", " | ", " / ", " \xC2\xB7 ", " \xE2\x80\xA2 "}) {
        const size_t p = t.rfind(sep);
        if (p == std::string::npos) continue;
        const size_t after = p + std::char_traits<char>::length(sep);
        if (after > cut) {
            cut = after;
            slash = std::string_view(sep) == " / ";
        }
    }
    const std::string name = trim_copy(t.substr(cut));

    static const std::unordered_map<std::string, const char*> kSites = {
        {"youtube", "youtube.com"}, {"youtube music", "music.youtube.com"}, {"github", "github.com"},
        {"gitlab", "gitlab.com"}, {"stack overflow", "stackoverflow.com"}, {"reddit", "reddit.com"},
        {"the heart of the internet", "reddit.com"}, {"twitter", "x.com"}, {"tiktok", "tiktok.com"},
        {"make your day", "tiktok.com"}, {"instagram", "instagram.com"},
        {"instagram photos and videos", "instagram.com"}, {"facebook", "facebook.com"}, {"threads", "threads.net"},
        {"twitch", "twitch.tv"}, {"netflix", "netflix.com"}, {"crunchyroll", "crunchyroll.com"},
        {"discord", "discord.com"}, {"gmail", "mail.google.com"}, {"google docs", "docs.google.com"},
        {"google sheets", "sheets.google.com"}, {"google drive", "drive.google.com"},
        {"google calendar", "calendar.google.com"}, {"google maps", "maps.google.com"},
        {"outlook", "outlook.live.com"}, {"openstreetmap", "openstreetmap.org"}, {"paypal", "paypal.com"},
        {"notion", "notion.so"}, {"wikipedia", "wikipedia.org"}, {"mit opencourseware", "ocw.mit.edu"},
        {"leetcode", "leetcode.com"}, {"figma", "figma.com"}, {"hacker news", "news.ycombinator.com"},
        {"chatgpt", "chatgpt.com"}, {"claude", "claude.ai"}, {"gemini", "gemini.google.com"},
        {"google gemini", "gemini.google.com"}, {"spotify", "open.spotify.com"}, {"amazon", "amazon.com"},
        {"linkedin", "linkedin.com"}, {"whatsapp", "web.whatsapp.com"}, {"telegram web", "web.telegram.org"}};
    if (const auto it = kSites.find(name); it != kSites.end()) return it->second;
    if (slash && name == "x") return "x.com"; // "Home / X"

    // An address standing for the title ("sqlite.org", or "reddit.com/r/cpp" while a page loads)
    const std::string host = name.substr(0, name.find('/'));
    return rule_match::looks_like_domain(host) ? strip_www(host) : std::string();
}

const CategoryRule* ActivityTracker::find_rule(const std::vector<CategoryRule>& rules,
                                               const std::string& app_exe,
                                               const std::string& window_title,
                                               const std::string& domain,
                                               const std::string& url) {
    if (rules.empty()) return nullptr;
    // A page recorded without its URL (before the extension) is matched by the site it is listed under
    const GuardTarget target = rule_match::activity_target(
        app_exe, window_title, (url.empty() && !domain.empty()) ? "https://" + domain + "/" : url);
    for (const auto& r : rules) {
        if (rule_match::match(r.rules, target)) return &r;
    }
    return nullptr;
}

ClassifiedActivity ActivityTracker::classify(const std::string& app_exe,
                                             const std::string& window_title,
                                             const std::string& domain,
                                             const std::string& url,
                                             bool is_afk,
                                             const std::vector<CategoryRule>& rules) {
    if (is_afk) {
        return {"AFK", LifeBucket::Rest};
    }
    if (const CategoryRule* r = find_rule(rules, app_exe, window_title, domain, url)) {
        return {r->category.empty() ? "Work" : r->category, r->bucket};
    }
    // Lucent and the OS shell are not a category anyone chooses, so they are not a rule
    if (app_exe == "com.lucent.app" || is_shell_exe(app_exe)) {
        return {"System", LifeBucket::Work};
    }
    return {"Uncategorized", LifeBucket::Rest};
}

std::optional<ActivityEvent> ActivityTracker::on_sample(const ActivitySample& sample,
                                                        const std::vector<CategoryRule>& user_rules) {
    const int64_t now_s = sample.now_epoch_s;
    if (now_s <= 0) return std::nullopt;

    std::string exe = sample.is_afk ? "AFK" : sample.app_exe;
    std::string title = sample.is_afk ? "Away from keyboard" : sample.window_title;
    std::string dom = sample.is_afk ? "" : sample.domain;
    std::string url = sample.is_afk ? "" : sample.url;

    if (!sample.is_afk) {
        if (dom.empty() && !url.empty()) dom = extract_domain_from_url(url);
        if (exe.empty()) exe = "Windows";
    }

    const ClassifiedActivity cls = classify(exe, title, dom, url, sample.is_afk, user_rules);

    if (has_current_) {
        const bool same_day = (current_.day_bucket == sample.day_bucket);
        const bool same_afk = (current_.is_afk == sample.is_afk);
        const bool same_app = (current_.app_exe == exe);
        const bool same_dom = (current_.domain == dom);
        // For browsers with a known domain, coalesce by domain (and keep latest title) so tab micro-updates
        // like unread counts "(1) GitHub" don't fragment into dozens of rows.
        const bool same_identity = same_day && same_afk && same_app && same_dom &&
                                   (!dom.empty() || current_.window_title == title);
        const int64_t gap = now_s - current_.end_epoch_s;

        if (same_identity && now_s >= current_.start_epoch_s && gap <= 10) {
            if (now_s > current_.end_epoch_s) {
                current_.end_epoch_s = now_s;
                dirty_ = true;
            }
            if (!title.empty() && title != current_.window_title) {
                current_.window_title = title;
                dirty_ = true;
            }
            current_.category = cls.category; // of the title and address it is stored with
            current_.bucket = cls.bucket;
            if (!url.empty() && url != current_.url) {
                current_.url = url;
                dirty_ = true;
            }
            return std::nullopt;
        }

        // Switching to a new window/domain/AFK state: finalize previous event
        std::optional<ActivityEvent> finished;
        if (current_.end_epoch_s <= current_.start_epoch_s && gap > 0 && gap <= 5) {
            current_.end_epoch_s = now_s;
        }
        // A new event counts a full second from the start: what is left of it now belongs to the next window
        if (now_s >= current_.start_epoch_s && current_.end_epoch_s > now_s) current_.end_epoch_s = now_s;
        if (current_.end_epoch_s > current_.start_epoch_s || current_.id > 0) {
            finished = current_;
        }

        current_ = ActivityEvent{};
        current_.id = 0;
        current_.day_bucket = sample.day_bucket;
        current_.start_epoch_s = now_s;
        current_.end_epoch_s = now_s + 1;
        current_.app_exe = exe;
        current_.window_title = title;
        current_.domain = dom;
        current_.url = url;
        current_.category = cls.category;
        current_.bucket = cls.bucket;
        current_.is_afk = sample.is_afk;
        dirty_ = true;
        return finished;
    }

    has_current_ = true;
    current_ = ActivityEvent{};
    current_.id = 0;
    current_.day_bucket = sample.day_bucket;
    current_.start_epoch_s = now_s;
    current_.end_epoch_s = now_s + 1;
    current_.app_exe = exe;
    current_.window_title = title;
    current_.domain = dom;
    current_.url = url;
    current_.category = cls.category;
    current_.bucket = cls.bucket;
    current_.is_afk = sample.is_afk;
    dirty_ = true;
    return std::nullopt;
}

std::optional<ActivityEvent> ActivityTracker::finalize_current(int64_t now_epoch_s) {
    if (!has_current_) return std::nullopt;
    if (now_epoch_s > current_.end_epoch_s && (now_epoch_s - current_.end_epoch_s) <= 10) {
        current_.end_epoch_s = now_epoch_s;
    }
    ActivityEvent ev = current_;
    has_current_ = false;
    dirty_ = false;
    current_ = ActivityEvent{};
    if (ev.end_epoch_s > ev.start_epoch_s) return ev;
    return std::nullopt;
}

std::vector<ActivityEvent> ActivityTracker::without_overlaps(std::vector<ActivityEvent> events) {
    std::sort(events.begin(), events.end(), [](const ActivityEvent& a, const ActivityEvent& b) {
        return a.start_epoch_s != b.start_epoch_s ? a.start_epoch_s < b.start_epoch_s : a.id < b.id;
    });
    const auto same_window = [](const ActivityEvent& a, const ActivityEvent& b) {
        return a.day_bucket == b.day_bucket && a.is_afk == b.is_afk && a.app_exe == b.app_exe && a.window_title == b.window_title &&
               a.domain == b.domain && a.url == b.url;
    };
    std::vector<ActivityEvent> out;
    std::vector<const ActivityEvent*> open; // the one started last on top
    int64_t at = 0;
    const auto advance = [&](int64_t until) {
        while (!open.empty() && at < until) {
            const ActivityEvent& top = *open.back();
            if (top.end_epoch_s <= at) {
                open.pop_back();
                continue;
            }
            const int64_t end = std::min(top.end_epoch_s, until);
            if (!out.empty() && out.back().end_epoch_s == at && same_window(out.back(), top)) {
                out.back().end_epoch_s = end;
            } else {
                out.push_back(top);
                out.back().start_epoch_s = at;
                out.back().end_epoch_s = end;
            }
            at = end;
        }
        at = until;
    };
    for (const ActivityEvent& ev : events) {
        advance(ev.start_epoch_s);
        open.push_back(&ev);
    }
    advance(INT64_MAX);
    return out;
}

ActivitySummary ActivityTracker::summarize(const std::vector<ActivityEvent>& events,
                                           const ActivityEvent* live_event,
                                           size_t max_items) {
    ActivitySummary out{};
    std::unordered_map<std::string, ActivityCategoryTotal> cat_map;
    std::unordered_map<std::string, ActivityItemTotal> app_map;
    std::unordered_map<std::string, ActivityItemTotal> dom_map;

    auto ingest = [&](const ActivityEvent& ev) {
        const int64_t dur = std::max<int64_t>(0, ev.end_epoch_s - ev.start_epoch_s);
        if (dur <= 0) return;
        out.timeline.push_back(ev);

        if (ev.is_afk) {
            out.afk_seconds += dur;
            return;
        }
        out.active_seconds += dur;

        if (ev.category == "Mindless Drift") {
            out.drift_seconds += dur;
        } else if (ev.bucket == LifeBucket::Work) {
            out.work_seconds += dur;
        } else if (ev.bucket == LifeBucket::Hobby) {
            out.hobby_seconds += dur;
        } else if (ev.bucket == LifeBucket::Fun) {
            out.fun_seconds += dur;
        }

        const std::string cat_key = ev.category.empty() ? "Uncategorized" : ev.category;
        auto& ct = cat_map[cat_key];
        if (ct.category.empty()) {
            ct.category = cat_key;
            ct.bucket = ev.bucket;
        }
        ct.seconds += dur;

        if (!ev.app_exe.empty()) {
            auto& at = app_map[ev.app_exe];
            if (at.label.empty()) {
                at.label = ev.app_exe;
                at.category = cat_key;
                at.bucket = ev.bucket;
            }
            at.seconds += dur;
        }
        if (!ev.domain.empty()) {
            auto& dt = dom_map[ev.domain];
            if (dt.label.empty()) {
                dt.label = ev.domain;
                dt.category = cat_key;
                dt.bucket = ev.bucket;
            }
            dt.seconds += dur;
        }
    };

    bool live_already_stored = false;
    for (const auto& ev : events) {
        if (live_event && live_event->id > 0 && ev.id == live_event->id) {
            ingest(*live_event);
            live_already_stored = true;
        } else {
            ingest(ev);
        }
    }
    if (live_event && !live_already_stored && live_event->end_epoch_s > live_event->start_epoch_s) {
        ingest(*live_event);
    }

    for (auto& kv : cat_map) out.categories.push_back(std::move(kv.second));
    for (auto& kv : app_map) out.top_apps.push_back(std::move(kv.second));
    for (auto& kv : dom_map) out.top_domains.push_back(std::move(kv.second));

    auto sort_cats = [](const ActivityCategoryTotal& a, const ActivityCategoryTotal& b) { return a.seconds > b.seconds; };
    auto sort_items = [](const ActivityItemTotal& a, const ActivityItemTotal& b) { return a.seconds > b.seconds; };
    std::sort(out.categories.begin(), out.categories.end(), sort_cats);
    std::sort(out.top_apps.begin(), out.top_apps.end(), sort_items);
    std::sort(out.top_domains.begin(), out.top_domains.end(), sort_items);

    if (out.top_apps.size() > max_items) out.top_apps.resize(max_items);
    if (out.top_domains.size() > max_items) out.top_domains.resize(max_items);

    // Keep timeline draw work bounded on huge All-Time histories while preserving exact aggregate totals above
    if (out.timeline.size() > 600) {
        std::vector<ActivityEvent> merged;
        merged.reserve(600);
        for (const auto& ev : out.timeline) {
            if (!merged.empty() && merged.back().is_afk == ev.is_afk &&
                merged.back().category == ev.category && merged.back().bucket == ev.bucket &&
                (ev.start_epoch_s - merged.back().end_epoch_s) <= 300) {
                merged.back().end_epoch_s = std::max(merged.back().end_epoch_s, ev.end_epoch_s);
            } else {
                merged.push_back(ev);
            }
        }
        if (merged.size() > 600) {
            const size_t stride = (merged.size() + 599) / 600;
            std::vector<ActivityEvent> down;
            down.reserve(600);
            for (size_t i = 0; i < merged.size(); i += stride) {
                ActivityEvent seg = merged[i];
                const size_t last = std::min(merged.size() - 1, i + stride - 1);
                seg.end_epoch_s = std::max(seg.end_epoch_s, merged[last].end_epoch_s);
                down.push_back(std::move(seg));
            }
            out.timeline = std::move(down);
        } else {
            out.timeline = std::move(merged);
        }
    }
    return out;
}

ProgressSummary ActivityTracker::compute_progress(int64_t now_epoch_s,
                                                  int reset_hour_local,
                                                  const ProgressOptions& opts,
                                                  const std::vector<SessionLog>& sessions_60d,
                                                  const std::vector<ActivityEvent>& activity_60d,
                                                  const std::vector<MilestoneEvent>& milestones_60d,
                                                  const std::vector<CategoryRule>& rules,
                                                  const std::vector<UsageSpan>& usage_spans_60d,
                                                  const ActivityEvent* live_activity,
                                                  int64_t active_session_elapsed_sec) {
    ProgressSummary out{};
    const bool is_all_time = (opts.range_days <= 0);
    const int clamped_range = is_all_time ? 0 : std::clamp(opts.range_days, 1, 30);
    const int rolling_win = std::clamp(opts.consistency_window_days, 7, 30);
    const int target_pct = std::clamp(opts.consistency_target_pct, 0, 100);
    const int64_t baseline_sec = static_cast<int64_t>(std::clamp(opts.daily_baseline_minutes, 5, 120)) * 60;

    out.consistency_window_days = rolling_win;
    out.consistency_target_pct = target_pct;
    out.consistency_target_days = (target_pct > 0)
        ? std::clamp((rolling_win * target_pct + 50) / 100, 1, rolling_win)
        : 0;

    const auto all60_buckets = SqliteStore::compute_recent_day_buckets(now_epoch_s, 60, reset_hour_local);
    const std::string today_b = all60_buckets.empty()
        ? SqliteStore::compute_day_bucket(now_epoch_s, reset_hour_local)
        : all60_buckets.front();

    std::unordered_map<std::string, int> bucket_age;
    bucket_age.reserve(all60_buckets.size());
    for (int i = 0; i < static_cast<int>(all60_buckets.size()); ++i) {
        bucket_age[all60_buckets[static_cast<size_t>(i)]] = i;
    }

    auto in_range = [&](const std::string& db) -> bool {
        if (is_all_time) return true;
        auto it = bucket_age.find(db);
        return it != bucket_age.end() && it->second < clamped_range;
    };
    auto in_prior_range = [&](const std::string& db) -> bool {
        if (is_all_time) return false;
        auto it = bucket_age.find(db);
        return it != bucket_age.end() && it->second >= clamped_range && it->second < clamped_range * 2;
    };
    auto in_30d = [&](const std::string& db) -> bool {
        if (is_all_time) return true;
        auto it = bucket_age.find(db);
        return it != bucket_age.end() && it->second < 30;
    };

    auto period_index_for_epoch = [](int64_t epoch_s) -> int {
        std::time_t tt = static_cast<std::time_t>(epoch_s);
        std::tm tmv{};
#ifdef _WIN32
        localtime_s(&tmv, &tt);
#else
        localtime_r(&tt, &tmv);
#endif
        const int h = tmv.tm_hour;
        if (h >= 5 && h < 12) return 0;  // Morning
        if (h >= 12 && h < 17) return 1; // Afternoon
        if (h >= 17 && h < 22) return 2; // Evening
        return 3;                        // Late
    };

    struct DayAcc {
        int64_t focus_sec = 0;
        int64_t work_sec = 0;
        int64_t hobby_sec = 0;
        int64_t fun_sec = 0;
        int64_t drift_sec = 0;
        int blocks = 0;
        int partials = 0;
        int tiny_starts = 0;
        int habits_done = 0;
        int shelf_advances = 0;
        bool has_any_activity = false;
    };
    std::unordered_map<std::string, DayAcc> by_day;

    for (const auto& s : sessions_60d) {
        const int64_t dur = std::max<int64_t>(0, s.duration_sec);
        auto& da = by_day[s.day_bucket];
        da.focus_sec += dur;
        da.has_any_activity = true;
        if (s.completed) ++da.blocks;
        else ++da.partials;
        if (s.tiny_mode) ++da.tiny_starts;

        if (in_30d(s.day_bucket) && dur > 0 && s.started_epoch_s > 0) {
            out.focus_by_period[static_cast<size_t>(period_index_for_epoch(s.started_epoch_s))] += dur;
        }

        if (in_range(s.day_bucket)) {
            out.focus_seconds += dur;
            if (s.completed) ++out.completed_blocks;
            else ++out.partial_sessions;
            if (s.tiny_mode) {
                ++out.tiny_starts;
                if (s.extended_from_tiny || (s.completed && dur >= 240)) {
                    ++out.tiny_breakthroughs;
                    out.tiny_breakthrough_seconds += dur;
                }
            }
            if (out.recent_wins.size() < 8) {
                out.recent_wins.push_back(s);
            }
        }
    }

    if (active_session_elapsed_sec > 0) {
        by_day[today_b].focus_sec += active_session_elapsed_sec;
        by_day[today_b].has_any_activity = true;
        out.focus_seconds += active_session_elapsed_sec;
    }

    int64_t prior_active_sec = 0;
    int64_t prior_drift_acc = 0;

    auto ingest_act = [&](const ActivityEvent& ev) {
        const int64_t dur = std::max<int64_t>(0, ev.end_epoch_s - ev.start_epoch_s);
        if (dur <= 0 || ev.is_afk) return;
        auto& da = by_day[ev.day_bucket];
        da.has_any_activity = true;
        if (ev.category == "Mindless Drift") {
            da.drift_sec += dur;
        } else if (ev.bucket == LifeBucket::Work) {
            da.work_sec += dur;
            if (in_30d(ev.day_bucket) && ev.start_epoch_s > 0) {
                out.focus_by_period[static_cast<size_t>(period_index_for_epoch(ev.start_epoch_s))] += dur;
            }
        } else if (ev.bucket == LifeBucket::Hobby) {
            da.hobby_sec += dur;
            if (in_30d(ev.day_bucket) && ev.start_epoch_s > 0) {
                out.focus_by_period[static_cast<size_t>(period_index_for_epoch(ev.start_epoch_s))] += dur;
            }
        } else if (ev.bucket == LifeBucket::Fun) {
            da.fun_sec += dur;
        }

        if (in_range(ev.day_bucket)) {
            if (ev.category == "Mindless Drift") {
                out.drift_seconds += dur;
            } else if (ev.bucket == LifeBucket::Work) {
                out.work_seconds += dur;
            } else if (ev.bucket == LifeBucket::Hobby) {
                out.hobby_seconds += dur;
            } else if (ev.bucket == LifeBucket::Fun) {
                out.fun_seconds += dur;
            }
        } else if (in_prior_range(ev.day_bucket)) {
            prior_active_sec += dur;
            if (ev.category == "Mindless Drift") {
                prior_drift_acc += dur;
            }
        }
    };

    bool live_replaced = false;
    for (const auto& ev : activity_60d) {
        if (live_activity && live_activity->id > 0 && ev.id == live_activity->id) {
            ingest_act(*live_activity);
            live_replaced = true;
        } else {
            ingest_act(ev);
        }
    }
    if (live_activity && !live_replaced && live_activity->end_epoch_s > live_activity->start_epoch_s) {
        ingest_act(*live_activity);
    }

    // Milestones: Habit follow-through, Shelf progress (+1), Off-Duty evenings
    std::unordered_map<std::string, int> anchor_counts;
    for (const auto& m : milestones_60d) {
        auto& da = by_day[m.day_bucket];
        if (m.kind == "habit_done") {
            ++da.habits_done;
            da.has_any_activity = true;
            if (in_range(m.day_bucket)) {
                ++out.habits_done;
                if (!m.detail.empty()) ++anchor_counts[m.detail];
            }
        } else if (m.kind == "shelf_progress") {
            ++da.shelf_advances;
            da.has_any_activity = true;
            if (in_range(m.day_bucket)) ++out.shelf_advances;
        } else if (m.kind == "off_duty") {
            if (in_range(m.day_bucket)) ++out.off_duty_evenings;
        }
    }
    int best_anchor_cnt = 0;
    for (const auto& [anchor, cnt] : anchor_counts) {
        if (cnt > best_anchor_cnt) {
            best_anchor_cnt = cnt;
            out.top_habit_anchor = anchor;
        }
    }

    const int64_t intentional = out.work_seconds + out.hobby_seconds + out.fun_seconds;
    const int64_t total_active = intentional + out.drift_seconds;
    if (total_active > 0) {
        out.intentional_pct = static_cast<int>((intentional * 100 + total_active / 2) / total_active);
    } else {
        out.intentional_pct = -1;
    }
    if (prior_active_sec > 0) {
        out.prior_drift_seconds = prior_drift_acc;
    }

    // Guard Quota Adherence (CRDT interval-union per service per day)
    std::unordered_map<std::string, bool> day_exceeded_quota;
    std::unordered_map<std::string, int> svc_limits;
    for (const auto& r : rules) {
        if (r.has_limit()) svc_limits[r.id] = r.daily_limit_sec;
    }
    if (!svc_limits.empty()) {

        // Group non-exempt spans by (day_bucket + "|" + service_id)
        std::unordered_map<std::string, std::vector<std::pair<int64_t, int64_t>>> span_groups;
        std::unordered_map<std::string, bool> day_has_spans;
        for (const auto& sp : usage_spans_60d) {
            if (sp.contextual_exempt || sp.end_epoch_s <= sp.start_epoch_s) continue;
            if (svc_limits.find(sp.service_id) == svc_limits.end()) continue;
            span_groups[sp.day_bucket + "\x1f" + sp.service_id].emplace_back(sp.start_epoch_s, sp.end_epoch_s);
            day_has_spans[sp.day_bucket] = true;
            by_day[sp.day_bucket].has_any_activity = true;
        }
        for (auto& [key, ivs] : span_groups) {
            const size_t sep = key.find('\x1f');
            if (sep == std::string::npos) continue;
            const std::string day_b = key.substr(0, sep);
            const std::string svc_id = key.substr(sep + 1);
            std::sort(ivs.begin(), ivs.end());
            int64_t used = 0;
            int64_t cur_s = ivs[0].first;
            int64_t cur_e = ivs[0].second;
            for (size_t i = 1; i < ivs.size(); ++i) {
                if (ivs[i].first <= cur_e) cur_e = std::max(cur_e, ivs[i].second);
                else {
                    used += (cur_e - cur_s);
                    cur_s = ivs[i].first;
                    cur_e = ivs[i].second;
                }
            }
            used += (cur_e - cur_s);

            const int lim = svc_limits[svc_id];
            const bool exceeded = (lim <= 0) ? (used >= 60) : (used > static_cast<int64_t>(lim) + 59);
            if (exceeded) day_exceeded_quota[day_b] = true;
        }
        if (is_all_time) {
            for (const auto& [b, d] : by_day) {
                const bool tracked = d.has_any_activity || day_has_spans[b];
                if (tracked) {
                    ++out.quota_tracked_days;
                    if (!day_exceeded_quota[b]) ++out.quota_within_days;
                }
            }
        } else {
            for (int i = 0; i < clamped_range && i < static_cast<int>(all60_buckets.size()); ++i) {
                const std::string& b = all60_buckets[static_cast<size_t>(i)];
                auto it = by_day.find(b);
                const bool tracked = (it != by_day.end() && it->second.has_any_activity) || day_has_spans[b];
                if (tracked) {
                    ++out.quota_tracked_days;
                    if (!day_exceeded_quota[b]) ++out.quota_within_days;
                }
            }
        }
    }

    // Best Focus Window (Chronotype Discovery across last 30d; requires >= 30 min total to avoid noise)
    int64_t period_total = 0;
    int best_p = 0;
    for (int p = 0; p < 4; ++p) {
        period_total += out.focus_by_period[static_cast<size_t>(p)];
        if (out.focus_by_period[static_cast<size_t>(p)] > out.focus_by_period[static_cast<size_t>(best_p)]) {
            best_p = p;
        }
    }
    if (period_total >= 1800) {
        static constexpr const char* kPeriodLabels[4] = {
            "Morning (05:00–12:00)",
            "Afternoon (12:00–17:00)",
            "Evening (17:00–22:00)",
            "Late (22:00–05:00)"
        };
        out.best_focus_window = kPeriodLabels[best_p];
        out.best_focus_window_pct = static_cast<int>(
            (out.focus_by_period[static_cast<size_t>(best_p)] * 100 + period_total / 2) / period_total);
    }

    auto build_day_point = [&](int age_idx) -> DailyProgressPoint {
        const std::string& b = all60_buckets[static_cast<size_t>(age_idx)];
        DailyProgressPoint pt{};
        pt.day_bucket = b;
        if (age_idx == 0) {
            pt.short_label = "Today";
        } else if (b.size() >= 10) {
            pt.short_label = b.substr(5, 5); // "MM-DD"
        } else {
            pt.short_label = b;
        }
        if (auto it = by_day.find(b); it != by_day.end()) {
            const auto& d = it->second;
            pt.focus_seconds = d.focus_sec;
            pt.work_seconds = d.work_sec;
            pt.hobby_seconds = d.hobby_sec;
            pt.fun_seconds = d.fun_sec;
            pt.drift_seconds = d.drift_sec;
            pt.completed_blocks = d.blocks;
            pt.partial_sessions = d.partials;
            pt.tiny_starts = d.tiny_starts;
            pt.habits_done = d.habits_done;
            pt.shelf_advances = d.shelf_advances;
            pt.qualified = (d.blocks >= 1) || (d.habits_done >= 1) ||
                           (d.focus_sec >= baseline_sec) || ((d.work_sec + d.hobby_sec) >= baseline_sec);
            pt.light_day = !pt.qualified && (d.partials >= 1 || d.tiny_starts >= 1 || d.focus_sec >= 180 ||
                                             (d.work_sec + d.hobby_sec + d.fun_sec) >= 300 || d.shelf_advances >= 1);
        }
        pt.within_quota = !day_exceeded_quota[b];
        return pt;
    };

    // Rolling Consistency window (chronological oldest -> today)
    out.rolling_days.reserve(static_cast<size_t>(rolling_win));
    for (int i = rolling_win - 1; i >= 0; --i) {
        DailyProgressPoint pt = build_day_point(i);
        if (pt.qualified) ++out.qualified_days;
        else if (pt.light_day) ++out.light_days;
        out.rolling_days.push_back(std::move(pt));
    }
    out.consistency_pct = (out.qualified_days * 100 + rolling_win / 2) / rolling_win;
    out.goal_met = (target_pct > 0 && out.qualified_days >= out.consistency_target_days);

    // Chosen Life Momentum chart (oldest -> today): the selected range, with a week around Today
    const int chart_days = (is_all_time || clamped_range > 7) ? 30 : 7;
    out.daily.reserve(static_cast<size_t>(chart_days));
    for (int i = chart_days - 1; i >= 0; --i) {
        out.daily.push_back(build_day_point(i));
    }

    return out;
}

} // namespace lucent
