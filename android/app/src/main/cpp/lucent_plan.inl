// Plan Today, the To Do list, the prompts that come to the user, days off and pausing Lucent: the
// phone's side of desktop/src/app_window_plan.cpp. Included at the end of lucent_jni.cpp.

namespace {

constexpr int kPromptEndRepeat = 30;
constexpr int kPromptRepeat = 60;
constexpr int kMaxLater = 2;
constexpr int kLaterSec = 30 * 60;
constexpr size_t kMaxPicks = 3;
constexpr int kBreakLateSec = 30 * 60; // a break over for longer was slept through

Planner& planner_locked() {
    ensure_sched_locked();
    if (!g_planner) {
        g_planner = std::make_unique<Planner>(g_db, *g_sched);
        const auto s = g_db.load_settings();
        g_planner->set_hours({s.task_from_min, s.task_to_min});
    }
    return *g_planner;
}

int64_t logical_today_locked(int64_t now) {
    int64_t d = 0;
    return parse_day_key(day_b(now), d) ? d : local_day_of(now);
}

std::string clock_of(int64_t epoch_s) {
    return hhmm_of(static_cast<int>((epoch_s - local_epoch_at(local_day_of(epoch_s), 0)) / 60));
}

std::string slot_text(int64_t epoch_s, int64_t now) {
    const int64_t d = local_day_of(epoch_s);
    return (d == local_day_of(now) ? "" : std::string(weekday_short(weekday_of(d))) + " ") + clock_of(epoch_s);
}

std::string when_text(const NextUp& n) {
    if (n.start_epoch_s <= 0) return n.item.note;
    return (n.missed ? "Missed at " : "At ") + clock_of(n.start_epoch_s);
}

std::string minutes_text(int m) {
    if (m < 60) return std::to_string(m) + " min";
    return std::to_string(m / 60) + " h" + (m % 60 ? " " + std::to_string(m % 60) + " min" : "");
}

std::string also_line(const std::vector<std::string>& titles) {
    if (titles.size() < 2) return {};
    std::string out = "Also: " + titles[1];
    if (titles.size() > 2) out += ", " + titles[2];
    if (titles.size() > 3) out += " and " + std::to_string(titles.size() - 3) + " more";
    return out;
}

void write_plan_item(JW& w, const PlanItem& i) {
    w.o();
    write_steps(w, i.step, i.more);
    w.ks("id", i.id).kb("task", i.is_task).ks("title", i.title).ks("step", i.step).ks("launch", i.launch_target)
        .kn("minutes", i.minutes).ks("due", i.due_day).ks("note", i.note).kn("bucket", static_cast<int>(i.bucket)).c();
}

void write_next(JW& w, const std::optional<NextUp>& n) {
    if (!n) { w.null(); return; }
    std::string when = n->item.note;
    if (n->start_epoch_s > 0) when = (n->missed ? "missed at " : "at ") + clock_of(n->start_epoch_s);
    else if (!when.empty()) when[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(when[0])));
    w.o().kb("timed", n->start_epoch_s > 0).ks("when", when).k("item");
    write_plan_item(w, n->item);
    w.c();
}

// ---- Prompts ---------------------------------------------------------------------------------

struct Card {
    std::string kind, badge, meta, title, line, line2;
    int repeat = 0;
    std::vector<std::pair<std::string, std::string>> buttons; // label, action (JSON)
    bool undo = false; // it follows a block that was completed, which can be taken back
};

std::string act(const char* name) { return JW().o().ks("act", name).c().str(); }
std::string act_min(const char* name, int minutes) { return JW().o().ks("act", name).kn("min", minutes).c().str(); }
std::string act_item(const PlanItem& i, bool timed, bool tiny) {
    return JW().o().ks("act", "start").ks("id", i.id).kb("task", i.is_task).kb("timed", timed).kb("tiny", tiny).c().str();
}

