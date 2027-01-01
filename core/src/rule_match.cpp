#include "lucent/rule_match.hpp"
#include "lucent/activity.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <mutex>
#include <regex>
#include <tuple>
#include <unordered_map>

namespace lucent {

namespace {

constexpr size_t kMaxMatchText = 80;    // bytes of matched text kept for a span or a preview row
// More than all rules have together, or every scan compiles them again. Bounded, as the dialog adds one per keystroke.
constexpr size_t kRegexCacheCap = 4096;

bool is_set(std::string_view field) noexcept {
    return std::any_of(field.begin(), field.end(), [](char c) { return !std::isspace(static_cast<unsigned char>(c)); });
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

// Whether a rule for the app is only the default for what is in it. An address tells a browser on Android, where
// activity records its package.
bool has_inner(const GuardTarget& t) { return !t.terminal.empty() || !t.url.empty() || is_browser(t); }

// The app itself: its package on Android, else its exe, or that of the terminal it runs in.
bool app_hit(const std::string& exe, const std::string& package, const GuardTarget& t, RuleMatch& m) {
    if (!t.package.empty()) {
        if (!search_field(package, t.package, &m.text)) return false;
        m.kind = MatchKind::Package;
        return true;
    }
    if (!is_set(exe)) return false;
    const std::vector<std::string> names = rule_match::exe_names(exe);
    for (const std::string* app : {&t.app_exe, &t.terminal}) {
        if (app->empty() || std::find(names.begin(), names.end(), *app) == names.end()) continue;
        m = {MatchKind::Exe, *app, app == &t.app_exe && !t.terminal.empty()};
        return true;
    }
    return false;
}

bool title_hit(const std::string& title, const GuardTarget& t, std::string* matched) {
    if (!is_set(title) || t.window_title.empty()) return false;
    // Browser titles are judged without the browser's name ("WhatsApp — Zen Browser" -> "WhatsApp")
    return search_field(title, is_browser(t) ? ActivityTracker::clean_browser_title(t.window_title) : t.window_title, matched);
}

// The strongest of four fields that matches `t`: app, then URL, then title.
RuleMatch first_hit(const std::string& exe, const std::string& title, const std::string& url,
                    const std::string& package, const GuardTarget& t) {
    RuleMatch app;
    const bool in_app = app_hit(exe, package, t, app);
    const bool page = t.terminal.empty() && has_inner(t);
    if (in_app && !page) return app;
    RuleMatch m;
    m.inner = page;
    if (search_field(url, t.url, &m.text)) {
        m.kind = MatchKind::Url;
        return m;
    }
    if (title_hit(title, t, &m.text)) {
        m.kind = MatchKind::Title;
        return m;
    }
    return app;
}

bool has_app(const MatchAll& c) noexcept { return is_set(c.exe) || is_set(c.package); }
int parts_of(const MatchAll& c) noexcept { return (has_app(c) ? 1 : 0) + (is_set(c.url) ? 1 : 0) + (is_set(c.title) ? 1 : 0); }
bool is_empty(const MatchAll& c) noexcept { return parts_of(c) == 0; }

RuleMatch all_hit(const MatchAll& c, const GuardTarget& t) {
    if (parts_of(c) < 2) return {}; // not finished: it would match more than was meant
    RuleMatch m;
    if (has_app(c) && !app_hit(c.exe, c.package, t, m)) return {};
    if (is_set(c.url)) {
        if (!search_field(c.url, t.url, &m.text)) return {};
        m.kind = MatchKind::Url;
    }
    if (is_set(c.title)) {
        if (!title_hit(c.title, t, &m.text)) return {};
        m.kind = MatchKind::Title;
    }
    if (t.terminal.empty() && has_inner(t)) m.inner = is_set(c.url) || is_set(c.title);
    return m;
}

// `first`, or the combination that matches when nothing did, or that names what is in the app where `first` does not.
RuleMatch or_all_hit(RuleMatch first, const MatchRules& r, const GuardTarget& t) {
    if (first && (first.inner || !has_inner(t))) return first;
    for (const MatchAll& c : r.all) {
        RuleMatch m = all_hit(c, t);
        if (m && (!first || m.inner)) first = std::move(m);
        if (first && (first.inner || !has_inner(t))) break;
    }
    return first;
}

RuleMatch any_hit(const MatchRules& r, const GuardTarget& t) {
    return or_all_hit(first_hit(r.exe, r.title, r.url, r.package, t), r, t);
}

void sort_and_cap(std::vector<MatchPreviewRow>& rows, size_t max_rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const MatchPreviewRow& a, const MatchPreviewRow& b) { return a.seconds > b.seconds; });
    if (rows.size() > max_rows) rows.resize(max_rows);
}

// ---- Patterns in plain words --------------------------------------------------------------------

constexpr const char* kOpenQuote = "\xE2\x80\x9C";
constexpr const char* kCloseQuote = "\xE2\x80\x9D";
constexpr const char* kEllipsis = "\xE2\x80\xA6";

std::string quoted(std::string_view s) { return kOpenQuote + std::string(s) + kCloseQuote; }

// The texts a simple pattern stands for. It reads literals, escapes, alternatives and optional
// subdomain groups; anything that repeats or picks from a range has no plain form.
class PlainReader {
public:
    static constexpr char kStart = '\x01', kEnd = '\x02';
    static constexpr size_t kMaxTexts = 64;

