#include "lucent/rule_match.hpp"
#include "lucent/activity.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <mutex>
#include <regex>
#include <unordered_map>

namespace lucent {

namespace {

constexpr size_t kMaxMatchText = 80;    // bytes of matched text kept for a span or a preview row
constexpr size_t kRegexCacheCap = 256;  // the dialog compiles a pattern per keystroke

bool is_set(std::string_view field) noexcept {
    return std::any_of(field.begin(), field.end(), [](char c) { return !std::isspace(static_cast<unsigned char>(c)); });
}

int rank(MatchKind k) noexcept {
    switch (k) {
    case MatchKind::Exe:
    case MatchKind::Package: return 3;
    case MatchKind::Url:     return 2;
    case MatchKind::Title:   return 1;
    case MatchKind::None:    break;
    }
    return 0;
}

const char* field_label(MatchKind k) noexcept {
    switch (k) {
    case MatchKind::Exe:     return "Windows apps";
    case MatchKind::Title:   return "Window titles";
    case MatchKind::Url:     return "Website URLs";
    case MatchKind::Package: return "Android packages";
    case MatchKind::None:    break;
    }
    return "";
}

// UTF-8 safe prefix of at most `max` bytes.
std::string clip_utf8(std::string_view s, size_t max) {
    if (s.size() <= max) return std::string(s);
    size_t n = max;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return std::string(s.substr(0, n));
}

const char* regex_error_text(std::regex_constants::error_type code) {
    using namespace std::regex_constants;
    switch (code) {
    case error_paren:      return "a parenthesis is not closed";
    case error_brack:      return "a bracket is not closed";
    case error_brace:      return "a brace is not closed";
    case error_badbrace:   return "a {n,m} repeat is not valid";
    case error_range:      return "a character range is not valid";
    case error_escape:     return "an escape is not valid";
    case error_badrepeat:  return "a repeat (*, + or ?) has nothing to repeat";
    case error_backref:    return "a back reference has no group";
    case error_complexity:
    case error_stack:      return "the pattern is too complex";
    default:               return "the pattern is not valid";
    }
}

struct Compiled {
    std::shared_ptr<const std::regex> re; // null when the pattern does not compile
    std::string error;
};

Compiled compile(const std::string& pattern) {
    static std::mutex mu;
    static std::unordered_map<std::string, Compiled> cache;
    std::lock_guard<std::mutex> lock(mu);
    if (auto it = cache.find(pattern); it != cache.end()) return it->second;
    Compiled c;
    try {
        c.re = std::make_shared<const std::regex>(pattern, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::regex_error& e) {
        c.error = regex_error_text(e.code());
    }
    if (cache.size() >= kRegexCacheCap) cache.clear();
    cache.emplace(pattern, c);
    return c;
}

// Searches the first kMaxTextBytes of `text`; a runtime regex failure counts as no match.
bool search(const std::regex& re, std::string_view text, std::string* matched) {
    const std::string_view s = text.substr(0, std::min(text.size(), rule_match::kMaxTextBytes));
    const char* begin = s.empty() ? "" : s.data();
    std::cmatch m;
    try {
        if (!std::regex_search(begin, begin + s.size(), m, re)) return false;
    } catch (const std::regex_error&) {
        return false;
    }
    if (matched) *matched = clip_utf8(std::string_view(m[0].first, static_cast<size_t>(m[0].length())), kMaxMatchText);
    return true;
}

bool search_field(const std::string& pattern, std::string_view text, std::string* matched) {
    if (!is_set(pattern) || text.empty()) return false;
    const Compiled c = compile(pattern);
    return c.re && search(*c.re, text, matched);
}

bool ends_with_exe_any_case(std::string_view s) {
    if (s.size() <= 4) return false;
    return text::to_lower_ascii(std::string(s.substr(s.size() - 4))) == ".exe";
}

// ---- Old free-text lists ------------------------------------------------------------------------

bool is_domain(const std::string& lo) {
    static constexpr const char* kTlds[] = {
        "com", "org", "net", "io", "dev", "edu", "gov", "ai", "tv", "gg", "rs", "app", "co", "me", "so",
        "be", "uk", "de", "fr", "jp", "in", "us", "info", "xyz", "ly", "fm", "to", "gl", "cc", "ca",
        "au", "eu", "nl", "ru", "br", "it", "es", "ch", "se", "no", "pl"};
    const size_t dot = lo.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= lo.size()) return false;
    for (char c : lo) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-')) return false;
    }
    const std::string tld = lo.substr(dot + 1);
    return std::any_of(std::begin(kTlds), std::end(kTlds), [&](const char* t) { return tld == t; });
}

std::string regex_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (std::strchr("\\^$.|?*+()[]{}", c) && c != '\0') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

// The URL regex of a site and its subdomains, or of a page path on it ("youtube.com/shorts").
std::string page_regex(const std::string& lower) {
    const size_t slash = lower.find('/');
    const std::string host = "^https?://([^/?#]*\\.)?" + regex_escape(lower.substr(0, slash));
    return slash == std::string::npos ? host + "([/:?#]|$)" : host + regex_escape(lower.substr(slash));
}

// The old lists ignored case. A word typed all in lowercase also finds its capitalized form, the way
// titles write names: "steam" becomes "[Ss]team". Words typed with a capital keep their case.
std::string word_regex(const std::string& words) {
    const bool lower = std::none_of(words.begin(), words.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
    if (!lower) return regex_escape(words);
    std::string out;
    bool start = true;
    for (char c : words) {
        const bool letter = c >= 'a' && c <= 'z';
        if (letter && start) out += std::string("[") + static_cast<char>(c - 'a' + 'A') + c + "]";
        else out += regex_escape(std::string_view(&c, 1));
        start = c == ' ' || c == '-';
    }
    return out;
}

std::string join_alternatives(const std::vector<std::string>& alts) {
    if (alts.empty()) return {};
    if (alts.size() == 1) return alts[0];
    std::string out;
    for (size_t i = 0; i < alts.size(); ++i) out += (i ? "|(?:" : "(?:") + alts[i] + ")";
    return out;
}

void push_unique(std::vector<std::string>& v, std::string s) {
    if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(std::move(s));
}

// Tokens of an old list, case kept: split on commas, semicolons, pipes, spaces and middle dots,
// without "https://", "www." and wrapping punctuation.
std::vector<std::string> link_tokens(const std::string& raw) {
    std::vector<std::string> out;
    std::string cur;
    const auto flush = [&]() {
        std::string t = cur;
        cur.clear();
        const std::string lo = text::to_lower_ascii(t);
        if (const size_t sep = lo.find("://"); sep != std::string::npos) {
            const std::string_view scheme(lo.data(), sep);
            if (scheme == "https" || scheme == "http") t = t.substr(sep + 3);
        }
        if (text::to_lower_ascii(t).rfind("www.", 0) == 0) t = t.substr(4);
        while (!t.empty() && std::strchr("/.(\"", t.front())) t.erase(t.begin());
        while (!t.empty() && std::strchr("/)\",;", t.back())) t.pop_back();
        const std::string tl = text::to_lower_ascii(t);
        if (tl.size() >= 2 && tl != "on-task" && tl != "free" && tl != "android") out.push_back(t);
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        const bool middot = (c == 0xC2 && i + 1 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xB7);
        if (middot || c == ',' || c == ';' || c == '|' || std::isspace(c)) {
            if (middot) ++i;
            flush();
        } else {
            cur.push_back(static_cast<char>(c));
        }
    }
    flush();
    return out;
}

// Old entries sorted into the kinds they become.
struct Converted {
    std::vector<std::string> exes, titles, urls, packages;

    // An app from history: exes and packages go to their own field, placeholders nowhere.
    void add_app(const std::string& app) {
        if (ends_with_exe_any_case(app)) push_unique(exes, app);
        else if (app.find('.') != std::string::npos) push_unique(packages, "^" + regex_escape(app) + "$");
    }
    MatchRules rules() const {
        MatchRules r;
        for (const auto& e : exes) r.exe += (r.exe.empty() ? "" : ", ") + e;
        r.title = join_alternatives(titles);
        r.url = join_alternatives(urls);
        r.package = join_alternatives(packages);
        return r;
    }
};

// The recorded app named `lower`, in its real case: "code.exe" or, with `by_base`, "code".
std::string seen_app(const std::vector<std::string>& seen, const std::string& lower, bool by_base) {
    for (const auto& e : seen) {
        std::string el = text::to_lower_ascii(e);
        if (by_base && el.size() > 4 && el.compare(el.size() - 4, 4, ".exe") == 0) el.resize(el.size() - 4);
        if (el == lower) return e;
    }
    return {};
}

bool is_browser(const GuardTarget& t) {
    return t.app_exe == "browser" || ActivityTracker::is_browser_exe(t.app_exe);
}

// The strongest of four fields that matches `t`: app, then URL, then title.
RuleMatch first_hit(const std::string& exe, const std::string& title, const std::string& url,
                    const std::string& package, const GuardTarget& t) {
    RuleMatch m;
    if (t.package.empty()) {
        if (!t.app_exe.empty() && is_set(exe)) {
            for (const std::string& name : rule_match::exe_names(exe)) {
                if (name == t.app_exe) return {MatchKind::Exe, name};
            }
        }
    } else if (search_field(package, t.package, &m.text)) {
        m.kind = MatchKind::Package;
        return m;
    }
    if (search_field(url, t.url, &m.text)) {
        m.kind = MatchKind::Url;
        return m;
    }
    if (is_set(title) && !t.window_title.empty()) {
        // Browser titles are judged without the browser's name ("WhatsApp — Zen Browser" -> "WhatsApp")
        const std::string shown = is_browser(t) ? ActivityTracker::clean_browser_title(t.window_title) : t.window_title;
        if (search_field(title, shown, &m.text)) {
            m.kind = MatchKind::Title;
            return m;
        }
    }
    return {};
}

void sort_and_cap(std::vector<MatchPreviewRow>& rows, size_t max_rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const MatchPreviewRow& a, const MatchPreviewRow& b) { return a.seconds > b.seconds; });
    if (rows.size() > max_rows) rows.resize(max_rows);
}

} // namespace

