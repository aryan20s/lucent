#include "lucent/checklist.hpp"

#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>

namespace lucent::checklist {

namespace {

template <typename Fn>
void each_line(std::string_view text, Fn&& fn) {
    while (!text.empty()) {
        const size_t end = text.find('\n');
        fn(text.substr(0, end));
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
}

// "- ", "* ", "• ", "3. ", "3) ", "[ ] ", "[x] ", also one after another
std::string without_marker(std::string s) {
    for (;;) {
        const std::string before = s;
        if (s.starts_with("- ") || s.starts_with("* ") || s.starts_with("+ ")) s.erase(0, 2);
        else if (s.starts_with("\xE2\x80\xA2")) s.erase(0, 3);
        else if (s.size() > 3 && s[0] == '[' && s[2] == ']') s.erase(0, 3);
        else {
            size_t n = 0;
            while (n < s.size() && std::isdigit(static_cast<unsigned char>(s[n]))) ++n;
            if (n > 0 && n <= 2 && n + 1 < s.size() && (s[n] == '.' || s[n] == ')') && s[n + 1] == ' ') s.erase(0, n + 2);
        }
        s = text::trim_ascii(s);
        if (s == before) return s;
    }
}

} // namespace

std::vector<std::string> steps_of(const std::string& first, const std::string& more) {
    std::vector<std::string> out;
    const auto add = [&](std::string s) { if (!s.empty() && out.size() < kMaxSteps) out.push_back(std::move(s)); };
    std::string f = text::trim_ascii(first);
    if (f != "Start for 5 minutes") add(std::move(f)); // what older versions filled in
    each_line(more, [&](std::string_view line) { add(text::trim_ascii(std::string(line))); });
    return out;
}

std::string more_of(const std::vector<std::string>& steps) {
    std::string out;
    for (size_t i = 1; i < steps.size(); ++i) out += (i > 1 ? "\n" : "") + steps[i];
    return out;
}

std::vector<std::string> split_list(std::string_view text) {
    std::vector<std::string> out;
    each_line(text, [&](std::string_view line) {
        std::string s = without_marker(text::trim_ascii(std::string(line)));
        if (!s.empty()) out.push_back(std::move(s));
    });
    return out;
}

std::vector<ChecklistItem> fresh(const std::vector<std::string>& steps) {
    std::vector<ChecklistItem> out;
    for (const auto& s : steps) out.push_back({s, false, false});
    return out;
}

std::vector<ChecklistItem> merged(const std::vector<std::string>& steps, const std::vector<ChecklistItem>& before) {
    std::vector<ChecklistItem> out = fresh(steps);
    for (auto& i : out) {
        i.done = std::any_of(before.begin(), before.end(), [&](const ChecklistItem& b) { return !b.extra && b.done && b.text == i.text; });
    }
    for (const auto& b : before) if (b.extra) out.push_back(b);
    return out;
}

int next_index(const std::vector<ChecklistItem>& items, const std::string& pickup) {
    const auto open_from = [&](size_t from) {
        for (size_t i = from; i < items.size(); ++i) if (!items[i].done) return static_cast<int>(i);
        return -1;
    };
    if (pickup.empty()) return open_from(0);
    const auto at = std::find_if(items.begin(), items.end(), [&](const ChecklistItem& i) { return i.text == pickup; });
    if (at == items.end()) return -1;
    const int after = open_from(static_cast<size_t>(at - items.begin()));
    return after >= 0 ? after : open_from(0);
}

std::string to_text(const std::vector<ChecklistItem>& items) {
    std::string out;
    for (const auto& i : items) {
        if (!out.empty()) out += '\n';
        out += i.done ? 'x' : '-';
        out += i.extra ? '+' : ' ';
        out += i.text;
    }
    return out;
}

std::vector<ChecklistItem> from_text(std::string_view text) {
    std::vector<ChecklistItem> out;
    each_line(text, [&](std::string_view line) {
        if (line.size() > 2) out.push_back({std::string(line.substr(2)), line[0] == 'x', line[1] == '+'});
    });
    return out;
}

} // namespace lucent::checklist
