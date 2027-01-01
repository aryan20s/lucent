#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
// ============================================================================
// PAGES
// ============================================================================

namespace {

// Activity names as shown: away-from-keyboard time is stored under the key "AFK" but always reads "Away".
std::wstring shown_activity_name(const std::string& s) {
    return s == "AFK" ? std::wstring(L"Away") : PlatformWin::to_wide(s);
}

} // namespace

// The page's name, an optional note on its baseline, and its actions at the right. Returns where content starts.
float AppWindow::draw_page_title(D2D1_RECT_F view, float y, std::wstring_view title, std::wstring_view sub, std::vector<RowButton> actions) {
    const float base = y + 26.0f;
    draw_cap(title, view.left, base - kCap28, view.right, fmt_page_.Get(), kTextPrimary);
    const float used = std::ceil(measure_text_w(title, fmt_page_.Get())) + 14.0f;
    draw_cap(sub, view.left + used, base - kCap15, view.right, fmt_nav_.Get(), kTextSecondary);
    float w = -kGapTight;
    for (const auto& a : actions) w += button_w(a.label) + kGapTight;
    const bool beside = view.left + used + w <= view.right; // else the actions get a line of their own
    if (!beside) y += kPageHeaderH + kGapPart;
    if (beside) button_row(view.right - std::max(0.0f, w), y, view.right, {}, std::move(actions));
    else y += button_row(view.left, y, view.right, std::move(actions), {}) - kPageHeaderH;
    return y + kPageHeaderH + kGapPart;
}

// What a card is about: a line above its big title and one below. 59 high.
float AppWindow::draw_headline(float l, float y, float r, std::wstring_view above, std::wstring_view title, std::wstring_view below) {
    y = draw_cap(above, l, y, r, fmt_small_.Get(), kTextSecondary) + kGapItem;
    y = draw_cap(title, l, y, r, fmt_h1_.Get(), kTextPrimary) + kGapItem;
    return draw_cap(below, l, y, r, fmt_small_.Get(), kTextSecondary);
}

void AppWindow::refresh_today() {
    refresh_todo();
    const bool active = sched_.session().active;
    const int64_t now_s = now_epoch(), now_min = now_s / 60;
    if (today_cache_gen_ != data_gen_ || today_cache_min_ != now_min || today_cache_sess_active_ != active) {
        today_cache_gen_ = data_gen_;
        today_cache_min_ = now_min;
        today_cache_sess_active_ = active;
        today_cache_bucket_ = sched_.day_bucket(now_s);
        const int64_t today = logical_today(now_s);
        today_date_w_ = to_wide(short_date(today, today));
        today_rows_.clear();
        for (size_t ti = 0; ti < tasks_.size(); ++ti) {
            if (const auto occ = sched_.occurrence_for_day(tasks_[ti], now_s)) today_rows_.push_back({ti, occ->start_epoch_s});
            else if (tasks_[ti].active) today_rows_.push_back({ti, sched_.session().started_epoch_s});
        }
        std::stable_sort(today_rows_.begin(), today_rows_.end(), [](const TodayRow& a, const TodayRow& b) { return a.start_epoch_s < b.start_epoch_s; });
    }
    if (today_sugg_gen_ != data_gen_ || today_sugg_off_duty_ != settings_.off_duty || today_sugg_idx_ != suggestion_idx_) {
        today_sugg_gen_ = data_gen_;
        today_sugg_off_duty_ = settings_.off_duty;
        today_sugg_idx_ = suggestion_idx_;
        today_sugg_ = sched_.pick_free_time_suggestion(suggestion_idx_);
    }
}

float AppWindow::draw_page_today(D2D1_RECT_F view, float y) {
    refresh_today();
    y = draw_page_title(view, y, L"Today", today_date_w_, {});
    const float w = view.right - view.left, half = std::floor((w - kGapCard) * 0.5f);
    const bool two_col = w >= 1080.0f; // a card fits the running block's buttons on one line
    const float mid_l = two_col ? view.left + half : view.right, mid_r = view.right - half;
    const auto beside = [&](float top) { return D2D1::RectF(two_col ? mid_r : view.left, top, view.right, top); };

    // Two by two in a wide window: what is on now over the day's lists. In a narrow one, one under the other.
    const bool checks = shows_checklist();
    const bool idea = today_sugg_ && !sched_.session().active; // nothing else is offered during a block
    const bool paired = two_col && (checks || idea);
    const D2D1_RECT_F first = D2D1::RectF(view.left, y, paired ? mid_l : view.right, y);
    const float now_h = now_card_h(first.right - first.left);
    if (checks) {
        const D2D1_RECT_F side = beside(two_col ? y : y + now_h + kGapCard);
        const float list_h = checklist_card_h(side.right - side.left), row_h = std::max(now_h, list_h);
        draw_now_card(D2D1::RectF(first.left, y, first.right, y + (two_col ? row_h : now_h)));
        draw_checklist_card(D2D1::RectF(side.left, side.top, side.right, side.top + (two_col ? row_h : list_h)));
        y = two_col ? y + row_h : side.top + list_h;
    } else {
        draw_now_card(D2D1::RectF(first.left, y, first.right, y + now_h));
        if (idea && two_col) draw_suggestion_card(D2D1::RectF(mid_r, y, view.right, y + now_h));
        y += now_h;
    }
    y += kGapCard;

    const D2D1_RECT_F todo = beside(y);
    float blocks_h = blocks_card_h(mid_l - view.left), todo_h = todo_card_h(todo.right - todo.left);
    if (two_col) blocks_h = todo_h = std::max(blocks_h, todo_h); // side by side they end together
    draw_blocks_card(D2D1::RectF(view.left, y, mid_l, y + blocks_h));
    if (!two_col) y += blocks_h + kGapCard;
    draw_todo_card(D2D1::RectF(todo.left, y, todo.right, y + todo_h));
    float end = y + todo_h;
    if (idea && !two_col) {
        end += kGapCard;
        const float h = suggestion_h(w);
        draw_suggestion_card(D2D1::RectF(view.left, end, view.right, end + h));
        end += h;
    }
    return end;
}

namespace {

constexpr float kHeadlineH = kCap13 + kGapItem + kCap24 + kGapItem + kCap13;
constexpr float kTimerH = kGapCard + kCap54 + kGapItem + 6.0f;

} // namespace

// The running block's buttons, or what can be started: at the left what backs out, at the right the main action.
void AppWindow::now_buttons(std::vector<RowButton>& left, std::vector<RowButton>& right) {
    const auto& sess = sched_.session();
    if (settings_.off_duty && !sess.active) { // a block started on a day off shows like any other
        left.push_back({L"Resume Focus", "td_unoff", kBtn, [this]() { resume_focus(); }});
        return;
    }
    if (!sess.active) {
        if (!todo_next_) {
            left.push_back({L"Plan Today…", "t_plan", kBtnPrimary, [this]() { open_plan(false); }});
            return;
        }
        left.push_back({L"Plan Today…", "t_plan", kBtn, [this]() { open_plan(false); }});
        right.push_back({L"Start", "t_next", kBtnPrimary, [this, n = *todo_next_]() { start_next(n, false); }});
        return;
    }
    // Ticking everything only makes finishing stand out: it is there all along
    const bool finished = shows_checklist() && std::all_of(sess.checklist.begin(), sess.checklist.end(), [](const ChecklistItem& i) { return i.done; });
    const bool opens = !sess.launch_target.empty();
    if (session_is_locked(sess)) { // neither paused nor shortened; its one way out
        left.push_back({L"Emergency Exit…", "t_exit", kBtn, [this]() { open_modal(ModalKind::EmergencyExit); }});
    } else {
        if (session_can_cancel(sess)) left.push_back({L"Cancel", "t_cancel", kBtn, [this]() { cancel_block(); }});
        right.push_back({L"Adjust…", "t_stuck", kBtn, [this]() { open_modal(ModalKind::BarrierTriage); }});
        const PauseState pause = pause_state(sess);
        right.push_back({sess.running ? to_wide(pause_label(pause)) : std::wstring(L"Resume"), "t_pr", kBtn, [this]() { toggle_pause(); }, !sess.running || pause.can});
        right.push_back({L"Complete Block", "t_done", !opens || finished ? kBtnPrimary : kBtn, [this]() { finish_block(true); }});
    }
    if (opens) {
        right.push_back({L"Open Target", "t_launch", finished ? kBtn : kBtnPrimary, [this]() {
            if (!PlatformWin::launch_target(sched_.session().launch_target)) show_toast(L"Could not open target. Check the path or address.");
        }});
    }
}

float AppWindow::now_card_h(float w) {
    std::vector<RowButton> left, right;
    now_buttons(left, right);
    const float pad = card_pad(w);
    return pad * 2.0f + kHeadlineH + (sched_.session().active ? kTimerH : 0.0f) + kGapCard + button_row(0.0f, 0.0f, w - pad * 2.0f, std::move(left), std::move(right), /*draw=*/false);
}