    explicit PlainReader(std::string_view p) : p_(p) {}

    std::optional<std::vector<std::string>> read() {
        auto out = alternatives();
        if (!ok_ || i_ != p_.size() || out.empty()) return std::nullopt;
        return out;
    }

private:
    std::vector<std::string> alternatives() {
        std::vector<std::string> out = sequence();
        while (ok_ && i_ < p_.size() && p_[i_] == '|') {
            ++i_;
            for (auto& s : sequence()) out.push_back(std::move(s));
        }
        if (out.size() > kMaxTexts) ok_ = false;
        return out;
    }

    std::vector<std::string> sequence() {
        std::vector<std::string> out{std::string()};
        while (ok_ && i_ < p_.size() && p_[i_] != '|' && p_[i_] != ')') {
            bool group = false;
            std::vector<std::string> part = item(group);
            if (!ok_) break;
            if (i_ < p_.size() && std::strchr("*+{?", p_[i_])) {
                // "(www\.)?" is an optional subdomain: the name reads the same without it
                const bool subdomain = group && p_[i_] == '?' &&
                    std::all_of(part.begin(), part.end(), [](const std::string& s) { return !s.empty() && s.back() == '.'; });
                if (!subdomain) { ok_ = false; break; }
                ++i_;
                continue;
            }
            std::vector<std::string> next;
            if (out.size() * part.size() > kMaxTexts) { ok_ = false; break; }
            for (const auto& a : out) for (const auto& b : part) next.push_back(a + b);
            out = std::move(next);
        }
        return out;
    }

    std::vector<std::string> item(bool& group) {
        const char c = p_[i_++];
        if (c == '^') return {std::string(1, kStart)};
        if (c == '$') return {std::string(1, kEnd)};
        if (c == '(') {
            group = true;
            if (p_.substr(i_, 2) == "?:") i_ += 2;
            else if (i_ < p_.size() && p_[i_] == '?') { ok_ = false; return {}; }
            auto out = alternatives();
            if (i_ >= p_.size() || p_[i_] != ')') { ok_ = false; return {}; }
            ++i_;
            return out;
        }
        if (c == '[') {
            // "[Ss]team": one letter in either case
            if (i_ + 2 < p_.size() && p_[i_ + 2] == ']' &&
                std::isalpha(static_cast<unsigned char>(p_[i_])) && p_[i_] != p_[i_ + 1] &&
                std::tolower(static_cast<unsigned char>(p_[i_])) == std::tolower(static_cast<unsigned char>(p_[i_ + 1]))) {
                const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(p_[i_])));
                i_ += 3;
                return {std::string(1, lower)};
            }
            ok_ = false;
            return {};
        }
        if (c == '\\') {
            if (i_ >= p_.size()) { ok_ = false; return {}; }
            const char e = p_[i_++];
            if (e == 'b') return {std::string()};
            if (std::isalnum(static_cast<unsigned char>(e))) { ok_ = false; return {}; }
            return {std::string(1, e)};
        }
        if (std::strchr("*+?{}]", c)) { ok_ = false; return {}; }
        return {std::string(1, c)}; // a bare "." is read as the dot it nearly always stands for
    }

    std::string_view p_;
    size_t i_ = 0;
    bool ok_ = true;
};

void replace_all(std::string& s, std::string_view from, std::string_view to) {
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}

