#include "lucent/recurrence.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace lucent {

namespace {

constexpr const char* kWeekdays[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
constexpr const char* kWeekdaysShort[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr const char* kMonths[12] = {"January", "February", "March", "April", "May", "June", "July",
                                     "August", "September", "October", "November", "December"};
constexpr const char* kRruleDays[7] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
constexpr const char* kOrdinals[4] = {"First", "Second", "Third", "Fourth"};
constexpr int kMondayFirst[7] = {1, 2, 3, 4, 5, 6, 0};
constexpr uint8_t kWeekdayMask = 0x3E;
constexpr uint8_t kWeekendMask = 0x41;
constexpr uint8_t kAllDaysMask = 0x7F;

int64_t floor_div(int64_t a, int64_t b) noexcept {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

int64_t pos_mod(int64_t a, int64_t b) noexcept {
    const int64_t m = a % b;
    return m < 0 ? m + b : m;
}

int64_t month_index(int64_t day) noexcept {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    return static_cast<int64_t>(y) * 12 + (m - 1);
}

int nth_in_month(int dom) noexcept { return (dom - 1) / 7 + 1; }

int dom_of(int64_t day) noexcept {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    return d;
}

std::tm to_local(int64_t epoch_s) noexcept {
    std::time_t tt = static_cast<std::time_t>(epoch_s);
    std::tm out{};
#ifdef _WIN32
    localtime_s(&out, &tt);
#else
    localtime_r(&tt, &out);
#endif
    return out;
}

int year_of(int64_t day) noexcept {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    return y;
}

// The day of the monthly rule in month `mi` (year * 12 + month - 1), or kNoDay when that month has none.
int64_t monthly_day_in(MonthlyBy by, int64_t first_day, int64_t mi) noexcept {
    const int y = static_cast<int>(floor_div(mi, 12));
    const int m = static_cast<int>(pos_mod(mi, 12)) + 1;
    const int dim = days_in_month(y, m);
    int fy = 0, fm = 0, fd = 0;
    civil_from_days(first_day, fy, fm, fd);
    if (by == MonthlyBy::DayOfMonth) {
        return fd <= dim ? days_from_civil(y, m, fd) : kNoDay;
    }
    const int wd = weekday_of(first_day);
    if (by == MonthlyBy::LastWeekday) {
        const int64_t last = days_from_civil(y, m, dim);
        return last - pos_mod(weekday_of(last) - wd, 7);
    }
    const int nth = nth_in_month(fd);
    const int64_t first_of_month = days_from_civil(y, m, 1);
    const int dom = 1 + static_cast<int>(pos_mod(wd - weekday_of(first_of_month), 7)) + (nth - 1) * 7;
    return dom <= dim ? first_of_month + dom - 1 : kNoDay;
}

int64_t rule_anchor(const TaskBlock& t) noexcept {
    const int64_t f = task_first_day(t);
    return f == kNoDay ? 4 : f; // undated weekly/daily rules: 1970-01-05, a Monday
}

int64_t until_day(const RepeatRule& r) noexcept {
    int64_t u = 0;
    return (r.end == RepeatEnd::Until && parse_day_key(r.until, u)) ? u : kEndless;
}

// The first day matching the rule on or after `from`, ignoring COUNT; kNoDay when none.
int64_t next_base_day(const TaskBlock& t, int64_t from) {
    const RepeatRule& r = t.repeat;
    const int64_t first = task_first_day(t);
    const int64_t anchor = rule_anchor(t);
    const int64_t n = std::max(1, r.interval);
    const int64_t s = (first != kNoDay) ? std::max(from, first) : from;
    const int64_t until = until_day(r);
    int64_t out = kNoDay;
    switch (r.freq) {
    case RepeatFreq::None:
        return (first != kNoDay && from <= first) ? first : kNoDay;
    case RepeatFreq::Daily: {
        const int64_t k = (s <= anchor) ? 0 : floor_div(s - anchor + n - 1, n);
        out = anchor + k * n;
        break;
    }
    case RepeatFreq::Weekly: {
        const uint8_t mask = static_cast<uint8_t>(r.weekdays & kAllDaysMask);
        if (mask == 0) return kNoDay;
        const int64_t anchor_mon = monday_of(anchor);
        int64_t d = s;
        for (int guard = 0; guard < 4 && out == kNoDay; ++guard) {
            const int64_t mon = monday_of(d);
            const int64_t off = pos_mod(floor_div(mon - anchor_mon, 7), n);
            if (off != 0) {
                d = mon + (n - off) * 7;
                continue;
            }
            for (int64_t x = d; x < mon + 7; ++x) {
                if ((mask >> weekday_of(x)) & 1u) { out = x; break; }
            }
            if (out == kNoDay) d = mon + n * 7;
        }
        break;
    }
    case RepeatFreq::Monthly: {
        if (first == kNoDay) return kNoDay;
        const int64_t m0 = month_index(first);
        int64_t mi = month_index(s);
        const int64_t off = pos_mod(mi - m0, n);
        if (off != 0) mi += n - off;
        for (int guard = 0; guard < 400; ++guard, mi += n) {
            const int64_t cand = monthly_day_in(r.monthly, first, mi);
            if (cand != kNoDay && cand >= s) { out = cand; break; }
        }
        break;
    }
    }
    return (out != kNoDay && out <= until) ? out : kNoDay;
}

std::string capitalized(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

} // namespace

// Howard Hinnant's days_from_civil / civil_from_days
int64_t days_from_civil(int y, int m, int d) noexcept {
    y -= m <= 2 ? 1 : 0;
    const int64_t era = floor_div(y, 400);
    const int64_t yoe = static_cast<int64_t>(y) - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void civil_from_days(int64_t z, int& y, int& m, int& d) noexcept {
    z += 719468;
    const int64_t era = floor_div(z, 146097);
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(yoe + era * 400 + (m <= 2 ? 1 : 0));
}

int weekday_of(int64_t day) noexcept {
    return static_cast<int>(pos_mod(day + 4, 7));
}

int days_in_month(int y, int m) noexcept {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2) {
        const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[std::clamp(m, 1, 12) - 1];
}

int64_t monday_of(int64_t day) noexcept {
    return day - pos_mod(weekday_of(day) - 1, 7);
}

std::string day_key(int64_t day) {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
    return buf;
}

bool parse_day_key(const std::string& key, int64_t& day) noexcept {
    if (key.size() != 10 || key[4] != '-' || key[7] != '-') return false;
    for (size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u}) {
        if (key[i] < '0' || key[i] > '9') return false;
    }
    const int y = std::atoi(key.substr(0, 4).c_str());
    const int m = std::atoi(key.substr(5, 2).c_str());
    const int d = std::atoi(key.substr(8, 2).c_str());
    if (m < 1 || m > 12 || d < 1 || d > days_in_month(y, m)) return false;
    day = days_from_civil(y, m, d);
    return true;
}

int64_t local_day_of(int64_t epoch_s) noexcept {
    const std::tm tm = to_local(epoch_s);
    return days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

int64_t logical_day_of(int64_t epoch_s, int reset_hour) noexcept {
    const std::tm tm = to_local(epoch_s);
    return days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday) - (tm.tm_hour < reset_hour ? 1 : 0);
}

int64_t local_epoch_at(int64_t day, int minute) noexcept {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_hour = minute / 60;
    tm.tm_min = minute % 60;
    tm.tm_isdst = -1;
    const std::time_t t = std::mktime(&tm);
    return t == static_cast<std::time_t>(-1) ? 0 : static_cast<int64_t>(t);
}

int minute_of_day(const std::string& hhmm) noexcept {
    const size_t colon = hhmm.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 2 || hhmm.size() != colon + 3) return -1;
    for (size_t i = 0; i < hhmm.size(); ++i) {
        if (i != colon && (hhmm[i] < '0' || hhmm[i] > '9')) return -1;
    }
    const int h = std::atoi(hhmm.substr(0, colon).c_str());
    const int m = std::atoi(hhmm.substr(colon + 1).c_str());
    return (h > 23 || m > 59) ? -1 : h * 60 + m;
}

std::string hhmm_of(int minute) {
    minute = static_cast<int>(pos_mod(minute, 24 * 60));
    char buf[8]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d", minute / 60, minute % 60);
    return buf;
}

const char* weekday_name(int wd) { return kWeekdays[pos_mod(wd, 7)]; }
const char* weekday_short(int wd) { return kWeekdaysShort[pos_mod(wd, 7)]; }
const char* month_name(int m) { return kMonths[std::clamp(m, 1, 12) - 1]; }
const char* month_short(int m) {
    static constexpr const char* kShort[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return kShort[std::clamp(m, 1, 12) - 1];
}

std::string day_month(int64_t day, int64_t today) {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    std::string out = std::to_string(d) + " " + month_short(m);
    if (y != year_of(today)) out += " " + std::to_string(y);
    return out;
}

std::string short_date(int64_t day, int64_t today) {
    return std::string(weekday_short(weekday_of(day))) + " " + day_month(day, today);
}

std::string long_date(int64_t day) {
    int y = 0, m = 0, d = 0;
    civil_from_days(day, y, m, d);
    return std::string(weekday_name(weekday_of(day))) + ", " + std::to_string(d) + " " + month_name(m) + " " +
           std::to_string(y);
}

std::string weekday_list(uint8_t mask) {
    std::vector<const char*> names;
    for (int wd : kMondayFirst) {
        if ((mask >> wd) & 1u) names.push_back(kWeekdaysShort[wd]);
    }
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) out += (i + 1 == names.size()) ? " and " : ", ";
        out += names[i];
    }
    return out;
}

std::string format_rrule(const RepeatRule& r, int64_t first_day) {
    if (r.freq == RepeatFreq::None) return {};
    std::string out = r.freq == RepeatFreq::Daily ? "FREQ=DAILY" : (r.freq == RepeatFreq::Weekly ? "FREQ=WEEKLY" : "FREQ=MONTHLY");
    if (r.interval > 1) out += ";INTERVAL=" + std::to_string(r.interval);
    if (r.freq == RepeatFreq::Weekly) {
        std::string days;
        for (int wd : kMondayFirst) {
            if ((r.weekdays >> wd) & 1u) days += (days.empty() ? "" : ",") + std::string(kRruleDays[wd]);
        }
        out += ";BYDAY=" + days;
    } else if (r.freq == RepeatFreq::Monthly && first_day != kNoDay) {
        if (r.monthly == MonthlyBy::DayOfMonth) {
            out += ";BYMONTHDAY=" + std::to_string(dom_of(first_day));
        } else {
            out += ";BYDAY=" + std::string(kRruleDays[weekday_of(first_day)]) + ";BYSETPOS=" +
                   (r.monthly == MonthlyBy::LastWeekday ? std::string("-1") : std::to_string(nth_in_month(dom_of(first_day))));
        }
    }
    int64_t u = 0;
    if (r.end == RepeatEnd::Until && parse_day_key(r.until, u)) {
        int y = 0, m = 0, d = 0;
        civil_from_days(u, y, m, d);
        char buf[16]{};
        std::snprintf(buf, sizeof(buf), "%04d%02d%02d", y, m, d);
        out += ";UNTIL=" + std::string(buf);
    } else if (r.end == RepeatEnd::Count && r.count > 0) {
        out += ";COUNT=" + std::to_string(r.count);
    }
    return out;
}

bool parse_rrule(const std::string& text, RepeatRule& out) {
    out = RepeatRule{};
    if (text.empty()) return true;
    std::string body = text;
    if (body.rfind("RRULE:", 0) == 0) body = body.substr(6);
    bool has_monthday = false, has_setpos = false;
    int setpos = 0, byday_prefix = 0;
    size_t pos = 0;
    while (pos <= body.size()) {
        const size_t semi = body.find(';', pos);
        const std::string part = body.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
        pos = (semi == std::string::npos) ? body.size() + 1 : semi + 1;
        const size_t eq = part.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = part.substr(0, eq);
        const std::string v = part.substr(eq + 1);
        if (k == "FREQ") {
            if (v == "DAILY") out.freq = RepeatFreq::Daily;
            else if (v == "WEEKLY") out.freq = RepeatFreq::Weekly;
            else if (v == "MONTHLY") out.freq = RepeatFreq::Monthly;
            else return false;
        } else if (k == "INTERVAL") {
            out.interval = std::clamp(std::atoi(v.c_str()), 1, 999);
        } else if (k == "BYDAY") {
            size_t p = 0;
            while (p < v.size()) {
                const size_t comma = v.find(',', p);
                std::string tok = v.substr(p, comma == std::string::npos ? std::string::npos : comma - p);
                p = (comma == std::string::npos) ? v.size() : comma + 1;
                if (tok.size() > 2) {
                    byday_prefix = std::atoi(tok.substr(0, tok.size() - 2).c_str());
                    tok = tok.substr(tok.size() - 2);
                }
                for (int wd = 0; wd < 7; ++wd) {
                    if (tok == kRruleDays[wd]) out.weekdays = static_cast<uint8_t>(out.weekdays | (1u << wd));
                }
            }
        } else if (k == "BYMONTHDAY") {
            has_monthday = true;
        } else if (k == "BYSETPOS") {
            has_setpos = true;
            setpos = std::atoi(v.c_str());
        } else if (k == "UNTIL" && v.size() >= 8) {
            out.end = RepeatEnd::Until;
            out.until = v.substr(0, 4) + "-" + v.substr(4, 2) + "-" + v.substr(6, 2);
        } else if (k == "COUNT") {
            out.end = RepeatEnd::Count;
            out.count = std::clamp(std::atoi(v.c_str()), 1, 999);
        }
    }
    if (out.freq == RepeatFreq::None) return false;
    if (out.freq == RepeatFreq::Monthly) {
        const int nth = has_setpos ? setpos : byday_prefix;
        if (has_monthday || out.weekdays == 0) out.monthly = MonthlyBy::DayOfMonth;
        else out.monthly = (nth < 0) ? MonthlyBy::LastWeekday : MonthlyBy::NthWeekday;
        out.weekdays = 0;
    } else if (out.freq != RepeatFreq::Weekly) {
        out.weekdays = 0;
    }
    return true;
}

bool monthly_by_available(MonthlyBy by, int64_t first_day) noexcept {
    if (first_day == kNoDay) return by == MonthlyBy::DayOfMonth;
    if (by == MonthlyBy::NthWeekday) return nth_in_month(dom_of(first_day)) <= 4;
    if (by == MonthlyBy::LastWeekday) {
        int y = 0, m = 0, d = 0;
        civil_from_days(first_day, y, m, d);
        return d + 7 > days_in_month(y, m);
    }
    return true;
}

std::string monthly_by_label(MonthlyBy by, int64_t first_day) {
    if (first_day == kNoDay) return "Day 1";
    if (by == MonthlyBy::DayOfMonth) return "Day " + std::to_string(dom_of(first_day));
    const std::string wd = weekday_name(weekday_of(first_day));
    if (by == MonthlyBy::LastWeekday) return "Last " + wd;
    return std::string(kOrdinals[std::clamp(nth_in_month(dom_of(first_day)), 1, 4) - 1]) + " " + wd;
}

std::string repeat_rule_label(const RepeatRule& r, int64_t first_day, int64_t today) {
    if (r.freq == RepeatFreq::None) return "Once";
    const int n = std::max(1, r.interval);
    const uint8_t m = static_cast<uint8_t>(r.weekdays & kAllDaysMask);
    std::string out;
    if (r.freq == RepeatFreq::Daily) {
        out = n == 1 ? "Every day" : "Every " + std::to_string(n) + " days";
    } else if (r.freq == RepeatFreq::Weekly) {
        const std::string on = m == kWeekdayMask ? "weekdays" : m == kWeekendMask ? "weekends"
                             : m == kAllDaysMask ? "all days" : weekday_list(m);
        if (n > 1) out = "Every " + std::to_string(n) + " weeks on " + on;
        else if (m == kAllDaysMask) out = "Every day";
        else if (m == kWeekdayMask) out = "Every weekday";
        else if (m == kWeekendMask) out = "Every weekend";
        else out = "Weekly on " + on;
    } else {
        std::string on;
        if (first_day == kNoDay) on = "the same day";
        else if (r.monthly == MonthlyBy::DayOfMonth) on = "day " + std::to_string(dom_of(first_day));
        else if (r.monthly == MonthlyBy::LastWeekday) on = std::string("the last ") + weekday_name(weekday_of(first_day));
        else on = "the " + lower(kOrdinals[std::clamp(nth_in_month(dom_of(first_day)), 1, 4) - 1]) + " " +
                  weekday_name(weekday_of(first_day));
        out = (n == 1 ? std::string("Monthly") : "Every " + std::to_string(n) + " months") + " on " + on;
    }
    int64_t u = 0;
    if (r.end == RepeatEnd::Until && parse_day_key(r.until, u)) {
        out += ", until " + day_month(u, today);
    } else if (r.end == RepeatEnd::Count) {
        out += ", " + std::to_string(r.count) + (r.count == 1 ? " time" : " times");
    }
    return capitalized(out);
}

std::string repeat_rule_problem(const RepeatRule& r, int64_t first_day) {
    if (r.freq == RepeatFreq::None) return {};
    const int max_n = r.freq == RepeatFreq::Daily ? 99 : (r.freq == RepeatFreq::Weekly ? 52 : 24);
    const char* unit = r.freq == RepeatFreq::Daily ? "days" : (r.freq == RepeatFreq::Weekly ? "weeks" : "months");
    if (r.interval < 1 || r.interval > max_n) return "Repeat every 1 to " + std::to_string(max_n) + " " + unit + ".";
    if (r.freq == RepeatFreq::Weekly && (r.weekdays & kAllDaysMask) == 0) return "Pick at least one day.";
    if (r.end == RepeatEnd::Count && (r.count < 1 || r.count > 999)) return "Repeat from 1 to 999 times.";
    int64_t u = 0;
    if (r.end == RepeatEnd::Until) {
        if (!parse_day_key(r.until, u)) return "Pick an end date.";
        if (first_day != kNoDay && u < first_day) return "The end date is before the first day.";
    }
    if (r.freq == RepeatFreq::Monthly && !monthly_by_available(r.monthly, first_day)) return "No days match this repeat.";
    TaskBlock probe{};
    probe.start_date = first_day == kNoDay ? std::string() : day_key(first_day);
    probe.repeat = r;
    if (next_series_day(probe, first_day == kNoDay ? 0 : first_day) == kNoDay) return "No days match this repeat.";
    return {};
}

int64_t task_first_day(const TaskBlock& t) noexcept {
    int64_t d = 0;
    if (parse_day_key(t.start_date, d)) return d;
    if (!task_is_repeating(t) && t.scheduled_epoch_s > 0) return local_day_of(t.scheduled_epoch_s);
    return kNoDay;
}

int64_t series_last_day(const TaskBlock& t) {
    const RepeatRule& r = t.repeat;
    if (r.freq == RepeatFreq::None) {
        const int64_t f = task_first_day(t);
        return f == kNoDay ? kEndless : f;
    }
    if (r.end == RepeatEnd::Until) return until_day(r);
    if (r.end != RepeatEnd::Count || r.count <= 0) return kEndless;
    const int64_t first = task_first_day(t);
    int64_t d = next_base_day(t, first == kNoDay ? 0 : first);
    for (int i = 1; i < r.count && d != kNoDay; ++i) {
        const int64_t nx = next_base_day(t, d + 1);
        if (nx == kNoDay) break;
        d = nx;
    }
    return d == kNoDay ? kEndless : d;
}

bool series_has_day(const TaskBlock& t, int64_t day) {
    if (!task_is_repeating(t)) return day == task_first_day(t);
    if (next_base_day(t, day) != day) return false;
    return t.repeat.end != RepeatEnd::Count || day <= series_last_day(t);
}

int64_t next_series_day(const TaskBlock& t, int64_t day) {
    const int64_t d = next_base_day(t, day);
    if (d == kNoDay || !task_is_repeating(t) || t.repeat.end != RepeatEnd::Count) return d;
    return d <= series_last_day(t) ? d : kNoDay;
}

const TaskException* find_exception(const TaskBlock& t, int64_t series_day) {
    if (t.exceptions.empty()) return nullptr;
    const std::string k = day_key(series_day);
    for (const auto& e : t.exceptions) {
        if (e.series_day == k) return &e;
    }
    return nullptr;
}

std::vector<Occurrence> occurrences_on(const TaskBlock& t, int64_t day, int64_t now_epoch_s) {
    std::vector<Occurrence> out;
    const int base_min = std::max(0, minute_of_day(t.start_time));
    const int base_dur = std::max(1, t.duration_minutes);
    if (!task_is_repeating(t)) {
        int64_t d = 0;
        if (parse_day_key(t.start_date, d)) {
            if (d == day) out.push_back({d, d, base_min, base_dur, false, local_epoch_at(d, base_min)});
        } else if (t.scheduled_epoch_s > 0) {
            if (local_day_of(t.scheduled_epoch_s) == day) {
                const std::tm tm = to_local(t.scheduled_epoch_s);
                out.push_back({day, day, tm.tm_hour * 60 + tm.tm_min, base_dur, false, t.scheduled_epoch_s});
            }
        } else if (local_day_of(now_epoch_s) == day) {
            out.push_back({day, day, base_min, base_dur, false, local_epoch_at(day, base_min)});
        }
        return out;
    }
    if (series_has_day(t, day) && find_exception(t, day) == nullptr) {
        out.push_back({day, day, base_min, base_dur, false, local_epoch_at(day, base_min)});
    }
    if (!t.exceptions.empty()) {
        const std::string k = day_key(day);
        for (const auto& e : t.exceptions) {
            int64_t sd = 0;
            if (e.skipped || e.day != k || !parse_day_key(e.series_day, sd) || !series_has_day(t, sd)) continue;
            const int m = minute_of_day(e.start_time);
            const int sm = m >= 0 ? m : base_min;
            out.push_back({sd, day, sm, e.duration_minutes > 0 ? e.duration_minutes : base_dur, true, local_epoch_at(day, sm)});
        }
        std::sort(out.begin(), out.end(), [](const Occurrence& a, const Occurrence& b) {
            return a.start_min < b.start_min || (a.start_min == b.start_min && a.series_day < b.series_day);
        });
    }
    return out;
}

std::vector<Occurrence> occurrences_starting(const TaskBlock& t, int64_t from_s, int64_t to_s, int64_t now_epoch_s) {
    std::vector<Occurrence> out;
    if (to_s <= from_s) return out;
    const int64_t d0 = local_day_of(from_s);
    const int64_t d1 = local_day_of(to_s - 1);
    for (int64_t d = d0; d <= d1 && d - d0 < 400; ++d) {
        for (const auto& o : occurrences_on(t, d, now_epoch_s)) {
            if (o.start_epoch_s >= from_s && o.start_epoch_s < to_s) out.push_back(o);
        }
    }
    std::sort(out.begin(), out.end(), [](const Occurrence& a, const Occurrence& b) { return a.start_epoch_s < b.start_epoch_s; });
    return out;
}

Occurrence next_occurrence_after(const TaskBlock& t, int64_t after_s, int64_t now_epoch_s) {
    Occurrence best{};
    if (!task_is_repeating(t)) {
        const int64_t d = task_first_day(t);
        const int64_t day = (d != kNoDay) ? d : local_day_of(now_epoch_s);
        for (const auto& o : occurrences_on(t, day, now_epoch_s)) {
            if (o.start_epoch_s > after_s) return o;
        }
        return best;
    }
    const int base_min = std::max(0, minute_of_day(t.start_time));
    int64_t d = local_day_of(after_s);
    for (int guard = 0; guard < 1000; ++guard) {
        d = next_series_day(t, d);
        if (d == kNoDay) break;
        if (find_exception(t, d) == nullptr) {
            const int64_t at = local_epoch_at(d, base_min);
            if (at > after_s) {
                best = {d, d, base_min, std::max(1, t.duration_minutes), false, at};
                break;
            }
        }
        ++d;
    }
    for (const auto& e : t.exceptions) {
        int64_t sd = 0, rd = 0;
        if (e.skipped || !parse_day_key(e.series_day, sd) || !parse_day_key(e.day, rd) || !series_has_day(t, sd)) continue;
        const int m = minute_of_day(e.start_time);
        const int sm = m >= 0 ? m : base_min;
        const int64_t at = local_epoch_at(rd, sm);
        if (at > after_s && (best.start_epoch_s == 0 || at < best.start_epoch_s)) {
            best = {sd, rd, sm, e.duration_minutes > 0 ? e.duration_minutes : std::max(1, t.duration_minutes), true, at};
        }
    }
    return best;
}

std::string next_days_text(const TaskBlock& t, int64_t now_epoch_s, int count) {
    const int64_t today = local_day_of(now_epoch_s), first = task_first_day(t);
    int64_t after = first == kNoDay ? now_epoch_s : std::max(now_epoch_s, local_epoch_at(first, 0) - 1);
    int64_t last = kNoDay;
    std::string out;
    for (int n = 0; n < count;) {
        const Occurrence o = next_occurrence_after(t, after, now_epoch_s);
        if (o.start_epoch_s <= 0) break;
        after = o.start_epoch_s;
        if (o.day == last) continue; // two on one day are one day
        last = o.day;
        out += (n++ ? ", " : "") + short_date(o.day, today);
    }
    return out;
}

std::string moved_today_text(const TaskBlock& t, int64_t today) {
    if (!task_is_repeating(t)) return {};
    for (const auto& o : occurrences_on(t, today, local_epoch_at(today, 0))) {
        if (o.moved && o.start_min != std::max(0, minute_of_day(t.start_time))) return hhmm_of(o.start_min);
    }
    return {};
}

} // namespace lucent