// The running block with its timer, or what is next. Its buttons keep to the bottom when the card is made taller.
void AppWindow::draw_now_card(D2D1_RECT_F c) {
    const auto& sess = sched_.session();
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    draw_card(c);
    std::vector<RowButton> left, right;
    now_buttons(left, right);
    const float by = c.bottom - pad - button_row(l, 0.0f, r, left, right, /*draw=*/false);
    button_row(l, by, r, std::move(left), std::move(right));

    if (settings_.off_duty && !sess.active) {
        if (on_day_off()) draw_headline(l, c.top + pad, r, L"Today", L"Day Off", L"Only scheduled blocks, habits and due dates remind today.");
        else draw_headline(l, c.top + pad, r, L"Until morning", L"Off-Duty Mode", L"Only blocks and habits already scheduled remind until morning.");
        return;
    }
    if (!sess.active) {
        if (!todo_next_) {
            draw_headline(l, c.top + pad, r, L"Up next", L"Ready to Focus", L"Nothing is waiting. Plan something small.");
            return;
        }
        const NextUp& n = *todo_next_;
        std::string when = n.item.note;
        if (n.start_epoch_s > 0) {
            when = (n.missed ? "missed at " : "at ") + clock_of(n.start_epoch_s);
        } else if (!when.empty()) {
            when[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(when[0])));
        }
        const std::string step = first_step(n.item.step);
        draw_headline(l, c.top + pad, r, to_wide(when.empty() ? "Up next" : "Up next, " + when), to_wide(n.item.title),
                      to_wide(dur_text(n.item.minutes) + (step.empty() ? "" : " · " + step)));
        return;
    }
    const bool all_ticked = shows_checklist() && std::all_of(sess.checklist.begin(), sess.checklist.end(), [](const ChecklistItem& i) { return i.done; });
    std::wstring above = strict_word(sess.strictness) + std::wstring(L" · ") + to_wide(bucket_label(sess.bucket));
    if (sess.tiny_mode) above += L" · 5 min";
    if (sess.soft_ended) above += L" · Time’s up";
    else if (!sess.running) above += L" · Paused";
    if (const ActiveSession* held = sched_.held()) above += L" · “" + to_wide(held->title) + L"” goes on after this";
    draw_headline(l, c.top + pad, r, above, to_wide(sess.title),
                  to_wide(sess.tiny_action.empty() ? (sess.launch_target.empty() ? "Focus session in progress" : sess.launch_target)
                          : all_ticked ? std::string("All steps are done") : "Next step: " + sess.tiny_action));
    const D2D1_RECT_F prog = D2D1::RectF(l, by - kGapCard - 6.0f, r, by - kGapCard);
    const float base = prog.top - kGapItem;
    const std::wstring left_s = format_mmss(sess.remaining_seconds);
    draw_cap(left_s, l - 2.0f, base - kCap54, r, fmt_timer_.Get(), kTextPrimary);
    draw_cap(to_wide("left of " + dur_text(std::max(1, sess.total_seconds / 60))), l + std::ceil(measure_text_w(left_s, fmt_timer_.Get())) + 8.0f, base - kCap13, r,
             fmt_small_.Get(), kTextSecondary);
    draw_bar(prog, prog_anim_, kAccent);
}

float AppWindow::suggestion_h(float w) { return card_pad(w) * 2.0f + kHeadlineH + kGapCard + kButtonH; }

void AppWindow::draw_suggestion_card(D2D1_RECT_F c) {
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad, by = c.bottom - pad - kButtonH;
    draw_card(c);
    const wchar_t* above = settings_.off_duty ? L"Optional Activity" : L"Free-Time Suggestion";
    if (suggestion_hidden_) {
        draw_headline(l, c.top + pad, r, above, L"Hidden", L"Shelves can suggest something for free time.");
        button_row(l, by, r, {{L"Show Suggestion", "sg_sh", kBtn, [this]() { suggestion_hidden_ = false; }}}, {});
        return;
    }
    const ShelfItem& item = *today_sugg_;
    draw_headline(l, c.top + pad, r, above, to_wide(item.title), to_wide(shelf_item_details(item, /*with_progress=*/true)));
    button_row(l, by, r, {{L"Hide", "sg_no", kBtn, [this]() { suggestion_hidden_ = true; }}},
               {{L"Another", "sg_nx", kBtn, [this]() { ++suggestion_idx_; }},
                {L"Create Block…", "sg_new", kBtn, [this, item]() { open_block_from(item); }}});
}

// "Ep 12 · 24 min · Watch first 5 min"
std::string AppWindow::shelf_item_details(const ShelfItem& i, bool with_progress) {
    std::string out = with_progress && !i.progress_cursor.empty() ? i.progress_cursor + " · " : "";
    out += dur_text(i.est_minutes);
    if (const std::string step = first_step(i.tiny_action); !step.empty()) out += " · " + step;
    return out;
}

// Where the list of a card and the control under it end. A card a little taller than it needs keeps that control at its
// bottom; in one that is much taller, it stays by its list.
float AppWindow::list_end(D2D1_RECT_F c, float needs) { return c.bottom - c.top - needs <= kRowH * 2.0f ? c.bottom : c.top + needs; }

namespace {
constexpr float kBlockTimeW = 56.0f;
} // namespace

// A running block's steps are in the checklist above
std::vector<std::string> AppWindow::block_steps(const TaskBlock& t) { return t.active ? std::vector<std::string>{} : checklist::steps_of(t.tiny_action, t.steps); }

float AppWindow::blocks_card_h(float w) {
    const float pad = card_pad(w), in = w - pad * 2.0f;
    float list_h = 0.0f;
    for (const auto& [ti, at] : today_rows_) {
        list_h += kRowH;
        if (tasks_[ti].id == steps_open_) if (const auto s = block_steps(tasks_[ti]); s.size() > 1) list_h += step_lines_height(s, in - kBlockTimeW) + kGapTight;
    }
    return pad * 2.0f + kCap18 + kGapPart + (today_rows_.empty() ? kEmptyTextH : list_h - (kRowH - kRowBtnH)) + kGapCard + kButtonH;
}

