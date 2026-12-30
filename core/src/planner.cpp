#include "lucent/planner.hpp"

#include "lucent/pad_synth.hpp"
#include "lucent/recurrence.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <ctime>

namespace lucent {

namespace {

constexpr int kGapMin = 10;
constexpr int64_t kSoonSec = 2 * 3600;
constexpr int64_t kDueAgainSec = 3 * 3600;

// Up to the next 5 minutes, so planned times read well.
int64_t round_up(int64_t s) noexcept { return (s + 299) / 300 * 300; }

int day_word(const std::string& w, int64_t today) {
    if (w == "today") return 0;
    if (w == "tomorrow") return 1;
    for (int d = 0; d < 7; ++d) {
        if (w == text::to_lower_ascii(weekday_name(d)) || w == text::to_lower_ascii(weekday_short(d))) {
            return (d - weekday_of(today) + 7) % 7;
        }
    }
    return -1;
}

} // namespace

std::string first_step(const std::string& s) {
    std::string t = text::trim_ascii(s);
    return t == "Start for 5 minutes" ? std::string() : t;
}

QuickEntry parse_quick_entry(const std::string& text_in, int64_t today) {
    QuickEntry e{text::trim_ascii(text_in), {}};
    const std::string low = text::to_lower_ascii(e.title);
    const size_t last = low.rfind(' ');
    if (last == std::string::npos) return e;
    const size_t before = low.find_last_not_of(' ', last);
    const size_t word = before == std::string::npos ? std::string::npos : low.rfind(' ', before);
    if (word == std::string::npos) return e; // "by Friday" alone is a title
    const std::string by = low.substr(word + 1, before - word);
    const int ahead = (by == "by" || by == "due") ? day_word(low.substr(last + 1), today) : -1;
    if (ahead < 0) return e;
    e.title = text::trim_ascii(e.title.substr(0, word));
    e.due_day = day_key(today + ahead);
    return e;
}

std::string due_label(const std::string& due_day, int64_t today) {
    int64_t d = 0;
    if (!parse_day_key(due_day, d)) return {};
    if (d < today) return "Overdue";
    if (d == today) return "Due today";
    if (d == today + 1) return "Due tomorrow";
    return "Due " + short_date(d, today);
}

int64_t Planner::logical_day(int64_t now_s) const {
    int64_t d = 0;
    return parse_day_key(sched_.day_bucket(now_s), d) ? d : local_day_of(now_s);
}

std::vector<PlanItem> Planner::waiting(int64_t now_s) const {
    const int64_t today = logical_day(now_s);
    const int64_t day_start = local_epoch_at(today, sched_.reset_hour() * 60);
    struct Row { PlanItem item; int group; int64_t order; };
    std::vector<Row> rows;
    const auto put = [&](PlanItem p, int64_t block_start) {
        int64_t due = 0;
        const bool has_due = parse_day_key(p.due_day, due);
        const std::string label = due_label(p.due_day, today);
        if (!label.empty()) p.note = label;
        const int group = has_due && due <= today ? 0 : p.bucket != LifeBucket::Work ? 4 : p.is_task ? 1 : has_due ? 2 : 3;
        rows.push_back({std::move(p), group, group == 1 || group == 4 ? -block_start : has_due ? due : 0});
    };
    for (const auto& t : store_.list_tasks()) {
        const int64_t day = task_first_day(t);
        if (task_is_repeating(t) || t.completed || t.bucket == LifeBucket::Rest || day == kNoDay || sched_.is_session_task(t.id)) continue;
        const int64_t start = local_epoch_at(day, std::max(0, minute_of_day(t.start_time)));
        if (start >= day_start) continue;
        const int64_t back = today - (start < local_epoch_at(day, sched_.reset_hour() * 60) ? day - 1 : day);
        put({t.id, true, t.title, first_step(t.tiny_action), t.launch_target, t.duration_minutes, t.due_day,
             back == 1 ? "From yesterday" : "From " + short_date(today - back, today), t.bucket, t.steps}, start);
    }
    for (const auto& s : store_.list_shelf_items()) {
        if (s.bucket != LifeBucket::Work || s.completed) continue;
        put({s.id, false, s.title, first_step(s.tiny_action), s.launch_target, s.est_minutes, s.due_day, "To do", LifeBucket::Work, s.steps}, 0);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.group != b.group ? a.group < b.group : a.order < b.order;
    });
    std::vector<PlanItem> out;
    for (auto& r : rows) out.push_back(std::move(r.item));
    return out;
}