std::string_view match_kind_key(MatchKind kind) noexcept {
    switch (kind) {
    case MatchKind::Exe:     return "exe";
    case MatchKind::Package: return "package";
    case MatchKind::Url:     return "url";
    case MatchKind::Title:   return "title";
    case MatchKind::None:    break;
    }
    return "";
}

MatchKind match_kind_from_key(std::string_view key) noexcept {
    if (key == "exe") return MatchKind::Exe;
    if (key == "package") return MatchKind::Package;
    if (key == "url") return MatchKind::Url;
    if (key == "title") return MatchKind::Title;
    return MatchKind::None;
}

namespace rule_match {

std::vector<std::string> exe_names(std::string_view list) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= list.size()) {
        size_t end = list.find_first_of(",;", start);
        if (end == std::string_view::npos) end = list.size();
        std::string name = text::trim_ascii(list.substr(start, end - start));
        if (!name.empty()) push_unique(out, std::move(name));
        start = end + 1;
    }
    return out;
}

bool looks_like_domain(std::string_view s) {
    return is_domain(text::to_lower_ascii(std::string(s)));
}

bool has_rules(const MatchRules& r) noexcept {
    return is_set(r.exe) || is_set(r.title) || is_set(r.url) || is_set(r.package);
}

bool has_exclusions(const MatchRules& r) noexcept {
    return is_set(r.not_exe) || is_set(r.not_title) || is_set(r.not_url) || is_set(r.not_package);
}