void AppWindow::draw_blocks_card(D2D1_RECT_F c) {
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    constexpr float kTimeW = kBlockTimeW;
    const bool narrow = r - l < 480.0f, none = today_rows_.empty();
    draw_card(c);
    float y = draw_cap(L"Today’s Blocks", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart;
    const float add_b = list_end(c, blocks_card_h(c.right - c.left)) - pad, add_w = std::ceil(measure_text_w(L"New Block…", fmt_label_.Get())) + 34.0f + 14.0f;
    draw_button(D2D1::RectF(l, add_b - kButtonH, l + add_w, add_b), L"New Block…", none ? "td_emp_add" : "td_addb", kBtnAdd, [this]() { open_modal(ModalKind::NewBlock); });
    if (none) {
        draw_empty(l, y, r, L"No blocks scheduled for today", L"Create a time block to receive an on-time reminder.");
        return;
    }
    y -= (kRowH - kRowBtnH) * 0.5f;
    bool line = false; // none above the first row, nor beside the active one or open steps
    for (const auto& row : today_rows_) {
        const size_t ti = row.task;
        const TaskBlock& t = tasks_[ti];
        const bool done = task_completed_for_day(t, today_cache_bucket_);
        const float mid = y + kRowH * 0.5f;
        if (t.active) fill_rrect(D2D1::RectF(l - kRowOverhang, y, r + kRowOverhang, y + kRowH), kCtlRadius, kRowOn);
        else if (line) draw_line(l, r, y);
        line = !t.active;

        float x = r; // controls, right to left
        const auto place = [&](float w, const std::wstring& label, const std::string& id, int style, std::function<void()> fn) {
            draw_button_dyn(D2D1::RectF(x - w, mid - kRowBtnH * 0.5f, x, mid + kRowBtnH * 0.5f), label, id, style, std::move(fn));
            x -= w + 4.0f;
        };
        const auto edit = [this, ti]() { if (ti < tasks_.size()) open_edit_task(tasks_[ti]); };
        const auto start = [this, ti](bool tiny) {
            if (ti >= tasks_.size()) return;
            const std::string tid = tasks_[ti].id, target = tasks_[ti].launch_target;
            start_task_session(tid, tiny, target);
        };
        const auto steps = block_steps(t);
        if (!done && !t.active) {
            place(64.0f, L"Start", "tg_" + t.id, kBtn, [start]() { start(false); });
            place(52.0f, L"5 min", "t5_" + t.id, kBtnQuiet, [start]() { start(true); });
        }
        if (t.active) { // its state stands where Start would
            draw_mid(L"Active", x - 64.0f, mid, x, fmt_fine_bold_mid_.Get(), kDue);
            x -= 68.0f;
        } else if (done) {
            draw_undo(x, mid, "td_" + t.id, [this, ti]() { if (ti < tasks_.size()) mark_not_done(TaskBlock(tasks_[ti]), today_cache_bucket_); });
            draw_mid(L"Done", x - 60.0f, mid, x - 24.0f, fmt_fine_.Get(), kTextSecondary);
            x -= 68.0f;
        }
        place(52.0f, L"Edit…", "te_" + t.id, kBtnQuiet, edit);
        if (steps.size() > 1) {
            const float w = steps_button_w(narrow);
            draw_steps_button(D2D1::RectF(x - w, mid - kRowBtnH * 0.5f, x, mid + kRowBtnH * 0.5f), t.id, steps.size(), narrow);
            x -= w + 4.0f;
        }
        draw_mid(to_wide(clock_of(row.start_epoch_s)), l, mid, l + kTimeW, fmt_body_.Get(), done ? kTextMuted : kTextSecondary);
        draw_mid(to_wide(t.title), l + kTimeW, mid, x - kGapTight, t.active ? fmt_body_bold_.Get() : fmt_body_.Get(), done ? kTextMuted : kTextPrimary);
        y += kRowH;
        if (steps.size() > 1 && t.id == steps_open_) {
            draw_step_lines(l + kTimeW, y, r, steps);
            y += step_lines_height(steps, r - l - kTimeW) + kGapTight;
            line = false;
        }
    }
}

// One segment per list on one track, at equal widths over `l`..`r` when `fill` and their names fit; else as wide as
// each name needs, over more lines when it takes them.
std::vector<D2D1_RECT_F> AppWindow::shelf_choice_rects(float l, float y, float r, bool fill) {
    std::vector<float> widths;
    float total = 0.0f, widest = 0.0f;
    for (const Shelf& s : shelf_lists_) {
        widths.push_back(std::clamp(button_w(to_wide(s.name)), 56.0f, std::min(240.0f, r - l)));
        total += widths.back();
        widest = std::max(widest, widths.back());
    }
    const float n = static_cast<float>(std::max<size_t>(1, widths.size())), share = (r - l) / n;
    std::vector<D2D1_RECT_F> out;
    float x = l;
    for (const float natural : widths) {
        const float w = !fill || total > r - l ? natural : widest <= share ? share : natural + (r - l - total) / n;
        if (x > l && x + w > r + 0.5f) { x = l; y += kButtonH + kGapTight; }
        out.push_back(D2D1::RectF(x, y, x + w, y + kButtonH));
        x += w;
    }
    return out;
}

float AppWindow::draw_shelf_choices(float l, float y, float r, bool fill, int selected, const char* id_prefix, std::function<void(int)> on_select) {
    const auto rects = shelf_choice_rects(l, y, r, fill);
    for (size_t i = 0; i < rects.size(); ++i) { // the track, a line at a time
        if (i > 0 && rects[i].top == rects[i - 1].top) continue;
        size_t last = i;
        while (last + 1 < rects.size() && rects[last + 1].top == rects[i].top) ++last;
        fill_rrect(D2D1::RectF(rects[i].left, rects[i].top, rects[last].right, rects[i].bottom), kCtlRadius, kSegTrack);
    }
    for (size_t i = 0; i < rects.size(); ++i) {
        const Shelf& s = shelf_lists_[i];
        draw_button_dyn(rects[i], to_wide(s.name), id_prefix + std::to_string(s.id), s.id == selected ? kBtnOn : kBtnSeg, [on_select, id = s.id]() { on_select(id); });
    }
    return rects.empty() ? y : rects.back().bottom;
}

float AppWindow::draw_page_shelves(D2D1_RECT_F view, float y) {
    const Shelf* list = shelf_list(shelf_id_);
    std::vector<RowButton> actions;
    if (list) actions.push_back({L"Edit Shelf…", "sh_el", kBtn, [this, s = *list]() { open_edit_shelf_list(s); }});
    actions.push_back({L"Add Shelf…", "sh_nl", list ? kBtn : kBtnPrimary, [this]() { open_modal(ModalKind::EditShelf); }});
    if (list) actions.push_back({L"Add Item…", "sh_new", kBtnPrimary, [this]() { open_modal(ModalKind::NewShelfItem); }});
    y = draw_page_title(view, y, L"Shelves", {}, std::move(actions));

    const float pad = card_pad(view.right - view.left), l = view.left + pad, r = view.right - pad;
    if (!list) {
        const D2D1_RECT_F none = D2D1::RectF(view.left, y, view.right, y + pad * 2.0f + kEmptyTextH);
        draw_card(none);
        draw_empty(l, y + pad, r, L"No shelves", L"Shelves hold things to do, watch, or play in free time.");
        return none.bottom;
    }
    y = draw_shelf_choices(view.left, y, view.right, /*fill=*/false, shelf_id_, "sht_", [this](int id) { shelf_id_ = id; }) + kGapCard;

    std::vector<const ShelfItem*> items;
    for (const auto& it : shelves_) if (it.shelf == list->id) items.push_back(&it);
    constexpr float kTrim = (kRowTwoH - kRowTwoBtnH) * 0.5f;
    const float body_h = items.empty() ? kEmptyTextH : static_cast<float>(items.size()) * kRowTwoH - kTrim * 2.0f;
    const D2D1_RECT_F c = D2D1::RectF(view.left, y, view.right, y + pad * 2.0f + kCap18 + kGapPart + body_h);
    draw_card(c);
    const float base = draw_cap(to_wide(list->name), l, y + pad, r - 80.0f, fmt_h2_.Get(), kTextPrimary);
    if (!items.empty()) draw_cap(std::to_wstring(items.size()) + (items.size() == 1 ? L" item" : L" items"), l, base - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    y = base + kGapPart;
    if (items.empty()) {
        draw_empty(l, y, r, L"Nothing here yet", L"Save items here for free-time suggestions.");
        return c.bottom;
    }
    y -= kTrim;
    const bool any_progress = std::any_of(items.begin(), items.end(), [](const ShelfItem* i) { return i->shelf == kWatchShelf || !i->progress_cursor.empty(); });
    const int64_t today = logical_today(now_epoch());
    for (size_t i = 0; i < items.size(); ++i) {
        const ShelfItem& it = *items[i];
        const float mid = y + kRowTwoH * 0.5f;
        if (i > 0) draw_line(l, r, y);
        draw_remove(r, mid, "sd_" + it.id, [this, copy = it]() {
            delete_with_undo(L"Item removed from shelf",
                [this, id = copy.id]() { db_.delete_shelf_item(id); reload_cache(); },
                [this, copy]() { db_.upsert_shelf_item(copy); reload_cache(); });
        });
        float x = r - 26.0f; // controls, right to left
        const auto place = [&](float w) {
            const D2D1_RECT_F b = D2D1::RectF(x - w, mid - kRowTwoBtnH * 0.5f, x, mid + kRowTwoBtnH * 0.5f);
            x -= w + 4.0f;
            return b;
        };
        draw_button_dyn(place(56.0f), L"Edit…", "se_" + it.id, kBtnQuiet, [this, copy = it]() { open_edit_shelf(copy); });
        draw_button_dyn(place(64.0f), L"Open", "sl_" + it.id, kBtn, [this, target = it.launch_target]() {
            if (target.empty()) show_toast(L"No link or file configured for this item.");
            else if (!PlatformWin::launch_target(target)) show_toast(L"Could not open target. Check the path or address.");
        });
        draw_button_dyn(place(54.0f), L"5 min", "s5_" + it.id, kBtnQuiet, [this, it]() {
            if (it.bucket == LifeBucket::Work) { // something to do: becomes a block, so finishing it takes it off the list
                start_item({it.id, false, it.title, first_step(it.tiny_action), it.launch_target, it.est_minutes, it.due_day, {}, LifeBucket::Work, it.steps}, /*tiny=*/true);
                switch_page(NavPage::Today);
                return;
            }
            start_session([this, it]() {
                return sched_.start_ad_hoc(it.title, it.tiny_action, it.launch_target, it.bucket,
                                           Strictness::L1_Gentle, 5, settings_.default_pad, true, now_epoch(), "shelf", {}, it.steps);
            }, it.launch_target, /*show_today=*/true);
        });
        if (any_progress) {
            const D2D1_RECT_F inc = place(42.0f);
            if (it.shelf == kWatchShelf || !it.progress_cursor.empty()) {
                draw_button_dyn(inc, L"+1", "sp_" + it.id, kBtnQuiet, [this, sid = it.id, title = it.title]() {
                    const std::string nxt = db_.advance_shelf_progress(sid);
                    const int64_t now_s = now_epoch();
                    db_.add_milestone_event(MilestoneEvent{0, sched_.day_bucket(now_s), now_s, "shelf_progress", title, nxt});
                    reload_cache(); // the row shows the new progress
                });
            }
            const std::wstring at = to_wide(it.progress_cursor);
            const float w = std::clamp(std::ceil(measure_text_w(at, fmt_body_.Get())) + 2.0f, 40.0f, 120.0f);
            draw_mid(at, x - w, mid, x - 2.0f, fmt_body_right_.Get(), kTextSecondary);
            x -= w + 4.0f;
        }
        draw_two_lines(l, mid, x - kGapTight, to_wide(it.title), to_wide(due_label(it.due_day, today)), kDue, to_wide(shelf_item_details(it, /*with_progress=*/false)));
        y += kRowTwoH;
    }
    return c.bottom;
}

float AppWindow::draw_page_stats(D2D1_RECT_F view, float y) {
    std::vector<RowButton> actions;
    if (stats_mode_ == 0) actions.push_back({L"Goals…", "st_gls", kBtn, [this]() { open_modal(ModalKind::ProgressGoals); }});
    if (stats_mode_ == 3) actions.push_back({L"Calibrate…", "st_cal", kBtn, [this]() { open_modal(ModalKind::CalibrateMouse); }});
    if (stats_mode_ == 2) actions.push_back({L"Add Rule…", "st_cadd", kBtnPrimary, [this]() { open_modal(ModalKind::EditCategoryRule); }});
    else actions.push_back({L"Copy Digest", "st_cpy", kBtn, [this]() {
        if (PlatformWin::copy_to_clipboard(hwnd_, build_real_coach_digest())) show_toast(L"Coach digest copied to clipboard");
    }});
    y = draw_page_title(view, y, L"Statistics", {}, std::move(actions));

    static constexpr std::wstring_view kModes[] = {L"Progress", L"Activity", L"Categories", L"Input"}, kRanges[] = {L"Today", L"7 Days", L"30 Days", L"All"};
    const float mw = segmented_w(kModes), rw = segmented_w(kRanges);
    draw_segmented(D2D1::RectF(view.left, y, view.left + mw, y + kButtonH), kModes, stats_mode_, "st_m", [this](int i) {
        stats_mode_ = i;
        if (i == 0) refresh_progress_summary();
        else if (i == 1) refresh_activity_summary();
        else if (i == 2) refresh_category_usage();
    });
    if (stats_mode_ <= 1) {
        const bool beside = mw + rw + kGapCard <= view.right - view.left;
        if (!beside) y += kButtonH + kGapTight;
        const float rl = beside ? view.right - rw : view.left;
        draw_segmented(D2D1::RectF(rl, y, rl + rw, y + kButtonH), kRanges, stats_range_, "sr_", [this](int i) {
            stats_range_ = i;
            refresh_progress_summary();
            refresh_activity_summary();
        });
    }
    y += kButtonH + kGapCard;

    switch (stats_mode_) {
    case 0:  return draw_stats_progress(view, y);
    case 1:  return draw_stats_activity(view, y);
    case 2:  return draw_stats_categories(view, y);
    default: return draw_stats_input(view, y);
    }
}

namespace {

// One day of chosen time. Focus time not attributed to a bucket by activity tracking counts as Work.
struct ChosenSplit {
    int64_t work = 0;
    int64_t hobby = 0;
    int64_t fun = 0;
    int64_t total() const noexcept { return work + hobby + fun; }
};

ChosenSplit split_chosen_day(const DailyProgressPoint& pt) noexcept {
    ChosenSplit s{pt.work_seconds, pt.hobby_seconds, pt.fun_seconds};
    if (pt.focus_seconds > s.total()) s.work += pt.focus_seconds - s.total();
    return s;
}

std::wstring count_label(int64_t n, const wchar_t* one, const wchar_t* many) {
    return std::to_wstring(n) + (n == 1 ? one : many);
}

// "Wed 23", or "Today"
std::wstring chart_day(const DailyProgressPoint& pt) {
    int64_t day = 0;
    if (pt.short_label == "Today" || !parse_day_key(pt.day_bucket, day)) return PlatformWin::to_wide(pt.short_label);
    return PlatformWin::to_wide(std::string(weekday_short(weekday_of(day))) + " " + std::to_string(std::atoi(pt.day_bucket.substr(8).c_str())));
}

std::wstring intentional_label(const ProgressSummary& ps) {
    return (ps.intentional_pct >= 0) ? (std::to_wstring(ps.intentional_pct) + L"%") : L"—";
}

struct ProgressInsight {
    std::wstring label;
    std::wstring value;
    D2D1_COLOR_F col;
};

// Rhythm & Highlights: only the facts this range actually has, so an empty range shows no card.
std::vector<ProgressInsight> progress_insights(const ProgressSummary& ps) {
    std::vector<ProgressInsight> out;
    if (ps.tiny_breakthroughs > 0) {
        out.push_back({
            L"5-minute breakthroughs",
            count_label(ps.tiny_breakthroughs, L" start", L" starts") +
                L", " + format_duration_hm(ps.tiny_breakthrough_seconds),
            kAccentMint
        });
    }
    if (ps.quota_tracked_days > 0) {
        out.push_back({
            L"Within limits",
            std::to_wstring(ps.quota_within_days) + L" of " + count_label(ps.quota_tracked_days, L" day", L" days"),
            (ps.quota_within_days == ps.quota_tracked_days) ? kAccentMint : kAccent
        });
    }
    if (!ps.best_focus_window.empty()) {
        out.push_back({
            L"Peak focus window",
            PlatformWin::to_wide(ps.best_focus_window) + L", " + std::to_wstring(ps.best_focus_window_pct) + L"%",
            kAccent
        });
    }
    if (ps.habits_done > 0 || ps.shelf_advances > 0 || ps.off_duty_evenings > 0) {
        const std::wstring lbl = ps.top_habit_anchor.empty()
            ? std::wstring(L"Habits and rest")
            : (L"Habits and rest (" + PlatformWin::to_wide(ps.top_habit_anchor) + L")");
        std::wstring mtxt;
        auto append = [&mtxt](const std::wstring& part) {
            if (!mtxt.empty()) mtxt += L", ";
            mtxt += part;
        };
        if (ps.habits_done > 0) append(count_label(ps.habits_done, L" habit", L" habits"));
        if (ps.shelf_advances > 0) append(count_label(ps.shelf_advances, L" shelf step", L" shelf steps"));
        if (ps.off_duty_evenings > 0) append(std::to_wstring(ps.off_duty_evenings) + L" off-duty");
        out.push_back({lbl, mtxt, kTextPrimary});
    }
    return out;
}

} // namespace

// Progress: non-punitive consistency, chosen momentum, highlights
float AppWindow::draw_stats_progress(D2D1_RECT_F view, float y) {
    y = draw_progress_kpis(view, y);
    const float w = view.right - view.left;
    const std::vector<ProgressInsight> insights = progress_insights(progress_summary_);
    if (w < 1000.0f) {
        y = draw_momentum_card(D2D1::RectF(view.left, y, view.right, y + 340.0f)) + kGapCard;
        y = draw_balance_card(D2D1::RectF(view.left, y, view.right, y + balance_h(w))) + kGapCard;
        if (!insights.empty()) y = draw_highlights_card(D2D1::RectF(view.left, y, view.right, y)) + kGapCard;
    } else {
        // Momentum beside the balance and the highlights, both columns as tall as the taller one
        const float half = std::floor((w - kGapCard) * 0.5f), l2 = view.right - half;
        const float right_h = balance_h(half) + (insights.empty() ? 0.0f : kGapCard + text_rows_h(insights.size(), half));
        const float h = std::max(340.0f, right_h);
        draw_momentum_card(D2D1::RectF(view.left, y, view.left + half, y + h));
        const float by = draw_balance_card(D2D1::RectF(l2, y, view.right, insights.empty() ? y + h : y + balance_h(half)));
        if (!insights.empty()) draw_highlights_card(D2D1::RectF(l2, by + kGapCard, view.right, by));
        y += h + kGapCard;
    }
    return draw_recent_sessions_card(view, y);
}

float AppWindow::draw_progress_kpis(D2D1_RECT_F view, float y) {
    const auto& ps = progress_summary_;

    const std::wstring cons_val = std::to_wstring(ps.qualified_days) + L" of " +
                                  std::to_wstring(ps.consistency_window_days) + L" days";
    std::wstring cons_sub;
    if (ps.consistency_target_pct > 0) {
        if (ps.goal_met) {
            cons_sub = L"Goal met";
        } else {
            cons_sub = L"Target " + std::to_wstring(ps.consistency_target_pct) + L"%";
        }
    } else {
        cons_sub = std::to_wstring(ps.consistency_pct) + L"%";
    }

    std::wstring sess_sub;
    if (ps.tiny_breakthroughs > 0) {
        sess_sub = std::to_wstring(ps.tiny_breakthroughs) + L" from 5 min";
    } else if (ps.partial_sessions > 0) {
        sess_sub = L"+" + std::to_wstring(ps.partial_sessions) + L" partial";
    }

    const KpiCard kpis[4] = {
        {
            L"Consistency", cons_val, kTextPrimary, cons_sub, kTextSecondary,
            static_cast<float>(ps.consistency_pct) / 100.0f,
            (ps.consistency_target_pct > 0) ? (static_cast<float>(ps.consistency_target_pct) / 100.0f) : -1.0f,
            kAccent
        },
        {
            L"Focus time", format_duration_hm(ps.focus_seconds), kTextPrimary,
            (ps.partial_sessions > 0 && ps.tiny_breakthroughs > 0)
                ? (L"+" + std::to_wstring(ps.partial_sessions) + L" partial")
                : L"",
            kTextSecondary
        },
        {L"Completed blocks", std::to_wstring(ps.completed_blocks), kTextPrimary, sess_sub, kTextSecondary},
        {
            L"Intentional time", intentional_label(ps), kTextPrimary, L"", kTextSecondary,
            (ps.intentional_pct >= 0) ? (static_cast<float>(ps.intentional_pct) / 100.0f) : -1.0f,
            -1.0f, kAccent
        }
    };
    return draw_kpi_grid(view, y, kpis, 680.0f);
}

// Rolling consistency strip (the window set in Goals) above a stacked chart of the selected range of chosen time (Work + Hobby + Fun)
float AppWindow::draw_momentum_card(D2D1_RECT_F c) {
    progress_bar_rects_.clear();
    consistency_tile_rects_.clear();
    draw_card(c);
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    const float base = draw_cap(L"Chosen Momentum", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary);
    bool readout_hi = false;
    const auto readout = momentum_readout(readout_hi);
    draw_segments_right(readout, l + measure_text_w(L"Chosen Momentum", fmt_h2_.Get()) + kGapPart, base - kCap13, r, readout_hi ? kAccent : kTextSecondary);
    const float strip = base + kGapPart;
    draw_consistency_strip(D2D1::RectF(l, strip, r, strip + 14.0f));
    draw_momentum_chart(D2D1::RectF(l, strip + 14.0f + kGapPart, r, c.bottom - pad - kCap13 - kGapItem), c.bottom - pad - kCap13);
    return c.bottom;
}

// Header readout: the hovered tile, else the hovered bar, else a calm summary of the window.
std::vector<std::wstring> AppWindow::momentum_readout(bool& highlighted) const {
    const auto& ps = progress_summary_;
    highlighted = true;
    std::vector<std::wstring> out;
    if (hovered_consistency_tile_ >= 0 && hovered_consistency_tile_ < static_cast<int>(ps.rolling_days.size())) {
        const auto& pt = ps.rolling_days[static_cast<size_t>(hovered_consistency_tile_)];
        const int64_t chosen_s = std::max(pt.focus_seconds, pt.work_seconds + pt.hobby_seconds + pt.fun_seconds);
        out.push_back(to_wide(pt.short_label));
        out.push_back(pt.qualified ? L"Active" : (pt.light_day ? L"Light day" : L"Rest day"));
        if (chosen_s > 0) out.push_back(format_duration_hm(chosen_s));
        if (pt.completed_blocks > 0) out.push_back(count_label(pt.completed_blocks, L" block", L" blocks"));
        return out;
    }
    if (hovered_progress_bar_ >= 0 && hovered_progress_bar_ < static_cast<int>(ps.daily.size())) {
        const auto& pt = ps.daily[static_cast<size_t>(hovered_progress_bar_)];
        const int64_t total_s = std::max(pt.focus_seconds, pt.work_seconds + pt.hobby_seconds + pt.fun_seconds);
        out.push_back(to_wide(pt.short_label));
        out.push_back(format_duration_hm(total_s));
        if (pt.hobby_seconds >= 60) out.push_back(L"Hobby " + format_duration_hm(pt.hobby_seconds));
        if (pt.fun_seconds >= 60) out.push_back(L"Fun " + format_duration_hm(pt.fun_seconds));
        if (pt.completed_blocks > 0) out.push_back(count_label(pt.completed_blocks, L" block", L" blocks"));
        return out;
    }
    highlighted = false;
    out.push_back(L"Last " + std::to_wstring(ps.consistency_window_days) + L" days: " +
                  std::to_wstring(ps.qualified_days) + L" active");
    if (ps.light_days > 0) out.push_back(std::to_wstring(ps.light_days) + L" light");
    return out;
}

// Non-punitive: rest days are calm neutral tiles, never red.
void AppWindow::draw_consistency_strip(D2D1_RECT_F strip) {
    const auto& days = progress_summary_.rolling_days;
    const size_t n = days.size();
    if (n == 0) return;
    constexpr float kGap = 4.0f;
    const float tile_w = std::max(4.0f, (strip.right - strip.left - kGap * static_cast<float>(n - 1)) / static_cast<float>(n));
    consistency_tile_rects_.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const float tx = strip.left + static_cast<float>(i) * (tile_w + kGap);
        const D2D1_RECT_F tr = D2D1::RectF(tx, strip.top, tx + tile_w, strip.bottom);
        consistency_tile_rects_[i] = clip_hit_rect(D2D1::RectF(tx - 2.0f, strip.top - 6.0f, tx + tile_w + 2.0f, strip.bottom + 6.0f));
        fill_rrect(tr, kCtlRadius, days[i].qualified ? rgba(116, 168, 226, 1.0f) : days[i].light_day ? rgba(49, 84, 134, 1.0f) : kSegTrack);
        if (hovered_consistency_tile_ == static_cast<int>(i)) fill_rrect(tr, kCtlRadius, rgba(255, 255, 255, 0.28f));
    }
}

// Bars stand on the bottom of `chart`; `label_y` is where the capitals of the day names begin, below it.
void AppWindow::draw_momentum_chart(D2D1_RECT_F chart, float label_y) {
    const auto& ps = progress_summary_;
    int64_t max_day_s = 1800; // 30m minimum visual scale so small wins look truthful & proportionate
    bool any_bar = false;
    for (const auto& pt : ps.daily) {
        const int64_t v = split_chosen_day(pt).total();
        if (v > 0) any_bar = true;
        max_day_s = std::max(max_day_s, v);
    }
    const size_t n = ps.daily.size();
    if (n > 0) {
        const float gap = n > 14 ? 4.0f : 12.0f;
        const float bar_w = std::max(3.0f, (chart.right - chart.left - gap * static_cast<float>(n - 1)) / static_cast<float>(n));
        const float max_h = chart.bottom - chart.top;
        progress_bar_rects_.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const auto& pt = ps.daily[i];
            const float bx = chart.left + static_cast<float>(i) * (bar_w + gap);
            const ChosenSplit day = split_chosen_day(pt);
            const int64_t val = day.total();
            const float bh = val > 0 ? std::max(8.0f, max_h * static_cast<float>(val) / static_cast<float>(max_day_s)) : 3.0f;
            const bool is_today = (i + 1 == n);
            progress_bar_rects_[i] = clip_hit_rect(D2D1::RectF(bx - gap * 0.5f, chart.top, bx + bar_w + gap * 0.5f, label_y + kCap13));
            const D2D1_RECT_F bar = D2D1::RectF(bx, chart.bottom - bh, bx + bar_w, chart.bottom);
            if (val > 0) draw_bar_segments(bar, bh, {day.work, day.hobby, day.fun});
            else fill_rrect(bar, 1.5f, kLine);
            if (hovered_progress_bar_ == static_cast<int>(i)) fill_rrect(bar, 3.0f, rgba(255, 255, 255, 0.18f));
            // Every day of a week, else one label a week back from Today
            if (n <= 7 || (n - 1 - i) % 7 == 0) {
                const float mid = bx + bar_w * 0.5f;
                draw_cap(chart_day(pt), std::max(chart.left, mid - 34.0f), label_y, std::min(chart.right, mid + 34.0f),
                         is_today ? fmt_small_center_.Get() : fmt_small_mid_.Get(), is_today ? kTextPrimary : kTextSecondary);
            }
        }
    }
    if (!any_bar) draw_mid(L"Start a focus block, hobby session, or activity to build momentum.", chart.left, (chart.top + chart.bottom) * 0.5f, chart.right, fmt_small_.Get(), kTextSecondary);
}

