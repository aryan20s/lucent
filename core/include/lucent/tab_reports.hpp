#pragma once

#include "lucent/activity.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace lucent {

// A process, known for as long as it runs: Windows uses its id again afterwards.
struct ProcessKey {
    uint32_t pid = 0; // 0: not known
    uint64_t created = 0;
    bool operator==(const ProcessKey&) const = default;
};

// The tab in front in one browser, as its extension reported it.
struct TabReport {
    std::string url;
    std::string domain;
    std::string title;
    int64_t seen_epoch_s = 0;
    int audible = -1; // whether it plays sound; -1 when the extension does not say
};

// The last report of each browser. Two that run at once must not overwrite each other.
class TabReports {
public:
    explicit TabReports(int64_t fresh_sec) : fresh_sec_(fresh_sec) {}

    void add(const ProcessKey& browser, TabReport report) {
        const int64_t now_s = report.seen_epoch_s;
        std::erase_if(reports_, [&](const auto& r) { return r.first == browser || !is_fresh(r.second, now_s); });
        reports_.emplace_back(browser, std::move(report));
    }

    // The tab that `browser` shows in a window with this title, or null. The extension reports web pages only, so
    // on any other page its last report is of another tab: the titles tell. One whose sender was not found out
    // may be of any browser.
    const TabReport* shown(const ProcessKey& browser, const std::string& window_title, int64_t now_s) const {
        const TabReport* best = nullptr;
        for (const auto& [from, r] : reports_) {
            if ((from.pid != 0 && !(from == browser)) || !is_fresh(r, now_s) || r.domain.empty()) continue;
            if (best && best->seen_epoch_s > r.seen_epoch_s) continue;
            if (ActivityTracker::same_page_title(window_title, r.title)) best = &r;
        }
        return best;
    }

    bool any(int64_t now_s) const {
        return std::any_of(reports_.begin(), reports_.end(), [&](const auto& r) { return is_fresh(r.second, now_s); });
    }

    void clear() { reports_.clear(); }

private:
    bool is_fresh(const TabReport& r, int64_t now_s) const { return now_s - r.seen_epoch_s <= fresh_sec_; }

    int64_t fresh_sec_;
    std::vector<std::pair<ProcessKey, TabReport>> reports_;
};

} // namespace lucent