std::string card_json(const Card& c) {
    JW w;
    w.o().ks("kind", c.kind).ks("badge", c.badge).ks("meta", c.meta).ks("title", c.title).ks("line", c.line).ks("line2", c.line2)
        .kn("repeat", c.repeat).kb("undo", c.undo).k("buttons").a();
    for (const auto& [label, action] : c.buttons) w.o().ks("label", label).k("do").raw(action).c();
    w.ca().c();
    return w.str();
}

Card card_block_end() {
    const auto& s = g_sched->session();
    Card c{"end", "Time\u2019s Up", minutes_text(std::max(1, s.total_seconds / 60)), s.title, {}, {}, kPromptEndRepeat, {}};
    if (const int64_t now = now_epoch(); s.ended_epoch_s > 0 && now - s.ended_epoch_s >= 120) { // it waited for an answer
        c.meta += " \u00B7 ended " + (local_day_of(s.ended_epoch_s) == local_day_of(now) ? "at " + clock_of(s.ended_epoch_s) : missed_when(s.ended_epoch_s, now, /*inside=*/true));
    }
    if (g_sched->held()) c.line = "\u201C" + g_sched->held()->title + "\u201D goes on after this.";
    if (s.task_id.empty()) c.buttons = {{"Done", act("done")}, {"Extend 15 min", act("extend")}};
    else if (s.tiny_mode) c.buttons = {{"Keep Going 15 min", act("extend")}, {"Enough for Now", act("enough")}, {"All Finished", act("done")}};
    else c.buttons = {{"Done", act("done")}, {"Extend 15 min", act("extend")}, {"Not Finished", act("not_finished")}};
    return c;
}

Card card_paused() {
    const auto& s = g_sched->session();
    Card c{"paused", "Paused", minutes_text(std::max(1, s.remaining_seconds / 60)) + " left", s.title, {}, {}, kPromptRepeat, {}};
    if (!s.tiny_action.empty()) c.line = "Next step: " + s.tiny_action;
    if (session_guards(s)) c.line2 = "Blocking is on again.";
    c.buttons = {{"Resume", act("resume")}, {"Stop for Now", act("not_finished")}};
    return c;
}

Card card_what_next(int64_t now) {
    const auto next = planner_locked().next(now);
    const auto idea = g_sched->pick_free_time_suggestion(SchedulerEngine::random_pick());
    Card c{"next", "Block Over", {}, "Take a Break?", {}, {}, 0, {}};
    if (next) c.line = "Next: " + next->item.title + (next->start_epoch_s > 0 && !next->missed ? " at " + clock_of(next->start_epoch_s) : "");
    if (idea) c.line2 = "From the shelf: " + idea->title + (idea->progress_cursor.empty() ? "" : ", " + idea->progress_cursor);
    c.buttons.emplace_back("Break 10 min", act_min("break", 10));
    if (next) c.buttons.emplace_back("Start Next", act_item(next->item, next->start_epoch_s > 0, false));
    else c.buttons.emplace_back("Choose Next\u2026", act("plan"));
    if (idea) c.buttons.emplace_back("Create Block\u2026", JW().o().ks("act", "shelf").ks("id", idea->id).c().str());
    c.buttons.emplace_back("Free Time", act("free"));
    c.undo = g_sched->can_undo_complete();
    return c;
}

Card card_start_something(int64_t now, bool after_break) {
    const auto next = planner_locked().next(now);
    Card c{after_break ? "break" : "time", after_break ? "Break Over" : "Time Check", {}, next ? next->item.title : std::string("What\u2019s Next?"), {}, {},
           after_break ? kPromptRepeat : 0, {}};
    c.meta = after_break ? (next ? when_text(*next) : std::string()) : minutes_text(std::max(1, g_time.used_sec() / 60)) + " without a block";
    if (next && !next->item.step.empty()) c.line2 = "First 5 min: " + next->item.step;
    if (const std::string at = g_time.mostly(); !after_break && !at.empty()) c.line = "Mostly " + at + " so far";
    if (next) {
        c.buttons.emplace_back("Start", act_item(next->item, next->start_epoch_s > 0, false));
        c.buttons.emplace_back("Start 5 min", act_item(next->item, next->start_epoch_s > 0, true));
    } else {
        c.buttons.emplace_back("Choose Next\u2026", act("plan"));
    }
    if (after_break) c.buttons.emplace_back("5 More Minutes", act_min("break", 5));
    c.buttons.emplace_back("Free Time 1 h", act("free"));
    return c;
}