MatchRules tidy(const MatchRules& r) {
    const auto exes = [](const std::string& list) {
        std::string out;
        for (const auto& e : exe_names(list)) out += (out.empty() ? "" : ", ") + e;
        return out;
    };
    MatchRules t;
    t.exe = exes(r.exe);
    t.title = text::trim_ascii(r.title);
    t.url = text::trim_ascii(r.url);
    t.package = text::trim_ascii(r.package);
    t.not_exe = exes(r.not_exe);
    t.not_title = text::trim_ascii(r.not_title);
    t.not_url = text::trim_ascii(r.not_url);
    t.not_package = text::trim_ascii(r.not_package);
    return t;
}

RulesProblem problem(const MatchRules& r) {
    struct Field { MatchKind kind; bool exclude; const std::string* value; };
    const Field fields[] = {
        {MatchKind::Exe, false, &r.exe}, {MatchKind::Exe, true, &r.not_exe},
        {MatchKind::Title, false, &r.title}, {MatchKind::Title, true, &r.not_title},
        {MatchKind::Url, false, &r.url}, {MatchKind::Url, true, &r.not_url},
        {MatchKind::Package, false, &r.package}, {MatchKind::Package, true, &r.not_package}};
    for (const Field& f : fields) {
        if (!is_set(*f.value)) continue;
        const std::string label = std::string(field_label(f.kind)) + (f.exclude ? ", except: " : ": ");
        if (f.kind == MatchKind::Exe) {
            for (const std::string& name : exe_names(*f.value)) {
                if (!ends_with_exe_any_case(name) || name.find_first_of("\\/:*?\"<>|") != std::string::npos) {
                    return {f.kind, f.exclude, label + "use full file names, such as WhatsApp.Root.exe."};
                }
            }
            continue;
        }
        const Compiled c = compile(*f.value);
        if (!c.re) return {f.kind, f.exclude, label + c.error + "."};
        // A pattern that matches nothing at all ("", ".*", "a?") would count, or exclude, every window
        if (search(*c.re, std::string_view(), nullptr)) {
            return {f.kind, f.exclude, label + "this pattern matches everything."};
        }
    }
    if (!has_rules(r)) return {MatchKind::None, false, "Fill in at least one rule to match."};
    return {};
}

