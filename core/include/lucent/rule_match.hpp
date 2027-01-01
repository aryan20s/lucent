#pragma once

#include "lucent/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lucent {

// The window or page being judged. `package` is set on Android only: the app's package name, also
// for browsers (where `app_exe` reads "browser"). On Windows `app_exe` is the executable's file name.
struct GuardTarget {
    std::string app_exe;
    std::string window_title;
    std::string domain;
    std::string url;
    std::string package;
    std::string terminal{}; // the terminal `app_exe` runs in ("alacritty.exe"), see terminals.hpp
};

// Which kind of rule matched. When several of one rule's fields do, exe and package outrank URL, which
// outranks title. A combination counts as its title, or without one as its URL.
enum class MatchKind : uint8_t { None = 0, Exe, Package, Url, Title };

// "exe" | "package" | "url" | "title" ("" for None), as stored in usage_spans.match_kind.
std::string_view match_kind_key(MatchKind kind) noexcept;
MatchKind match_kind_from_key(std::string_view key) noexcept;

struct RuleMatch {
    MatchKind kind = MatchKind::None;
    std::string text; // the exe name, or the part of the package, URL or title the regex found
    // It says more than the app around it: the program in a terminal, or a page in a browser. Such a rule goes
    // before the one for the terminal or the browser itself.
    bool inner = false;
    explicit operator bool() const noexcept { return kind != MatchKind::None; }
};

// The rule with a daily limit that a window counts toward, and why.
struct MatchedService {
    CategoryRule service;
    RuleMatch match;
};

struct RulesProblem {
    MatchKind field = MatchKind::None; // the kind to fix; None with a message means nothing to match
    bool exclude = false;              // the problem is in that kind's exclude field
    std::string message;               // empty: the rules are fine
    int set = -1;                      // the combination it is in, or -1
};

// Time spent in one window (app + title + URL), summed over activity events.
struct WindowTime {
    std::string app;
    std::string title;
    std::string url;
    int64_t seconds = 0;
};

struct MatchPreviewRow {
    MatchKind kind = MatchKind::None;
    std::string app;  // the exe or package the time was spent in
    std::string text; // what matched
    int64_t seconds = 0;
};

struct MatchPreview {
    int64_t total_seconds = 0;
    std::vector<MatchPreviewRow> rows;          // largest first
    int64_t excluded_seconds = 0;               // time that matches but is excluded
    std::vector<MatchPreviewRow> excluded_rows; // by the exclusion that applied, largest first
};