std::vector<NextUp> Planner::today(int64_t now_s) const {
    std::vector<NextUp> out;
    const std::string bucket = sched_.day_bucket(now_s);
    for (const auto& t : store_.list_tasks()) {
        if (task_completed_for_day(t, bucket) || sched_.is_session_task(t.id)) continue;
        const auto o = sched_.occurrence_for_day(t, now_s);
        if (!o || sched_.day_bucket(o->start_epoch_s) != bucket) continue;
        const bool passed = o->start_epoch_s < now_s;
        if (passed && t.bucket != LifeBucket::Work && task_is_repeating(t)) continue;
        out.push_back({{t.id, true, t.title, first_step(t.tiny_action), t.launch_target, o->duration_min, t.due_day, {}, t.bucket, t.steps},
                       o->start_epoch_s, passed});
    }
    std::stable_sort(out.begin(), out.end(), [](const NextUp& a, const NextUp& b) { return a.start_epoch_s < b.start_epoch_s; });
    return out;
}

std::optional<NextUp> Planner::next(int64_t now_s) const {
    const auto blocks = today(now_s);
    const auto rest = waiting(now_s);
    const std::string day = day_key(logical_day(now_s));
    const auto ahead = std::find_if(blocks.begin(), blocks.end(), [](const NextUp& n) { return !n.missed; });
    const auto missed = [&](bool work) {
        return std::find_if(blocks.begin(), blocks.end(), [&](const NextUp& n) { return n.missed && (n.item.bucket == LifeBucket::Work) == work; });
    };
    if (const auto m = missed(/*work=*/true); m != blocks.end()) return *m;
    if (!rest.empty() && !rest.front().due_day.empty() && rest.front().due_day <= day) return NextUp{rest.front(), 0, false};
    if (ahead != blocks.end() && ahead->start_epoch_s - now_s <= kSoonSec) return *ahead;
    if (!rest.empty() && rest.front().bucket == LifeBucket::Work) return NextUp{rest.front(), 0, false};
    if (ahead != blocks.end()) return *ahead;
    if (const auto m = missed(/*work=*/false); m != blocks.end()) return *m; // fun is never pressed on anyone
    if (!rest.empty()) return NextUp{rest.front(), 0, false};
    return std::nullopt;
}

std::vector<int64_t> Planner::slots(const std::vector<int>& minutes, int64_t now_s, std::vector<std::pair<int64_t, int64_t>> busy, TaskHours hours) {
    std::sort(busy.begin(), busy.end());
    const int last = hours.to > hours.from ? hours.to : hours.to + 24 * 60;
    const auto within_hours = [&](int64_t at, int64_t len) {
        for (int64_t d = local_day_of(at) - 1;; ++d) {
            const int64_t from = local_epoch_at(d, hours.from);
            const int64_t to = last > 24 * 60 ? local_epoch_at(d + 1, last - 24 * 60) : local_epoch_at(d, last);
            const int64_t s = std::max(at, from);
            // One longer than the hours themselves starts with them
            if (s + len <= to || (s == from && len > to - from)) return s;
        }
    };
    std::vector<int64_t> out;
    int64_t at = round_up(now_s);
    for (const int m : minutes) {
        const int64_t len = static_cast<int64_t>(std::max(1, m)) * 60;
        for (bool moved = true; moved;) {
            moved = false;
            at = within_hours(at, len);
            for (const auto& [from, to] : busy) {
                if (from < at + len && to > at) {
                    at = round_up(to + kGapMin * 60);
                    moved = true;
                }
            }
        }
        out.push_back(at);
        at = round_up(at + len + kGapMin * 60);
    }
    return out;
}

