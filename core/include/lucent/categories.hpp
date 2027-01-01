#pragma once

#include "lucent/rule_match.hpp"
#include "lucent/types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace lucent {

// The Categories page (Statistics) and the rules every install starts with. Desktop and Android
// draw the same View, so search, filters, order and totals cannot differ between them.
namespace categories {

inline constexpr const char* kDrift = "Mindless Drift";
inline constexpr const char* kUncategorized = "Uncategorized";

// 0 Work, 1 Hobby, 2 Fun, 3 Mindless Drift: the four choices of a category dialog.
int bucket_index(const std::string& category, LifeBucket bucket) noexcept;
// The category label a bucket choice stands for ("Work" … "Mindless Drift"), and its LifeBucket.
const char* bucket_category(int index) noexcept;
LifeBucket bucket_of(int index) noexcept;

// The editable rules a new database starts with. They are the oldest rules, so any rule added later wins.
// `seen_apps` (real app names from history) gives an app its recorded case, and adds the versioned
// names a fixed list cannot know ("gimp-2.10.exe"). `android` names the phone's apps instead.
std::vector<CategoryRule> default_rules(const std::vector<std::string>& seen_apps = {}, bool android = false);


// The name shown for a rule saved without one: the first thing it matches ("Discord", "ocw.mit.edu").
std::string default_name(const MatchRules& rules);

// A new rule that puts one app or site in a bucket (0..3). Its rules are empty for an
// entry no rule can name.
CategoryRule rule_for_activity(const std::string& label, bool is_site, int bucket);

// Gives a limit from before limits were part of rules a category: that of what it matches, by `rules`,
// then by the defaults, or Mindless Drift.
void categorize_limit(CategoryRule& limit, const std::vector<CategoryRule>& rules);

// What a window falls under, to follow its name: "counts toward Reddit, 3 of 7 min today", "is covered by
// Coding tools" or "is not covered by a rule". `used` holds today's seconds per limited rule.
std::string coverage(const std::vector<CategoryRule>& rules, const GuardTarget& target,
                     const std::unordered_map<std::string, int64_t>& used);

// The rules as they count now: off duty, those allowed after Park & Close have no limit. Their time then is
// not counted toward it either.
std::vector<CategoryRule> in_force(std::vector<CategoryRule> rules, bool off_duty);
// Names what Park & Close allows: "Discord", "Discord and Steam", "Discord, Steam and 2 more". Empty: nothing.
std::string off_duty_names(const std::vector<CategoryRule>& rules);

// ---- Changing a limit ----
// Stricter counts at once. Looser waits for a daily reset at least 6 hours away, so a limit cannot be lifted at the
// moment it is in the way.
inline constexpr int64_t kLooserNoticeSec = 6 * 3600;
inline constexpr int64_t kNewLimitUndoSec = 10 * 60; // a limit this new can be changed freely
int64_t looser_from(int64_t now_s, int reset_hour) noexcept;

struct RuleChange {
    CategoryRule to;     // the rule as it will be; of one to be deleted, its id
    bool remove = false;
    int64_t due_s = 0;
};
// An edit of `old`: what counts from now on, and what waits.
struct RuleEdit {
    CategoryRule now;
    std::optional<RuleChange> later;
};
RuleEdit split_edit(const CategoryRule* old, const CategoryRule& edited, int64_t now_s, int reset_hour);
// Whether deleting it waits too.
bool deletes_later(const CategoryRule& rule, int64_t now_s) noexcept;
bool same_rule(const CategoryRule& a, const CategoryRule& b);

// Apps, titles and pages whose time counts with nobody at the keyboard. What is added counts at once; what is taken
// out still does until `due_s` while there are limits.
struct CountIdle {
    MatchRules now;
    MatchRules later;  // while due_s > 0: the list as it will be
    int64_t due_s = 0;

    const MatchRules& edited() const noexcept { return due_s > 0 ? later : now; }
    bool matches(const GuardTarget& t) const;
};
CountIdle edit_count_idle(const CountIdle& old, const MatchRules& edited, bool has_limits, int64_t now_s, int reset_hour);
bool same_matches(const MatchRules& a, const MatchRules& b);
// "None", "vlc.exe", "vlc.exe and Zoom.exe" or "vlc.exe, Zoom.exe and 2 more".
std::string short_list(const MatchRules& rules);

// The first other rule that already matches something the rule `id` (empty for a new one) would newly match with
// `edited`, or none. `windows` is recent activity to try it on.
struct Clash {
    const CategoryRule* rule = nullptr;
    std::string what; // "youtube.com"
    MatchKind kind = MatchKind::None;
};
Clash clash(const std::vector<CategoryRule>& rules, const MatchRules& edited, const std::string& id, const std::vector<WindowTime>& windows);

// `windows` without those that other rules take from `edited`: pages in its browser, programs in its terminal.
std::vector<WindowTime> left_to(const std::vector<CategoryRule>& rules, const MatchRules& edited, const std::string& id, std::vector<WindowTime> windows);

struct Uncategorized {
    std::string label; // an exe, a package or a site
    bool is_site = false;
    int64_t seconds = 0;
};

// Time per rule, and what no rule covers (a minute or more, longest first).
struct Usage {
    std::unordered_map<std::string, int64_t> seconds_by_rule;
    std::vector<Uncategorized> uncategorized;
};

// `skip_apps` are left out of the uncategorized list: the home screen, browsers without a page.
Usage usage(const std::vector<ActivityEvent>& events, const ActivityEvent* live_event,
            const std::vector<CategoryRule>& rules, const std::vector<std::string>& skip_apps = {});

enum class Sort : int { Usage = 0, Name = 1, Category = 2 };

struct Query {
    std::string text;     // found in names, categories and what a rule matches; an address finds the rules that cover it
    int bucket = -1;      // 0..3, or -1 for all
    bool limited = false; // only rules with a daily limit
    Sort sort = Sort::Usage;
    bool descending = true;
};

struct Row {
    CategoryRule rule;
    int64_t seconds = 0;
};

struct View {
    std::vector<Row> rows;                    // in the query's order; equal ones by time, then name
    std::array<int, 5> counts{};              // all, Work, Hobby, Fun, Drift — for the search and limit filter
    int limited = 0;                          // rules with a limit, for the search and bucket
    std::vector<Uncategorized> uncategorized; // empty while a filter is on
    int64_t uncategorized_seconds = 0;
};

View view(const std::vector<CategoryRule>& rules, const Usage& usage, const Query& query);

} // namespace categories

} // namespace lucent