std::optional<Card> card_missed(int64_t now) {
    const std::string today = day_b(now);
    std::erase_if(g_missed, [&](const ReminderEvent& e) { // done or deleted since
        const auto t = e.is_habit ? std::nullopt : g_db.get_task(e.source_id);
        return !e.is_habit && (!t || task_completed_for_day(*t, today));
    });
    if (g_missed.empty()) return std::nullopt; // they stay there until a button is pressed
    std::vector<std::string> titles;
    for (const auto& e : g_missed) titles.push_back(e.title);
    const ReminderEvent& first = g_missed.front();
    Card c{"missed", "Missed", missed_when(first.fire_epoch_s, now), first.title, also_line(titles), {}, 0, {}};
    if (const std::string step = first_step(first.tiny_action); !step.empty()) c.line2 = "First 5 min: " + step;
    JW w;
    w.o().ks("act", "reminder").k("reminder");
    write_reminder(w, first);
    w.c();
    c.buttons = {{"Start", w.str()}, {"Plan Today\u2026", act("missed_plan")}, {"Not Now", act("missed_ok")}};
    return c;
}
Card card_due(const std::vector<PlanItem>& due, int64_t now) {
    std::vector<std::string> titles;
    for (const auto& i : due) titles.push_back(i.title);
    const PlanItem& first = due.front();
    const std::string today = day_key(logical_today_locked(now));
    Card c{"due", first.due_day < today ? "Overdue" : first.due_day == today ? "Due Today" : "Due Tomorrow",
           due.size() > 1 ? std::to_string(due.size()) + " things" : std::string(), first.title, also_line(titles), {}, 0, {}};
    if (!first.step.empty()) c.line2 = "First 5 min: " + first.step;
    c.buttons = {{"Start", act_item(first, false, false)}, {"Start 5 min", act_item(first, false, true)}, {"Plan Today\u2026", act("plan")}, {"Not Now", act("none")}};
    return c;
}

// Whether a card on screen still asks something: a block may have been started or ended meanwhile.
bool card_still_asks(const std::string& kind) {
    const auto& s = g_sched->session();
    if (kind == "end") return s.active && s.soft_ended;
    if (kind == "paused") return s.active && !s.running && !s.soft_ended;
    return !s.active;
}

// Time passing without a block since the last call, as things were then.
void advance_time_check_locked(int64_t now, const std::string& place, bool away, bool off, bool asking) {
    if (g_time_last > 0 && now > g_time_last) {
        const int64_t gap = std::min<int64_t>(now - g_time_last, TimeCheck::kLongAwaySec + 60);
        // A long gap is one in which nothing ran: the phone was asleep
        const auto doing = TimeCheck::doing(off, g_sched->guarded(), g_time_away || now - g_time_last > 120, asking);
        for (int64_t i = gap - 1; i >= 0; --i) {
            if (g_time.on_time(now - i, 1, doing, g_time_place)) g_time_due = true;
        }
        if (doing == TimeCheck::Doing::Rest || g_time.long_away()) g_time_due = false;
    }
    g_time_last = now;
    g_time_place = place;
    g_time_away = away;
}