// Work, Hobby, Fun stacked bottom-up with 2px gaps; the top segment takes the rounding remainder.
void AppWindow::draw_bar_segments(D2D1_RECT_F full_bar, float total_h, const std::array<int64_t, 3>& seg_v) {
    const D2D1_COLOR_F seg_c[3] = {kBucketWork, kBucketHobby, kBucketFun};
    const int64_t val = seg_v[0] + seg_v[1] + seg_v[2];
    int seg_cnt = 0;
    for (int64_t v : seg_v) if (v > 0) ++seg_cnt;
    const float seg_gap = (seg_cnt > 1) ? 2.0f : 0.0f;
    const float usable_h = std::max(4.0f, total_h - seg_gap * static_cast<float>(seg_cnt - 1));
    float cur_bot = full_bar.bottom;
    int drawn = 0;
    for (size_t s = 0; s < 3; ++s) {
        if (seg_v[s] <= 0) continue;
        const bool is_last = (drawn + 1 == seg_cnt);
        const float sh = is_last
            ? std::max(3.0f, cur_bot - full_bar.top)
            : std::max(3.0f, usable_h * (static_cast<float>(seg_v[s]) / static_cast<float>(val)));
        const float seg_top = std::max(full_bar.top, cur_bot - sh);
        brush_->SetColor(seg_c[s]);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(full_bar.left, seg_top, full_bar.right, cur_bot), 3.0f, 3.0f), brush_.Get());
        cur_bot = seg_top - seg_gap;
        ++drawn;
    }
}

