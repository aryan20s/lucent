#include "lucent/activity.hpp"
#include "lucent/gemini_client.hpp"
#include "lucent/sqlite_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <sstream>
#include <unordered_map>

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

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string csv_escape(const std::string& s) {
    bool quote = false;
    for (char c : s) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            quote = true;
            break;
        }
    }
    if (!quote) return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool parse_uint_digits(const std::string& s, size_t pos, size_t len, int& out) {
    if (pos + len > s.size()) return false;
    int v = 0;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[pos + i]);
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

// Parse ISO-8601 timestamp e.g. "2026-12-15T14:30:05.123456+00:00" or "...Z" -> UTC epoch seconds.
int64_t parse_iso8601_epoch(const std::string& ts) {
    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (ts.size() < 19 || ts[4] != '-' || ts[7] != '-' || (ts[10] != 'T' && ts[10] != ' ') ||
        ts[13] != ':' || ts[16] != ':') {
        return 0;
    }
    if (!parse_uint_digits(ts, 0, 4, yr) || !parse_uint_digits(ts, 5, 2, mo) ||
        !parse_uint_digits(ts, 8, 2, dy) || !parse_uint_digits(ts, 11, 2, hr) ||
        !parse_uint_digits(ts, 14, 2, mn) || !parse_uint_digits(ts, 17, 2, sc)) {
        return 0;
    }
    std::tm tmv{};
    tmv.tm_year = yr - 1900;
    tmv.tm_mon = mo - 1;
    tmv.tm_mday = dy;
    tmv.tm_hour = hr;
    tmv.tm_min = mn;
    tmv.tm_sec = sc;
#ifdef _WIN32
    int64_t base = static_cast<int64_t>(_mkgmtime(&tmv));
#else
    int64_t base = static_cast<int64_t>(timegm(&tmv));
#endif
    if (base <= 0) return 0;

    // Optional timezone offset +HH:MM or -HH:MM after 'T'
    const size_t tz = ts.find_first_of("+-", 19);
    if (tz != std::string::npos && tz + 5 < ts.size()) {
        const int sign = (ts[tz] == '-') ? -1 : 1;
        int tzh = 0, tzm = 0;
        if (parse_uint_digits(ts, tz + 1, 2, tzh)) {
            if (ts[tz + 3] == ':' && parse_uint_digits(ts, tz + 4, 2, tzm)) {
                base -= static_cast<int64_t>(sign * (tzh * 3600 + tzm * 60));
            } else {
                base -= static_cast<int64_t>(sign * (tzh * 3600));
            }
        }
    }
    return base;
}