// The next of those chosen to start after the block that is over. One left from another day is missed instead.
std::string start_after_locked(int64_t now) {
    const ReminderEvent ev = g_after.front();
    g_after.erase(g_after.begin());
    if (day_b(ev.fire_epoch_s) != day_b(now)) {
        add_missed(ev);
        return {};
    }
    const auto t = ev.is_habit ? std::nullopt : g_db.get_task(ev.source_id);
    if (!ev.is_habit && (!t || task_completed_for_day(*t, day_b(now)))) return {};
    const bool ok = ev.is_habit ? g_sched->start_ad_hoc(ev.title, ev.tiny_action, ev.launch_target, ev.bucket, ev.strictness, ev.duration_minutes, ev.pad,
                                                        /*tiny_5min=*/false, now, "habit", ev.trigger_reason)
                                : g_sched->start_task(ev.source_id, /*tiny_5min=*/false, now);
    if (!ok) return {};
    g_ask_next = false;
    JW w;
    w.o().ks("launch", ev.launch_target).k("pad");
    write_pad(w, ev.pad);
    w.c();
    return w.str();
}
struct Started { bool ok = false; std::string launch, plan_pick; };

Started start_item_locked(const PlanItem& item, bool timed, bool tiny, int64_t now) {
    Started r{};
    if (session_is_strict(g_sched->guarded())) return r;
    std::string id = item.id;
    if (!timed) {
        if (item.step.empty()) { // it gets its first step in the plan
            r.plan_pick = item.id;
            return r;
        }
        id = planner_locked().schedule(item, now, item.minutes, g_db.load_settings().default_pad);
        if (id.empty()) return r;
    }
    r.ok = g_sched->start_task(id, tiny, now);
    if (r.ok) r.launch = item.launch_target;
    return r;
}

std::optional<PlanItem> find_waiting(const std::string& id, int64_t now) {
    for (auto& i : planner_locked().waiting(now)) if (i.id == id) return i;
    return std::nullopt;
}

// Ends the block and asks what is next, unless it was a habit.
std::vector<ReminderEvent> finish_block_locked(bool done, int64_t now) {
    if (!g_sched->session().active) return {};
    g_ask_next = g_ask_next || g_sched->session().source_kind != "habit";
    std::vector<ReminderEvent> after;
    if (done) after = g_sched->complete_block(now);
    else g_sched->stop_active(now, /*log_partial=*/true);
    save_state_locked();
    return after;
}

void plan_done_locked(int64_t now) {
    auto s = settings_locked(now);
    s.plan_day = day_b(now);
    g_db.save_settings(s);
    // The plan showed these already: today's blocks, and unfinished ones of earlier days
    std::erase_if(g_missed, [&](const ReminderEvent& e) {
        const auto t = e.is_habit ? std::nullopt : g_db.get_task(e.source_id);
        return !e.is_habit && (!t || !task_is_repeating(*t) || day_b(e.fire_epoch_s) == s.plan_day);
    });
    auto& p = planner_locked();
    p.mark_due(p.due_now(now), now);
}

bool take_day_off_locked(int64_t now) {
    if (g_db.days_off(day_b(now)).left <= 0) return false;
    g_after.clear();
    g_sched->stop_all(now, /*log_partial=*/true);
    g_db.set_day_off(day_b(now), true);
    auto s = settings_locked(now);
    s.off_duty = true;
    s.off_duty_day = day_b(now);
    g_db.save_settings(s);
    plan_done_locked(now);
    save_state_locked();
    return true;
}

std::string next_day_off_text(const DaysOff& d) {
    return d.work_days_to_next == 1 ? "1 more working day earns one" : std::to_string(d.work_days_to_next) + " more working days earn one";
}

struct Pick { std::string id; int minutes = 25; int64_t at = 0; };

// "id<tab>minutes<tab>at" a line
std::vector<Pick> read_picks(const std::string& text) {
    std::vector<Pick> out;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line) && out.size() < kMaxPicks;) {
        std::istringstream f(line);
        Pick p{};
        std::string m, at;
        if (!std::getline(f, p.id, '\t') || !std::getline(f, m, '\t') || !std::getline(f, at)) continue;
        p.minutes = std::clamp(std::atoi(m.c_str()), 5, 480);
        p.at = std::strtoll(at.c_str(), nullptr, 10);
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<int64_t> pick_slots_locked(std::vector<Pick>& picks, int64_t now) {
    std::vector<SlotWish> wishes;
    for (auto& p : picks) {
        if (p.at > 0 && p.at < now) p.at = 0; // the time set for it has passed
        wishes.push_back({p.minutes, p.at});
    }
    return planner_locked().plan_slots(wishes, now);
}

} // namespace