std::vector<int64_t> Planner::plan_slots(const std::vector<SlotWish>& wishes, int64_t now_s) const {
    std::vector<std::pair<int64_t, int64_t>> busy;
    for (const auto& t : store_.list_tasks()) {
        if ((!task_is_repeating(t) && t.completed) || sched_.is_session_task(t.id)) continue;
        for (const auto& o : occurrences_starting(t, now_s, now_s + 2 * 86400, now_s)) {
            if (task_completed_for_day(t, sched_.day_bucket(o.start_epoch_s))) continue;
            busy.emplace_back(o.start_epoch_s, o.start_epoch_s + o.duration_min * 60);
        }
    }
    std::vector<int> open;
    for (const auto& w : wishes) {
        if (w.at > 0) busy.emplace_back(w.at, w.at + w.minutes * 60);
        else open.push_back(w.minutes);
    }
    const auto found = slots(open, now_s, std::move(busy), hours_);
    std::vector<int64_t> out;
    size_t next = 0;
    for (const auto& w : wishes) out.push_back(w.at > 0 ? w.at : found[next++]);
    return out;
}

int64_t Planner::next_at(int minute, int64_t now_s) {
    const int64_t day = local_day_of(now_s), today = local_epoch_at(day, minute);
    return today > now_s ? today : local_epoch_at(day + 1, minute);
}

std::string Planner::due_key(const PlanItem& item, int64_t now_s) const {
    const int64_t day = logical_day(now_s);
    const int64_t begin = local_epoch_at(day, hours_.from);
    const int64_t end = hours_.to > hours_.from ? local_epoch_at(day, hours_.to) : local_epoch_at(day + 1, hours_.to);
    if (now_s < begin) return {};
    const bool late = item.due_day <= day_key(day) && end - kDueAgainSec > begin && now_s >= end - kDueAgainSec;
    return "due::" + item.id + "::" + item.due_day + "::" + day_key(day) + (late ? "::late" : "");
}

std::vector<PlanItem> Planner::due_now(int64_t now_s) const {
    const int64_t today = logical_day(now_s);
    const std::string until = day_key(today + 1);
    std::vector<PlanItem> out;
    const auto put = [&](PlanItem p) {
        if (p.due_day.empty() || p.due_day > until) return;
        const std::string key = due_key(p, now_s);
        if (key.empty() || store_.has_reminder_fired(key)) return;
        p.note = due_label(p.due_day, today);
        out.push_back(std::move(p));
    };
    for (const auto& t : store_.list_tasks()) {
        if (task_is_repeating(t) || t.completed || sched_.is_session_task(t.id)) continue;
        put({t.id, true, t.title, first_step(t.tiny_action), t.launch_target, t.duration_minutes, t.due_day, {}, t.bucket, t.steps});
    }
    for (const auto& s : store_.list_shelf_items()) {
        if (s.bucket != LifeBucket::Work || s.completed) continue;
        put({s.id, false, s.title, first_step(s.tiny_action), s.launch_target, s.est_minutes, s.due_day, {}, LifeBucket::Work, s.steps});
    }
    std::stable_sort(out.begin(), out.end(), [](const PlanItem& a, const PlanItem& b) { return a.due_day < b.due_day; });
    return out;
}

void Planner::mark_due(const std::vector<PlanItem>& items, int64_t now_s) {
    for (const auto& i : items) {
        if (i.due_day.empty()) continue;
        if (const std::string key = due_key(i, now_s); !key.empty()) store_.mark_reminder_fired(key, now_s);
    }
}

