#pragma once

#include "lucent/rule_match.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// The program running inside a terminal: "alacritty.exe" runs "pwsh.exe", which runs "claude.exe".
namespace lucent::terminals {

// Executable names, comma-separated, in any case.
struct Lists {
    std::string terminals = "alacritty.exe";
    std::string shells = "pwsh.exe, powershell.exe, cmd.exe, bash.exe"; // passed over on the way to the program
    bool operator==(const Lists&) const = default;
};

// The lists in use, and those that replace them at `due_s` (0: none wait).
struct Config {
    Lists now;
    Lists later;
    int64_t due_s = 0;
    const Lists& edited() const noexcept { return due_s > 0 ? later : now; }
};

std::string to_text(const Config& c); // for SqliteStore::save_app_state
Config from_text(const std::string& text);

bool lists_name(const std::string& list, const std::string& exe);
Lists tidy(const Lists& l);
// What is wrong with a list as typed, or empty.
std::string problem(const std::string& list);

// Saving `edited`. A change that would take time away from a limit waits for a daily reset, and `because` names
// the limited program: a terminal or shell taken out while that program ran in a terminal (`windows`, the last
// days of activity), or the program itself made a shell.
Config edit(const Config& old, const Lists& edited, const std::vector<CategoryRule>& rules, const std::vector<WindowTime>& windows,
            int64_t now_s, int reset_hour, std::string* because = nullptr);

struct Process {
    uint32_t pid = 0;
    uint32_t parent = 0;
    std::string exe;
};

struct Facts {
    int64_t started_s = 0; // 0: gone, or not ours to ask
    bool console = false;  // a program that runs in a terminal and has no window of its own
};

// What one tab, pane or window of a terminal runs.
struct Session {
    std::string program; // empty at a prompt
    std::string shell;   // the last shell passed over
    int64_t started_s = 0;
};

// Every session of the terminal process `terminal`. A shell counts for the program it started last.
std::vector<Session> sessions(const std::vector<Process>& all, uint32_t terminal, const Lists& lists,
                              const std::function<Facts(uint32_t)>& facts);

// Shorter runs, such as "git status", stay with the terminal.
inline constexpr int64_t kMinRunSec = 15;

// The program the terminal's time goes to. Empty, which leaves it with the terminal, unless every session runs
// the same one: which of them is in front is not known.
std::string program_in_front(const std::vector<Session>& s, int64_t now_s);

// The dialog's line for a terminal: "claude.exe", "claude.exe, pwsh.exe" or "No program running".
std::string preview(const std::vector<Session>& s);

} // namespace lucent::terminals