// Coloured names, each with its value when there is one: on one line, or two by two.
float AppWindow::legend_h(size_t n, float w) { return n > 3 && w < 480.0f ? kCap13 * 2.0f + kGapItem + 4.0f : kCap13; }

void AppWindow::draw_legend(float l, float y, float r, std::span<const LegendItem> items) {
    const bool wrap = legend_h(items.size(), r - l) > kCap13;
    float x = l;
    for (size_t i = 0; i < items.size(); ++i) {
        if (wrap) {
            x = i % 2 == 0 ? l : (l + r) * 0.5f;
            if (i > 0 && i % 2 == 0) y += kCap13 + kGapItem + 4.0f;
        }
        draw_dot(x, y + kCap13 * 0.5f, items[i].col);
        x += 16.0f;
        draw_cap(items[i].name, x, y, r, fmt_small_.Get(), kTextSecondary);
        x += std::ceil(measure_text_w(items[i].name, fmt_small_.Get())) + 6.0f;
        draw_cap(items[i].value, x, y, r, fmt_small_.Get(), kTextPrimary);
        if (!items[i].value.empty()) x += std::ceil(measure_text_w(items[i].value, fmt_small_.Get()));
        x += 20.0f;
    }
}

float AppWindow::balance_h(float w) {
    const float pad = card_pad(w);
    return pad * 2.0f + kCap18 + kGapPart + 14.0f + kGapPart + legend_h(4, w - pad * 2.0f);
}