extern "C" {

// What should come to the user now, asked every few seconds while the phone is in use and by alarms:
// {"drop": the card on screen no longer applies, "plan": open Plan Today over everything, "card"}.
// In: {"present", "away", "place", "asking", "showing": the kind on screen}
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nOffer(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string j = from_j(env, jjson);
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    const auto set = settings_locked(now);
    const std::string showing = jstr(j, "showing");
    const bool present = jbool(j, "present", false);
    bool drop = !showing.empty() && !card_still_asks(showing);
    const auto& s = g_sched->session();

    advance_time_check_locked(now, jstr(j, "place"), jbool(j, "away", false), set.off_duty || !set.time_checks,
                              jbool(j, "asking", false) || (!showing.empty() && !drop));
    drop = drop || (showing == "time" && g_time.long_away()); // it is about the time before the break
    const bool asking = jbool(j, "asking", false) || (!showing.empty() && !drop);

    std::optional<Card> card;
    std::string started;
    bool plan = false;
    if (s.active) g_break_until = 0;
    const std::string today = day_b(now);
    if (today != g_plan_later_day) {
        g_plan_later_day = today;
        g_plan_later = 0;
    }
    if (asking || g_closed_until > now) {
        // one thing at a time
    } else if (!s.active && !g_after.empty()) {
        started = start_after_locked(now);
        save_state_locked();
    } else if (s.active) {
        if (s.soft_ended) card = card_block_end();
        else if (!s.running && !session_on_pause(s)) card = card_paused();
    } else if (present && set.morning_plan && set.plan_day != today && !set.off_duty && now >= g_plan_after) {
        plan = true;
    } else {
        if (present && g_break_until == 0) { // told on a day off too
            card = card_missed(now);
            if (!card && g_due_checked != now / 60) {
                g_due_checked = now / 60;
                auto& p = planner_locked();
                if (const auto due = p.due_now(now); !due.empty()) {
                    p.mark_due(due, now);
                    card = card_due(due, now);
                }
            }
        }
        if (card) {
        } else if (set.off_duty) {
            g_ask_next = false;
            g_break_until = 0;
        } else if (g_break_until > 0) {
            if (now >= g_break_until) {
                if (now - g_break_until < kBreakLateSec) card = card_start_something(now, /*after_break=*/true);
                g_break_until = 0;
            }
        } else if (std::exchange(g_ask_next, false)) {
            card = card_what_next(now);
        } else if (g_time_due && present) {
            g_time_due = false;
            card = card_start_something(now, /*after_break=*/false);
        }
    }
    JW w;
    w.o().kb("drop", drop).kb("plan", plan).k("card");
    if (card) w.raw(card_json(*card));
    else w.null();
    w.k("started");
    if (!started.empty()) w.raw(started);
    else w.null();
    w.c();
    return to_j(env, w.str());
}

// A button of a card. Returns {"ok", "launch", "open": "" | "plan" | "exit" | "block", "pick", "reminders"}.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nAct(JNIEnv* env, jclass, jstring jjson) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string j = from_j(env, jjson), a = jstr(j, "act");
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    std::string open, pick, launch;
    std::vector<ReminderEvent> after;
    bool ok = true;
    auto& s = g_sched->session();
    if (a == "done") {
        if (s.active && s.soft_ended) after = finish_block_locked(true, now); // never ends one that was started since
    } else if (a == "enough") {
        if (s.active && s.soft_ended) finish_block_locked(false, now);
    } else if (a == "undo") {
        ok = undo_complete_locked(now);
    } else if (a == "extend") {
        if (s.active) g_sched->extend_minutes(15);
    } else if (a == "resume") {
        g_sched->resume();
    } else if (a == "not_finished") {
        if (s.active && (s.soft_ended || !s.running) && !session_is_locked(s)) finish_block_locked(false, now);
    } else if (a == "break") {
        g_break_until = now + jnum(j, "min", 10) * 60;
        g_time.wait_until(g_break_until);
    } else if (a == "free") {
        g_time.wait_until(now + TimeCheck::kFreeSec);
    } else if (a == "plan") {
        open = "plan";
    } else if (a == "missed_plan" || a == "missed_ok") { // all of them were seen
        g_missed.clear();
        if (a == "missed_plan") open = "plan";
    } else if (a == "start") {
        const std::string id = jstr(j, "id");
        PlanItem item{};
        bool found = false, timed = jbool(j, "timed", false);
        if (const auto t = jbool(j, "task", false) ? g_db.get_task(id) : std::nullopt) {
            item = {t->id, true, t->title, first_step(t->tiny_action), t->launch_target, t->duration_minutes, t->due_day, {}, t->bucket, t->steps};
            timed = timed || !item.step.empty(); // a block starts as it is
            found = true;
        } else if (const auto w = find_waiting(id, now)) {
            item = *w;
            found = true;
        }
        const Started r = found ? start_item_locked(item, timed, jbool(j, "tiny", false), now) : Started{};
        ok = r.ok;
        launch = r.launch;
        if (!r.plan_pick.empty()) { open = "plan"; pick = r.plan_pick; ok = true; }
        else if (found && session_is_strict(g_sched->guarded()) && !r.ok) open = "exit";
    } else if (a == "shelf") {
        open = "block"; // the block dialog, filled in from the item
        pick = jstr(j, "id");
    }
    save_state_locked();
    JW w;
    w.o().kb("ok", ok).ks("launch", launch).ks("open", open).ks("pick", pick).k("reminders").raw(hand_out_locked(after)).c();
    return to_j(env, w.str());
}