RulesProblem allowed_problem(const MatchRules& r) {
    if (!has_rules(r) && !has_exclusions(r)) return {};
    RulesProblem p = problem(r);
    if (!p.message.empty() || has_exclusions(r)) return p;
    for (const std::string& name : exe_names(r.exe)) {
        if (ActivityTracker::is_browser_exe(name)) {
            return {MatchKind::Exe, false, kWholeBrowserProblem};
        }
    }
    return {};
}

RuleMatch excluded_by(const MatchRules& r, const GuardTarget& t) {
    return first_hit(r.not_exe, r.not_title, r.not_url, r.not_package, t);
}

RuleMatch match(const MatchRules& r, const GuardTarget& t) {
    RuleMatch m = first_hit(r.exe, r.title, r.url, r.package, t);
    if (m && has_exclusions(r) && excluded_by(r, t)) return {};
    return m;
}

RuleMatch match_allowed(const MatchRules& r, const GuardTarget& t) {
    if (!is_browser(t) || has_exclusions(r)) return match(r, t);
    GuardTarget page = t;
    page.app_exe = "browser";
    page.package.clear();
    return match(r, page);
}

bool lists_app(const MatchRules& r, const std::string& app) {
    if (app.empty()) return false;
    if (ends_with_exe_any_case(app)) {
        const auto names = exe_names(r.exe);
        return std::find(names.begin(), names.end(), app) != names.end();
    }
    return search_field(r.package, app, nullptr);
}

void add_app(MatchRules& r, const std::string& app) {
    const std::string name = text::trim_ascii(app);
    if (name.empty() || lists_app(r, name)) return;
    if (ends_with_exe_any_case(name)) {
        std::string list;
        for (const auto& e : exe_names(r.exe)) list += e + ", ";
        r.exe = list + name;
    } else {
        r.package = text::trim_ascii(r.package) + (is_set(r.package) ? "|" : "") + "^" + regex_escape(name) + "$";
    }
}