// The one matcher behind category rules, their limits and block whitelists.
namespace rule_match {

// Titles, URLs and packages are tested on their first 512 bytes (std::regex recurses per character).
inline constexpr size_t kMaxTextBytes = 512;

// The names in a comma-separated exe list, trimmed, empty entries dropped. Case is kept.
std::vector<std::string> exe_names(std::string_view list);

// "x.com", "web.whatsapp.com": dotted, ending in a common top-level domain. "com.whatsapp" is not.
bool looks_like_domain(std::string_view s);

// Combinations as text, one a line, and back.
std::string all_to_text(const std::vector<MatchAll>& all);
std::vector<MatchAll> all_from_text(std::string_view text);
inline constexpr size_t kMaxAll = 6; // as many as the editors offer

// Whether any match field is filled (exclusions alone match nothing).
bool has_rules(const MatchRules& r) noexcept;
bool has_exclusions(const MatchRules& r) noexcept;

// `r` as it is stored: fields trimmed, exe lists written "A.exe, B.exe" without repeats.
MatchRules tidy(const MatchRules& r);

// The first problem, in dialog order: Windows apps, window titles, website URLs, Android packages,
// each kind's match field before its exclude field, then the combinations, which need two fields each.
// At least one match field is needed.
RulesProblem problem(const MatchRules& r);

inline constexpr const char* kWholeBrowserProblem =
    "A whole browser can't be allowed. Exclude something from it, or allow sites by URL instead.";

// The problem with a block's whitelist: it may be empty, and may allow a whole browser only when
// something is excluded from it.
RulesProblem allowed_problem(const MatchRules& r);

// How `r` matches `t`, the strongest kind first, or nothing when an exclude field matches it.
// Invalid patterns never match.
RuleMatch match(const MatchRules& r, const GuardTarget& t);

// The exclude field that matches `t`, whether or not anything else in `r` does.
RuleMatch excluded_by(const MatchRules& r, const GuardTarget& t);

// match() for a block's whitelist. A browser's own exe or package counts only with an exclusion;
// without one its pages are judged by URL and title alone, so no list lets the whole web through.
RuleMatch match_allowed(const MatchRules& r, const GuardTarget& t);

// Adds one app by its exact name: an exe to the Windows apps, anything else as an Android package
// pattern ("^com\\.discord$"). An app already listed is not added twice.
void add_app(MatchRules& r, const std::string& app);

// Adds what was allowed for good to a block's whitelist: an app by its name, of a website only this page, by its
// address or else its title. False, with nothing added, when the list would still not allow it: something it
// excludes matches, or nothing names it.
bool allow_target(MatchRules& r, const GuardTarget& t);

// Whether add_app() has nothing to add.
bool lists_app(const MatchRules& r, const std::string& app);

// The regex for a site and its subdomains: "x.com" matches https://x.com/ and https://mobile.x.com/.
std::string site_pattern(const std::string& domain);
// Whether `now` matches all that `before` did, as far as the patterns tell: nothing taken out, no new exception.
bool covers(const MatchRules& now, const MatchRules& before);
// Apps, pages and titles the rules name, each one they match.
std::vector<GuardTarget> samples(const MatchRules& r);

// One regex for several sites, each with its subdomains or a page path ("youtube.com/shorts"); empty for none.
std::string sites_pattern(const std::vector<std::string>& sites);

// The rules for one app or site from the activity lists: its exact name, or the site and its subdomains.
// Empty for an entry no rule can name ("Windows").
MatchRules rules_for_activity(const std::string& label, bool is_site);

// Whether `r` already names that app or site, so a click on it edits `r` instead of adding a rule.
bool names_activity(const MatchRules& r, const std::string& label, bool is_site);

// A program in a terminal is recorded with both names: "claude.exe in alacritty.exe".
std::string app_label(const std::string& program, const std::string& terminal);
// The two names in it. The second is empty for any other app.
std::pair<std::string, std::string> split_app(std::string_view app);
// The app of `t` as activity records it.
std::string activity_app(const GuardTarget& t);

// The target of a recorded activity event: `app` is an exe, an Android package, or an app_label().
GuardTarget activity_target(const std::string& app, const std::string& title, const std::string& url);

// The rule `t` falls under: the first that names the program in a terminal or the page in a browser, else the
// first that matches.
const CategoryRule* first_rule(const std::vector<CategoryRule>& rules, const GuardTarget& t, RuleMatch* match = nullptr);

// The limit `t` counts toward. The first rule that matches decides, as it does for the category (the
// newest rule is first), so a rule without a limit keeps its windows out of older rules' limits. A limit on
// a terminal or a browser is the exception: it also counts what is in it under a rule without one.
std::optional<MatchedService> find(const std::vector<CategoryRule>& rules, const GuardTarget& t);

// Activity events (AFK ones skipped) summed per distinct window, for preview().
std::vector<WindowTime> window_times(const std::vector<ActivityEvent>& events);

// Time per app in `windows`, longest first: what an app field suggests. AFK and placeholders are out.
std::vector<WindowTime> recent_apps(const std::vector<WindowTime>& windows);

// What `r` would have matched in `windows`, and what its exclusions kept out, grouped by app, kind
// and matched text.
MatchPreview preview(const MatchRules& r, const std::vector<WindowTime>& windows, size_t max_rows);

// Rules for entries saved before the kinds were separate. `seen_apps` (real app names from activity
// history) restores the exact case of an app typed in another case.
//  - a service's free-text list: "x.com, discord.exe, com.whatsapp"
//  - a block's allowed apps: "code.exe, wikipedia.org, physics"
//  - a category's one pattern and what it was matched against: "exe" | "domain" | "title" | "any"
MatchRules from_service_links(const std::string& links, const std::vector<std::string>& seen_apps);
MatchRules from_allowed_apps(const std::string& list, const std::vector<std::string>& seen_apps);
MatchRules from_category_pattern(const std::string& pattern, const std::string& field,
                                 const std::vector<std::string>& seen_apps);

// One line for what a span counted: "WhatsApp.Root.exe", "youtube.com/shorts", "Window title “WhatsApp” in alacritty.exe".
std::string describe(MatchKind kind, std::string_view app, std::string_view text);

// What the match fields name, in plain words: sites, Windows apps, Android packages, then titles.
// "^https?://([^/?#]*\\.)?x\\.com([/:?#]|$)" is "x.com", "^com\\.whatsapp$" is "com.whatsapp". A pattern
// with no plain form is shown as written.
std::vector<std::string> plain_matches(const MatchRules& r);

// The rules in one short plain line, for every list that shows rules (the editor shows the patterns):
// "youtube.com, chrome.exe, except window title “Lecture”".
std::string rules_summary(const MatchRules& r);
// Its two halves: "youtube.com, chrome.exe", and "Except window title “Lecture”" (empty without exclusions).
std::string matches_summary(const MatchRules& r);
std::string exclusions_summary(const MatchRules& r);

} // namespace rule_match

} // namespace lucent