// The next moment something may have to be said without anybody touching the phone, or 0.
JNIEXPORT jlong JNICALL
Java_com_lucent_app_LucentCore_nNextWake(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    if (g_closed_until > now) return g_closed_until;
    const auto& s = g_sched->session();
    int64_t at = 0;
    const auto put = [&](int64_t t) { if (t > now && (at == 0 || t < at)) at = t; };
    if (session_on_pause(s)) put(now + s.pause_left_sec);
    if (!s.active) put(g_break_until);
    const auto set = g_db.load_settings();
    // When the task hours begin (the plan, what is due) and 3 hours before they end (what is still due)
    put(Planner::next_at(set.task_from_min, now + 1));
    put(Planner::next_at((set.task_to_min + 24 * 60 - 180) % (24 * 60), now + 1));
    return at;
}

// ---- Pausing a block -------------------------------------------------------------------------

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nPauseFor(JNIEnv* env, jclass, jint minutes, jstring jnote) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    g_sched->note_next_step(first_step(from_j(env, jnote)));
    const bool ok = g_sched->pause_for(minutes);
    save_state_locked();
    return ok ? JNI_TRUE : JNI_FALSE;
}

// ---- Plan Today and To Do --------------------------------------------------------------------

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nTodo(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    auto& p = planner_locked();
    JW w;
    w.o().k("items").a();
    for (const auto& i : p.waiting(now)) write_plan_item(w, i);
    w.ca().k("next");
    write_next(w, p.next(now));
    w.c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nPlanView(JNIEnv* env, jclass, jstring jpicks) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    auto& p = planner_locked();
    auto picks = read_picks(from_j(env, jpicks));
    const auto items = p.waiting(now);
    std::erase_if(picks, [&](const Pick& x) { return std::none_of(items.begin(), items.end(), [&](const PlanItem& i) { return i.id == x.id; }); });
    const auto slots = pick_slots_locked(picks, now);
    const int64_t today = logical_today_locked(now);
    const DaysOff off = g_db.days_off(day_b(now));
    JW w;
    w.o().ks("date", short_date(today, today)).kn("days_left", off.left).ks("days_next", next_day_off_text(off))
        .kn("later_left", kMaxLater - g_plan_later).k("items").a();
    for (const auto& i : items) write_plan_item(w, i);
    w.ca().k("picks").a();
    for (size_t i = 0; i < picks.size(); ++i) {
        w.o().ks("id", picks[i].id).kn("minutes", picks[i].minutes).kn("at", picks[i].at)
            .ks("time", i < slots.size() ? slot_text(slots[i], now) : std::string()).kn("slot", i < slots.size() ? slots[i] : 0).c();
    }
    w.ca().k("today").a();
    for (const auto& b : p.today(now)) {
        w.o().ks("time", clock_of(b.start_epoch_s)).ks("title", b.item.title).kn("minutes", b.item.minutes).kb("missed", b.missed).c();
    }
    w.ca().c();
    return to_j(env, w.str());
}