std::string site_pattern(const std::string& domain) {
    return page_regex(text::to_lower_ascii(domain));
}

MatchRules rules_for_activity(const std::string& label, bool is_site) {
    MatchRules r;
    if (is_site) r.url = site_pattern(label);
    else if (label.find('.') != std::string::npos) add_app(r, label);
    return r;
}

bool names_activity(const MatchRules& r, const std::string& label, bool is_site) {
    if (!is_site) return lists_app(r, label);
    return match(r, activity_target("browser", "", "https://" + label + "/")).kind == MatchKind::Url;
}

GuardTarget activity_target(const std::string& app, const std::string& title, const std::string& url) {
    GuardTarget t{};
    t.app_exe = app;
    t.window_title = title;
    t.url = url;
    // Android records package names, which are dotted and never end in .exe
    if (app.find('.') != std::string::npos && !ends_with_exe_any_case(app)) t.package = app;
    return t;
}

std::optional<MatchedService> find(const std::vector<ServiceGroup>& services, const GuardTarget& t) {
    std::optional<MatchedService> best;
    for (const auto& svc : services) {
        RuleMatch m = match(svc.rules, t);
        if (!m) continue;
        if (!best || rank(m.kind) > rank(best->match.kind)) {
            best = MatchedService{svc, std::move(m)};
            if (rank(best->match.kind) == 3) break; // nothing outranks an app match
        }
    }
    return best;
}

std::vector<WindowTime> window_times(const std::vector<ActivityEvent>& events) {
    std::vector<WindowTime> out;
    std::unordered_map<std::string, size_t> at;
    for (const auto& ev : events) {
        if (ev.is_afk || ev.app_exe == "AFK" || ev.end_epoch_s <= ev.start_epoch_s) continue;
        std::string key;
        key.reserve(ev.app_exe.size() + ev.window_title.size() + ev.url.size() + 2);
        key += ev.app_exe;
        key += '\x1F';
        key += ev.window_title;
        key += '\x1F';
        key += ev.url;
        auto [it, fresh] = at.try_emplace(std::move(key), out.size());
        if (fresh) out.push_back(WindowTime{ev.app_exe, ev.window_title, ev.url, 0});
        out[it->second].seconds += ev.end_epoch_s - ev.start_epoch_s;
    }
    return out;
}

std::vector<WindowTime> recent_apps(const std::vector<WindowTime>& windows) {
    std::vector<WindowTime> out;
    std::unordered_map<std::string, size_t> at;
    for (const auto& w : windows) {
        if (w.app.find('.') == std::string::npos) continue; // "Windows", "browser": not an app a rule can name
        auto [it, fresh] = at.try_emplace(w.app, out.size());
        if (fresh) out.push_back(WindowTime{w.app, {}, {}, 0});
        out[it->second].seconds += w.seconds;
    }
    std::stable_sort(out.begin(), out.end(), [](const WindowTime& a, const WindowTime& b) { return a.seconds > b.seconds; });
    return out;
}

MatchPreview preview(const MatchRules& r, const std::vector<WindowTime>& windows, size_t max_rows) {
    MatchPreview p;
    if (!has_rules(r)) return p;
    const auto count = [](std::vector<MatchPreviewRow>& rows, const std::string& app, RuleMatch m, int64_t seconds) {
        auto it = std::find_if(rows.begin(), rows.end(), [&](const MatchPreviewRow& x) {
            return x.kind == m.kind && x.app == app && x.text == m.text;
        });
        if (it == rows.end()) it = rows.insert(rows.end(), MatchPreviewRow{m.kind, app, std::move(m.text), 0});
        it->seconds += seconds;
    };
    for (const auto& w : windows) {
        const GuardTarget t = activity_target(w.app, w.title, w.url);
        RuleMatch m = first_hit(r.exe, r.title, r.url, r.package, t);
        if (!m) continue;
        if (RuleMatch x = excluded_by(r, t)) {
            p.excluded_seconds += w.seconds;
            count(p.excluded_rows, w.app, std::move(x), w.seconds);
        } else {
            p.total_seconds += w.seconds;
            count(p.rows, w.app, std::move(m), w.seconds);
        }
    }
    sort_and_cap(p.rows, max_rows);
    sort_and_cap(p.excluded_rows, max_rows);
    return p;
}

