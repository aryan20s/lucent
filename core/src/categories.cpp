#include "lucent/categories.hpp"
#include "lucent/activity.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/rule_match.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>

namespace lucent::categories {

namespace {

constexpr int64_t kMinListedSec = 60;
constexpr int kDefaultPriority = 1000; // every rule added later goes below

struct Default {
    const char* id;
    const char* name;
    const char* category;
    int bucket;
    std::vector<std::string> sites; // hosts with their subdomains, or a path on one
    std::vector<std::string> apps;  // exact exe names
    std::vector<std::string> app_words; // recorded exes containing one of these are listed by name
};

const std::vector<Default>& defaults() {
    // In matching order: short-form video goes before the video sites it lives on
    static const std::vector<Default> kDefaults = {
        {"def_01_short_video", "Short-form video", kDrift, 3,
         {"youtube.com/shorts", "instagram.com/reels", "tiktok.com", "facebook.com/reel"}, {}, {}},
        {"def_02_social", "Social feeds", kDrift, 3,
         {"x.com", "twitter.com", "instagram.com", "reddit.com", "9gag.com", "threads.net"}, {}, {}},
        {"def_03_coding", "Coding tools", "Work", 0, {},
         {"Code.exe", "devenv.exe", "clion64.exe", "idea64.exe", "pycharm64.exe", "rider64.exe", "webstorm64.exe",
          "Cursor.exe", "Windsurf.exe", "nvim.exe", "vim.exe", "sublime_text.exe", "notepad++.exe",
          "WindowsTerminal.exe", "alacritty.exe", "wezterm-gui.exe", "powershell.exe", "pwsh.exe", "cmd.exe"},
         {"clion", "idea64", "pycharm", "rider", "webstorm", "nvim", "vim", "sublime_text", "notepad++"}},
        {"def_04_dev_sites", "Developer sites", "Work", 0,
         {"github.com", "gitlab.com", "stackoverflow.com", "docs.rs", "cppreference.com", "learn.microsoft.com",
          "developer.mozilla.org", "develop.kde.org", "cmake.org", "sqlite.org"}, {}, {}},
        {"def_05_research", "Study and research", "Work", 0,
         {"wikipedia.org", "arxiv.org", "scholar.google.com", "ocw.mit.edu", "leetcode.com"},
         {"anki.exe", "zotero.exe"}, {}},
        {"def_06_documents", "Documents and notes", "Work", 0,
         {"docs.google.com", "sheets.google.com", "notion.so"},
         {"WINWORD.EXE", "EXCEL.EXE", "POWERPNT.EXE", "ONENOTE.EXE", "Obsidian.exe", "Notion.exe", "Acrobat.exe", "SumatraPDF.exe"},
         {"sumatrapdf"}},
        {"def_07_art", "3D, art and design", "Hobby", 1,
         {"figma.com", "blender.org", "itch.io"},
         {"blender.exe", "krita.exe", "Photoshop.exe", "Illustrator.exe", "inkscape.exe", "Aseprite.exe", "Unity.exe", "UnrealEditor.exe"},
         {"gimp", "godot", "unreal"}},
        {"def_08_music", "Music and video editing", "Hobby", 1,
         {"justinguitar.com"},
         {"FL64.exe", "reaper.exe", "Audacity.exe", "Resolve.exe", "obs64.exe"},
         {"ableton", "davinci", "premiere"}},
        {"def_09_games", "Games", "Fun", 2,
         {"steampowered.com"},
         {"steam.exe", "steamwebhelper.exe", "EpicGamesLauncher.exe", "RiotClientServices.exe"},
         {"epicgameslauncher", "riotclient", "minecraft", "hollow_knight", "hades"}},
        {"def_10_streaming", "Streaming and video", "Fun", 2,
         {"youtube.com", "twitch.tv", "netflix.com", "crunchyroll.com", "open.spotify.com", "disneyplus.com", "primevideo.com"},
         {"vlc.exe", "mpv.exe", "Spotify.exe"}, {}},
        {"def_11_messaging", "Messaging", "Communication", 0,
         {"mail.google.com", "discord.com", "slack.com", "web.whatsapp.com", "web.telegram.org"},
         {"Discord.exe", "slack.exe", "Teams.exe", "ms-teams.exe", "Telegram.exe", "WhatsApp.exe", "WhatsApp.Root.exe",
          "OUTLOOK.EXE", "thunderbird.exe", "Zoom.exe"}, {}}};
    return kDefaults;
}

// The phone's apps for the same rules
const std::vector<std::string>& default_packages(std::string_view id) {
    static const std::unordered_map<std::string_view, std::vector<std::string>> kPackages = {
            {"def_01_short_video", {"com.zhiliaoapp.musically", "com.ss.android.ugc.trill", "com.zhiliaoapp.musically.go"}},
            {"def_02_social", {"com.twitter.android", "com.twitter.android.lite", "com.instagram.android", "com.instagram.lite", "com.instagram.barcelona", "com.reddit.frontpage", "com.ninegag.android.app"}},
            {"def_03_coding", {"com.termux", "com.foxdebug.acode"}},
            {"def_04_dev_sites", {"com.github.android"}},
            {"def_05_research", {"com.ichi2.anki", "org.wikipedia", "org.zotero.android"}},
            {"def_06_documents", {"com.google.android.apps.docs", "com.google.android.apps.docs.editors.docs", "com.google.android.apps.docs.editors.sheets", "com.google.android.apps.docs.editors.slides", "com.google.android.keep", "notion.id", "md.obsidian", "com.microsoft.office.word", "com.microsoft.office.excel", "com.microsoft.office.powerpoint", "com.microsoft.office.onenote", "com.microsoft.office.officehubrow", "com.adobe.reader"}},
            {"def_07_art", {"com.adsk.sketchbook", "org.krita", "jp.ne.ibis.ibispaintx.app"}},
            {"def_08_music", {"com.bandlab.bandlab", "com.kinemaster.kinemasterfree"}},
            {"def_09_games", {"com.valvesoftware.android.steam.community", "com.valvesoftware.steamlink", "com.mojang.minecraftpe", "com.roblox.client", "com.supercell.clashofclans", "com.supercell.clashroyale", "com.supercell.brawlstars"}},
            {"def_10_streaming", {"com.google.android.youtube", "com.google.android.apps.youtube.music", "tv.twitch.android.app", "com.netflix.mediaclient", "com.crunchyroll.crunchyroid", "com.spotify.music", "com.disney.disneyplus", "com.amazon.avod.thirdpartyclient", "org.videolan.vlc"}},
            {"def_11_messaging", {"com.discord", "com.Slack", "com.whatsapp", "com.whatsapp.w4b", "org.telegram.messenger", "org.thoughtcrime.securesms", "com.microsoft.teams", "com.google.android.apps.messaging", "com.samsung.android.messaging", "com.google.android.gm", "com.microsoft.office.outlook", "us.zoom.videomeetings"}},
    };
    static const std::vector<std::string> kNone;
    const auto it = kPackages.find(id);
    return it != kPackages.end() ? it->second : kNone;
}

void push_unique(std::vector<std::string>& v, const std::string& s) {
    if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
}

bool is_exe(const std::string& lower) {
    return lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".exe") == 0;
}

} // namespace