JNIEXPORT jlong JNICALL
Java_com_lucent_app_LucentCore_nNextAt(JNIEnv*, jclass, jint minute) {
    return Planner::next_at(minute, now_epoch());
}

// {"title", "due", "label"} of what is typed: "Finish lab report by Friday"
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nQuickEntry(JNIEnv* env, jclass, jstring jtext) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t today = logical_today_locked(now_epoch());
    const QuickEntry e = parse_quick_entry(from_j(env, jtext), today);
    JW w;
    w.o().ks("title", e.title).ks("due", e.due_day).ks("label", due_label(e.due_day, today)).c();
    return to_j(env, w.str());
}

JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nTodoAdd(JNIEnv* env, jclass, jstring jtext, jstring jstep) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const QuickEntry e = parse_quick_entry(from_j(env, jtext), logical_today_locked(now_epoch()));
    return to_j(env, planner_locked().add(e.title, first_step(from_j(env, jstep)), e.due_day));
}

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nSetStep(JNIEnv* env, jclass, jstring jid, jstring jstep) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const std::string step = first_step(from_j(env, jstep));
    const auto i = find_waiting(from_j(env, jid), now_epoch());
    return i && !step.empty() && planner_locked().set_step(*i, step) ? JNI_TRUE : JNI_FALSE;
}

// Save Plan, or Start First Block. Returns {"ok", "launch", "message"}.
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nPlanCommit(JNIEnv* env, jclass, jstring jpicks, jboolean start) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    auto& p = planner_locked();
    auto picks = read_picks(from_j(env, jpicks));
    const auto items = p.waiting(now);
    std::erase_if(picks, [&](const Pick& x) { return std::none_of(items.begin(), items.end(), [&](const PlanItem& i) { return i.id == x.id; }); });
    std::string launch, message;
    bool ok = true;
    if (start == JNI_TRUE && session_is_strict(g_sched->guarded())) {
        ok = false;
        message = "End the running block first.";
    } else if (picks.empty()) {
        const auto today = p.today(now);
        if (start == JNI_TRUE && !today.empty()) {
            const Started r = start_item_locked(today.front().item, /*timed=*/true, false, now);
            ok = r.ok;
            launch = r.launch;
        }
    } else {
        const auto slots = pick_slots_locked(picks, now);
        const auto pad = g_db.load_settings().default_pad;
        std::string first;
        int64_t from = 0;
        for (size_t i = 0; i < picks.size(); ++i) {
            const auto item = std::find_if(items.begin(), items.end(), [&](const PlanItem& x) { return x.id == picks[i].id; });
            const int64_t at = start == JNI_TRUE && i == 0 ? now : slots[i];
            const std::string id = p.schedule(*item, at, picks[i].minutes, pad);
            if (id.empty()) { ok = false; continue; }
            if (first.empty()) { first = id; launch = item->launch_target; }
            if (from == 0 || at < from) from = at;
        }
        if (start == JNI_TRUE && !first.empty()) ok = g_sched->start_task(first, false, now) && ok;
        else {
            launch.clear();
            message = std::to_string(picks.size()) + (picks.size() == 1 ? " block planned at " : " blocks planned from ") + slot_text(from, now);
        }
        if (!ok) message = "Could not save everything. Try again.";
    }
    if (ok) plan_done_locked(now);
    save_state_locked();
    JW w;
    w.o().kb("ok", ok).ks("launch", launch).ks("message", message).c();
    return to_j(env, w.str());
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nPlanLater(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ++g_plan_later;
    g_plan_after = now_epoch() + kLaterSec;
    save_state_locked();
}

