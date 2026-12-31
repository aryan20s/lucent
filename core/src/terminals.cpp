#include "lucent/terminals.hpp"

#include "lucent/categories.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cstdlib>

namespace lucent::terminals {

namespace {

constexpr int kMaxDepth = 16;

// Part of the terminal itself: Windows starts one beside each shell.
bool is_console_host(const std::string& exe) {
    const std::string lo = text::to_lower_ascii(exe);
    return lo == "conhost.exe" || lo == "openconsole.exe";
}

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const auto& n : names) out += (out.empty() ? "" : ", ") + n;
    return out;
}

// The names in either list, each once whatever its case.
std::string merged(const std::string& a, const std::string& b) {
    std::vector<std::string> out;
    for (auto& n : rule_match::exe_names(a + "," + b)) if (!lists_name(joined(out), n)) out.push_back(std::move(n));
    return joined(out);
}

std::vector<std::string> missing_from(const std::string& list, const std::string& other) {
    std::vector<std::string> out = rule_match::exe_names(list);
    std::erase_if(out, [&](const std::string& n) { return lists_name(other, n); });
    return out;
}

// The limit a program has by its own name, not by its terminal's.
bool has_own_limit(const std::vector<CategoryRule>& rules, const GuardTarget& t) {
    const auto hit = rule_match::find(rules, t);
    return hit && (hit->match.program || t.terminal.empty());
}

} // namespace

bool lists_name(const std::string& list, const std::string& exe) {
    const std::string lo = text::to_lower_ascii(exe);
    const auto names = rule_match::exe_names(list);
    return std::any_of(names.begin(), names.end(), [&](const std::string& n) { return text::to_lower_ascii(n) == lo; });
}

Lists tidy(const Lists& l) { return {merged(l.terminals, {}), merged(l.shells, {})}; }

std::string problem(const std::string& list) {
    MatchRules r;
    r.exe = list;
    const RulesProblem p = rule_match::problem(r);
    return p.field == MatchKind::Exe ? "Use full file names, such as alacritty.exe." : std::string();
}

std::string to_text(const Config& c) {
    std::string out = c.now.terminals + "\n" + c.now.shells;
    if (c.due_s > 0) out += "\n" + std::to_string(c.due_s) + "\n" + c.later.terminals + "\n" + c.later.shells;
    return out;
}

Config from_text(const std::string& text) {
    if (text.empty()) return {}; // never saved: the starting lists
    std::vector<std::string> lines;
    for (size_t from = 0; from <= text.size();) {
        const size_t end = std::min(text.find('\n', from), text.size());
        lines.push_back(text.substr(from, end - from));
        from = end + 1;
    }
    lines.resize(5);
    Config c;
    c.now = {lines[0], lines[1]};
    c.due_s = std::strtoll(lines[2].c_str(), nullptr, 10);
    if (c.due_s > 0) c.later = {lines[3], lines[4]};
    else c.later = {};
    return c;
}

Config edit(const Config& old, const Lists& typed, const std::vector<CategoryRule>& rules, const std::vector<WindowTime>& windows,
            int64_t now_s, int reset_hour, std::string* because) {
    const Lists edited = tidy(typed);
    std::string why;
    std::string new_shells = edited.shells;
    for (const std::string& s : missing_from(edited.shells, old.now.shells)) {
        if (!has_own_limit(rules, rule_match::activity_target(s, "", ""))) continue;
        if (why.empty()) why = s;
        std::vector<std::string> rest = rule_match::exe_names(new_shells);
        std::erase(rest, s);
        new_shells = joined(rest);
    }
    const bool shell_gone = !missing_from(old.now.shells, edited.shells).empty();
    for (const WindowTime& w : windows) {
        if (!why.empty()) break;
        const GuardTarget t = rule_match::activity_target(w.app, w.title, w.url);
        if (t.terminal.empty() || !lists_name(old.now.terminals, t.terminal)) continue;
        if ((shell_gone || !lists_name(edited.terminals, t.terminal)) && has_own_limit(rules, t)) why = t.app_exe;
    }
    if (because) *because = why;
    if (why.empty()) return Config{edited, {}, 0};
    if (old.due_s > 0 && edited == old.later) return old; // saved again as it was
    return Config{{merged(old.now.terminals, edited.terminals), merged(old.now.shells, new_shells)}, edited, categories::looser_from(now_s, reset_hour)};
}

std::vector<Session> sessions(const std::vector<Process>& all, uint32_t terminal, const Lists& lists,
                              const std::function<Facts(uint32_t)>& facts) {
    struct Child {
        const Process* p;
        int64_t started_s;
    };
    // What a process started that still runs in the terminal. An id is used again once its process is gone, so a
    // child older than its parent is somebody else's.
    const auto children = [&](uint32_t pid, int64_t since_s) {
        std::vector<Child> out;
        for (const Process& p : all) {
            if (p.parent != pid || p.pid == pid || is_console_host(p.exe)) continue;
            const Facts f = facts(p.pid);
            if (f.console && f.started_s > 0 && f.started_s >= since_s) out.push_back({&p, f.started_s});
        }
        return out;
    };
    const auto follow = [&](const Process& first, int64_t started_s) {
        Session s;
        const Process* at = &first;
        for (int depth = 0; depth < kMaxDepth; ++depth) {
            if (!lists_name(lists.shells, at->exe)) {
                s.program = at->exe;
                s.started_s = started_s;
                return s;
            }
            s.shell = at->exe;
            const auto next = children(at->pid, started_s);
            if (next.empty()) return s;
            const auto newest = std::max_element(next.begin(), next.end(), [](const Child& a, const Child& b) { return a.started_s < b.started_s; });
            at = newest->p;
            started_s = newest->started_s;
        }
        return s;
    };

    const auto self = std::find_if(all.begin(), all.end(), [&](const Process& p) { return p.pid == terminal; });
    if (self == all.end()) return {};
    const int64_t since_s = facts(terminal).started_s;
    if (lists_name(lists.shells, self->exe)) return {follow(*self, since_s)}; // a shell in a plain console window
    std::vector<Session> out;
    for (const Child& c : children(terminal, since_s)) out.push_back(follow(*c.p, c.started_s));
    return out;
}

std::string program_in_front(const std::vector<Session>& s, int64_t now_s) {
    for (const Session& x : s) {
        if (x.program.empty() || x.program != s.front().program || now_s - x.started_s < kMinRunSec) return {};
    }
    return s.empty() ? std::string() : s.front().program;
}

std::string preview(const std::vector<Session>& s) {
    std::vector<std::string> names;
    bool any = false;
    for (const Session& x : s) {
        any = any || !x.program.empty();
        const std::string& name = x.program.empty() ? x.shell : x.program;
        if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
    }
    return any ? joined(names) : "No program running";
}

} // namespace lucent::terminals