MatchRules from_service_links(const std::string& links, const std::vector<std::string>& seen_apps) {
    Converted c;
    for (const std::string& tok : link_tokens(links)) {
        const std::string lo = text::to_lower_ascii(tok);
        if (ends_with_exe_any_case(lo)) {
            const std::string real = seen_app(seen_apps, lo, false);
            push_unique(c.exes, real.empty() ? tok : real);
        } else if (lo.find('/') != std::string::npos) {
            if (is_domain(lo.substr(0, lo.find('/')))) push_unique(c.urls, page_regex(lo));
        } else if (lo.find('.') != std::string::npos) {
            if (is_domain(lo)) push_unique(c.urls, page_regex(lo));
            else push_unique(c.packages, "^" + regex_escape(tok) + "$");
        } else if (const std::string real = seen_app(seen_apps, lo, true); !real.empty()) {
            c.add_app(real);
        } else if (lo.size() >= 3) {
            push_unique(c.titles, "\\b" + regex_escape(tok) + "\\b");
        }
    }
    return c.rules();
}

MatchRules from_allowed_apps(const std::string& list, const std::vector<std::string>& seen_apps) {
    Converted c;
    for (const std::string& tok : link_tokens(list)) {
        const std::string lo = text::to_lower_ascii(tok);
        std::string real = seen_app(seen_apps, lo, false);
        if (real.empty()) real = seen_app(seen_apps, lo, true);
        if (!real.empty() || ends_with_exe_any_case(lo)) {
            // A whole browser in the list never let anything through
            if (!ActivityTracker::is_browser_exe(lo) && !ActivityTracker::is_browser_exe(real)) c.add_app(real.empty() ? tok : real);
        } else if (lo.find('/') != std::string::npos) {
            if (is_domain(lo.substr(0, lo.find('/')))) push_unique(c.urls, page_regex(lo));
        } else if (lo.find('.') != std::string::npos) {
            if (is_domain(lo)) push_unique(c.urls, page_regex(lo));
            else push_unique(c.packages, "^" + regex_escape(tok) + "$");
        } else if (lo.size() >= 4) {
            // A plain word was looked for in titles and site names
            push_unique(c.titles, word_regex(tok));
            push_unique(c.urls, "^https?://[^/?#]*" + regex_escape(lo));
        }
    }
    return c.rules();
}

MatchRules from_category_pattern(const std::string& pattern, const std::string& field,
                                 const std::vector<std::string>& seen_apps) {
    const std::string p = text::trim_ascii(pattern);
    if (p.empty()) return {};
    const std::string lo = text::to_lower_ascii(p);
    const bool any = field != "exe" && field != "domain" && field != "title";
    const bool exe_name = ends_with_exe_any_case(lo);
    const bool site = is_domain(lo.substr(0, lo.find('/')));
    Converted c;
    if (field == "exe" || any) {
        // The pattern was part of an app's name: every recorded app it covers is listed by its full name
        for (const auto& app : seen_apps) {
            if (text::to_lower_ascii(app).find(lo) != std::string::npos) c.add_app(app);
        }
        if (c.exes.empty() && c.packages.empty()) {
            if (exe_name) c.add_app(p);
            else if (field == "exe") c.add_app(p.find('.') == std::string::npos ? p + ".exe" : p);
        }
    }
    if (field == "domain" || (any && !exe_name && lo.find(' ') == std::string::npos)) {
        push_unique(c.urls, site ? page_regex(lo) : "^https?://[^/?#]*" + regex_escape(lo));
    }
    if (field == "title" || (any && !exe_name && !site)) push_unique(c.titles, word_regex(p));
    return c.rules();
}