int bucket_index(const std::string& category, LifeBucket bucket) noexcept {
    if (category == kDrift) return 3;
    if (bucket == LifeBucket::Hobby) return 1;
    if (bucket == LifeBucket::Fun) return 2;
    return 0;
}

const char* bucket_category(int index) noexcept {
    switch (index) {
    case 1:  return "Hobby";
    case 2:  return "Fun";
    case 3:  return kDrift;
    default: return "Work";
    }
}

LifeBucket bucket_of(int index) noexcept {
    return index == 1 ? LifeBucket::Hobby : (index == 2 || index == 3) ? LifeBucket::Fun : LifeBucket::Work;
}

std::vector<CategoryRule> default_rules(const std::vector<std::string>& seen_apps, bool android) {
    std::vector<CategoryRule> out;
    out.reserve(defaults().size());
    for (const Default& d : defaults()) {
        std::vector<std::string> apps;
        for (const std::string& app : d.apps) {
            const std::string lo = text::to_lower_ascii(app);
            const auto real = std::find_if(seen_apps.begin(), seen_apps.end(),
                                           [&](const std::string& s) { return text::to_lower_ascii(s) == lo; });
            push_unique(apps, real != seen_apps.end() ? *real : app);
        }
        for (const std::string& s : seen_apps) {
            const std::string lo = text::to_lower_ascii(s);
            if (is_exe(lo) && std::any_of(d.app_words.begin(), d.app_words.end(),
                                          [&](const std::string& w) { return lo.find(w) != std::string::npos; })) {
                push_unique(apps, s);
            }
        }
        CategoryRule r{};
        r.id = d.id;
        r.name = d.name;
        r.category = d.category;
        r.bucket = bucket_of(d.bucket);
        r.priority = kDefaultPriority;
        if (android) {
            for (const std::string& p : default_packages(d.id)) rule_match::add_app(r.rules, p);
            apps.clear();
        }
        for (const std::string& a : apps) r.rules.exe += (r.rules.exe.empty() ? "" : ", ") + a;
        r.rules.url = rule_match::sites_pattern(d.sites);
        out.push_back(std::move(r));
    }
    return out;
}