std::vector<std::string> plain_pattern(MatchKind kind, const std::string& pattern) {
    const std::string raw = text::trim_ascii(pattern);
    if (raw.empty()) return {};
    std::string p = raw;
    if (kind == MatchKind::Url) {
        // The parts every site pattern shares: the scheme, any subdomain, and where the host ends
        replace_all(p, "([^/?#]*\\.)?", "");
        for (const char* scheme : {"^https?://", "^https://", "^http://", "^http(s)?://"}) {
            replace_all(p, std::string(scheme) + "[^/?#]*", "");
            replace_all(p, scheme, "^");
        }
        for (const char* end : {"([/:?#]|$)", "([/?#]|$)", "(/|$)", "(/|\\?|$)", "(#|$)"}) replace_all(p, end, "$");
    }
    std::vector<std::string> out;
    if (const auto texts = PlainReader(p).read()) {
        for (std::string t : *texts) {
            const bool start = !t.empty() && t.front() == PlainReader::kStart;
            const bool end = !t.empty() && t.back() == PlainReader::kEnd;
            t.erase(std::remove_if(t.begin(), t.end(), [](char c) { return c == PlainReader::kStart || c == PlainReader::kEnd; }), t.end());
            if (kind == MatchKind::Url) {
                if (start && t.rfind("www.", 0) == 0) t.erase(0, 4);
                while (start && !t.empty() && t.back() == '/') t.pop_back();
                if (!t.empty() && !(start && t.find('.') != std::string::npos)) t = "URL " + quoted(t);
            } else if (kind == MatchKind::Package) {
                if (!t.empty()) t = (start ? "" : kEllipsis) + t + (end ? "" : kEllipsis);
            } else if (!t.empty()) {
                t = "window title " + quoted(t);
            }
            if (t.empty()) { out.clear(); break; }
            push_unique(out, std::move(t));
        }
    }
    if (out.empty()) {
        out.push_back((kind == MatchKind::Url ? "URL " : kind == MatchKind::Package ? "package " : "window title ") + raw);
    }
    return out;
}

std::vector<std::string> plain_fields(const std::string& exe, const std::string& title, const std::string& url, const std::string& package) {
    std::vector<std::string> out = plain_pattern(MatchKind::Url, url);
    for (const auto& e : rule_match::exe_names(exe)) push_unique(out, e);
    for (auto& s : plain_pattern(MatchKind::Package, package)) push_unique(out, std::move(s));
    for (auto& s : plain_pattern(MatchKind::Title, title)) push_unique(out, std::move(s));
    return out;
}

std::string join_plain(const std::vector<std::string>& v, const char* between = ", ") {
    std::string out;
    for (const auto& s : v) out += (out.empty() ? "" : between) + s;
    return out;
}

// "javaw.exe with window title “Minecraft”", "youtube.com in chrome.exe with window title “Lecture”".
std::string plain_all(const MatchAll& c) {
    std::vector<std::string> apps = rule_match::exe_names(c.exe);
    for (auto& s : plain_pattern(MatchKind::Package, c.package)) push_unique(apps, std::move(s));
    const std::string app = join_plain(apps, " or "), title = join_plain(plain_pattern(MatchKind::Title, c.title), " or ");
    std::string out = join_plain(plain_pattern(MatchKind::Url, c.url), " or ");
    if (!app.empty()) out += (out.empty() ? "" : " in ") + app;
    if (!title.empty()) out += (out.empty() ? "" : " with ") + title;
    return out;
}

// A line that starts with one of our own words starts with a capital; an app's name keeps its case.
std::string line_start(std::string s) {
    if (s.rfind("window title ", 0) == 0 || s.rfind("package ", 0) == 0) s[0] = static_cast<char>(s[0] - 'a' + 'A');
    return s;
}