// Chosen Life Balance: Work, Hobby and Fun beside mindless drift, plus the drift delta
float AppWindow::draw_balance_card(D2D1_RECT_F c) {
    const auto& ps = progress_summary_;
    draw_card(c);
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    float y = draw_cap(L"Chosen Life Balance", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary);
    const int64_t vals[4] = {ps.work_seconds, ps.hobby_seconds, ps.fun_seconds, ps.drift_seconds};
    const int64_t total = vals[0] + vals[1] + vals[2] + vals[3];
    const std::wstring note = ps.prior_drift_seconds >= 0 && ps.drift_seconds + 60 <= ps.prior_drift_seconds
        ? L"Drift down " + format_duration_hm(ps.prior_drift_seconds - ps.drift_seconds)
        : total > 0 ? intentional_label(ps) + L" intentional" : std::wstring();
    draw_cap(note, l + 190.0f, y - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    y += kGapPart;
    const LegendItem items[4] = {{L"Work", kBucketWork, format_duration_hm(vals[0])}, {L"Hobby", kBucketHobby, format_duration_hm(vals[1])},
                                 {L"Fun", kBucketFun, format_duration_hm(vals[2])}, {L"Drift", kBucketDrift, format_duration_hm(vals[3])}};
    if (total > 0) {
        const auto n = static_cast<float>(std::count_if(std::begin(vals), std::end(vals), [](int64_t v) { return v > 0; }));
        const float room = r - l - 2.0f * (n - 1.0f);
        float x = l;
        for (int i = 0; i < 4; ++i) {
            if (vals[i] <= 0) continue;
            const float w = std::max(4.0f, room * static_cast<float>(vals[i]) / static_cast<float>(total));
            fill_rrect(D2D1::RectF(x, y, std::min(r, x + w), y + 14.0f), 3.0f, items[i].col);
            x += w + 2.0f;
        }
    } else {
        draw_bar(D2D1::RectF(l, y, r, y + 14.0f), 0.0f, kBucketWork);
    }
    draw_legend(l, y + 14.0f + kGapPart, r, items);
    return c.bottom;
}

// A titled card of one-line rows.
float AppWindow::text_rows_h(size_t n, float w) { return card_pad(w) * 2.0f + kCap18 + kGapPart + static_cast<float>(n) * kRowH - (kRowH - kCap14); }

// Shown only when real insights exist: zero clutter when empty.
float AppWindow::draw_highlights_card(D2D1_RECT_F at) {
    const std::vector<ProgressInsight> insights = progress_insights(progress_summary_);
    const float w = at.right - at.left, pad = card_pad(w), l = at.left + pad, r = at.right - pad;
    const D2D1_RECT_F c = D2D1::RectF(at.left, at.top, at.right, at.top + text_rows_h(insights.size(), w));
    draw_card(c);
    float y = draw_cap(L"Rhythm & Highlights", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart - (kRowH - kCap14) * 0.5f;
    for (size_t i = 0; i < insights.size(); ++i) {
        const float mid = y + kRowH * 0.5f, vw = std::ceil(measure_text_w(insights[i].value, fmt_body_.Get())) + 2.0f;
        if (i > 0) draw_line(l, r, y);
        draw_mid(insights[i].label, l, mid, std::max(l + 120.0f, r - vw - kGapItem), fmt_body_.Get(), kTextSecondary);
        draw_mid(insights[i].value, std::max(l + 120.0f + kGapItem, r - vw), mid, r, fmt_body_right_.Get(), kTextPrimary);
        y += kRowH;
    }
    return c.bottom;
}

// Completed sessions plus partial focus credit, newest first
float AppWindow::draw_recent_sessions_card(D2D1_RECT_F view, float y) {
    const auto& wins = progress_summary_.recent_wins;
    const size_t n = std::min<size_t>(6, wins.size());
    const float w = view.right - view.left, pad = card_pad(w), l = view.left + pad, r = view.right - pad;
    const D2D1_RECT_F c = D2D1::RectF(view.left, y, view.right, n == 0 ? y + pad * 2.0f + kCap18 + kGapPart + kEmptyH : y + text_rows_h(n, w));
    draw_card(c);
    y = draw_cap(L"Recent Sessions", l, y + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart;
    if (n == 0) {
        draw_empty(l, y, r, L"No focus sessions yet", L"Start a 5-minute or 25-minute block to build steady consistency.",
                   L"Go to Today", "pr_go_td", [this]() { switch_page(NavPage::Today); });
        return c.bottom;
    }
    y -= (kRowH - kCap14) * 0.5f;
    for (size_t i = 0; i < n; ++i) {
        const auto& win = wins[i];
        const float mid = y + kRowH * 0.5f;
        if (i > 0) draw_line(l, r, y);
        draw_dot(l, mid, bucket_color(win.bucket));
        draw_mid(to_wide(bucket_label(win.bucket)), l + 20.0f, mid, l + 88.0f, fmt_body_.Get(), kTextSecondary);
        draw_mid(format_duration_hm(win.duration_sec), r - 90.0f, mid, r, fmt_body_right_.Get(), kTextSecondary);
        const std::wstring_view state = win.extended_from_tiny ? L"5 min+" : win.completed ? L"" : L"Partial"; // only what is not usual
        float x = r - 90.0f;
        if (!state.empty()) {
            const float sw = pill_w(state);
            draw_pill(D2D1::RectF(x - sw, mid - kPillH * 0.5f, x, mid + kPillH * 0.5f), state, win.extended_from_tiny ? kAccent : kTextSecondary);
            x -= sw;
        }
        draw_mid(to_wide(win.title), l + 90.0f, mid, x - kGapItem, fmt_body_.Get(), kTextPrimary);
        y += kRowH;
    }
    return c.bottom;
}

// Activity: where the time went
float AppWindow::draw_stats_activity(D2D1_RECT_F view, float y) {
    const float w = view.right - view.left;
    const bool has_filter = !in_activity_filter_.empty();
    field_on_map_ = true;
    draw_text_input(D2D1::RectF(view.left, y, view.right, y + kButtonH), TextFieldId::ActivityFilter, in_activity_filter_, L"Filter apps, websites, or categories", has_filter ? kButtonH : 0.0f);
    field_on_map_ = false;
    if (has_filter) {
        draw_remove(view.right - 12.0f, y + kButtonH * 0.5f, "af_clr", [this]() {
            in_activity_filter_.clear();
            refresh_activity_summary();
        });
    }
    y += kButtonH + kGapCard;

    const KpiCard kpis[4] = {
        {L"Active time",    format_duration_hm(activity_summary_.active_seconds), kTextPrimary},
        {L"Work and focus", format_duration_hm(activity_summary_.work_seconds),   kTextPrimary},
        {L"Mindless drift", format_duration_hm(activity_summary_.drift_seconds),  kTextPrimary},
        {L"Away",           format_duration_hm(activity_summary_.afk_seconds),    kTextPrimary}
    };
    y = draw_kpi_grid(view, y, kpis, 760.0f);
    y = draw_timeline_card(view, y) + kGapCard;

    // Two cards a line in a wide window, each line as tall as its taller card
    const bool wide = w >= 1000.0f;
    const float half = std::floor((w - kGapCard) * 0.5f), cw = wide ? half : w;
    const auto& s = activity_summary_;
    struct Part {
        float h;
        std::function<void(D2D1_RECT_F)> draw;
    };
    std::vector<Part> parts;
    if (!s.categories.empty()) parts.push_back({text_rows_h(std::min<size_t>(6, s.categories.size()), cw), [this](D2D1_RECT_F c) { draw_category_shares(c); }});
    if (!block_records_.empty()) parts.push_back({blocked_h(cw), [this](D2D1_RECT_F c) { draw_blocked_card(c); }});
    const float empty_h = card_pad(cw) * 2.0f + kCap18 + kGapPart + (settings_.activity_tracking_enabled ? kEmptyTextH : kEmptyH);
    const auto ranked_h = [&](size_t n) { return n == 0 ? empty_h : text_rows_h(std::min<size_t>(8, n), cw); };
    parts.push_back({ranked_h(s.top_apps.size()), [this](D2D1_RECT_F c) { draw_ranked_card(c, /*sites=*/false); }});
    parts.push_back({ranked_h(s.top_domains.size()), [this](D2D1_RECT_F c) { draw_ranked_card(c, /*sites=*/true); }});
    for (size_t i = 0; i < parts.size();) {
        const bool pair = wide && (parts.size() - i) % 2 == 0; // an odd one out goes first, at full width
        const float h = pair ? std::max(parts[i].h, parts[i + 1].h) : parts[i].h;
        parts[i].draw(D2D1::RectF(view.left, y, pair ? view.left + half : view.right, y + h));
        if (pair) parts[i + 1].draw(D2D1::RectF(view.right - half, y, view.right, y + h));
        i += pair ? 2 : 1;
        y += h + kGapCard;
    }
    return y - kGapCard;
}

float AppWindow::draw_timeline_card(D2D1_RECT_F view, float y) {
    constexpr float kBarH = 26.0f;
    static const LegendItem kLegend[5] = {{L"Work", kBucketWork}, {L"Hobby", kBucketHobby}, {L"Fun", kBucketFun}, {L"Drift", kBucketDrift}, {L"Away", kAway}};
    timeline_hits_.clear();
    const float w = view.right - view.left, pad = card_pad(w), l = view.left + pad, r = view.right - pad;
    const D2D1_RECT_F c = D2D1::RectF(view.left, y, view.right, y + pad * 2.0f + kCap18 + kGapPart + kBarH + kGapPart + legend_h(5, r - l));
    draw_card(c);
    y = draw_cap(L"Activity Timeline", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary);
    const auto& events = activity_summary_.timeline;
    const bool hov = hovered_timeline_idx_ >= 0 && hovered_timeline_idx_ < static_cast<int>(events.size());
    std::wstring info = activity_watcher_.browser_extension_seen_recently(now_epoch()) ? L"Browser extension active" : L"Window and title tracking";
    if (hov) {
        const auto& ev = events[static_cast<size_t>(hovered_timeline_idx_)];
        info = to_wide((!ev.domain.empty() ? ev.domain : ev.app_exe) + " · " + ev.category + " · ") + format_duration_hm(ev.end_epoch_s - ev.start_epoch_s);
    }
    draw_cap(info, l + 180.0f, y - kCap13, r, fmt_small_right_.Get(), hov ? kAccent : kTextSecondary);
    y += kGapPart;
    fill_rrect(D2D1::RectF(l, y, r, y + kBarH), kCtlRadius, kTrack);
    if (events.empty()) {
        draw_mid(L"Activity shows here when switching windows.", l + 12.0f, y + kBarH * 0.5f, r, fmt_small_.Get(), kTextSecondary);
    } else {
        int64_t from = events.front().start_epoch_s, to = events.back().end_epoch_s;
        for (const auto& ev : events) {
            from = std::min(from, ev.start_epoch_s);
            to = std::max(to, ev.end_epoch_s);
        }
        const double span = std::max<double>(60.0, static_cast<double>(to - from));
        const auto at = [&](int64_t t) { return l + static_cast<float>(static_cast<double>(t - from) / span) * (r - l); };
        for (const auto& ev : events) {
            const float x0 = at(ev.start_epoch_s), x1 = std::min(r, std::max(x0 + 2.0f, at(ev.end_epoch_s) - 1.0f));
            const D2D1_RECT_F seg = D2D1::RectF(x0, y, x1, y + kBarH);
            fill_rrect(seg, std::min(3.0f, (x1 - x0) * 0.5f), category_color(ev.category, ev.bucket, ev.is_afk));
            timeline_hits_.push_back(TimelineHit{clip_hit_rect(seg), {}});
        }
    }
    draw_legend(l, y + kBarH + kGapPart, r, kLegend);
    return c.bottom;
}

void AppWindow::draw_category_shares(D2D1_RECT_F c) {
    draw_card(c);
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    const auto& cats = activity_summary_.categories;
    const double total = std::max<double>(1.0, static_cast<double>(activity_summary_.active_seconds));
    float y = draw_cap(L"Categories", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart - (kRowH - kCap14) * 0.5f;
    for (size_t i = 0; i < std::min<size_t>(6, cats.size()); ++i) {
        const float mid = y + kRowH * 0.5f, share = static_cast<float>(static_cast<double>(cats[i].seconds) / total);
        if (i > 0) draw_line(l, r, y);
        draw_mid(shown_activity_name(cats[i].category), l, mid, l + 130.0f, fmt_body_.Get(), kTextPrimary);
        draw_bar(D2D1::RectF(l + 138.0f, mid - 3.0f, r - 126.0f, mid + 3.0f), share, category_color(cats[i].category, cats[i].bucket, false));
        draw_mid(format_duration_hm(cats[i].seconds) + L", " + std::to_wstring(static_cast<int>(std::round(share * 100.0f))) + L"%", r - 122.0f, mid, r, fmt_body_right_.Get(), kTextSecondary);
        y += kRowH;
    }
}

// The apps or sites used most. The category of each is a button that changes it.
void AppWindow::draw_ranked_card(D2D1_RECT_F c, bool sites) {
    draw_card(c);
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    const auto& items = sites ? activity_summary_.top_domains : activity_summary_.top_apps;
    const std::string prefix = sites ? "cat_d_" : "cat_a_";
    float y = draw_cap(sites ? L"Top Websites" : L"Top Apps", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary) + kGapPart;
    if (items.empty()) {
        if (!settings_.activity_tracking_enabled) {
            draw_empty(l, y, r, L"Tracking is off", L"Turn it on to record active apps and websites.", L"Turn On Tracking", (prefix + "emp").c_str(), [this]() { set_activity_tracking(true); });
        } else if (sites) {
            draw_empty(l, y, r, L"No website activity yet", L"Sites appear here with the browser extension.");
        } else {
            draw_empty(l, y, r, L"No app activity yet", L"Switch between windows to record active time.");
        }
        return;
    }
    y -= (kRowH - kCap14) * 0.5f;
    constexpr float kCatW = 140.0f, kTimeW = 80.0f;
    const float name_r = l + std::min(140.0f, (r - l) * 0.38f), cat_l = r - kTimeW - kCatW;
    const auto longest = static_cast<float>(std::max<int64_t>(1, items.front().seconds));
    for (size_t i = 0; i < std::min<size_t>(8, items.size()); ++i) {
        const auto& it = items[i];
        const float mid = y + kRowH * 0.5f;
        const D2D1_COLOR_F col = category_color(it.category, it.bucket, false);
        const bool bar = cat_l - name_r > 60.0f;
        if (i > 0) draw_line(l, r, y);
        draw_mid(shown_activity_name(it.label), l, mid, bar ? name_r : cat_l - kGapTight, fmt_body_.Get(), kTextPrimary);
        if (bar) draw_bar(D2D1::RectF(name_r + kGapTight, mid - 3.0f, cat_l - 14.0f, mid + 3.0f), static_cast<float>(it.seconds) / longest, col);
        const std::wstring cat = shown_activity_name(it.category) + L" ▾";
        const float cat_w = std::min(kCatW, std::ceil(measure_text_w(cat, fmt_fine_.Get())) + 24.0f);
        const std::string id = prefix + std::to_string(i);
        draw_button(D2D1::RectF(cat_l - 6.0f, mid - 14.0f, cat_l + cat_w, mid + 14.0f), L"", id.c_str(), kBtnQuiet, [this, lbl = it.label, sites, cat = it.category, b = it.bucket]() {
            open_quick_categorize(lbl, sites, cat, b);
        });
        draw_dot(cat_l, mid, col);
        draw_mid(cat, cat_l + 18.0f, mid, cat_l + kCatW, fmt_fine_.Get(), kTextSecondary);
        draw_mid(format_duration_hm(it.seconds), r - kTimeW, mid, r, fmt_body_right_.Get(), kTextSecondary);
        y += kRowH;
    }
}

float AppWindow::blocked_h(float w) const {
    return card_pad(w) * 2.0f + kCap18 + kGapPart + static_cast<float>(std::min<size_t>(8, block_records_.size())) * kRowTwoH - (kRowTwoH - kTwoLines);
}

// What the guard blocked in this range, and the reason its card gave
void AppWindow::draw_blocked_card(D2D1_RECT_F c) {
    draw_card(c);
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    const size_t n = std::min<size_t>(8, block_records_.size());
    float y = draw_cap(L"Blocked Apps & Websites", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary);
    if (block_records_.size() > n) draw_cap(L"Latest " + std::to_wstring(n), l + 230.0f, y - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    y += kGapPart - (kRowTwoH - kTwoLines) * 0.5f;
    const int64_t today = local_day_of(now_epoch());
    for (size_t i = 0; i < n; ++i) {
        const BlockRecord& b = block_records_[i];
        const float mid = y + kRowTwoH * 0.5f;
        if (i > 0) draw_line(l, r, y);
        const int64_t day = local_day_of(b.epoch_s);
        const std::string at = hhmm_of(static_cast<int>((b.epoch_s - local_epoch_at(day, 0)) / 60));
        const std::wstring when = to_wide(day == today ? at : day_key(day).substr(5) + " " + at);
        const float ww = std::ceil(measure_text_w(when, fmt_body_.Get())) + 2.0f;
        // A page's title says more than its site alone
        const std::string what = b.target + (b.title.empty() || b.title == b.target ? "" : ", " + b.title);
        draw_two_lines(l, mid, r - ww - kGapItem, to_wide(what), {}, kTextSecondary, to_wide(b.reason));
        draw_mid(when, r - ww, mid, r, fmt_body_right_.Get(), kTextSecondary);
        y += kRowTwoH;
    }
}

// Input: keyboard and mouse heatmaps, all time only
float AppWindow::draw_stats_input(D2D1_RECT_F view, float y) {
    const KpiCard cards[3] = {
        {L"Mouse travel", format_meters(telemetry_.mouse_meters_total), kTextPrimary},
        {L"Keystrokes",   format_count(telemetry_.keystrokes_total),    kTextPrimary},
        {L"Clicks",       format_count(telemetry_.clicks_total),        kTextPrimary}
    };
    y = draw_kpi_grid(view, y, cards, 420.0f);
    const float w = view.right - view.left, pad = card_pad(w), l = view.left + pad, r = view.right - pad;
    const float unit = (r - l + 6.0f) / keyboard::kUnitsWide, key_h = std::clamp(unit, 34.0f, 56.0f);
    const bool side = r - l >= 640.0f;
    const float map_w = side ? std::floor((r - l - kGapCard) * 0.5f) : r - l, map_h = std::floor(map_w * 9.0f / 16.0f);
    constexpr float kMapHead = kCap13 + 16.0f;
    const float body_h = stats_tab_ == 0 ? keyboard::kUnitsHigh * key_h - 6.0f : side ? kMapHead + map_h : (kMapHead + map_h) * 2.0f + kGapCard;
    const D2D1_RECT_F c = D2D1::RectF(view.left, y, view.right, y + pad * 2.0f + kCap18 + kGapPart + kButtonH + kGapPart + body_h);
    draw_card(c);
    y = draw_cap(L"Heatmap", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary);
    if (stats_tab_ == 0 && hovered_key_idx_ >= 0) {
        const auto i = static_cast<size_t>(hovered_key_idx_);
        const uint32_t cnt = telemetry_.key_heat[i];
        draw_cap(keyboard::kKeys[i].label + std::wstring(L": ") + format_count(cnt) + (cnt == 1 ? L" press" : L" presses"), l + 120.0f, y - kCap13, r, fmt_small_right_.Get(), kAccent);
    }
    y += kGapPart;
    draw_segmented(D2D1::RectF(l, y, l + segmented_w({L"Keyboard", L"Mouse"}), y + kButtonH), {L"Keyboard", L"Mouse"}, stats_tab_, "s_tab", [this](int i) { stats_tab_ = i; });
    y += kButtonH + kGapPart;
    if (stats_tab_ == 0) {
        draw_keyboard(l, y, unit, key_h);
    } else {
        draw_mouse_map(D2D1::RectF(l, y, l + map_w, y + kMapHead + map_h), /*clicks=*/false);
        const float x2 = side ? r - map_w : l, y2 = side ? y : y + kMapHead + map_h + kGapCard;
        draw_mouse_map(D2D1::RectF(x2, y2, x2 + map_w, y2 + kMapHead + map_h), /*clicks=*/true);
    }
    return c.bottom;
}

// A full-size keyboard: the more a key is pressed, the brighter it is.
void AppWindow::draw_keyboard(float l, float y, float unit, float key_h) {
    using namespace keyboard;
    const float gap = unit < 36.0f ? 3.0f : 6.0f;
    const auto most = static_cast<float>(std::max<uint32_t>(1, *std::max_element(telemetry_.key_heat.begin(), telemetry_.key_heat.end())));
    const auto rect_of = [&](const Key& k) { return D2D1::RectF(l + k.x * unit, y + k.y * key_h, l + (k.x + k.w) * unit - gap, y + (k.y + k.h) * key_h - gap); };
    const auto shown = [&](size_t i) -> const Key& { return i == kKeys.size() ? kRightShift : kKeys[i]; };
    const auto heat = [&](size_t i) { return telemetry_.key_heat[i == kKeys.size() ? static_cast<size_t>(kShift) : i]; };
    key_rects_.resize(kKeys.size() + 1);
    // All the keys, then all the labels: one glyph batch
    for (size_t i = 0; i < key_rects_.size(); ++i) {
        const D2D1_RECT_F k = rect_of(shown(i));
        key_rects_[i] = clip_hit_rect(k);
        const uint32_t n = heat(i);
        fill_rrect(k, kCtlRadius, rgba(84, 142, 212, n == 0 ? 0.12f : 0.18f + 0.67f * std::pow(static_cast<float>(n) / most, 0.6f)));
        if (hovered_key_idx_ >= 0 && static_cast<size_t>(hovered_key_idx_) == (i == kKeys.size() ? static_cast<size_t>(kShift) : i)) fill_rrect(k, kCtlRadius, rgba(255, 255, 255, 0.18f));
    }
    for (size_t i = 0; i < key_rects_.size(); ++i) {
        const D2D1_RECT_F k = rect_of(shown(i));
        const bool used = heat(i) > 0;
        IDWriteTextFormat* fmt = used ? fmt_small_center_.Get() : fmt_small_mid_.Get();
        if (measure_text_w(shown(i).label, fmt) > k.right - k.left) continue; // hovering tells its name
        draw_text(shown(i).label, k, fmt, used ? kKnob : kTextSecondary);
    }
}

// Where on the screens the pointer went, or clicked.
void AppWindow::draw_mouse_map(D2D1_RECT_F r, bool clicks) {
    draw_cap(clicks ? L"Clicks" : L"Movement", r.left, r.top, r.right, fmt_label_.Get(), kTextPrimary);
    const D2D1_RECT_F map = D2D1::RectF(r.left, r.top + kCap13 + 16.0f, r.right, r.bottom);
    const auto& grid = clicks ? telemetry_.click_grid : telemetry_.move_grid;
    if (std::any_of(grid.begin(), grid.end(), [](float v) { return v > 0.0001f; })) {
        rebuild_heatmap_bitmap(clicks);
        if (ID2D1Bitmap1* bmp = clicks ? click_heat_bmp_.Get() : move_heat_bmp_.Get()) dc_->DrawBitmap(bmp, map, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return;
    }
    fill_rrect(map, kCtlRadius, kFieldFill);
    const float l = map.left + kGapPart, right = map.right - kGapPart;
    if (settings_.input_stats_enabled) draw_empty(l, map.top + kGapPart, right, clicks ? L"No clicks yet" : L"No movement yet", L"It shows here as the mouse is used.");
    else draw_empty(l, map.top + kGapPart, right, L"Input statistics are off", L"Turn them on to build heatmaps.", L"Turn On Statistics", clicks ? "hm_emp_on2" : "hm_emp_on", [this]() { set_input_stats(true); });
}

void AppWindow::set_activity_tracking(bool on) {
    settings_.activity_tracking_enabled = on;
    if (on && !qa_mode_) activity_watcher_.start(hwnd_, kMsgActivityChg, kMsgBrowserAct, true);
    else activity_watcher_.stop();
    persist_settings();
}

void AppWindow::set_input_stats(bool on) {
    settings_.input_stats_enabled = on;
    if (on) win_tel_.start(hinst_);
    else win_tel_.stop();
    persist_settings();
}

float AppWindow::draw_page_settings(D2D1_RECT_F view, float y) {
    std::vector<RowButton> actions;
    if (settings_.close_to_tray) actions.push_back({L"Hide to Tray", "st_tray", kBtn, [this]() { hide_to_tray(); }});
    y = draw_page_title(view, y, L"Settings", {}, std::move(actions));

    // One row of a card: a switch, or something else that `control` draws. 
    struct Row {
        std::wstring name;
        bool on = false;
        const char* id = "";
        std::function<void()> flip;
        std::function<void(float l, float mid, float r)> control = {};
    };
    const auto toggle = [this](bool AppSettings::* field) {
        return [this, field]() {
            settings_.*field = !(settings_.*field);
            persist_settings();
        };
    };
    const auto card_h = [&](size_t n, float w, float row_h) { return card_pad(w) * 2.0f + kCap18 + kGapPart + static_cast<float>(n) * row_h - (row_h - 24.0f); };
    const auto group = [&](float l, float top, float r, std::wstring_view title, const std::vector<Row>& rows, float row_h = kRowH) {
        const D2D1_RECT_F c = D2D1::RectF(l, top, r, top + card_h(rows.size(), r - l, row_h));
        const float pad = card_pad(r - l), il = l + pad, ir = r - pad;
        draw_card(c);
        float ry = draw_cap(title, il, top + pad, ir, fmt_h2_.Get(), kTextPrimary) + kGapPart - (row_h - 24.0f) * 0.5f;
        for (size_t i = 0; i < rows.size(); ++i) {
            const float mid = ry + row_h * 0.5f;
            if (i > 0) draw_line(il, ir, ry);
            if (rows[i].control) {
                rows[i].control(il, mid, ir);
            } else {
                draw_mid(rows[i].name, il, mid, ir - 44.0f - kGapItem, fmt_body_.Get(), kTextPrimary);
                draw_switch(ir, mid, rows[i].on, rows[i].id, rows[i].flip);
            }
            ry += row_h;
        }
        return c.bottom;
    };

    const std::vector<Row> planning = {
        {L"Plan the day at first use, over the whole screen", settings_.morning_plan, "st_plan", toggle(&AppSettings::morning_plan)},
        {L"", false, "", {}, [this](float l, float mid, float r) {
            const int from = minute_of_day(text::trim_ascii(PlatformWin::to_utf8(in_hours_from_))), to = minute_of_day(text::trim_ascii(PlatformWin::to_utf8(in_hours_to_)));
            const bool bad = from < 0 || to < 0 || from == to;
            const float field_l = r - 160.0f, top = mid - kRowBtnH * 0.5f;
            const wchar_t* name = L"Hours for planned tasks";
            if (bad) draw_two_lines(l, mid, field_l - kGapItem, name, L"Use two different 24-hour times", kAccentPink, {});
            else if (to < from) draw_two_lines(l, mid, field_l - kGapItem, name, {}, kTextSecondary, L"Past midnight");
            else draw_mid(name, l, mid, field_l - kGapItem, fmt_body_.Get(), kTextPrimary);
            draw_text_input(D2D1::RectF(field_l, top, field_l + 66.0f, top + kRowBtnH), TextFieldId::HoursFrom, in_hours_from_, L"09:00");
            draw_mid(L"to", field_l + 66.0f, mid, r - 66.0f, fmt_fine_mid_.Get(), kTextSecondary);
            draw_text_input(D2D1::RectF(r - 66.0f, top, r, top + kRowBtnH), TextFieldId::HoursTo, in_hours_to_, L"22:00");
        }},
        {L"Ask what is next after 45 minutes without a block", settings_.time_checks, "st_time", toggle(&AppSettings::time_checks)}};
    // A switch limits depend on: while it waits to turn off, it says when
    const auto waits = [this](const wchar_t* name, bool on, const char* id, int64_t AppSettings::* due, std::function<void()> flip) {
        const auto click = [this, on, due, flip = std::move(flip)]() { if (!on || !wait_to_turn_off(due)) flip(); };
        if (settings_.*due <= 0) return Row{name, on, id, click};
        return Row{name, on, id, click, [this, name, id, due, click](float l, float mid, float r) {
            draw_two_lines(l, mid, r - 44.0f - kGapItem, name, {}, kTextSecondary, L"Turns off " + starts_label(settings_.*due) + L". Select to keep it on");
            draw_switch(r, mid, true, id, click);
        }};
    };
    const std::vector<Row> window = {
        {L"Start with Windows", starts_with_windows_, "st_boot", [this]() {
            after_block(starts_with_windows_ && session_is_strict(sched_.guarded()), [this]() {
                const bool on = !starts_with_windows_;
                if (qa_mode_ || memory_db_ || startup::set(on)) starts_with_windows_ = on;
                else show_toast(L"Windows did not allow the change");
                request_redraw();
            });
        }},
        {L"Show corner sightline pill", settings_.sightline_enabled, "st_sg", toggle(&AppSettings::sightline_enabled)},
        {L"Break through fullscreen apps", settings_.fullscreen_breakthrough, "st_fs", toggle(&AppSettings::fullscreen_breakthrough)},
        {L"Keep running in system tray when closed", settings_.close_to_tray, "st_ctray", [this]() {
            settings_.close_to_tray = !settings_.close_to_tray;
            if (settings_.close_to_tray) init_tray_icon();
            else remove_tray_icon();
            persist_settings();
        }},
        waits(L"Reopen Lucent after it is closed", settings_.reopen_when_closed, "st_reopen", &AppSettings::reopen_off_at, [this]() {
            const bool turn_on = !settings_.reopen_when_closed;
            after_block(!turn_on && session_is_strict(sched_.guarded()), [this, turn_on]() {
                settings_.reopen_when_closed = turn_on;
                if (!turn_on) watcher_.stop();
                else if (!qa_mode_) watcher_.start(0);
                persist_settings();
            });
        })};
    const std::vector<Row> tracking = {
        waits(L"Track active apps and websites", settings_.activity_tracking_enabled, "st_act", &AppSettings::tracking_off_at, [this]() { set_activity_tracking(!settings_.activity_tracking_enabled); }),
        {L"", false, "", {}, [this](float l, float mid, float r) {
            const float bw = button_w(L"Choose…"), names_l = r - bw - std::min(300.0f, (r - l) * 0.4f);
            if (count_idle_.due_s > 0) draw_two_lines(l, mid, names_l, L"Count without input", {}, kTextSecondary, L"Changes " + starts_label(count_idle_.due_s));
            else draw_mid(L"Count without input", l, mid, names_l, fmt_body_.Get(), kTextPrimary);
            draw_mid(count_idle_names_, names_l + kGapItem, mid, r - bw - kGapItem, fmt_body_right_.Get(), kTextSecondary);
            draw_button(D2D1::RectF(r - bw, mid - kRowBtnH * 0.5f, r, mid + kRowBtnH * 0.5f), L"Choose…", "st_idle", kBtn, [this]() { open_modal(ModalKind::CountIdle); });
        }},
        {L"", false, "", {}, [this](float l, float mid, float r) {
            const float bw = button_w(L"Choose…"), names_l = r - bw - std::min(300.0f, (r - l) * 0.4f);
            if (terminals_.due_s > 0) draw_two_lines(l, mid, names_l, L"Programs in terminals", {}, kTextSecondary, L"Changes " + starts_label(terminals_.due_s));
            else draw_mid(L"Programs in terminals", l, mid, names_l, fmt_body_.Get(), kTextPrimary);
            draw_mid(terminal_names_, names_l + kGapItem, mid, r - bw - kGapItem, fmt_body_right_.Get(), kTextSecondary);
            draw_button(D2D1::RectF(r - bw, mid - kRowBtnH * 0.5f, r, mid + kRowBtnH * 0.5f), L"Choose…", "st_term", kBtn, [this]() { open_modal(ModalKind::Terminals); });
        }},
        waits(L"Enforce limits and focus blocking", settings_.guard_enforcement_enabled, "st_grd", &AppSettings::guard_off_at, [this]() {
            const bool turn_on = !settings_.guard_enforcement_enabled;
            after_block(!turn_on && session_is_locked(sched_.guarded()), [this, turn_on]() {
                settings_.guard_enforcement_enabled = turn_on;
                if (!turn_on) {
                    guard_overlay_.dismiss();
                    audio_muter_.unmute_all();
                }
                persist_settings();
            });
        }),
        {L"Track keyboard and mouse statistics", settings_.input_stats_enabled, "st_tel", [this]() { set_input_stats(!settings_.input_stats_enabled); }},
        {L"", false, "", {}, [this](float l, float mid, float r) {
            const float bw = button_w(L"Calibrate…");
            draw_mid(L"Mouse sensor sensitivity", l, mid, r - bw - 90.0f, fmt_body_.Get(), kTextPrimary);
            draw_mid(std::to_wstring(static_cast<int>(std::round(settings_.mouse_cpi))) + L" DPI", r - bw - 90.0f, mid, r - bw - kGapItem, fmt_body_right_.Get(), kTextSecondary);
            draw_button(D2D1::RectF(r - bw, mid - kRowBtnH * 0.5f, r, mid + kRowBtnH * 0.5f), L"Calibrate…", "st_mcal", kBtn, [this]() { open_modal(ModalKind::CalibrateMouse); });
        }}};
    const std::vector<Row> data = {{L"", false, "", {}, [this](float l, float mid, float r) {
        const float bw = button_w(L"Delete All Data…");
        draw_two_lines(l, mid, r - bw - kGapItem, L"Local data", {}, kTextSecondary, L"Blocks, habits, shelves, limits, activity, and statistics");
        draw_button(D2D1::RectF(r - bw, mid - kRowTwoBtnH * 0.5f, r, mid + kRowTwoBtnH * 0.5f), L"Delete All Data…", "st_clr", kBtnDeleteSoft, [this]() {
            when_unlocked([this]() { open_modal(ModalKind::ConfirmClearData); });
        });
    }}};

    const float w = view.right - view.left;
    if (w < 1000.0f) {
        y = group(view.left, y, view.right, L"Planning", planning) + kGapCard;
        y = group(view.left, y, view.right, L"Window and Reminders", window) + kGapCard;
        y = group(view.left, y, view.right, L"Tracking and Limits", tracking) + kGapCard;
        return group(view.left, y, view.right, L"Data", data, kRowTwoH);
    }
    const float half = std::floor((w - kGapCard) * 0.5f);
    const float a = group(view.left, group(view.left, y, view.left + half, L"Planning", planning) + kGapCard, view.left + half, L"Data", data, kRowTwoH);
    const float b = group(view.right - half, group(view.right - half, y, view.right, L"Window and Reminders", window) + kGapCard, view.right, L"Tracking and Limits", tracking);
    return std::max(a, b);
}

} // namespace lucent::win