std::string default_name(const MatchRules& rules) {
    const std::vector<std::string> entries = rule_match::plain_matches(rules);
    if (entries.empty()) return "Rule";
    std::string name = entries.front();
    if (is_exe(text::to_lower_ascii(name))) name.resize(name.size() - 4);
    return name;
}

CategoryRule rule_for_activity(const std::string& label, bool is_site, int bucket) {
    CategoryRule r{};
    r.rules = rule_match::rules_for_activity(label, is_site);
    r.name = default_name(r.rules);
    r.category = bucket_category(bucket);
    r.bucket = bucket_of(bucket);
    return r;
}

void categorize_limit(CategoryRule& limit, const std::vector<CategoryRule>& rules) {
    // What it matches, as recorded activity: its apps, its sites, its packages
    std::vector<GuardTarget> targets;
    for (const std::string& exe : rule_match::exe_names(limit.rules.exe)) targets.push_back(rule_match::activity_target(exe, "", ""));
    MatchRules part{};
    part.url = limit.rules.url;
    for (const std::string& site : rule_match::plain_matches(part)) targets.push_back(rule_match::activity_target("browser", "", "https://" + site));
    part = {};
    part.package = limit.rules.package;
    for (const std::string& pkg : rule_match::plain_matches(part)) targets.push_back(rule_match::activity_target(pkg, "", ""));

    for (const auto& list : {rules, default_rules()}) {
        for (const GuardTarget& t : targets) {
            for (const CategoryRule& r : list) {
                if (!rule_match::match(r.rules, t)) continue;
                limit.category = r.category;
                limit.bucket = r.bucket;
                return;
            }
        }
    }
    limit.category = kDrift;
    limit.bucket = bucket_of(3);
}

std::vector<CategoryRule> in_force(std::vector<CategoryRule> rules, bool off_duty) {
    if (off_duty) {
        for (auto& r : rules) if (r.allow_off_duty) r.daily_limit_sec = -1;
    }
    return rules;
}

std::string off_duty_names(const std::vector<CategoryRule>& rules) {
    std::vector<std::string> names;
    for (const auto& r : rules) if (r.allow_off_duty && r.has_limit()) names.push_back(r.name);
    if (names.empty()) return {};
    if (names.size() == 1) return names[0];
    if (names.size() == 2) return names[0] + " and " + names[1];
    return names[0] + ", " + names[1] + " and " + (names.size() == 3 ? names[2] : std::to_string(names.size() - 2) + " more");
}

std::string coverage(const std::vector<CategoryRule>& rules, const GuardTarget& target,
                     const std::unordered_map<std::string, int64_t>& used) {
    if (const auto hit = GuardEngine::find_matching_service(rules, target)) {
        const CategoryRule& r = hit->service;
        if (r.daily_limit_sec == 0) return "counts toward " + r.name + ", always blocked";
        const auto it = used.find(r.id);
        return "counts toward " + r.name + ", " + std::to_string((it != used.end() ? it->second : 0) / 60) + " of " +
               std::to_string(r.daily_limit_sec / 60) + " min today";
    }
    const std::string& app = target.package.empty() ? target.app_exe : target.package;
    const CategoryRule* r = ActivityTracker::find_rule(rules, app, target.window_title, target.domain, target.url);
    return r ? "is covered by " + r->name : "is not covered by a rule";
}