// ---- Days off, and pausing Lucent ------------------------------------------------------------

JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nDayOff(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    return take_day_off_locked(now_epoch()) ? JNI_TRUE : JNI_FALSE;
}

// Off-Duty or a day off ends early; the day off is given back.
JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nResumeFocus(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    auto s = settings_locked(now);
    if (s.off_duty && g_db.days_off(day_b(now)).today) g_db.set_day_off(day_b(now), false);
    s.off_duty = false;
    g_db.save_settings(s);
}

// {"off_today", "left", "next", "park_costs"}
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nDaysOff(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    const DaysOff d = g_db.days_off(day_b(now));
    const auto set = settings_locked(now);
    const auto& s = g_sched->guarded(); // a habit never counts
    const bool working = d.work_sec_today > 0 || (s.active && s.bucket == LifeBucket::Work && s.source_kind != "habit" && s.elapsed_seconds >= 180);
    JW w;
    w.o().kb("off_today", set.off_duty && d.today).kn("left", d.left).ks("next", next_day_off_text(d))
        .kb("park_costs", !working && !set.off_duty)
        .ks("park_allows", categories::off_duty_names(g_db.list_category_rules()))
        .kn("hours_left", hour_quits_left(set, day_b(now))).kn("hours_max", kHourQuitsPerDay)
        .ks("hour_at", clock_of(now + 3600))
        .ks("tomorrow_at", clock_of(local_epoch_at(logical_today_locked(now) + 1, set.daily_reset_hour * 60))).c();
    return to_j(env, w.str());
}

// Pause Lucent for an hour (twice a day) or until tomorrow (a day off): the phone's Quit.
JNIEXPORT jboolean JNICALL
Java_com_lucent_app_LucentCore_nClose(JNIEnv*, jclass, jboolean until_tomorrow) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    wall_tick_locked(now);
    if (session_is_strict(g_sched->guarded())) return JNI_FALSE;
    const std::string today = day_b(now);
    auto set = settings_locked(now);
    if (until_tomorrow == JNI_TRUE) {
        if (!(set.off_duty && g_db.days_off(today).today) && !take_day_off_locked(now)) return JNI_FALSE;
        g_closed_until = local_epoch_at(logical_today_locked(now) + 1, set.daily_reset_hour * 60);
    } else {
        if (hour_quits_left(set, today) <= 0) return JNI_FALSE;
        count_hour_quit(set, today);
        g_db.save_settings(set);
        g_after.clear();
        g_sched->stop_all(now, /*log_partial=*/true);
        g_closed_until = now + 3600;
    }
    g_ask_next = false;
    g_break_until = 0;
    flush_locked(now, true);
    save_state_locked();
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_lucent_app_LucentCore_nReopen(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_closed_until = 0;
    save_state_locked();
}

// Blocked apps and sites of the range, newest first: [{"time", "target", "title", "reason"}]
JNIEXPORT jstring JNICALL
Java_com_lucent_app_LucentCore_nBlocked(JNIEnv* env, jclass, jint range_days) {
    std::lock_guard<std::mutex> lock(g_mu);
    ensure_sched_locked();
    const int64_t now = now_epoch();
    JW w;
    w.a();
    for (const auto& b : g_db.list_block_records(range_buckets(now, range_days, g_db.load_settings().daily_reset_hour), 30)) {
        w.o().ks("time", slot_text(b.epoch_s, now)).ks("target", b.target).ks("title", b.title).ks("reason", b.reason).ks("context", b.context).c();
    }
    w.ca();
    return to_j(env, w.str());
}

} // extern "C"