// The alternatives of a pattern, those of a group at its end included: "a(b|c)|d" is "ab", "ac" and "d".
void add_alternatives(std::string_view p, const std::string& before, std::vector<std::string>& out, int depth = 0) {
    const auto parts = [](std::string_view s) {
        std::vector<std::string_view> v;
        size_t from = 0;
        int open = 0;
        bool set = false;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\\') ++i;
            else if (set) set = s[i] != ']';
            else if (s[i] == '[') set = true;
            else if (s[i] == '(') ++open;
            else if (s[i] == ')') --open;
            else if (s[i] == '|' && open == 0) { v.push_back(s.substr(from, i - from)); from = i + 1; }
        }
        v.push_back(s.substr(from));
        return v;
    };
    // Where the group that ends `s` begins
    const auto last_group = [](std::string_view s) {
        std::vector<size_t> open;
        bool set = false;
        size_t at = std::string_view::npos;
        for (size_t i = 0; i < s.size(); ++i) {
            at = std::string_view::npos;
            if (s[i] == '\\') ++i;
            else if (set) set = s[i] != ']';
            else if (s[i] == '[') set = true;
            else if (s[i] == '(') open.push_back(i);
            else if (s[i] == ')' && !open.empty()) { at = open.back(); open.pop_back(); }
        }
        return at;
    };
    for (const std::string_view part : parts(p)) {
        const size_t at = depth < 8 ? last_group(part) : std::string_view::npos;
        if (at == std::string_view::npos) { push_unique(out, before + std::string(part)); continue; }
        std::string_view inner = part.substr(at + 1, part.size() - at - 2);
        if (inner.starts_with("?:")) inner.remove_prefix(2);
        if (inner.starts_with("?")) { push_unique(out, before + std::string(part)); continue; }
        add_alternatives(inner, before + std::string(part.substr(0, at)), out, depth + 1);
    }
}

// Whether every alternative of `few` is one of `many`.
bool within(const std::string& few, const std::string& many) {
    const std::string a = text::trim_ascii(few), b = text::trim_ascii(many);
    if (a.empty() || a == b) return true;
    if (b.empty()) return false;
    std::vector<std::string> as, bs;
    add_alternatives(a, {}, as);
    add_alternatives(b, {}, bs);
    return std::all_of(as.begin(), as.end(), [&](const std::string& x) { return std::find(bs.begin(), bs.end(), x) != bs.end(); });
}

bool names_within(const std::string& few, const std::string& many) {
    const auto as = rule_match::exe_names(few), bs = rule_match::exe_names(many);
    return std::all_of(as.begin(), as.end(), [&](const std::string& x) { return std::find(bs.begin(), bs.end(), x) != bs.end(); });
}

bool app_within(const MatchAll& few, const std::string& exe, const std::string& package) {
    return has_app(few) && names_within(few.exe, exe) && within(few.package, package);
}

// Whether all that `few` matches is matched by a field of `now`, or by a combination that asks for no more.
bool all_within(const MatchAll& few, const MatchRules& now) {
    const auto part = [](const std::string& a, const std::string& b) { return is_set(a) && within(a, b); };
    if (app_within(few, now.exe, now.package) || part(few.url, now.url) || part(few.title, now.title)) return true;
    return std::any_of(now.all.begin(), now.all.end(), [&](const MatchAll& c) {
        return parts_of(c) >= 2 && (!has_app(c) || app_within(few, c.exe, c.package)) && (!is_set(c.url) || part(few.url, c.url)) &&
               (!is_set(c.title) || part(few.title, c.title));
    });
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

std::string all_to_text(const std::vector<MatchAll>& all) {
    std::string out;
    for (const MatchAll& c : all) {
        if (!out.empty()) out += '\n';
        bool first = true;
        for (const std::string* f : {&c.exe, &c.title, &c.url, &c.package}) {
            if (!first) out += '\x1F';
            first = false;
            for (const char ch : *f) out += ch == '\n' || ch == '\x1F' ? ' ' : ch;
        }
    }
    return out;
}

std::vector<MatchAll> all_from_text(std::string_view text) {
    std::vector<MatchAll> out;
    while (!text.empty()) {
        std::string_view line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(text.size(), line.size() + 1));
        MatchAll c;
        for (std::string* f : {&c.exe, &c.title, &c.url, &c.package}) {
            const std::string_view part = line.substr(0, line.find('\x1F'));
            *f = std::string(part);
            line.remove_prefix(std::min(line.size(), part.size() + 1));
        }
        if (!is_empty(c)) out.push_back(std::move(c));
    }
    return out;
}

bool has_rules(const MatchRules& r) noexcept {
    return is_set(r.exe) || is_set(r.title) || is_set(r.url) || is_set(r.package) ||
           std::any_of(r.all.begin(), r.all.end(), [](const MatchAll& c) { return !is_empty(c); });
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
    for (const MatchAll& c : r.all) {
        if (!is_empty(c)) t.all.push_back({exes(c.exe), text::trim_ascii(c.title), text::trim_ascii(c.url), text::trim_ascii(c.package)});
    }
    return t;
}

