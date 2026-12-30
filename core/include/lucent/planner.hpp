#pragma once

#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lucent {

// The first 5-minute step as written, or empty when there is none ("Start for 5 minutes" is what older
// versions filled in). Every new block, habit and Work item has one.
std::string first_step(const std::string& s);

// "Finish lab report by Friday" is a title and the day it is due. The last words count only after "by" or
// "due": today, tomorrow or a weekday (the next one, today included).
struct QuickEntry {
    std::string title;
    std::string due_day; // YYYY-MM-DD or empty
};
QuickEntry parse_quick_entry(const std::string& text, int64_t today);
std::string due_label(const std::string& due_day, int64_t today); // "Overdue", "Due today", "Due Fri 18 Dec"

// Something to do that has no time today: an unfinished one-off block of an earlier day, or an item on a Work shelf.
struct PlanItem {
    std::string id;
    bool is_task = false; // else a shelf item
    std::string title;
    std::string step;
    std::string launch_target;
    int minutes = 25;
    std::string due_day;
    std::string note;     // why it is here: "Overdue", "From yesterday", or its shelf
    LifeBucket bucket = LifeBucket::Work;
    std::string more;     // the steps after `step`, one a line
};

// What to do now: a block of today, or something waiting.
struct NextUp {
    PlanItem item;
    int64_t start_epoch_s = 0; // 0: waiting, it has no time
    bool missed = false;       // its time passed and it is not done
};

// The hours tasks are planned in, as minutes of the day. An end at or before the start is on the next day.
struct TaskHours {
    int from = 9 * 60;
    int to = 22 * 60;
};

// A chosen thing on its way to a time: `at` 0 takes the next free one.
struct SlotWish {
    int minutes = 25;
    int64_t at = 0;
};

class Planner {
public:
    Planner(SqliteStore& store, SchedulerEngine& sched) : store_(store), sched_(sched) {}

    void set_hours(TaskHours h) noexcept { hours_ = h; }
    TaskHours hours() const noexcept { return hours_; }

    // Overdue and due today first, then unfinished Work blocks (newest first), the rest by due day, and
    // Hobby and Fun blocks last.
    std::vector<PlanItem> waiting(int64_t now_s) const;
    // Today's blocks that are not done, by time. A repeating Hobby or Fun block whose time passed is let go.
    std::vector<NextUp> today(int64_t now_s) const;
    // A Work block missed today, what is due, a block within 2 hours, what waits, then any later block.
    std::optional<NextUp> next(int64_t now_s) const;

    // Start times for blocks of these lengths, one after another from now with 10 min between them,
    // around what `busy` (start, end) already takes and within `hours`, on the next day when today's are over.
    static std::vector<int64_t> slots(const std::vector<int>& minutes, int64_t now_s,
                                      std::vector<std::pair<int64_t, int64_t>> busy, TaskHours hours = {});
    std::vector<int64_t> plan_slots(const std::vector<SlotWish>& wishes, int64_t now_s) const;
    // The next time the clock shows this minute of the day.
    static int64_t next_at(int minute, int64_t now_s);

    // What has to be told now: due tomorrow, today or overdue, once a day when the task hours begin, and
    // what is due today or overdue again 3 hours before they end. mark_due() ends that for `items`.
    std::vector<PlanItem> due_now(int64_t now_s) const;
    void mark_due(const std::vector<PlanItem>& items, int64_t now_s);

    // Gives an item a time: an unfinished block moves there, a shelf item becomes a Focused Work block.
    // Returns the block's id, or empty when it could not be saved.
    std::string schedule(const PlanItem& item, int64_t start_s, int minutes, const PadConfig& pad);
    // Puts something on the list: the Pending shelf, or the first Work shelf without one.
    std::string add(const std::string& title, const std::string& step, const std::string& due_day);
    bool set_step(const PlanItem& item, const std::string& step);

private:
    int64_t logical_day(int64_t now_s) const;
    std::string due_key(const PlanItem& item, int64_t now_s) const; // empty before the task hours

    SqliteStore& store_;
    SchedulerEngine& sched_;
    TaskHours hours_{};
};

// Notices time passing while no block runs. After 45 minutes in use it is due, at the next switch to
// another app or 10 minutes later. Answered with free time it waits an hour.
class TimeCheck {
public:
    enum class Doing {
        Using,
        Away, // nobody there, or asleep: the count waits, and half an hour of it starts it over
        Held, // a block that has only just begun, or a card that is asking: the count waits
        Rest, // a block that has run for 3 minutes, Off-Duty, or time checks turned off: it starts over
    };
    static constexpr int kBlockSec = 3 * 60;
    // `off`: Off-Duty or turned off. `block`: the running one, SchedulerEngine::guarded().
    static Doing doing(bool off, const ActiveSession& block, bool away, bool asking) noexcept {
        if (off || (block.active && block.elapsed_seconds >= kBlockSec)) return Doing::Rest;
        return away ? Doing::Away : block.active || asking ? Doing::Held : Doing::Using;
    }

    static constexpr int kDueSec = 45 * 60;
    static constexpr int kPatienceSec = 10 * 60;
    static constexpr int kLongAwaySec = 30 * 60;
    static constexpr int kFreeSec = 60 * 60;

    // Call about once a second with the seconds since the last call. `place` is the app or site in front.
    // Returns whether the check is due now.
    bool on_time(int64_t now_s, int secs, Doing doing, const std::string& place);
    bool long_away() const noexcept { return away_sec_ >= kLongAwaySec; } // what waited to be said is over
    void wait_until(int64_t when_s) noexcept { quiet_until_s_ = when_s; } // free time or a break
    void reset() noexcept { *this = TimeCheck{}; }

    int used_sec() const noexcept { return used_sec_; }
    std::string mostly() const; // the place most of the time went to, or empty when it was mixed

private:
    int used_sec_ = 0;
    int away_sec_ = 0;
    int64_t quiet_until_s_ = 0;
    std::string last_place_;
    std::unordered_map<std::string, int> places_;
};

} // namespace lucent