std::string describe(MatchKind kind, std::string_view app, std::string_view text) {
    static constexpr const char* kOpen = "\xE2\x80\x9C";
    static constexpr const char* kClose = "\xE2\x80\x9D";
    switch (kind) {
    case MatchKind::Exe:     return std::string(text.empty() ? app : text);
    case MatchKind::Package: return std::string(app.empty() ? text : app);
    case MatchKind::Url:     return "URL " + std::string(kOpen) + std::string(text) + kClose;
    case MatchKind::Title: {
        std::string s = "Window title " + std::string(kOpen) + std::string(text) + kClose;
        if (!app.empty()) s += " in " + std::string(app);
        return s;
    }
    case MatchKind::None: break;
    }
    return "Earlier rules";
}

std::string rules_summary(const MatchRules& r) {
    std::string out;
    const auto add = [&](const char* before, const std::string& s) { out += (out.empty() ? "" : ",  ") + std::string(before) + s; };
    const MatchRules t = tidy(r);
    if (!t.exe.empty()) add("", t.exe);
    if (!t.title.empty()) add("title ", t.title);
    if (!t.url.empty()) add("URL ", t.url);
    if (!t.package.empty()) add("package ", t.package);
    if (!t.not_exe.empty()) add("except ", t.not_exe);
    if (!t.not_title.empty()) add("except title ", t.not_title);
    if (!t.not_url.empty()) add("except URL ", t.not_url);
    if (!t.not_package.empty()) add("except package ", t.not_package);
    // It starts a line; a leading exe name keeps its case
    if (t.exe.empty() && !out.empty()) out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

std::string matches_summary(const MatchRules& r) {
    return rules_summary(MatchRules{r.exe, r.title, r.url, r.package, {}, {}, {}, {}});
}

std::string exclusions_summary(const MatchRules& r) {
    return rules_summary(MatchRules{{}, {}, {}, {}, r.not_exe, r.not_title, r.not_url, r.not_package});
}

std::unordered_map<std::string, std::vector<MatchPreviewRow>> counted(const std::vector<UsageSpan>& spans) {
    std::unordered_map<std::string, std::vector<MatchPreviewRow>> out;
    for (const auto& sp : spans) {
        if (sp.contextual_exempt || sp.end_epoch_s <= sp.start_epoch_s) continue;
        auto& rows = out[sp.service_id];
        const MatchKind kind = match_kind_from_key(sp.match_kind);
        auto it = std::find_if(rows.begin(), rows.end(), [&](const MatchPreviewRow& r) {
            return r.kind == kind && r.app == sp.match_app && r.text == sp.match_text;
        });
        if (it == rows.end()) it = rows.insert(rows.end(), MatchPreviewRow{kind, sp.match_app, sp.match_text, 0});
        it->seconds += sp.end_epoch_s - sp.start_epoch_s;
    }
    for (auto& [id, rows] : out) {
        std::stable_sort(rows.begin(), rows.end(),
                         [](const MatchPreviewRow& a, const MatchPreviewRow& b) { return a.seconds > b.seconds; });
    }
    return out;
}

std::string row_subtitle(const ServiceGroup& g, const std::vector<MatchPreviewRow>* counted_rows, size_t max_items,
                         std::string (*duration)(int64_t seconds)) {
    if (!counted_rows || counted_rows->empty()) return rules_summary(g.rules);
    std::string sub = "Today: ";
    const size_t n = std::min(max_items, counted_rows->size());
    for (size_t k = 0; k < n; ++k) {
        const MatchPreviewRow& c = (*counted_rows)[k];
        sub += (k ? ", " : "") + describe(c.kind, c.app, c.text) + " (" + duration(c.seconds) + ")";
    }
    if (counted_rows->size() > n) sub += ", " + std::to_string(counted_rows->size() - n) + " more";
    return sub;
}

} // namespace rule_match

} // namespace lucent
