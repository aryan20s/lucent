#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace lucent {

// One line of the checklist of the running block. Ticks and added lines are reminders for this block
// only: they are not kept when it ends, and nothing depends on them.
struct ChecklistItem {
    std::string text;
    bool done = false;
    bool extra = false; // added while the block runs

    bool operator==(const ChecklistItem&) const = default;
};

// A task's steps are its first 5-minute step (`tiny_action`) and the ones after it (`steps`, one a line).
namespace checklist {

inline constexpr size_t kMaxSteps = 30;
inline constexpr size_t kMaxStepChars = 500; // a long one is shown on several lines

// All steps in order, the first one first; empty lines are left out.
std::vector<std::string> steps_of(const std::string& first, const std::string& more);
// Everything after the first step, as it is stored.
std::string more_of(const std::vector<std::string>& steps);
// A pasted list: one step a line, without bullets, numbers or check boxes.
std::vector<std::string> split_list(std::string_view text);

std::vector<ChecklistItem> fresh(const std::vector<std::string>& steps);
// The steps after an edit: what is still there keeps its tick, and added lines stay.
std::vector<ChecklistItem> merged(const std::vector<std::string>& steps, const std::vector<ChecklistItem>& before);
// The step to do now, or -1. `pickup` is the step noted when pausing: from there on, then what came before.
// One that is no step of the list is told by itself, so it has no index.
int next_index(const std::vector<ChecklistItem>& items, const std::string& pickup);

// For the saved session: a line per item, "x" or "-", "+" or " ", then the text.
std::string to_text(const std::vector<ChecklistItem>& items);
std::vector<ChecklistItem> from_text(std::string_view text);

} // namespace checklist
} // namespace lucent