// Lightweight JSON string/number extractors for ActivityWatch event objects
std::string json_get_string(const std::string& obj, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    size_t pos = obj.find(pat);
    if (pos == std::string::npos) return {};
    pos = obj.find(':', pos + pat.size());
    if (pos == std::string::npos) return {};
    ++pos;
    while (pos < obj.size() && std::isspace(static_cast<unsigned char>(obj[pos]))) ++pos;
    if (pos >= obj.size() || obj[pos] != '"') return {};
    ++pos;
    std::string out;
    while (pos < obj.size()) {
        char c = obj[pos++];
        if (c == '\\' && pos < obj.size()) {
            char e = obj[pos++];
            switch (e) {
            case '"':  out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            default:   out.push_back(e); break;
            }
        } else if (c == '"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

double json_get_double(const std::string& obj, const std::string& key, double fallback = 0.0) {
    const std::string pat = "\"" + key + "\"";
    size_t pos = obj.find(pat);
    if (pos == std::string::npos) return fallback;
    pos = obj.find(':', pos + pat.size());
    if (pos == std::string::npos) return fallback;
    ++pos;
    while (pos < obj.size() && std::isspace(static_cast<unsigned char>(obj[pos]))) ++pos;
    try {
        return std::stod(obj.substr(pos));
    } catch (...) {
        return fallback;
    }
}

int64_t json_get_int64(const std::string& obj, const std::string& key, int64_t fallback = 0) {
    const std::string pat = "\"" + key + "\"";
    size_t pos = obj.find(pat);
    if (pos == std::string::npos) return fallback;
    pos = obj.find(':', pos + pat.size());
    if (pos == std::string::npos) return fallback;
    ++pos;
    while (pos < obj.size() && std::isspace(static_cast<unsigned char>(obj[pos]))) ++pos;
    try {
        return std::stoll(obj.substr(pos));
    } catch (...) {
        return fallback;
    }
}

} // namespace

std::string ActivityTracker::to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool ActivityTracker::is_browser_exe(const std::string& app_exe) {
    const std::string e = to_lower_ascii(app_exe);
    return contains_any(e, {"chrome.exe", "msedge.exe", "firefox.exe", "brave.exe",
                            "opera.exe", "vivaldi.exe", "arc.exe", "zen.exe",
                            "waterfox.exe", "librewolf.exe", "chromium.exe"});
}

bool ActivityTracker::is_sensitive_window(const std::string& app_exe,
                                          const std::string& window_title,
                                          const std::string& url) {
    const std::string e = to_lower_ascii(app_exe);
    const std::string t = to_lower_ascii(window_title);
    const std::string u = to_lower_ascii(url);
    if (contains_any(e, {"keepass", "1password", "bitwarden", "lastpass", "dashlane"})) {
        return true;
    }
    if (contains_any(t, {"inprivate", "incognito", "private browsing", "password manager",
                         "1password", "bitwarden", "keepass"})) {
        return true;
    }
    if (contains_any(u, {"chrome://", "edge://", "about:private"})) {
        return true;
    }
    return false;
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
        "microsoft edge", "edge", "brave", "vivaldi", "opera", "librewolf", "waterfox", "arc"};
    // " — " (em dash), " – " (en dash), " - "
    static const char* kSeparators[] = {" \xE2\x80\x94 ", " \xE2\x80\x93 ", " - "};

    const auto is_browser_name = [](std::string s) {
        // Edge writes "Microsoft\u200B Edge"; drop zero-width spaces before comparing
        for (size_t p; (p = s.find("\xE2\x80\x8B")) != std::string::npos;) s.erase(p, 3);
        s = to_lower_ascii(trim_copy(s));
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

bool ActivityTracker::is_browser_internal_title(const std::string& cleaned_title) {
    const std::string t = to_lower_ascii(trim_copy(cleaned_title));
    if (t.empty()) return true;
    if (t.rfind("about:", 0) == 0 || t.rfind("chrome://", 0) == 0 || t.rfind("edge://", 0) == 0 ||
        t.rfind("brave://", 0) == 0 || t.rfind("vivaldi://", 0) == 0 || t.rfind("opera://", 0) == 0) {
        return true;
    }
    static const char* kInternal[] = {
        "new tab", "new private tab", "add-ons manager", "extensions", "settings", "preferences",
        "downloads", "history", "library", "bookmarks", "bookmarks manager", "passwords",
        "password manager", "advanced preferences", "firefox view", "start page", "speed dial"};
    for (const char* n : kInternal) {
        if (t == n) return true;
    }
    return false;
}

std::string ActivityTracker::infer_domain_from_title(const std::string& app_exe, const std::string& window_title) {
    if (!is_browser_exe(app_exe) || window_title.empty()) return {};
    const std::string t = to_lower_ascii(window_title);

    // Direct domain inside title (e.g., "docs.rs", "github.com")
    static const std::pair<const char*, const char*> kKnownSites[] = {
        {"youtube", "youtube.com"},
        {"github", "github.com"},
        {"gitlab", "gitlab.com"},
        {"stackoverflow", "stackoverflow.com"},
        {"stack overflow", "stackoverflow.com"},
        {"reddit", "reddit.com"},
        {"twitter", "x.com"},
        {" / x", "x.com"},
        {"x.com", "x.com"},
        {"tiktok", "tiktok.com"},
        {"instagram", "instagram.com"},
        {"twitch", "twitch.tv"},
        {"netflix", "netflix.com"},
        {"crunchyroll", "crunchyroll.com"},
        {"discord", "discord.com"},
        {"gmail", "mail.google.com"},
        {"google docs", "docs.google.com"},
        {"google sheets", "sheets.google.com"},
        {"google drive", "drive.google.com"},
        {"google calendar", "calendar.google.com"},
        {"notion", "notion.so"},
        {"wikipedia", "wikipedia.org"},
        {"arxiv", "arxiv.org"},
        {"mit ocw", "ocw.mit.edu"},
        {"leetcode", "leetcode.com"},
        {"figma", "figma.com"},
        {"hacker news", "news.ycombinator.com"},
        {"chatgpt", "chatgpt.com"},
        {"claude", "claude.ai"},
        {"gemini", "gemini.google.com"},
        {"spotify", "open.spotify.com"},
        {"amazon", "amazon.com"},
        {"linkedin", "linkedin.com"},
        {"whatsapp", "web.whatsapp.com"},
        {"telegram", "web.telegram.org"}
    };
    for (const auto& [needle, dom] : kKnownSites) {
        if (t.find(needle) != std::string::npos) return dom;
    }

    // Check for explicit token containing a dot (like "sqlite.org" or "develop.kde.org")
    std::istringstream iss(t);
    std::string tok;
    while (iss >> tok) {
        while (!tok.empty() && !std::isalnum(static_cast<unsigned char>(tok.front()))) tok.erase(tok.begin());
        while (!tok.empty() && !std::isalnum(static_cast<unsigned char>(tok.back()))) tok.pop_back();
        const size_t dot = tok.find('.');
        if (dot != std::string::npos && dot > 0 && dot + 2 < tok.size()) {
            const std::string tld = tok.substr(tok.rfind('.') + 1);
            if (tld == "com" || tld == "org" || tld == "net" || tld == "io" ||
                tld == "dev" || tld == "edu" || tld == "gov" || tld == "ai" ||
                tld == "tv" || tld == "gg" || tld == "rs" || tld == "app") {
                return strip_www(tok);
            }
        }
    }
    return {};
}

ClassifiedActivity ActivityTracker::classify(const std::string& app_exe,
                                             const std::string& window_title,
                                             const std::string& domain,
                                             const std::string& url,
                                             bool is_afk,
                                             const std::vector<CategoryRule>& user_rules) {
    if (is_afk) {
        return {"AFK", LifeBucket::Rest};
    }

    const std::string e = to_lower_ascii(app_exe);
    const std::string t = to_lower_ascii(window_title);
    const std::string d = to_lower_ascii(domain);
    const std::string u = to_lower_ascii(url);

    // 1. User-defined rules take highest priority
    for (const auto& r : user_rules) {
        const std::string p = to_lower_ascii(r.pattern);
        if (p.empty()) continue;
        bool matched = false;
        if (r.match_field == "exe") matched = (e.find(p) != std::string::npos);
        else if (r.match_field == "title") matched = (t.find(p) != std::string::npos);
        else if (r.match_field == "domain") matched = (d.find(p) != std::string::npos || u.find(p) != std::string::npos);
        else {
            matched = (e.find(p) != std::string::npos ||
                       t.find(p) != std::string::npos ||
                       d.find(p) != std::string::npos ||
                       u.find(p) != std::string::npos);
        }
        if (matched) {
            return {r.category.empty() ? "Work" : r.category, r.bucket, /*user_rule=*/true};
        }
    }

    // 2. Mindless Drift (infinite feeds / short-form video)
    if (contains_any(u, {"youtube.com/shorts", "instagram.com/reels", "tiktok.com", "facebook.com/reel"}) ||
        contains_any(d, {"tiktok.com", "x.com", "twitter.com", "instagram.com", "reddit.com", "9gag.com", "threads.net"}) ||
        contains_any(t, {"/ shorts", "tiktok", "instagram reels"})) {
        return {"Mindless Drift", LifeBucket::Fun};
    }

    // 3. Work (IDEs, terminals, compilers, docs, writing, spreadsheets, research)
    if (contains_any(e, {"code.exe", "devenv.exe", "clion", "idea64", "pycharm", "rider", "webstorm",
                         "cursor.exe", "windsurf.exe", "nvim", "vim", "sublime_text", "notepad++",
                         "windowsterminal.exe", "wt.exe", "powershell.exe", "pwsh.exe", "cmd.exe",
                         "obsidian.exe", "notion.exe", "winword.exe", "excel.exe", "powerpnt.exe",
                         "onenote.exe", "anki.exe", "zotero.exe", "acrobat.exe", "sumatrapdf.exe", "lucent.exe"}) ||
        contains_any(d, {"github.com", "gitlab.com", "stackoverflow.com", "docs.rs", "cppreference.com",
                         "learn.microsoft.com", "developer.mozilla.org", "develop.kde.org", "arxiv.org",
                         "scholar.google.com", "ocw.mit.edu", "docs.google.com", "sheets.google.com",
                         "notion.so", "wikipedia.org", "leetcode.com", "cmake.org", "sqlite.org"})) {
        return {"Work", LifeBucket::Work};
    }

    // 4. Hobby (3D, art, music production, video editing, design)
    if (contains_any(e, {"blender.exe", "krita.exe", "gimp", "photoshop.exe", "illustrator.exe",
                         "inkscape.exe", "aseprite.exe", "ableton", "fl64.exe", "reaper.exe",
                         "audacity.exe", "davinci", "premiere", "obs64.exe", "godot", "unity.exe", "unreal"}) ||
        contains_any(d, {"figma.com", "blender.org", "justinguitar.com", "itch.io"})) {
        return {"Hobby", LifeBucket::Hobby};
    }

    // 5. Fun (games, streaming, music listening)
    if (contains_any(e, {"steam.exe", "steamwebhelper.exe", "epicgameslauncher", "riotclient",
                         "vlc.exe", "mpv.exe", "spotify.exe", "minecraft", "hollow_knight", "hades"}) ||
        contains_any(d, {"youtube.com", "twitch.tv", "netflix.com", "crunchyroll.com", "open.spotify.com",
                         "disneyplus.com", "primevideo.com", "steampowered.com"})) {
        return {"Fun", LifeBucket::Fun};
    }

    // 6. Communication
    if (contains_any(e, {"discord.exe", "slack.exe", "teams.exe", "ms-teams.exe", "telegram.exe",
                         "whatsapp.exe", "outlook.exe", "thunderbird.exe", "zoom.exe"}) ||
        contains_any(d, {"mail.google.com", "discord.com", "slack.com", "web.whatsapp.com", "web.telegram.org"})) {
        return {"Communication", LifeBucket::Work};
    }

    // 7. System / OS Shell
    if (contains_any(e, {"explorer.exe", "searchhost.exe", "shellexperiencehost.exe",
                         "startmenuexperiencehost.exe", "taskmgr.exe", "lockapp.exe", "systemsettings.exe"})) {
        return {"System", LifeBucket::Work};
    }

    return {"Uncategorized", LifeBucket::Work};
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
        if (is_sensitive_window(exe, title, url)) {
            title = "Private window";
            dom.clear();
            url.clear();
        } else {
            if (dom.empty() && !url.empty()) {
                dom = extract_domain_from_url(url);
            }
            if (dom.empty()) {
                dom = infer_domain_from_title(exe, title);
            }
        }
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

        if (same_identity && gap >= 0 && gap <= 10) {
            if (now_s > current_.end_epoch_s) {
                current_.end_epoch_s = now_s;
                if (!title.empty()) current_.window_title = title;
                if (!url.empty()) current_.url = url;
                dirty_ = true;
            }
            return std::nullopt;
        }

        // Switching to a new window/domain/AFK state: finalize previous event
        std::optional<ActivityEvent> finished;
        if (current_.end_epoch_s <= current_.start_epoch_s && gap > 0 && gap <= 5) {
            current_.end_epoch_s = now_s;
        }
        if (current_.end_epoch_s > current_.start_epoch_s) {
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
                                                  const std::vector<ServiceGroup>& services,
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
    if (!services.empty()) {
        std::unordered_map<std::string, int> svc_limits;
        for (const auto& g : services) svc_limits[g.id] = g.daily_limit_sec;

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

    // 14-day chronological Chosen Life Momentum chart (oldest -> today)
    out.daily_14d.reserve(14);
    for (int i = 13; i >= 0; --i) {
        out.daily_14d.push_back(build_day_point(i));
    }

    return out;
}

std::string ActivityTracker::export_json(const std::vector<ActivityEvent>& events) {
    std::ostringstream oss;
    oss << "{\"format\":\"lucent-activity-v1\",\"events\":[\n";
    for (size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        const int64_t dur = std::max<int64_t>(0, e.end_epoch_s - e.start_epoch_s);
        if (i) oss << ",\n";
        oss << "  {\"start_epoch_s\":" << e.start_epoch_s
            << ",\"duration\":" << dur
            << ",\"day_bucket\":\"" << GeminiClient::json_escape(e.day_bucket) << "\""
            << ",\"data\":{"
            << "\"app\":\"" << GeminiClient::json_escape(e.app_exe) << "\""
            << ",\"title\":\"" << GeminiClient::json_escape(e.window_title) << "\""
            << ",\"domain\":\"" << GeminiClient::json_escape(e.domain) << "\""
            << ",\"url\":\"" << GeminiClient::json_escape(e.url) << "\""
            << ",\"category\":\"" << GeminiClient::json_escape(e.category) << "\""
            << ",\"status\":\"" << (e.is_afk ? "afk" : "not-afk") << "\"}}";
    }
    oss << "\n]}\n";
    return oss.str();
}

std::string ActivityTracker::export_csv(const std::vector<ActivityEvent>& events) {
    std::ostringstream oss;
    oss << "day_bucket,start_epoch_s,end_epoch_s,duration_s,app_exe,domain,category,is_afk,window_title,url\n";
    for (const auto& e : events) {
        const int64_t dur = std::max<int64_t>(0, e.end_epoch_s - e.start_epoch_s);
        oss << csv_escape(e.day_bucket) << ','
            << e.start_epoch_s << ','
            << e.end_epoch_s << ','
            << dur << ','
            << csv_escape(e.app_exe) << ','
            << csv_escape(e.domain) << ','
            << csv_escape(e.category) << ','
            << (e.is_afk ? 1 : 0) << ','
            << csv_escape(e.window_title) << ','
            << csv_escape(e.url) << '\n';
    }
    return oss.str();
}

std::vector<ActivityEvent> ActivityTracker::import_activitywatch_json(const std::string& json_text,
                                                                      int reset_hour_local,
                                                                      const std::vector<CategoryRule>& user_rules) {
    std::vector<ActivityEvent> out;
    if (json_text.empty()) return out;

    // Scan every `"events"` array in the JSON (supports both ActivityWatch multi-bucket exports
    // `{"buckets": {"aw-watcher-window_...": {"events": [...]}}}` and Lucent's own `{"events": [...]}`).
    size_t search_pos = 0;
    while (true) {
        const size_t ev_key = json_text.find("\"events\"", search_pos);
        if (ev_key == std::string::npos) break;
        const size_t arr_start = json_text.find('[', ev_key + 8);
        if (arr_start == std::string::npos) break;

        // Walk objects inside this array
        size_t pos = arr_start + 1;
        int arr_depth = 1;
        while (pos < json_text.size() && arr_depth > 0) {
            const char c = json_text[pos];
            if (c == '"') {
                ++pos;
                while (pos < json_text.size()) {
                    if (json_text[pos] == '\\') { pos += 2; continue; }
                    if (json_text[pos] == '"') { ++pos; break; }
                    ++pos;
                }
                continue;
            }
            if (c == '[') { ++arr_depth; ++pos; continue; }
            if (c == ']') { --arr_depth; ++pos; continue; }
            if (c == '{' && arr_depth == 1) {
                const size_t obj_start = pos;
                int obj_depth = 0;
                while (pos < json_text.size()) {
                    if (json_text[pos] == '"') {
                        ++pos;
                        while (pos < json_text.size()) {
                            if (json_text[pos] == '\\') { pos += 2; continue; }
                            if (json_text[pos] == '"') { ++pos; break; }
                            ++pos;
                        }
                        continue;
                    }
                    if (json_text[pos] == '{') ++obj_depth;
                    else if (json_text[pos] == '}') {
                        --obj_depth;
                        if (obj_depth == 0) { ++pos; break; }
                    }
                    ++pos;
                }
                const std::string obj = json_text.substr(obj_start, pos - obj_start);
                int64_t start_s = json_get_int64(obj, "start_epoch_s", 0);
                if (start_s <= 0) {
                    const std::string ts = json_get_string(obj, "timestamp");
                    start_s = parse_iso8601_epoch(ts);
                }
                const double dur_d = json_get_double(obj, "duration", 0.0);
                const int64_t dur_s = static_cast<int64_t>(dur_d + 0.5);
                if (start_s <= 0 || dur_s <= 0) continue;

                const std::string status = to_lower_ascii(json_get_string(obj, "status"));
                const bool is_afk = (status == "afk");
                std::string app = json_get_string(obj, "app");
                std::string title = json_get_string(obj, "title");
                std::string url = json_get_string(obj, "url");
                std::string dom = json_get_string(obj, "domain");

                // Skip aw-watcher-afk "not-afk" heartbeat records (they have no app/url)
                if (!is_afk && app.empty() && url.empty() && title.empty()) continue;

                if (dom.empty() && !url.empty()) dom = extract_domain_from_url(url);
                if (app.empty() && !dom.empty()) app = "browser";
                if (is_afk) {
                    app = "AFK";
                    title = "Away from keyboard";
                    dom.clear();
                    url.clear();
                } else if (is_sensitive_window(app, title, url)) {
                    title = "Private window";
                    dom.clear();
                    url.clear();
                } else if (dom.empty()) {
                    dom = infer_domain_from_title(app, title);
                }

                const ClassifiedActivity cls = classify(app, title, dom, url, is_afk, user_rules);
                ActivityEvent ev{};
                ev.day_bucket = SqliteStore::compute_day_bucket(start_s, reset_hour_local);
                ev.start_epoch_s = start_s;
                ev.end_epoch_s = start_s + dur_s;
                ev.app_exe = app;
                ev.window_title = title;
                ev.domain = dom;
                ev.url = url;
                ev.category = cls.category;
                ev.bucket = cls.bucket;
                ev.is_afk = is_afk;
                out.push_back(std::move(ev));
                continue;
            }
            ++pos;
        }
        search_pos = pos;
    }

    std::sort(out.begin(), out.end(), [](const ActivityEvent& a, const ActivityEvent& b) {
        return a.start_epoch_s < b.start_epoch_s;
    });
    return out;
}

} // namespace lucent
