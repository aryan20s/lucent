#pragma once

#include "lucent/types.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace lucent {

// Calendar days are whole days counted from 1970-01-01 (day 0, a Thursday), proleptic Gregorian.
constexpr int64_t kNoDay = std::numeric_limits<int64_t>::min();
constexpr int64_t kEndless = std::numeric_limits<int64_t>::max();

int64_t days_from_civil(int y, int m, int d) noexcept;
void civil_from_days(int64_t day, int& y, int& m, int& d) noexcept;
int weekday_of(int64_t day) noexcept; // 0 = Sunday .. 6 = Saturday
int days_in_month(int y, int m) noexcept;
int64_t monday_of(int64_t day) noexcept;
std::string day_key(int64_t day); // "YYYY-MM-DD"
bool parse_day_key(const std::string& key, int64_t& day) noexcept;
// The local calendar day an instant falls on, and the instant of a local wall-clock time.
int64_t local_day_of(int64_t epoch_s) noexcept;
// The day it belongs to when days begin at `reset_hour` on the clock, also when the clocks change that night.
int64_t logical_day_of(int64_t epoch_s, int reset_hour) noexcept;
int64_t local_epoch_at(int64_t day, int minute_of_day) noexcept;
int minute_of_day(const std::string& hhmm) noexcept; // -1 when not a valid HH:MM
std::string hhmm_of(int minute_of_day);

// English date words shared by every screen. A year is added only when it is not today's.
const char* weekday_name(int wd);  // "Friday"
const char* weekday_short(int wd); // "Fri"
const char* month_name(int m);     // "December" (1-based)
const char* month_short(int m);    // "Dec"
std::string short_date(int64_t day, int64_t today); // "Fri 18 Dec"
std::string day_month(int64_t day, int64_t today);  // "18 Dec"
std::string long_date(int64_t day);                 // "Friday, 18 December 2026"
// Weekday names of a mask, Monday first, the last two joined by "and": "Mon, Wed and Fri".
std::string weekday_list(uint8_t mask);

// RRULE text for a rule (empty for once). A monthly rule takes its day or weekday from first_day.
std::string format_rrule(const RepeatRule& r, int64_t first_day);
bool parse_rrule(const std::string& text, RepeatRule& out);
// Plain words: "Every 2 weeks on Thu and Fri, until 7 Jan 2027".
std::string repeat_rule_label(const RepeatRule& r, int64_t first_day, int64_t today);
// Whether a monthly rule can use `by` for this first day (the 5th Friday has no rule; only a
// weekday in the month's last 7 days is its last).
bool monthly_by_available(MonthlyBy by, int64_t first_day) noexcept;
// Name of a monthly option for a first day: "Day 18", "Third Friday", "Last Friday".
std::string monthly_by_label(MonthlyBy by, int64_t first_day);
// Why the rule cannot be saved with this first day, or empty when it can.
std::string repeat_rule_problem(const RepeatRule& r, int64_t first_day);

// The block's first day (a one-off block's date), or kNoDay when it has none.
int64_t task_first_day(const TaskBlock& t) noexcept;
// Whether the block's rule has a day on `day`, before any one-day change.
bool series_has_day(const TaskBlock& t, int64_t day);
// The block's last series day; kEndless when it never ends.
int64_t series_last_day(const TaskBlock& t);
// The first series day on or after `day`, or kNoDay.
int64_t next_series_day(const TaskBlock& t, int64_t day);
// The change recorded for a series day, or nullptr.
const TaskException* find_exception(const TaskBlock& t, int64_t series_day);

struct Occurrence {
    int64_t series_day = 0; // the series day it belongs to (the key of its one-day change)
    int64_t day = 0;        // the day it runs on
    int start_min = 0;
    int duration_min = 0;
    bool moved = false;     // changed on its own
    int64_t start_epoch_s = 0;
};

// The occurrences that run on `day`, by start time. A day changed on its own appears on the day it
// runs. now_epoch_s places a one-off block saved without a date (today).
std::vector<Occurrence> occurrences_on(const TaskBlock& t, int64_t day, int64_t now_epoch_s);
// Occurrences starting in [from_s, to_s), in order.
std::vector<Occurrence> occurrences_starting(const TaskBlock& t, int64_t from_s, int64_t to_s, int64_t now_epoch_s);
// The first occurrence starting after after_s; start_epoch_s is 0 when there is none.
Occurrence next_occurrence_after(const TaskBlock& t, int64_t after_s, int64_t now_epoch_s);
// The next days a repeating block runs, as changed on their own, from its first day or now on: "Thu 31 Dec, Fri 1 Jan".
std::string next_days_text(const TaskBlock& t, int64_t now_epoch_s, int count = 3);
// When it runs today instead of its usual time ("19:30"), or empty.
std::string moved_today_text(const TaskBlock& t, int64_t today);

} // namespace lucent