RulesProblem problem(const MatchRules& r) {
    struct Field { MatchKind kind; bool exclude; const std::string* value; int set = -1; };
    std::vector<Field> fields = {
        {MatchKind::Exe, false, &r.exe}, {MatchKind::Exe, true, &r.not_exe},
        {MatchKind::Title, false, &r.title}, {MatchKind::Title, true, &r.not_title},
        {MatchKind::Url, false, &r.url}, {MatchKind::Url, true, &r.not_url},
        {MatchKind::Package, false, &r.package}, {MatchKind::Package, true, &r.not_package}};
    for (size_t i = 0; i < r.all.size(); ++i) {
        const MatchAll& c = r.all[i];
        const int set = static_cast<int>(i);
        fields.insert(fields.end(), {{MatchKind::Exe, false, &c.exe, set}, {MatchKind::Title, false, &c.title, set},
                                     {MatchKind::Url, false, &c.url, set}, {MatchKind::Package, false, &c.package, set}});
    }
    for (const Field& f : fields) {
        if (!is_set(*f.value)) continue;
        const std::string label = std::string(field_label(f.kind)) + (f.exclude ? ", except: " : ": ");
        if (f.kind == MatchKind::Exe) {
            for (const std::string& name : exe_names(*f.value)) {
                if (!ends_with_exe_any_case(name) || name.find_first_of("\\/:*?\"<>|") != std::string::npos) {
                    return {f.kind, f.exclude, label + "use full file names, such as WhatsApp.Root.exe.", f.set};
                }
            }
            continue;
        }
        const Compiled c = compile(*f.value);
        if (!c.re) return {f.kind, f.exclude, label + c.error + ".", f.set};
        // A pattern that matches nothing at all ("", ".*", "a?") would count, or exclude, every window
        if (search(*c.re, std::string_view(), nullptr)) {
            return {f.kind, f.exclude, label + "this pattern matches everything.", f.set};
        }
    }
    for (size_t i = 0; i < r.all.size(); ++i) {
        if (parts_of(r.all[i]) != 1) continue; // an empty one is dropped when it is saved
        return {is_set(r.all[i].title) ? MatchKind::Exe : MatchKind::Title, false, "Combination: fill in at least two of these.", static_cast<int>(i)};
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
    RuleMatch m = any_hit(r, t);
    if (m && has_exclusions(r) && excluded_by(r, t)) return {};
    return m;
}

RuleMatch match_allowed(const MatchRules& r, const GuardTarget& t) {
    if (!is_browser(t) || has_exclusions(r)) return match(r, t);
    GuardTarget page = t;
    page.app_exe = "browser";
    page.package.clear();
    // A combination asks for more than the browser, so it may name it
    return or_all_hit(first_hit(r.exe, r.title, r.url, r.package, page), r, t);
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

bool allow_target(MatchRules& r, const GuardTarget& target) {
    GuardTarget t = target;
    if (t.package.empty()) t.package = activity_target(t.app_exe, "", "").package;
    if (match_allowed(r, t)) return true;
    MatchRules after = r;
    const auto add = [](std::string& field, const std::string& pattern) { field = text::trim_ascii(field) + (is_set(field) ? "|" : "") + pattern; };
    if (!t.url.empty()) {
        add(after.url, "^" + regex_escape(t.url.substr(0, t.url.find('#'))) + "(#|$)");
    } else if (is_browser(t)) {
        const std::string title = ActivityTracker::clean_browser_title(t.window_title);
        if (title.empty()) return false;
        add(after.title, "^" + regex_escape(title) + "$");
    } else {
        add_app(after, t.package.empty() ? t.app_exe : t.package);
    }
    if (!match_allowed(after, t)) return false;
    r = std::move(after);
    return true;
}

std::string site_pattern(const std::string& domain) {
    return page_regex(text::to_lower_ascii(domain));
}

std::string sites_pattern(const std::vector<std::string>& sites) {
    if (sites.empty()) return {};
    if (sites.size() == 1) return page_regex(text::to_lower_ascii(sites[0]));
    std::string alts;
    for (const std::string& site : sites) {
        const std::string lo = text::to_lower_ascii(site);
        alts += (alts.empty() ? "" : "|") + regex_escape(lo) + (lo.find('/') == std::string::npos ? "([/:?#]|$)" : "");
    }
    return "^https?://([^/?#]*\\.)?(" + alts + ")";
}

bool covers(const MatchRules& now, const MatchRules& before) {
    return names_within(before.exe, now.exe) && within(before.title, now.title) && within(before.url, now.url) && within(before.package, now.package) &&
           std::all_of(before.all.begin(), before.all.end(), [&](const MatchAll& c) { return parts_of(c) < 2 || all_within(c, now); }) &&
           names_within(now.not_exe, before.not_exe) && within(now.not_title, before.not_title) && within(now.not_url, before.not_url) &&
           within(now.not_package, before.not_package);
}

std::vector<GuardTarget> samples(const MatchRules& r) {
    std::vector<GuardTarget> out;
    const auto add = [&](GuardTarget t) {
        if (!match(r, t)) return false;
        out.push_back(std::move(t));
        return true;
    };
    for (const std::string& exe : exe_names(r.exe)) add(activity_target(exe, "", ""));
    for (const std::string& site : plain_pattern(MatchKind::Url, r.url)) {
        if (site.find(' ') != std::string::npos) continue; // in our own words, not an address
        for (const char* head : {"https://", "https://www.", "http://", "http://www."}) {
            if (add(activity_target("browser", "", head + site)) || add(activity_target("browser", "", head + site + "/"))) break;
        }
    }
    for (const std::string& name : plain_pattern(MatchKind::Title, r.title)) {
        const size_t from = name.find(kOpenQuote), to = name.rfind(kCloseQuote);
        if (from == std::string::npos || to == std::string::npos) continue;
        GuardTarget t{};
        t.window_title = name.substr(from + 3, to - from - 3);
        add(std::move(t));
    }
    for (std::string pkg : plain_pattern(MatchKind::Package, r.package)) {
        replace_all(pkg, kEllipsis, "");
        add(activity_target(pkg, "", ""));
    }
    for (const MatchAll& c : r.all) {
        std::vector<GuardTarget> apps;
        for (const std::string& exe : exe_names(c.exe)) apps.push_back(activity_target(exe, "", ""));
        for (std::string pkg : plain_pattern(MatchKind::Package, c.package)) {
            replace_all(pkg, kEllipsis, "");
            apps.push_back(activity_target(pkg, "", ""));
        }
        if (apps.empty()) apps.push_back(activity_target(is_set(c.url) ? "browser" : "", "", ""));
        std::vector<std::string> titles, urls;
        for (const std::string& name : plain_pattern(MatchKind::Title, c.title)) {
            const size_t from = name.find(kOpenQuote), to = name.rfind(kCloseQuote);
            if (from != std::string::npos && to != std::string::npos) titles.push_back(name.substr(from + 3, to - from - 3));
        }
        for (const std::string& site : plain_pattern(MatchKind::Url, c.url)) {
            if (site.find(' ') != std::string::npos) continue;
            for (const char* head : {"https://", "https://www.", "http://", "http://www."}) {
                for (const char* tail : {"", "/"}) urls.push_back(head + site + tail);
            }
        }
        if (titles.empty()) titles.emplace_back();
        if (urls.empty()) urls.emplace_back();
        for (const GuardTarget& app : apps) {
            for (const std::string& title : titles) {
                GuardTarget t = app;
                t.window_title = title;
                for (const std::string& url : urls) {
                    t.url = url;
                    if (add(t)) break;
                }
            }
        }
    }
    return out;
}

MatchRules rules_for_activity(const std::string& label, bool is_site) {
    MatchRules r;
    if (is_site) r.url = site_pattern(label);
    else if (label.find('.') != std::string::npos) add_app(r, split_app(label).first);
    return r;
}

bool names_activity(const MatchRules& r, const std::string& label, bool is_site) {
    if (!is_site) return lists_app(r, split_app(label).first);
    return match(r, activity_target("browser", "", "https://" + label + "/")).kind == MatchKind::Url;
}

namespace {
constexpr std::string_view kInTerminal = ".exe in ";
} // namespace

std::string app_label(const std::string& program, const std::string& terminal) {
    if (program.empty() || terminal.empty()) return program.empty() ? terminal : program;
    return ends_with_exe_any_case(program) ? program + " in " + terminal : terminal; // else it could not be read back
}

std::pair<std::string, std::string> split_app(std::string_view app) {
    const size_t at = text::to_lower_ascii(std::string(app)).rfind(kInTerminal);
    if (at == std::string::npos || at == 0 || !ends_with_exe_any_case(app)) return {std::string(app), {}};
    return {std::string(app.substr(0, at + 4)), std::string(app.substr(at + kInTerminal.size()))};
}

std::string activity_app(const GuardTarget& t) {
    return !t.package.empty() ? t.package : app_label(t.app_exe, t.terminal);
}

GuardTarget activity_target(const std::string& app, const std::string& title, const std::string& url) {
    GuardTarget t{};
    std::tie(t.app_exe, t.terminal) = split_app(app);
    t.window_title = title;
    t.url = url;
    // Android records package names, which are dotted and never end in .exe
    if (app.find('.') != std::string::npos && !ends_with_exe_any_case(app)) t.package = app;
    return t;
}

const CategoryRule* first_rule(const std::vector<CategoryRule>& rules, const GuardTarget& t, RuleMatch* matched) {
    const CategoryRule* first = nullptr;
    for (const auto& r : rules) {
        RuleMatch m = match(r.rules, t);
        if (!m || (first && !m.inner)) continue;
        first = &r;
        const bool done = m.inner || !has_inner(t);
        if (matched) *matched = std::move(m);
        if (done) break;
    }
    return first;
}

std::optional<MatchedService> find(const std::vector<CategoryRule>& rules, const GuardTarget& t) {
    RuleMatch m;
    const CategoryRule* r = first_rule(rules, t, &m);
    if (r && !r->has_limit() && m.inner) { // what its terminal or browser counts toward
        r = nullptr;
        for (const auto& x : rules) {
            m = match(x.rules, t);
            if (!m || m.inner) continue;
            r = &x;
            break;
        }
    }
    if (!r || !r->has_limit()) return std::nullopt;
    return MatchedService{*r, std::move(m)};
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
        const auto [program, terminal] = split_app(w.app); // a rule can name either
        for (const std::string& app : {program, terminal}) {
            if (app.empty()) continue;
            auto [it, fresh] = at.try_emplace(app, out.size());
            if (fresh) out.push_back(WindowTime{app, {}, {}, 0});
            out[it->second].seconds += w.seconds;
        }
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
        RuleMatch m = any_hit(r, t);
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
    switch (kind) {
    case MatchKind::Exe:     return std::string(text.empty() ? app : text);
    case MatchKind::Package: return std::string(app.empty() ? text : app);
    case MatchKind::Url: {
        // The part of the address the pattern found: "https://www.youtube.com/shorts" reads "youtube.com/shorts"
        const size_t scheme = text.find("://");
        if (scheme == std::string_view::npos) return "URL " + quoted(text);
        std::string_view site = text.substr(scheme + 3);
        if (site.rfind("www.", 0) == 0) site.remove_prefix(4);
        while (!site.empty() && std::strchr("/:?#", site.back())) site.remove_suffix(1);
        return site.find('.') == std::string_view::npos ? "URL " + quoted(text) : std::string(site);
    }
    case MatchKind::Title: {
        std::string s = "Window title " + quoted(text);
        if (!app.empty()) s += " in " + split_app(app).first;
        return s;
    }
    case MatchKind::None: break;
    }
    return "Earlier rules";
}

std::vector<std::string> plain_matches(const MatchRules& r) {
    std::vector<std::string> out = plain_fields(r.exe, r.title, r.url, r.package);
    for (const MatchAll& c : r.all) {
        if (std::string s = plain_all(c); !s.empty()) push_unique(out, std::move(s));
    }
    return out;
}

std::string matches_summary(const MatchRules& r) {
    return line_start(join_plain(plain_matches(r)));
}

std::string exclusions_summary(const MatchRules& r) {
    const std::string s = join_plain(plain_fields(r.not_exe, r.not_title, r.not_url, r.not_package));
    return s.empty() ? s : "Except " + s;
}

std::string rules_summary(const MatchRules& r) {
    const std::string m = matches_summary(r);
    std::string x = exclusions_summary(r);
    if (m.empty() || x.empty()) return m + x;
    x[0] = 'e';
    return m + ", " + x;
}

} // namespace rule_match

} // namespace lucent