Usage usage(const std::vector<ActivityEvent>& events, const ActivityEvent* live_event,
            const std::vector<CategoryRule>& rules, const std::vector<std::string>& skip_apps) {
    // A week repeats the same windows many times: each distinct one is matched once
    struct Window {
        const ActivityEvent* ev;
        int64_t seconds = 0;
    };
    std::unordered_map<std::string, Window> windows;
    const auto add = [&](const ActivityEvent& ev) {
        const int64_t dur = ev.end_epoch_s - ev.start_epoch_s;
        if (dur <= 0 || ev.is_afk) return;
        const std::string key = ev.app_exe + '\x1F' + ev.window_title + '\x1F' + ev.domain + '\x1F' + ev.url;
        windows.try_emplace(key, Window{&ev, 0}).first->second.seconds += dur;
    };
    bool live_stored = false;
    for (const auto& ev : events) {
        const bool is_live = live_event && live_event->id > 0 && ev.id == live_event->id;
        add(is_live ? *live_event : ev);
        live_stored = live_stored || is_live;
    }
    if (live_event && !live_stored) add(*live_event);

    Usage out;
    std::unordered_map<std::string, Uncategorized> loose;
    for (const auto& [key, w] : windows) {
        const ActivityEvent& ev = *w.ev;
        if (const CategoryRule* r = ActivityTracker::find_rule(rules, ev.app_exe, ev.window_title, ev.domain, ev.url)) {
            out.seconds_by_rule[r->id] += w.seconds;
            continue;
        }
        const ClassifiedActivity cls = ActivityTracker::classify(ev.app_exe, ev.window_title, ev.domain, ev.url, false, rules);
        if (cls.category != kUncategorized) continue; // Lucent and the system shell
        const bool site = !ev.domain.empty();
        if (!site && (ActivityTracker::is_browser_exe(ev.app_exe) ||
                      std::find(skip_apps.begin(), skip_apps.end(), ev.app_exe) != skip_apps.end())) continue;
        const std::string& label = site ? ev.domain : ev.app_exe;
        if (!rule_match::has_rules(rule_match::rules_for_activity(label, site))) continue;
        auto& u = loose[(site ? "s:" : "a:") + label];
        u.label = label;
        u.is_site = site;
        u.seconds += w.seconds;
    }
    for (auto& [key, u] : loose) {
        if (u.seconds >= kMinListedSec) out.uncategorized.push_back(std::move(u));
    }
    std::sort(out.uncategorized.begin(), out.uncategorized.end(), [](const Uncategorized& a, const Uncategorized& b) {
        return a.seconds != b.seconds ? a.seconds > b.seconds : a.label < b.label;
    });
    return out;
}

View view(const std::vector<CategoryRule>& rules, const Usage& usage, const Query& query) {
    View out;
    const std::string typed = text::trim_ascii(query.text);
    const std::string q = text::to_lower_ascii(typed);
    const auto has = [&](const std::string& s) { return text::to_lower_ascii(s).find(q) != std::string::npos; };
    GuardTarget address = GuardEngine::target_from_query(typed);
    // A browser reports its host in lowercase, however it was typed ("Reddit.com" from a phone keyboard)
    if (const size_t scheme = address.url.find("://"); scheme != std::string::npos) {
        const size_t host_end = std::min(address.url.find_first_of("/?#", scheme + 3), address.url.size());
        address.url = text::to_lower_ascii(address.url.substr(0, host_end)) + address.url.substr(host_end);
    }
    const auto found = [&](const CategoryRule& r, int bucket) {
        // What the list shows, the patterns themselves as the editor shows them, or the page an address names
        return q.empty() || has(r.name) || has(r.category) || has(bucket_category(bucket)) ||
               has(rule_match::rules_summary(r.rules)) || has(r.rules.url) || has(r.rules.title) || has(r.rules.package) ||
               (!address.url.empty() && rule_match::match(r.rules, address).kind == MatchKind::Url);
    };
    for (const CategoryRule& r : rules) {
        const int bucket = bucket_index(r.category, r.bucket);
        if (!found(r, bucket)) continue;
        const bool in_bucket = query.bucket < 0 || query.bucket == bucket;
        if (r.has_limit() && in_bucket) ++out.limited;
        if (query.limited && !r.has_limit()) continue;
        ++out.counts[0];
        ++out.counts[static_cast<size_t>(bucket) + 1];
        if (!in_bucket) continue;
        const auto it = usage.seconds_by_rule.find(r.id);
        out.rows.push_back(Row{r, it != usage.seconds_by_rule.end() ? it->second : 0});
    }

    const auto name = [](const Row& r) { return text::to_lower_ascii(r.rule.name); };
    const auto by_key = [&](const Row& a, const Row& b) -> int {
        switch (query.sort) {
        case Sort::Name: return name(a).compare(name(b));
        case Sort::Category: {
            const int ba = bucket_index(a.rule.category, a.rule.bucket), bb = bucket_index(b.rule.category, b.rule.bucket);
            return ba != bb ? ba - bb : text::to_lower_ascii(a.rule.category).compare(text::to_lower_ascii(b.rule.category));
        }
        case Sort::Usage: break;
        }
        return a.seconds < b.seconds ? -1 : a.seconds > b.seconds ? 1 : 0;
    };
    std::stable_sort(out.rows.begin(), out.rows.end(), [&](const Row& a, const Row& b) {
        if (const int c = by_key(a, b); c != 0) return query.descending ? c > 0 : c < 0;
        return a.seconds != b.seconds ? a.seconds > b.seconds : name(a) < name(b);
    });
    if (query.bucket < 0 && !query.limited) {
        for (const Uncategorized& u : usage.uncategorized) {
            if (!q.empty() && !has(u.label)) continue;
            out.uncategorized.push_back(u);
            out.uncategorized_seconds += u.seconds;
        }
    }
    return out;
}

} // namespace lucent::categories