std::string Planner::schedule(const PlanItem& item, int64_t start_s, int minutes, const PadConfig& pad) {
    TaskBlock t{};
    if (item.is_task) {
        const auto old = store_.get_task(item.id);
        if (!old || task_is_repeating(*old)) return {};
        t = *old;
    } else {
        t.id = SqliteStore::generate_id("t");
        t.title = item.title;
        t.launch_target = item.launch_target;
        t.due_day = item.due_day;
        t.bucket = LifeBucket::Work;
        t.strictness = Strictness::L2_Focused;
        for (const auto& s : store_.list_shelf_items()) if (s.id == item.id) t.steps = s.steps;
        t.pad = pad;
        t.pad.seed = PadSynth::random_seed(); // the tuning is the user's, the notes are its own
    }
    const int64_t day = local_day_of(start_s);
    t.tiny_action = item.step;
    t.start_date = day_key(day);
    t.start_time = hhmm_of(static_cast<int>((start_s - local_epoch_at(day, 0)) / 60));
    t.duration_minutes = std::max(5, minutes);
    t.end_time = SchedulerEngine::compute_end_hhmm(t.start_time, t.duration_minutes);
    t.scheduled_epoch_s = 0;
    t.completed = false;
    if (!store_.upsert_task(t)) return {};
    if (!item.is_task) mark_due({{t.id, true, {}, {}, {}, 0, t.due_day, {}}}, static_cast<int64_t>(std::time(nullptr))); // told as an item already
    if (!item.is_task) store_.delete_shelf_item(item.id);
    return t.id;
}

std::string Planner::add(const std::string& title, const std::string& step, const std::string& due_day) {
    int shelf = -1;
    for (const auto& s : store_.list_shelves()) {
        if (s.bucket != LifeBucket::Work) continue;
        if (shelf < 0 || s.id == 0) shelf = s.id;
    }
    if (shelf < 0) {
        Shelf s{};
        s.name = "To Do";
        s.bucket = LifeBucket::Work;
        shelf = store_.upsert_shelf(s);
        if (shelf < 0) return {};
    }
    ShelfItem i{};
    i.id = SqliteStore::generate_id("s");
    i.shelf = shelf;
    i.title = title;
    i.tiny_action = step;
    i.due_day = due_day;
    if (!store_.upsert_shelf_item(i)) return {};
    mark_due({{i.id, false, {}, {}, {}, 0, due_day, {}}}, static_cast<int64_t>(std::time(nullptr))); // whoever typed it knows
    return i.id;
}

bool Planner::set_step(const PlanItem& item, const std::string& step) {
    if (item.is_task) {
        auto t = store_.get_task(item.id);
        if (!t) return false;
        t->tiny_action = step;
        return store_.upsert_task(*t);
    }
    for (auto& s : store_.list_shelf_items()) {
        if (s.id != item.id) continue;
        s.tiny_action = step;
        return store_.upsert_shelf_item(s);
    }
    return false;
}

bool TimeCheck::on_time(int64_t now_s, int secs, Doing doing, const std::string& place) {
    if (doing == Doing::Rest) {
        reset();
        return false;
    }
    if (doing == Doing::Away) {
        away_sec_ = std::min(away_sec_ + std::max(0, secs), kLongAwaySec);
        if (long_away()) { // a break of its own
            used_sec_ = 0;
            places_.clear();
        }
        return false;
    }
    away_sec_ = 0;
    if (doing == Doing::Held) return false;
    used_sec_ += std::max(0, secs);
    if (!place.empty()) places_[place] += std::max(0, secs);
    const bool moved = !place.empty() && !last_place_.empty() && place != last_place_;
    if (!place.empty()) last_place_ = place;
    if (now_s < quiet_until_s_ || used_sec_ < kDueSec) return false;
    return moved || used_sec_ >= kDueSec + kPatienceSec;
}

std::string TimeCheck::mostly() const {
    const auto top = std::max_element(places_.begin(), places_.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    return top != places_.end() && top->second * 5 >= used_sec_ * 2 ? top->first : std::string();
}

} // namespace lucent
