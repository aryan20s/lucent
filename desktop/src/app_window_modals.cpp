#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

#include <cctype>
#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

constexpr Strictness kStrictLevels[3] = {Strictness::L1_Gentle, Strictness::L2_Focused, Strictness::L3_Lockdown};
constexpr TriggerType kHabitTriggers[3] = {TriggerType::PcUnlock, TriggerType::IdleReturn15m, TriggerType::AfterBlock};
constexpr int kBlockDurations[4] = {15, 25, 45, 60};
constexpr int kLimitMinutes[4] = {0, 15, 30, 60};
constexpr int kCheckinMinutes[5] = {0, 5, 10, 15, 30};
constexpr int kCpiPresets[6] = {400, 800, 1000, 1200, 1600, 3200};
constexpr double kCalRefInches[3] = {10.0 / 2.54, 8.56 / 2.54, 1.0};
constexpr int kGoalWindows[3] = {14, 20, 30};
constexpr int kGoalTargets[4] = {0, 60, 75, 85};
constexpr int kGoalBaselines[4] = {5, 15, 30, 45};
constexpr const wchar_t* kRuleBuckets[4] = {L"Work", L"Hobby", L"Fun", L"Mindless Drift"};

template <class T, size_t N>
int index_of(const T (&arr)[N], const T& v) noexcept {
    for (size_t i = 0; i < N; ++i) if (arr[i] == v) return static_cast<int>(i);
    return -1;
}

int parse_int_or(const std::wstring& s, int fallback) {
    try { return std::stoi(PlatformWin::to_utf8(s)); } catch (...) { return fallback; }
}

// Dialog form rhythm, shared by every dialog: label, 2 gap, control, 12 gap, next label.

// Dialog height for `content` below the title: top margin + title step + content + 20 gap + footer.
constexpr float dialog_h(float content, bool compact) noexcept {
    return 18.0f + kDlgTitleStep + content + (compact ? (12.0f + 48.0f) : (20.0f + 60.0f));
}

} // namespace

// ============================================================================
// DIALOG CHROME (KDE HIG: contrasting outline, field labels, live validation, right-aligned footer)
// ============================================================================

void AppWindow::draw_dialog_title(const DialogFrame& f, float y, std::wstring_view title, const char* close_id,
                                  float h, std::function<void()> on_close) {
    draw_text(title, D2D1::RectF(f.ml, y, f.mr - 36.0f, y + h), fmt_h1_.Get(), kTextPrimary);
    if (!on_close) on_close = [this]() { close_modal(); };
    draw_button(D2D1::RectF(f.mr - 28.0f, y, f.mr, y + h), L"×", close_id, 0, std::move(on_close));
}

float AppWindow::dialog_footer_top(const DialogFrame& f) const noexcept {
    return f.m.bottom - (f.compact ? 48.0f : 60.0f);
}

// Footer buttons sit 14 below the separator and 14 above the dialog edge (10 / 10 when compact).
D2D1_RECT_F AppWindow::dialog_footer_row(const DialogFrame& f) const noexcept {
    return f.compact ? D2D1::RectF(f.ml, f.m.bottom - 38.0f, f.mr, f.m.bottom - 10.0f)
                     : D2D1::RectF(f.ml, f.m.bottom - 46.0f, f.mr, f.m.bottom - 14.0f);
}

void AppWindow::draw_dialog_footer(const DialogFrame& f, std::initializer_list<DialogAction> actions) {
    const float fy = dialog_footer_top(f);
    brush_->SetColor(kSidebarBorder);
    dc_->DrawLine(D2D1::Point2F(f.m.left + 1.0f, fy), D2D1::Point2F(f.m.right - 1.0f, fy), brush_.Get(), 1.0f);

    constexpr float kGap = 8.0f;
    const D2D1_RECT_F row = dialog_footer_row(f);
    float total = 0.0f;
    for (const auto& a : actions) total += a.width;
    total += kGap * static_cast<float>(actions.size() > 0 ? actions.size() - 1 : 0);
    float x = row.right - total;
    for (const auto& a : actions) {
        draw_button(D2D1::RectF(x, row.top, x + a.width, row.bottom), a.label, a.id, a.style, a.on_click, a.enabled);
        if (a.enabled) footer_btn_hashes_.push_back(hash_cstr(a.id));
        x += a.width + kGap;
    }
}

AppWindow::DialogAction AppWindow::cancel_action(const char* id, const wchar_t* label, float width) {
    return DialogAction{label, id, 0, [this]() { close_modal(); }, width, true};
}

float AppWindow::begin_dialog_body(const DialogFrame& f, float top, float min_viewport, float& body_right) {
    modal_body_clip_ = D2D1::RectF(f.m.left + 4.0f, top, f.m.right - 4.0f, dialog_footer_top(f) - 4.0f);
    modal_viewport_h_ = std::max(min_viewport, modal_body_clip_.bottom - modal_body_clip_.top);
    // The scrollbar lives in the right margin, so content keeps the same right edge as the title and footer
    body_right = f.mr;
    dc_->PushAxisAlignedClip(modal_body_clip_, D2D1_ANTIALIAS_MODE_ALIASED);
    modal_clipping_hits_ = true;
    return modal_body_clip_.top + 2.0f - modal_scroll_y_;
}

void AppWindow::end_dialog_body(const DialogFrame& f, float start_y, float end_y, float bottom_pad) {
    modal_content_h_ = std::max(0.0f, (end_y - start_y) + bottom_pad);
    modal_clipping_hits_ = false;
    dc_->PopAxisAlignedClip();
    if (modal_content_h_ > modal_viewport_h_ + 2.0f) {
        modal_scrollbar_track_ = D2D1::RectF(f.m.right - 13.0f, modal_body_clip_.top, f.m.right - 8.0f, modal_body_clip_.bottom);
        draw_scroll_thumb(modal_scrollbar_track_, modal_scroll_y_, modal_content_h_, modal_viewport_h_, 24.0f,
                          dragging_modal_scrollbar_);
    } else {
        modal_scrollbar_track_ = D2D1::RectF(0, 0, 0, 0);
    }
}

// Each height is the dialog's own content (in the shared form rhythm) plus the shared chrome.
float AppWindow::modal_height(bool compact, float err_h) {
    // Composer: per-field steps (label + control + gap); compact windows use a tighter rhythm.
    const float lbl = compact ? 17.0f : kLabelStep;
    const float gap = compact ? 6.0f : kFormGap;
    const float field = lbl + (compact ? 28.0f : kFieldH) + gap;
    const float choice = lbl + (compact ? 24.0f : kChoiceH) + gap;
    const float sound = (compact ? 26.0f : 30.0f) + gap;
    const float tune_h = (190.0f + gap) * tune_modal_anim_;
    // Title row, then body (2 lead + rows + 4 tail + 4 clip margin), then the footer
    const float composer_chrome = compact ? (12.0f + 28.0f + 10.0f + 48.0f) : (18.0f + kDlgTitleStep + 10.0f + 60.0f);
    switch (modal_) {
    case ModalKind::NewBlock:
        // As tall as its content, measured while drawing (its rows come and go with the repeat and options)
        // Title row, then body (2 lead + content + 4 clip margin), then the footer
        return (compact ? (12.0f + 28.0f + 6.0f + 48.0f) : (18.0f + kDlgTitleStep + 6.0f + 60.0f)) +
               (modal_content_h_ > 0.0f ? modal_content_h_ : 540.0f);
    case ModalKind::NewHabit:
        return composer_chrome + field * (comp_habit_trigger_ == TriggerType::Clock ? 4.0f : 3.0f) + choice + sound + err_h + tune_h;
    case ModalKind::NewShelfItem:
        return 18.0f + kDlgTitleStep + 6.0f + 60.0f + (modal_content_h_ > 0.0f ? modal_content_h_ : 420.0f);
    case ModalKind::EditShelf:
        return dialog_h(kLabelStep * 2.0f + kFieldH + kFormGap + kChoiceH + kHintGap + kHintH, compact) + err_h;
    case ModalKind::EditCategoryRule:
        // As tall as its content, measured while drawing (match rows and the preview come and go)
        return 18.0f + kDlgTitleStep + 6.0f + (compact ? 48.0f : 60.0f) +
               (modal_content_h_ > 0.0f ? modal_content_h_ : 420.0f);
    case ModalKind::ShutdownRitual:
        return dialog_h(shutdown_show_sugg_ ? 72.0f : 56.0f, false);
    case ModalKind::EmergencyExit:
        // Fixed to the taller tab (reason field + last exit), so switching tabs never resizes the dialog
        return dialog_h(kLabelStep + kFieldH + kFormGap + 40.0f, false) + err_h;
    case ModalKind::CalibrateMouse:
        return dialog_h(kLabelStep * 2.0f + kChoiceH * 2.0f + 68.0f + kFieldH + kFormGap * 3.0f, compact) + err_h;
    case ModalKind::ConfirmClearData:
        return dialog_h(44.0f + kFormGap + kHintH, false);
    case ModalKind::ProgressGoals:
        return dialog_h(kLabelStep * 3.0f + kChoiceH * 3.0f + (kHintGap + kHintH) * 2.0f + kFormGap * 2.0f, false);
    case ModalKind::GuardAppeal:
        return dialog_h(52.0f + kFormGap + kLabelStep + kFieldH +
                        ((appeal_feedback_.empty() && !appeal_pending_) ? 0.0f : (kFormGap + kFieldH)), false);
    case ModalKind::BarrierTriage:
        // No footer: 22 bottom margin, matching the sides
        return 18.0f + kDlgTitleStep + 22.0f + 8.0f + kFieldH * 3.0f + 8.0f * 2.0f + 22.0f;
    case ModalKind::QuitLucent:
        return dialog_h(30.0f + kFieldH * 3.0f + kMediumSpacing * 2.0f, compact);
    case ModalKind::PauseBlock:
        return dialog_h(kLabelStep + kFieldH + kFormGap + kLabelStep + kChoiceH, compact) + err_h;
    default:                          return 250.0f;
    }
}

void AppWindow::draw_modal(float w, float h) {
    // Prevent background page fields/sliders/buttons from ever intercepting modal clicks or focus
    buttons_.clear();
    fields_.clear();
    sliders_.clear();
    footer_btn_hashes_.clear();

    const float alpha = std::clamp(modal_anim_, 0.0f, 1.0f);
    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    brush_->SetColor(rgba(2, 6, 14, 0.74f * alpha));
    if (modal_scrim_baked_) {
        dc_->FillRectangle(D2D1::RectF(0, 0, modal_scrim_split_x_, h), brush_.Get());
    } else {
        dc_->FillRectangle(D2D1::RectF(0, 0, w, h), brush_.Get());
    }
    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    buttons_.push_back(HitButton{D2D1::RectF(0, 0, w, h), hash_id("scrim", 5), [this]() { close_modal(); }, true});

    DialogFrame f;
    f.compact = (h < 520.0f);
    f.err = validate_active_modal();
    f.show_err = !f.err.empty() &&
        (modal_submit_attempted_ ||
         (modal_ == ModalKind::NewBlock && !in_block_time_.empty() && !in_block_title_.empty()) ||
         (modal_ == ModalKind::CalibrateMouse));

    const float mw = std::min(548.0f, w - 36.0f);
    const bool composer = (modal_ == ModalKind::NewBlock || modal_ == ModalKind::NewHabit);
    const float err_step = kErrH + ((f.compact && composer) ? 6.0f : kFormGap);
    const float mh = std::min(modal_height(f.compact, f.show_err ? err_step : 0.0f), h - 28.0f);
    const float slide = (1.0f - alpha) * 14.0f;
    f.m = D2D1::RectF(std::floor((w - mw) * 0.5f), std::floor((h - mh) * 0.5f + slide),
                      std::floor((w + mw) * 0.5f), std::floor((h + mh) * 0.5f + slide));
    f.ml = f.m.left + 22.0f;
    f.mr = f.m.right - 22.0f;
    f.top = f.m.top + 18.0f;
    modal_rect_ = f.m;

    fill_cached_grad_rrect(f.m, 14.0f, grad_modal_.Get());
    brush_->SetColor(rgba(186, 224, 255, 0.34f));
    dc_->DrawRoundedRectangle(inset_rrect(f.m, 14.0f, 1.25f), brush_.Get(), 1.25f);
    buttons_.push_back(HitButton{f.m, hash_id("modal_eat", 9), []() {}, true});

    switch (modal_) {
    case ModalKind::NewBlock:
    case ModalKind::NewHabit:         draw_modal_composer(f); break;
    case ModalKind::NewShelfItem:     draw_modal_shelf_item(f); break;
    case ModalKind::EditShelf:        draw_modal_shelf_list(f); break;
    case ModalKind::PauseBlock:       draw_modal_pause(f); break;
    case ModalKind::BarrierTriage:    draw_modal_barrier_triage(f); break;
    case ModalKind::ShutdownRitual:   draw_modal_shutdown(f); break;
    case ModalKind::EmergencyExit:    draw_modal_emergency_exit(f); break;
    case ModalKind::QuitLucent:       draw_modal_quit(f); break;
    case ModalKind::CalibrateMouse:   draw_modal_calibrate_mouse(f); break;
    case ModalKind::ConfirmClearData: draw_modal_confirm_clear(f); break;
    case ModalKind::EditCategoryRule: draw_modal_edit_category_rule(f); break;
    case ModalKind::ProgressGoals:    draw_modal_progress_goals(f); break;
    case ModalKind::GuardAppeal:      draw_modal_guard_appeal(f); break;
    case ModalKind::None:             break;
    }
    if (suggest_.open) draw_app_suggestions(h);
}

// ============================================================================
// DIALOGS
// ============================================================================

// ----------------------------------------------------------------------------
// Block composer: what the block is, when it runs and repeats, and how strict it is
// ----------------------------------------------------------------------------

namespace {

int parse_count(const std::wstring& s) {
    if (s.empty() || s.size() > 4) return -1;
    for (wchar_t c : s) if (c < L'0' || c > L'9') return -1;
    return std::stoi(s);
}

bool repeats_weekly(const RepeatRule& r) noexcept {
    return r.freq != RepeatFreq::None && r.interval == 1 && (r.freq == RepeatFreq::Weekly || r.freq == RepeatFreq::Daily);
}

} // namespace

RepeatRule AppWindow::composer_rule() const {
    RepeatRule r{};
    switch (comp_rep_kind_) {
    case 0: return r;
    case 1: r = RepeatRule::daily(); break;
    case 2: r = RepeatRule::weekly(0x3Eu); break;
    default: {
        const int n = parse_count(in_rep_every_);
        if (comp_rep_unit_ == 0) r = RepeatRule::daily(n);
        else if (comp_rep_unit_ == 1) r = RepeatRule::weekly(static_cast<uint8_t>(comp_rep_days_ & 0x7Fu), n);
        else r = RepeatRule::monthly_by(comp_rep_monthly_, n);
        break;
    }
    }
    if (comp_rep_end_ == 1) {
        r.end = RepeatEnd::Until;
        r.until = day_key(comp_until_);
    } else if (comp_rep_end_ == 2) {
        r.end = RepeatEnd::Count;
        r.count = parse_count(in_rep_count_);
    }
    return r;
}

int AppWindow::composer_start_min() const {
    const wchar_t* s = in_block_time_.data();
    size_t n = in_block_time_.size();
    while (n > 0 && (*s == L' ' || *s == L'\t')) { ++s; --n; }
    while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t')) { --n; }
    if (n < 4 || n > 5) return -1;
    size_t colon = 0;
    while (colon < n && s[colon] != L':') ++colon;
    if (colon == 0 || colon >= n - 1 || (n - colon - 1) != 2) return -1;
    int h = 0, m = 0;
    for (size_t i = 0; i < colon; ++i) {
        if (s[i] < L'0' || s[i] > L'9') return -1;
        h = h * 10 + (s[i] - L'0');
    }
    for (size_t i = colon + 1; i < n; ++i) {
        if (s[i] < L'0' || s[i] > L'9') return -1;
        m = m * 10 + (s[i] - L'0');
    }
    if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

int AppWindow::composer_duration() const {
    if (!comp_dur_custom_) return comp_dur_min_;
    const int n = parse_count(in_block_dur_);
    return (n >= 5 && n <= 480) ? n : -1;
}

void AppWindow::set_composer_duration(int minutes) {
    comp_dur_min_ = std::clamp(minutes, 5, 480);
    comp_dur_custom_ = std::find(std::begin(kBlockDurations), std::end(kBlockDurations), comp_dur_min_) == std::end(kBlockDurations);
    in_block_dur_ = std::to_wstring(comp_dur_min_);
}

void AppWindow::draw_duration_choices(float l, float y, float r, float h) {
    constexpr float dg = 6.0f;
    const float dw = (r - l - dg * 4.0f) / 5.0f;
    static constexpr const wchar_t* kDurLabels[4] = {L"15 min", L"25 min", L"45 min", L"60 min"};
    const char* dids[4] = {"md_0", "md_1", "md_2", "md_3"};
    float x = l;
    for (int i = 0; i < 4; ++i) {
        const bool on = !comp_dur_custom_ && comp_dur_min_ == kBlockDurations[i];
        draw_button(D2D1::RectF(x, y, x + dw, y + h), kDurLabels[i], dids[i], on ? 5 : 0, [this, i]() {
            comp_dur_custom_ = false;
            comp_dur_min_ = kBlockDurations[i];
            if (focused_field_ == TextFieldId::BlockDuration) focused_field_ = TextFieldId::None;
        });
        x += dw + dg;
    }
    const D2D1_RECT_F cr = D2D1::RectF(x, y, r, y + h);
    if (comp_dur_custom_) {
        draw_suffix_field(cr, TextFieldId::BlockDuration, in_block_dur_, L"min");
    } else {
        draw_button(cr, L"Custom", "md_c", 0, [this]() {
            comp_dur_custom_ = true;
            in_block_dur_ = std::to_wstring(comp_dur_min_);
            focused_field_ = TextFieldId::BlockDuration;
            select_all_text();
        });
    }
}

TaskBlock AppWindow::composer_preview() const {
    TaskBlock t{};
    t.id = editing_id_;
    t.repeat = composer_rule();
    t.start_date = day_key(comp_date_);
    const int st = composer_start_min();
    t.start_time = hhmm_of(std::max(0, st));
    t.duration_minutes = std::max(1, composer_duration());
    return t;
}

void AppWindow::set_composer_repeat_kind(int kind) {
    if (kind == 3 && comp_rep_kind_ != 3) {
        // Custom starts from what was chosen, so switching never loses the rhythm
        if (comp_rep_kind_ == 1) { comp_rep_unit_ = 0; in_rep_every_ = L"1"; }
        else if (comp_rep_kind_ == 2) { comp_rep_unit_ = 1; in_rep_every_ = L"1"; comp_rep_days_ = 0x3Eu; }
        else { comp_rep_unit_ = 1; in_rep_every_ = L"1"; comp_rep_days_ = static_cast<uint8_t>(1u << weekday_of(comp_date_)); }
    }
    comp_rep_kind_ = kind;
    if (focused_field_ == TextFieldId::RepeatEvery && kind != 3) focused_field_ = TextFieldId::None;
    request_redraw();
}

int64_t AppWindow::default_new_block_day() const {
    const int64_t today = local_day_of(now_epoch());
    if (page_ != NavPage::Schedule) return today;
    int64_t first = 0;
    int n = 0;
    cal_visible_range(first, n);
    if (today >= first && today < first + n) return today;
    if (cal_view_ == 2) {
        int y = 0, m = 0, d = 0;
        civil_from_days(cal_anchor_ == kNoDay ? today : cal_anchor_, y, m, d);
        return days_from_civil(y, m, 1);
    }
    return first;
}

void AppWindow::open_new_block(int64_t day, int start_min, int dur, int bucket, const std::wstring& title) {
    open_modal(ModalKind::NewBlock);
    comp_date_ = day;
    comp_until_ = day + 28;
    comp_rep_days_ = static_cast<uint8_t>(1u << weekday_of(day));
    in_block_title_ = title;
    in_block_time_ = to_wide(hhmm_of(start_min));
    set_composer_duration(dur);
    comp_bucket_ = std::clamp(bucket, 0, 2);
    comp_strict_ = (comp_bucket_ == 0) ? Strictness::L2_Focused : Strictness::L1_Gentle;
}

// Everything the item has is filled in and can be changed; the item itself stays on its shelf. It starts now,
// at the next 5 minutes.
void AppWindow::open_block_from(const ShelfItem& item) {
    if (in_tray_ || GetForegroundWindow() != hwnd_) restore_from_tray();
    const int64_t at = (now_epoch() + 299) / 300 * 300, day = local_day_of(at);
    open_new_block(day, static_cast<int>((at - local_epoch_at(day, 0)) / 60), item.est_minutes, static_cast<int>(item.bucket), to_wide(item.title));
    load_steps(item.tiny_action, item.steps);
    in_block_launch_ = to_wide(item.launch_target);
    select_all_text();
}

// The rule in words, its next days, and what it overlaps. Worked out only when an input changes.
void AppWindow::refresh_composer_hints() {
    const int64_t now_s = now_epoch();
    const int64_t today = local_day_of(now_s);
    const RepeatRule r = composer_rule();
    const int st = composer_start_min();
    const int du = composer_duration();
    CompHintKey key{};
    key.valid = true;
    key.st = st;
    key.du = du;
    key.freq = r.freq;
    key.interval = r.interval;
    key.weekdays = r.weekdays;
    key.monthly = r.monthly;
    key.end = r.end;
    key.until_day = (comp_rep_end_ == 1) ? comp_until_ : 0;
    key.count = r.count;
    key.comp_date = comp_date_;
    key.editing_id = editing_id_;
    key.data_gen = data_gen_;
    key.today = today;
    if (key == comp_hint_key_) return;
    comp_hint_key_ = std::move(key);
    comp_hint_summary_.clear();
    comp_hint_next_.clear();
    comp_hint_overlap_.clear();
    comp_hint_rule_error_ = false;

    const TaskBlock preview = composer_preview();
    std::string problem;
    if (r.freq != RepeatFreq::None) {
        problem = repeat_rule_problem(r, comp_date_);
        if (!problem.empty()) {
            comp_hint_summary_ = to_wide(problem);
            comp_hint_rule_error_ = true;
        } else {
            comp_hint_summary_ = to_wide(repeat_rule_label(r, comp_date_, today) + ".");
            std::string next;
            int64_t d = std::max(comp_date_, today);
            for (int k = 0; k < 3; ++k) {
                d = next_series_day(preview, d);
                if (d == kNoDay) break;
                next += (k ? ", " : "") + short_date(d, today);
                ++d;
            }
            comp_hint_next_ = to_wide(next.empty() ? std::string("This repeat has ended.") : "Next: " + next);
        }
    }
    if (st < 0 || du < 0 || !problem.empty()) return;

    // Overlaps over the next 120 days, grouped by block
    std::vector<int64_t> days;
    if (r.freq == RepeatFreq::None) {
        days.push_back(comp_date_);
    } else {
        const int64_t from = std::max(comp_date_, today);
        int64_t d = from;
        while (days.size() < 40) {
            d = next_series_day(preview, d);
            if (d == kNoDay || d > from + 120) break;
            days.push_back(d);
            ++d;
        }
    }
    struct Hit { size_t task; std::vector<int64_t> days; Occurrence o; };
    std::vector<Hit> hits;
    const int en = st + du;
    for (const int64_t d : days) {
        for (size_t ti = 0; ti < tasks_.size(); ++ti) {
            if (!editing_id_.empty() && tasks_[ti].id == editing_id_) continue;
            for (const Occurrence& o : occurrences_on(tasks_[ti], d, now_s)) {
                if (!(o.start_min < en && st < o.start_min + o.duration_min)) continue;
                auto h = std::find_if(hits.begin(), hits.end(), [&](const Hit& x) { return x.task == ti; });
                if (h == hits.end()) hits.push_back(Hit{ti, {d}, o});
                else if (h->days.back() != d) h->days.push_back(d);
            }
        }
    }
    if (hits.empty()) return;
    std::vector<std::string> parts;
    for (const Hit& h : hits) {
        const TaskBlock& other = tasks_[h.task];
        std::string when;
        if (h.days.size() == 1) {
            when = short_date(h.days.front(), today);
        } else if (!repeats_weekly(r) || !repeats_weekly(other.repeat)) {
            when = "from " + short_date(h.days.front(), today);
        } else {
            uint8_t m = 0;
            for (const int64_t d : h.days) m = static_cast<uint8_t>(m | (1u << weekday_of(d)));
            when = (m == 0x7Fu) ? "every day" : (m == 0x3Eu ? "weekdays" : weekday_list(m));
        }
        parts.push_back(other.title + " (" + when + ", " + span_text(h.o.start_min, h.o.duration_min) + ")");
    }
    std::string msg = "Overlaps " + parts[0];
    if (parts.size() > 1) msg += " and " + parts[1];
    if (parts.size() > 2) msg += " and " + std::to_string(parts.size() - 2) + " more";
    comp_hint_overlap_ = to_wide(msg + ".");
}

void AppWindow::draw_dropdown_button(D2D1_RECT_F r, std::wstring_view label, const char* id, std::function<void()> on_click) {
    const uint64_t hk = hash_cstr(id);
    const float hv = hover_amount(hk);
    draw_glass_well(r, false, kCornerRadius);
    if (hv > 0.01f) {
        brush_->SetColor(rgba(214, 238, 255, 0.06f * hv));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
    }
    draw_text(label, D2D1::RectF(r.left + 12.0f, r.top, r.right - 28.0f, r.bottom), fmt_body_.Get(), kTextPrimary);
    draw_text(L"▾", D2D1::RectF(r.right - 24.0f, r.top, r.right - 10.0f, r.bottom), fmt_small_.Get(), kTextMuted);
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), true});
}

void AppWindow::draw_suffix_field(D2D1_RECT_F r, TextFieldId id, std::wstring_view value, std::wstring_view suffix) {
    const bool foc = (focused_field_ == id);
    constexpr float rad = kCornerRadius;
    brush_->SetColor(kSegActiveBg);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
    brush_->SetColor(foc ? kFocusRing : kSegActiveRim);
    dc_->DrawRoundedRectangle(inset_rrect(r, rad, foc ? 1.4f : 1.1f), brush_.Get(), foc ? 1.4f : 1.1f);
    const float wn = value.empty() ? 0.0f : measure_text_w(value, fmt_body_bold_.Get());
    const float ws = measure_text_w(suffix, fmt_small_.Get());
    const float gx = std::floor((r.left + r.right - (wn + 4.0f + ws)) * 0.5f);
    const auto x_of = [&](size_t pos) { return pos == 0 ? gx : gx + measure_text_w(value.substr(0, pos), fmt_body_bold_.Get()); };
    const text_edit::State st = foc ? edit_state() : text_edit::State{0, 0};
    if (text_edit::has_selection(st)) {
        brush_->SetColor(rgba(84, 174, 255, 0.36f));
        dc_->FillRectangle(D2D1::RectF(x_of(text_edit::first(st)), r.top + 7.0f, x_of(text_edit::last(st)) + 1.0f, r.bottom - 7.0f), brush_.Get());
    }
    draw_text(value, D2D1::RectF(gx, r.top, gx + wn + 2.0f, r.bottom), fmt_body_bold_.Get(), kTextPrimary);
    if (foc && ((GetTickCount64() - caret_ms_) / 500ULL) % 2ULL == 0ULL) {
        brush_->SetColor(kTextPrimary);
        const float cy = (r.top + r.bottom) * 0.5f, x = x_of(st.caret) + 0.5f;
        dc_->DrawLine(D2D1::Point2F(x, cy - 7.0f), D2D1::Point2F(x, cy + 7.0f), brush_.Get(), 1.0f);
    }
    draw_text(suffix, D2D1::RectF(gx + wn + 4.0f, r.top, gx + wn + 4.0f + ws + 2.0f, r.bottom), fmt_small_.Get(), kTextPrimary);
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) fields_.push_back(HitField{hr, id});
}

float AppWindow::draw_inline_message_wrapped(float x, float y, float w, std::wstring_view msg, int severity) {
    const float th = measure_text_wrapped(msg, w - 24.0f, fmt_wrap_small_.Get());
    const float h = std::max(kErrH, th + 14.0f);
    const D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    D2D1_COLOR_F bg = rgba(68, 160, 255, 0.14f);
    D2D1_COLOR_F rim = rgba(130, 206, 255, 0.45f);
    if (severity == 1) { bg = kWarnBg; rim = kWarnRim; }
    else if (severity == 2) { bg = kNegBg; rim = kNegRim; }
    else if (severity == 3) { bg = kPosBg; rim = kPosRim; }
    brush_->SetColor(bg);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
    brush_->SetColor(rim);
    dc_->DrawRoundedRectangle(inset_rrect(r, kCornerRadius, 1.0f), brush_.Get(), 1.0f);
    draw_text_wrapped(msg, x + 12.0f, y + std::floor((h - th) * 0.5f), w - 24.0f, fmt_wrap_small_.Get(), kTextPrimary);
    return h;
}

void AppWindow::draw_modal_composer(const DialogFrame& f) {
    if (modal_ == ModalKind::NewHabit) { draw_modal_habit(f); return; }
    const bool compact = f.compact;
    const float ml = f.ml;
    const float ih = compact ? 28.0f : kFieldH;
    const float bh = compact ? 24.0f : kChoiceH;
    const float gap = compact ? 6.0f : kFormGap;
    const float lbl_h = compact ? 14.0f : kLabelH;
    const float lbl_gap = compact ? 3.0f : (kLabelStep - kLabelH);
    const float hint_h = compact ? 15.0f : kHintH;
    const float hint_gap = compact ? 3.0f : kHintGap;
    float cy = compact ? (f.m.top + 12.0f) : f.top;
    const bool is_edit = !editing_id_.empty();
    const int64_t now_s = now_epoch();
    const int64_t today = local_day_of(now_s);
    refresh_composer_hints();

    draw_dialog_title(f, cy, is_edit ? L"Edit Block" : L"New Block", "mc_x", compact ? 24.0f : 28.0f);
    cy += compact ? 28.0f : kDlgTitleStep;

    float br = f.mr;
    const float measured_before = modal_content_h_;
    const float body_start_y = begin_dialog_body(f, cy, 60.0f, br);
    cy = body_start_y;
    const auto label_at = [&](const wchar_t* text, float l, float r) {
        draw_text(text, D2D1::RectF(l, cy, r, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
    };

    label_at(L"Title", ml, br);
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTitle, in_block_title_, L"Study Physics, Ch. 4");
    cy += ih + gap;

    label_at(L"Description (optional)", ml, br);
    cy += lbl_h + lbl_gap;
    const float desc_h = wrapped_field_height(TextFieldId::BlockDescription, in_block_desc_, br - ml, ih);
    draw_text_input(D2D1::RectF(ml, cy, br, cy + desc_h), TextFieldId::BlockDescription, in_block_desc_, L"What it involves. Gemini reads it to judge apps and sites.");
    cy += desc_h + gap;

    label_at(L"Repeat", ml, br);
    cy += lbl_h + lbl_gap;
    draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"Once", L"Daily", L"Weekdays", L"Custom"}, comp_rep_kind_, "mrp_",
                   [this](int i) { set_composer_repeat_kind(i); });
    cy += bh + gap;

    if (comp_rep_kind_ == 3) {
        label_at(L"Repeat every", ml, br);
        cy += lbl_h + lbl_gap;
        draw_text_input(D2D1::RectF(ml, cy, ml + 64.0f, cy + ih), TextFieldId::RepeatEvery, in_rep_every_, L"1");
        const bool plural = in_rep_every_ != L"1";
        draw_segmented(D2D1::RectF(ml + 72.0f, cy, br, cy + ih),
                       {plural ? L"Days" : L"Day", plural ? L"Weeks" : L"Week", plural ? L"Months" : L"Month"},
                       comp_rep_unit_, "mru_", [this](int i) { comp_rep_unit_ = i; });
        cy += ih + gap;
        if (comp_rep_unit_ == 1) {
            label_at(L"On", ml, br);
            cy += lbl_h + lbl_gap;
            // Weekday toggles are multi-select, so they are independent toggle buttons rather than a segmented control
            static constexpr int kDayBits[7] = {1, 2, 3, 4, 5, 6, 0}; // Mon..Sun
            const char* dids7[7] = {"mrd_0", "mrd_1", "mrd_2", "mrd_3", "mrd_4", "mrd_5", "mrd_6"};
            constexpr float kDayGap = 6.0f;
            const float bw7 = (br - ml - kDayGap * 6.0f) / 7.0f;
            for (int i = 0; i < 7; ++i) {
                const uint8_t bit = static_cast<uint8_t>(1u << kDayBits[i]);
                const float x = ml + static_cast<float>(i) * (bw7 + kDayGap);
                draw_button(D2D1::RectF(x, cy, x + bw7, cy + bh), to_wide(weekday_short(kDayBits[i])), dids7[i],
                            (comp_rep_days_ & bit) ? 5 : 0, [this, bit]() { comp_rep_days_ = static_cast<uint8_t>(comp_rep_days_ ^ bit); });
            }
            cy += bh + gap;
        } else if (comp_rep_unit_ == 2) {
            // "The third Friday" and "the last Friday" depend on the first day
            if (!monthly_by_available(comp_rep_monthly_, comp_date_)) {
                if (comp_rep_monthly_ == MonthlyBy::NthWeekday && monthly_by_available(MonthlyBy::LastWeekday, comp_date_)) comp_rep_monthly_ = MonthlyBy::LastWeekday;
                else if (comp_rep_monthly_ == MonthlyBy::LastWeekday && monthly_by_available(MonthlyBy::NthWeekday, comp_date_)) comp_rep_monthly_ = MonthlyBy::NthWeekday;
                else comp_rep_monthly_ = MonthlyBy::DayOfMonth;
            }
            label_at(L"On", ml, br);
            cy += lbl_h + lbl_gap;
            MonthlyBy opts[3]{};
            int n_opts = 0;
            for (MonthlyBy by : {MonthlyBy::DayOfMonth, MonthlyBy::NthWeekday, MonthlyBy::LastWeekday}) {
                if (monthly_by_available(by, comp_date_)) opts[n_opts++] = by;
            }
            const char* mids[3] = {"mrm_0", "mrm_1", "mrm_2"};
            const float ow = (br - ml - 6.0f * static_cast<float>(n_opts - 1)) / static_cast<float>(n_opts);
            for (int i = 0; i < n_opts; ++i) {
                const float x = ml + static_cast<float>(i) * (ow + 6.0f);
                const MonthlyBy by = opts[i];
                draw_button(D2D1::RectF(x, cy, x + ow, cy + bh), to_wide(monthly_by_label(by, comp_date_)), mids[i],
                            comp_rep_monthly_ == by ? 5 : 0, [this, by]() { comp_rep_monthly_ = by; });
            }
            cy += bh + gap;
        }
    }

    if (comp_date_word_day_ != comp_date_ || comp_date_word_today_ != today) {
        comp_date_word_day_ = comp_date_;
        comp_date_word_today_ = today;
        comp_date_word_cache_ = to_wide(date_word(comp_date_, today));
    }
    if (comp_rep_kind_ == 0) {
        label_at(L"Date", ml, br);
        cy += lbl_h + lbl_gap;
        const D2D1_RECT_F dr = D2D1::RectF(ml, cy, br, cy + ih);
        draw_dropdown_button(dr, comp_date_word_cache_, "mc_date",
                             [this, dr]() { open_mini_month(MiniMonthTarget::FirstDay, comp_date_, dr); });
        if (mm_.open && mm_.target == MiniMonthTarget::FirstDay) mm_.anchor = dr;
        cy += ih + gap;
    } else {
        const float left_w = std::floor((br - ml - 12.0f) / 2.45f);
        const float rl = ml + left_w + 12.0f;
        label_at(L"First day", ml, ml + left_w);
        label_at(L"Ends", rl, br);
        cy += lbl_h + lbl_gap;
        const D2D1_RECT_F dr = D2D1::RectF(ml, cy, ml + left_w, cy + ih);
        draw_dropdown_button(dr, comp_date_word_cache_, "mc_date",
                             [this, dr]() { open_mini_month(MiniMonthTarget::FirstDay, comp_date_, dr); });
        if (mm_.open && mm_.target == MiniMonthTarget::FirstDay) mm_.anchor = dr;

        // Ends: Never | On Date (then the date) | After (then "N times")
        constexpr float eg = 6.0f;
        const float ew = br - rl - eg * 2.0f;
        const float w_never = std::floor(ew * 0.28f), w_until = std::floor(ew * 0.40f);
        float ex = rl;
        draw_button(D2D1::RectF(ex, cy, ex + w_never, cy + ih), L"Never", "mce_0", comp_rep_end_ == 0 ? 5 : 0, [this]() {
            comp_rep_end_ = 0;
            if (focused_field_ == TextFieldId::RepeatCount) focused_field_ = TextFieldId::None;
        });
        ex += w_never + eg;
        const D2D1_RECT_F ur = D2D1::RectF(ex, cy, ex + w_until, cy + ih);
        if (comp_rep_end_ == 1) {
            draw_button(ur, to_wide(day_month(comp_until_, today)) + L"  ▾", "mce_1", 5,
                        [this, ur]() { open_mini_month(MiniMonthTarget::UntilDay, comp_until_, ur); });
        } else {
            draw_button(ur, L"On Date", "mce_1", 0, [this, ur]() {
                comp_rep_end_ = 1;
                if (focused_field_ == TextFieldId::RepeatCount) focused_field_ = TextFieldId::None;
                if (comp_until_ < comp_date_) comp_until_ = comp_date_ + 28;
                open_mini_month(MiniMonthTarget::UntilDay, comp_until_, ur);
            });
        }
        if (mm_.open && mm_.target == MiniMonthTarget::UntilDay) mm_.anchor = ur;
        ex += w_until + eg;
        const D2D1_RECT_F ar = D2D1::RectF(ex, cy, br, cy + ih);
        if (comp_rep_end_ == 2) {
            draw_suffix_field(ar, TextFieldId::RepeatCount, in_rep_count_, in_rep_count_ == L"1" ? L"time" : L"times");
        } else {
            draw_button(ar, L"After", "mce_2", 0, [this]() {
                comp_rep_end_ = 2;
                focused_field_ = TextFieldId::RepeatCount;
                select_all_text();
            });
        }
        cy += ih + hint_gap;
        // The rule in words and its next days, or why it cannot be saved
        if (comp_hint_rule_error_) {
            cy += draw_inline_message_wrapped(ml, cy, br - ml, comp_hint_summary_, 2) + gap;
        } else {
            draw_text(comp_hint_summary_, D2D1::RectF(ml, cy, br, cy + hint_h), fmt_small_.Get(), kTextMuted);
            cy += hint_h;
            draw_text(comp_hint_next_, D2D1::RectF(ml, cy, br, cy + hint_h), fmt_small_.Get(), kTextMuted);
            cy += hint_h + gap;
        }
    }

    // Start time and duration
    constexpr float tw = 96.0f;
    const float dl = ml + tw + 12.0f;
    label_at(L"Start time", ml, ml + tw);
    label_at(L"Duration", dl, br);
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, ml + tw, cy + ih), TextFieldId::BlockTime, in_block_time_, L"19:00");
    draw_duration_choices(dl, cy, br, ih);
    cy += ih + hint_gap;
    {
        const int st = composer_start_min();
        const int du = composer_duration();
        if (st < 0) {
            cy += draw_inline_message_wrapped(ml, cy, br - ml, L"Use 24-hour time for the start, for example 19:00.", 2) + gap;
        } else if (du < 0) {
            cy += draw_inline_message_wrapped(ml, cy, br - ml, L"Set a duration from 5 to 480 min.", 2) + gap;
        } else {
            const int en = st + du;
            const int en_mod = ((en % (24 * 60)) + (24 * 60)) % (24 * 60);
            wchar_t ebuf[48]{};
            if (en >= 24 * 60) std::swprintf(ebuf, 48, L"Ends %02d:%02d the next day", en_mod / 60, en_mod % 60);
            else std::swprintf(ebuf, 48, L"Ends %02d:%02d", en_mod / 60, en_mod % 60);
            draw_text(ebuf, D2D1::RectF(ml, cy, br, cy + hint_h),
                      fmt_small_.Get(), kTextMuted);
            cy += hint_h;
            std::wstring warn = comp_hint_overlap_;
            const int now_min = static_cast<int>((now_s - local_epoch_at(today, 0)) / 60);
            if (warn.empty() && comp_rep_kind_ == 0 && comp_date_ == today && st < now_min) {
                warn = std::format(L"{:02d}:{:02d} has already passed today.", st / 60, st % 60);
            }
            if (!warn.empty()) cy += 4.0f + draw_inline_message_wrapped(ml, cy + 4.0f, br - ml, warn, 1);
            cy += gap;
        }
    }

    label_at(L"Category", ml, br);
    cy += lbl_h + lbl_gap;
    draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"Work", L"Hobby", L"Fun"}, comp_bucket_, "mb_", [this](int i) { comp_bucket_ = i; });
    cy += bh + gap;

    label_at(L"Strictness", ml, br - 30.0f);
    {
        const D2D1_RECT_F help_r = D2D1::RectF(br - 20.0f, cy - 2.0f, br, cy + lbl_h + 1.0f);
        strict_help_rect_ = clip_hit_rect(help_r);
        draw_button(help_r, L"?", "ms_hlp", strict_help_pinned_ ? 5 : 0, [this]() { strict_help_pinned_ = !strict_help_pinned_; });
    }
    cy += lbl_h + lbl_gap;
    draw_segmented(D2D1::RectF(ml, cy, br, cy + bh),
                   {strict_word(kStrictLevels[0]), strict_word(kStrictLevels[1]), strict_word(kStrictLevels[2])},
                   index_of(kStrictLevels, comp_strict_), "ms_", [this](int i) { comp_strict_ = kStrictLevels[i]; });
    cy += bh + hint_gap;
    // Inline help directly below Strictness (KDE HIG: never hide important explanation exclusively in hover tooltips)
    const wchar_t* strict_summary = L"Topmost reminder and contextual app & site guard during the block.";
    if (comp_strict_ == Strictness::L1_Gentle) strict_summary = L"Topmost reminder, warm pad chime, and 1-click open. No blocking.";
    else if (comp_strict_ == Strictness::L2_Focused && comp_bucket_ != 0) strict_summary = L"Topmost reminder. Blocks Mindless Drift: short videos & social feeds.";
    else if (comp_strict_ == Strictness::L3_Lockdown) strict_summary = L"App & site guard with no pausing. Only Emergency Exit ends it early.";
    draw_text(strict_summary, D2D1::RectF(ml, cy, br, cy + hint_h), fmt_small_.Get(), kTextMuted);
    cy += hint_h + gap;

    cy = draw_steps_editor(ml, cy, br, /*required=*/true);
    if (modal_submit_attempted_ && f.err == L"Write the first 5-minute step.") cy += draw_inline_message_wrapped(ml, cy, br - ml, f.err, 2) + gap;

    // More options: link, allowed apps and the reminder sound (KDE HIG progressive disclosure)
    {
        const D2D1_RECT_F dr = D2D1::RectF(ml - 6.0f, cy, br, cy + 30.0f);
        const uint64_t hk = hash_id("mc_more", 7);
        const float hv = hover_amount(hk);
        if (hv > 0.01f) {
            brush_->SetColor(rgba(214, 238, 255, 0.06f * hv));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(dr, 6.0f, 6.0f), brush_.Get());
        }
        draw_text(comp_more_open_ ? L"▾" : L"▸", D2D1::RectF(ml, cy, ml + 14.0f, cy + 30.0f), fmt_small_.Get(), kTextMuted);
        draw_text(L"More options", D2D1::RectF(ml + 18.0f, cy, br - 220.0f, cy + 30.0f), fmt_body_bold_.Get(), kTextSecondary);
        if (!comp_more_open_) {
            std::string sum;
            const auto add = [&](const std::string& s) { sum += (sum.empty() ? "" : ", ") + s; };
            if (!in_block_launch_.empty()) add("link");
            if (comp_strict_ != Strictness::L1_Gentle && rule_match::has_rules(rule_fields())) add("allowed apps");
            if (pad_tuned(comp_pad_)) add("tuned sound");
            if (!sum.empty()) sum[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(sum[0])));
            draw_text(to_wide(sum), D2D1::RectF(br - 216.0f, cy, br - 6.0f, cy + 30.0f), fmt_small_right_.Get(), kTextMuted);
        }
        const D2D1_RECT_F hr = clip_hit_rect(dr);
        if (hr.right > hr.left) {
            buttons_.push_back(HitButton{hr, hk, [this]() {
                comp_more_open_ = !comp_more_open_;
                if (comp_more_open_) load_rule_activity(); // the apps its fields suggest
                if (!comp_more_open_) {
                    tune_open_modal_ = false;
                    if (focused_field_ == TextFieldId::BlockLaunch || is_rule_field(focused_field_)) focused_field_ = TextFieldId::None;
                }
                animating_ = animations_enabled();
            }, true});
        }
        cy += 30.0f + (comp_more_open_ ? (compact ? 4.0f : 6.0f) : gap);
    }

    if (comp_more_open_) {
        label_at(L"Link or file to open (optional)", ml, br);
        cy += lbl_h + lbl_gap;
        draw_text_input(D2D1::RectF(ml, cy, br - 94.0f, cy + ih), TextFieldId::BlockLaunch, in_block_launch_, L"https://ocw.mit.edu or local file path");
        draw_button(D2D1::RectF(br - 86.0f, cy, br, cy + ih), L"Browse…", "mb_brw", 0, [this]() {
            const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
            if (!picked.empty()) in_block_launch_ = picked;
        });
        cy += ih + gap;

        if (comp_strict_ != Strictness::L1_Gentle) {
            cy = draw_rules_editor(ml, cy, br, FormRhythm{lbl_h, lbl_h + lbl_gap, ih, bh, gap});
        }

        const float snd_h = bh + 2.0f;
        draw_text(L"Reminder sound", D2D1::RectF(ml, cy, br - 196.0f, cy + snd_h), fmt_small_.Get(), kTextSecondary);
        draw_button(D2D1::RectF(br - 188.0f, cy, br - 84.0f, cy + snd_h), L"♪ Preview", "mc_pl", 0, [this]() { play_pad_preview(comp_pad_); });
        draw_button(D2D1::RectF(br - 76.0f, cy, br, cy + snd_h), tune_open_modal_ ? L"Tune ▴" : L"Tune ▾", "mc_tn", 0, [this]() {
            tune_open_modal_ = !tune_open_modal_;
            if (tune_open_modal_) modal_scroll_target_ += 196.0f;
            animating_ = animations_enabled();
        });
        cy += snd_h + gap;

        const float th = 190.0f * tune_modal_anim_;
        if (th > 4.0f) {
            const D2D1_RECT_F tr = D2D1::RectF(ml, cy, br, cy + th);
            const D2D1_RECT_F tr_clip = D2D1::RectF(tr.left - 2.0f, tr.top - 2.0f, tr.right + 2.0f, tr.bottom + 2.0f);
            dc_->PushAxisAlignedClip(tr_clip, D2D1_ANTIALIAS_MODE_ALIASED);
            draw_tune_panel(D2D1::RectF(tr.left, tr.top, tr.right, tr.top + 188.0f), comp_pad_, true);
            dc_->PopAxisAlignedClip();
            cy += th + gap * tune_modal_anim_;
        }
    }

    // A missing title (after trying to save) is told here; every other problem is told where it is.
    std::wstring bottom_err;
    if (modal_submit_attempted_ && text::trim_ascii(PlatformWin::to_utf8(in_block_title_)).empty()) {
        bottom_err = L"Enter a title for this block.";
    }
    if (!bottom_err.empty()) {
        cy += draw_inline_message_wrapped(ml, cy, br - ml, bottom_err, 2) + gap;
    }

    // Last row's gap + 4 tail + 4 clip margin = 20 above the footer
    end_dialog_body(f, body_start_y, cy, 4.0f);
    // The dialog is as tall as its content: draw again when the content height changed
    if (std::abs(modal_content_h_ - measured_before) > 0.5f) request_redraw();

    if (is_edit) {
        const D2D1_RECT_F row = dialog_footer_row(f);
        draw_button(D2D1::RectF(row.left, row.top, row.left + 88.0f, row.bottom), L"Delete", "mc_del", 6, [this]() {
            const auto ex = db_.get_task(editing_id_);
            close_modal();
            if (!ex) return;
            cal_clear_selection();
            const TaskBlock copy = *ex;
            delete_with_undo(to_wide(copy.title) + L" deleted",
                [this, id = copy.id]() { db_.delete_task(id); reload_cache(); },
                [this, copy]() { db_.upsert_task(copy); reload_cache(); });
        });
    }
    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Save Block", "mc_sv", 1, [this]() { submit_active_modal(); }, 124.0f, true},
        cancel_action("mc_cn"),
    });

    if (strict_help_pinned_ || strict_help_hovered_) draw_strictness_help(f);
    if (mm_.open && mm_.target != MiniMonthTarget::CalendarRange) {
        const D2D1_SIZE_F sz = dc_->GetSize();
        draw_mini_month(sz.width, sz.height);
    }
}

void AppWindow::draw_modal_habit(const DialogFrame& f) {
    const bool compact = f.compact;
    const float ml = f.ml;
    const float ih = compact ? 28.0f : kFieldH;
    const float bh = compact ? 24.0f : kChoiceH;
    const float gap = compact ? 6.0f : kFormGap;
    const float lbl_h = compact ? 14.0f : kLabelH;
    const float lbl_gap = compact ? 3.0f : (kLabelStep - kLabelH);
    float cy = compact ? (f.m.top + 12.0f) : f.top;

    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_edit ? L"Edit Habit" : L"New Habit", "mc_x", compact ? 24.0f : 28.0f);
    cy += compact ? 28.0f : kDlgTitleStep;

    float br = f.mr;
    const float body_start_y = begin_dialog_body(f, cy, 60.0f, br);
    cy = body_start_y;
    const auto label = [&](const wchar_t* text) {
        draw_text(text, D2D1::RectF(ml, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
    };

    label(L"Habit title");
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTitle, in_block_title_, L"Drink water and stretch");
    cy += ih + gap;

    label(L"Trigger event");
    cy += lbl_h + lbl_gap;
    draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"System Unlock", L"Idle 15 min", L"After Block"},
                   index_of(kHabitTriggers, comp_habit_trigger_), "mh_",
                   [this](int i) { comp_habit_trigger_ = kHabitTriggers[i]; });
    cy += bh + gap;

    // A habit saved with a clock time keeps it until another trigger is picked. A bad one is told beside it.
    const bool bad_time = f.show_err && comp_habit_trigger_ == TriggerType::Clock && !in_block_title_.empty() && composer_start_min() < 0;
    if (comp_habit_trigger_ == TriggerType::Clock) {
        label(L"Every day at");
        cy += lbl_h + lbl_gap;
        draw_text_input(D2D1::RectF(ml, cy, ml + 96.0f, cy + ih), TextFieldId::BlockTime, in_block_time_, L"19:00");
        if (bad_time) draw_inline_message(D2D1::RectF(ml + 96.0f + kFormGap, cy, br, cy + ih), f.err, 2);
        cy += ih + gap;
    }

    label(L"First 5-minute step");
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTiny, in_block_tiny_, L"Fill the bottle");
    cy += ih + gap;

    label(L"Link or file to open (optional)");
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, br - 94.0f, cy + ih), TextFieldId::BlockLaunch, in_block_launch_, L"https://ocw.mit.edu or local file path");
    draw_button(D2D1::RectF(br - 86.0f, cy, br, cy + ih), L"Browse…", "mb_brw", 0, [this]() {
        const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
        if (!picked.empty()) in_block_launch_ = picked;
    });
    cy += ih + gap;

    const float snd_h = bh + 2.0f;
    draw_text(L"Reminder sound", D2D1::RectF(ml, cy, br - 196.0f, cy + snd_h), fmt_small_.Get(), kTextSecondary);
    draw_button(D2D1::RectF(br - 188.0f, cy, br - 84.0f, cy + snd_h), L"♪ Preview", "mc_pl", 0, [this]() { play_pad_preview(comp_pad_); });
    draw_button(D2D1::RectF(br - 76.0f, cy, br, cy + snd_h), tune_open_modal_ ? L"Tune ▴" : L"Tune ▾", "mc_tn", 0, [this]() {
        tune_open_modal_ = !tune_open_modal_;
        if (tune_open_modal_) modal_scroll_target_ += 196.0f;
        animating_ = animations_enabled();
    });
    cy += snd_h + gap;

    if (f.show_err && !bad_time) {
        draw_inline_message(D2D1::RectF(ml, cy, br, cy + kErrH), f.err, 2);
        cy += kErrH + gap;
    }

    const float th = 190.0f * tune_modal_anim_;
    if (th > 4.0f) {
        const D2D1_RECT_F tr = D2D1::RectF(ml, cy, br, cy + th);
        const D2D1_RECT_F tr_clip = D2D1::RectF(tr.left - 2.0f, tr.top - 2.0f, tr.right + 2.0f, tr.bottom + 2.0f);
        dc_->PushAxisAlignedClip(tr_clip, D2D1_ANTIALIAS_MODE_ALIASED);
        draw_tune_panel(D2D1::RectF(tr.left, tr.top, tr.right, tr.top + 188.0f), comp_pad_, true);
        dc_->PopAxisAlignedClip();
        cy += th + gap * tune_modal_anim_;
    }

    end_dialog_body(f, body_start_y, cy, 4.0f);

    if (is_edit) {
        const D2D1_RECT_F row = dialog_footer_row(f);
        draw_button(D2D1::RectF(row.left, row.top, row.left + 88.0f, row.bottom), L"Delete", "mc_del", 6, [this]() {
            HabitTrigger copy{};
            bool found = false;
            for (const auto& h : habits_) {
                if (h.id == editing_id_) { copy = h; found = true; break; }
            }
            close_modal();
            if (!found) return;
            delete_with_undo(to_wide(copy.title) + L" deleted",
                [this, id = copy.id]() { db_.delete_habit(id); reload_cache(); },
                [this, copy]() { db_.upsert_habit(copy); reload_cache(); });
        });
    }
    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Save Habit", "mc_sv", 1, [this]() { submit_active_modal(); }, 124.0f, true},
        cancel_action("mc_cn"),
    });
}

// Contextual Help popover for Strictness (? button — clickable & hoverable, KDE HIG ContextualHelpButton pattern)
void AppWindow::draw_strictness_help(const DialogFrame& f) {
    const D2D1_RECT_F anchor = strict_help_rect_;
    if (anchor.right <= anchor.left) return;
    const int sel_idx = std::max(0, index_of(kStrictLevels, comp_strict_));
    // Each level adds one capability on top of the previous: level i enables the first i + 2 items.
    const wchar_t* items[4] = {
        L"Topmost reminder & warm pad chime",
        L"1-click target open & 5-minute start",
        L"Contextual app & site guard",
        L"No pausing or finishing early"
    };
    const wchar_t* titles[3] = {L"Gentle", L"Focused", L"Lockdown"};

    const D2D1_RECT_F& m = f.m;
    const float pop_w = 278.0f;
    const float pop_h = 114.0f;
    const float px = std::clamp(anchor.right - pop_w, m.left + 12.0f, m.right - pop_w - 12.0f);
    const bool place_below = (anchor.bottom + pop_h + 10.0f <= m.bottom);
    const float py = place_below ? (anchor.bottom + 8.0f) : (anchor.top - pop_h - 8.0f);
    D2D1_RECT_F pop = D2D1::RectF(std::floor(px), std::floor(py), std::floor(px + pop_w), std::floor(py + pop_h));

    strict_help_pop_rect_ = pop; // a pinned popover eats clicks (see on_mouse_down)

    brush_->SetColor(rgba(2, 6, 14, 0.52f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pop.left + 2.0f, pop.top + 4.0f, pop.right + 2.0f, pop.bottom + 4.0f), 10.0f, 10.0f), brush_.Get());

    fill_cached_grad_rrect(pop, 10.0f, grad_modal_.Get());
    brush_->SetColor(kSegActiveRim);
    dc_->DrawRoundedRectangle(inset_rrect(pop, 10.0f, 1.1f), brush_.Get(), 1.1f);

    draw_text(titles[sel_idx], D2D1::RectF(pop.left + 12.0f, pop.top + 8.0f, pop.right - 12.0f, pop.top + 26.0f), fmt_mono_.Get(), kAccentCyan);
    float iy = pop.top + 28.0f;
    for (int k = 0; k < 4; ++k) {
        const bool on = k < sel_idx + 2;
        // Focused judges everything in Work blocks only
        const wchar_t* item = k == 2 && sel_idx == 1 && comp_bucket_ != 0 ? L"Blocks short videos & social feeds" : items[k];
        draw_text(on ? L"✓" : L"×", D2D1::RectF(pop.left + 12.0f, iy, pop.left + 28.0f, iy + 19.0f),
                  fmt_mono_.Get(), on ? kAccentMint : kTextMuted);
        draw_text(item, D2D1::RectF(pop.left + 28.0f, iy, pop.right - 12.0f, iy + 19.0f),
                  fmt_small_.Get(), on ? kTextPrimary : kTextMuted);
        iy += 19.5f;
    }
}

void AppWindow::draw_modal_shelf_list(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    const Shelf* editing = shelf_list(editing_shelf_list());
    draw_dialog_title(f, cy, editing ? L"Edit Shelf" : L"Add Shelf", "sl_x");
    cy += kDlgTitleStep;

    draw_text(L"Shelf name", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::ShelfName, in_shelf_name_, L"To-Read");
    cy += kFieldH + kFormGap;
    draw_text(L"Time on its items counts as", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"Work", L"Hobby", L"Fun"}, comp_shelf_bucket_, "slb_",
                   [this](int i) { comp_shelf_bucket_ = i; });
    cy += kChoiceH + kHintGap;
    if (editing) {
        const auto n = std::count_if(shelves_.begin(), shelves_.end(), [&](const ShelfItem& i) { return i.shelf == editing->id; });
        if (n > 0) draw_text(L"Deleting this shelf also deletes its " + (n == 1 ? std::wstring(L"item.") : std::to_wstring(n) + L" items."),
                             D2D1::RectF(ml, cy, mr, cy + kHintH), fmt_small_.Get(), kTextMuted);
    }
    cy += kHintH + kFormGap;
    if (f.show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);

    draw_dialog_footer(f, {
        {editing ? L"Save Changes" : L"Add Shelf", "sl_sv", 1, [this]() { submit_active_modal(); }, 124.0f, true},
        cancel_action("sl_cn"),
    });
    if (editing) {
        const D2D1_RECT_F fr = dialog_footer_row(f);
        draw_button(D2D1::RectF(fr.left, fr.top, fr.left + 80.0f, fr.bottom), L"Delete", "sl_del", 6, [this, s = *editing]() {
            close_modal();
            delete_shelf_list(s);
        });
        footer_btn_hashes_.push_back(hash_cstr("sl_del"));
    }
}

void AppWindow::draw_modal_shelf_item(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_edit ? L"Edit Shelf Item" : L"Add Shelf Item", "ms_x");
    cy += kDlgTitleStep;

    // As tall as its content; with many steps it scrolls
    float body_r = f.mr;
    const float measured_before = modal_content_h_;
    const float body_top = begin_dialog_body(f, cy, 60.0f, body_r);
    cy = body_top;
    draw_text(L"Shelf", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    cy = draw_shelf_choices(ml, cy, mr, kChoiceH, comp_shelf_id_, "msk_", [this](int id) { comp_shelf_id_ = id; }) + kFormGap;

    draw_text(L"Title", D2D1::RectF(ml, cy, mr - 118.0f, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    draw_text(L"Progress", D2D1::RectF(mr - 110.0f, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr - 118.0f, cy + kFieldH), TextFieldId::ShelfTitle, in_shelf_title_, L"Title of show, game, hobby, or task");
    draw_text_input(D2D1::RectF(mr - 110.0f, cy, mr, cy + kFieldH), TextFieldId::ShelfProgress, in_shelf_progress_, L"Ep 1");
    cy += kFieldH + kFormGap;

    draw_text(L"Duration", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_duration_choices(ml, cy, mr, kChoiceH);
    cy += kChoiceH + kFormGap;
    const bool dur_err = f.show_err && composer_duration() < 0 && f.err == L"Set a duration from 5 to 480 min."; // told where it is
    if (dur_err) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);
        cy += kErrH + kFormGap;
    }

    const Shelf* on = shelf_list(comp_shelf_id_);
    const bool work = on && on->bucket == LifeBucket::Work; // something to do has a first step and may be due
    cy = draw_steps_editor(ml, cy, mr, /*required=*/work);
    const bool step_err = f.show_err && f.err == L"Write the first 5-minute step."; // told where it is
    if (step_err) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);
        cy += kErrH + kFormGap;
    }
    if (work) {
        const int64_t today = local_day_of(now_epoch());
        const std::string d0 = day_key(today), d1 = day_key(today + 1);
        int64_t due = 0;
        const bool dated = parse_day_key(comp_due_day_, due) && comp_due_day_ != d0 && comp_due_day_ != d1;
        draw_text(L"Due", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
        const float dw = (mr - ml - 18.0f) / 4.0f;
        const auto at = [&](int i) { return D2D1::RectF(ml + static_cast<float>(i) * (dw + 6.0f), cy, ml + static_cast<float>(i) * (dw + 6.0f) + dw, cy + kChoiceH); };
        draw_button(at(0), L"None", "msd_0", comp_due_day_.empty() ? 5 : 0, [this]() { comp_due_day_.clear(); });
        draw_button(at(1), L"Today", "msd_1", comp_due_day_ == d0 ? 5 : 0, [this, d0]() { comp_due_day_ = d0; });
        draw_button(at(2), L"Tomorrow", "msd_2", comp_due_day_ == d1 ? 5 : 0, [this, d1]() { comp_due_day_ = d1; });
        const D2D1_RECT_F pr = at(3);
        draw_button(pr, dated ? to_wide(day_month(due, today)) + L"  ▾" : std::wstring(L"On Date  ▾"), "msd_3", dated ? 5 : 0,
                    [this, pr, day = dated ? due : today]() { open_mini_month(MiniMonthTarget::DueDay, day, pr); });
        if (mm_.open && mm_.target == MiniMonthTarget::DueDay) mm_.anchor = pr;
        cy += kChoiceH + kFormGap;
    }
    draw_text(L"Link or file to open (optional)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr - 94.0f, cy + kFieldH), TextFieldId::ShelfLaunch, in_shelf_launch_, L"Web link or local file path");
    draw_button(D2D1::RectF(mr - 86.0f, cy, mr, cy + kFieldH), L"Browse…", "ms_brw", 0, [this]() {
        const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
        if (!picked.empty()) in_shelf_launch_ = picked;
    });
    cy += kFieldH + kFormGap;
    if (f.show_err && !step_err && !dur_err) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);
        cy += kErrH + kFormGap;
    }
    end_dialog_body(f, body_top, cy, 4.0f);
    if (std::abs(modal_content_h_ - measured_before) > 0.5f) request_redraw();

    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Add Item", "ms_sv", 1, [this]() { submit_active_modal(); }, 124.0f, true},
        cancel_action("ms_cn"),
    });
    if (mm_.open && mm_.target == MiniMonthTarget::DueDay) {
        const D2D1_SIZE_F sz = dc_->GetSize();
        draw_mini_month(sz.width, sz.height);
    }
}

void AppWindow::draw_modal_pause(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Pause Block", "pb_x");
    cy += kDlgTitleStep;
    draw_text(L"Next step, to pick this up again", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::PauseNote, in_pause_note_, L"Solve problem 4"); cy += kFieldH + kFormGap;
    static constexpr int kPauses[4] = {5, 10, 15, 30};
    draw_text(L"Remind after", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"5 min", L"10 min", L"15 min", L"30 min"}, index_of(kPauses, pause_minutes_), "pb_m",
                   [this](int i) { pause_minutes_ = kPauses[i]; });
    cy += kChoiceH + kFormGap;
    if (f.show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);
    draw_dialog_footer(f, {
        {L"Pause", "pb_ok", 1, [this]() { submit_active_modal(); }, 116.0f},
        cancel_action("pb_cn"),
    });
}

void AppWindow::draw_modal_barrier_triage(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Adjust Block", "bt_x");
    cy += kDlgTitleStep;
    if (const auto t = std::find_if(tasks_.begin(), tasks_.end(), [&](const TaskBlock& b) { return b.id == adjust_task_id_; });
        !adjust_task_id_.empty() && t != tasks_.end()) {
        // Opened by a second delay: nothing of this block runs yet, so it can start shorter
        draw_text(L"Delayed twice: " + to_wide(t->title), D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_small_.Get(), kTextSecondary); cy += 30.0f;
        const auto start_for = [this, id = t->id, launch = t->launch_target](int secs) {
            close_modal();
            start_session([this, id, secs]() {
                if (!sched_.start_task(id, false, now_epoch())) return false;
                sched_.session().remaining_seconds = sched_.session().total_seconds = secs;
                return true;
            }, launch);
            refresh_sightline();
        };
        draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Start a 10-Minute Step", "bt1", 1, [start_for]() { start_for(600); });
        cy += kFieldH + 8.0f;
        draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Start a 20-Minute Sprint", "bt3", 0, [start_for]() { start_for(1200); });
        cy += kFieldH + 8.0f;
        draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Keep the Delay", "bt2", 0, [this]() { close_modal(); });
        return;
    }
    draw_text(L"Time already spent still counts.", D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_small_.Get(), kTextSecondary); cy += 30.0f;
    auto shrink_to = [this](int secs) {
        sched_.session().remaining_seconds = secs;
        sched_.session().total_seconds = secs;
        sched_.session().running = true;
        close_modal();
        refresh_sightline();
    };
    draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Shrink to 10-Minute Step", "bt1", 1, [shrink_to]() { shrink_to(600); });
    cy += kFieldH + 8.0f;
    draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Switch to 20-Minute Sprint", "bt3", 0, [shrink_to]() { shrink_to(1200); });
    cy += kFieldH + 8.0f;
    draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Pause Block…", "bt2", 0, [this]() {
        close_modal();
        open_pause();
    });
}

void AppWindow::draw_modal_shutdown(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    if (!shutdown_show_sugg_) {
        draw_dialog_title(f, cy, L"Park & Close", "sd_x");
        cy += kDlgTitleStep;
        if (park_count_gen_ != data_gen_) { // counted once, not every frame
            park_count_gen_ = data_gen_;
            park_count_ = sched_.count_unfinished_work(now_epoch());
        }
        const int open_cnt = park_count_;
        draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 56.0f), false, kCornerRadius);
        const bool costs = parking_costs_a_day();
        const std::wstring msg = costs && days_off_.left == 0
            ? L"No work yet today and no days off left. " + next_day_off_text() + L"."
            : costs ? L"No work yet today, so this takes 1 of " + std::to_wstring(days_off_.left) + (days_off_.left == 1 ? L" day off." : L" days off.")
            : (open_cnt == 0)
            ? L"Nothing to move. Repeating blocks still remind this evening."
            : (std::to_wstring(open_cnt) + (open_cnt == 1 ? L" unfinished work block" : L" unfinished work blocks") + L" will move to tomorrow.");
        draw_text(msg, D2D1::RectF(ml + 14.0f, cy, mr - 14.0f, cy + 56.0f), fmt_body_.Get(), kTextSecondary);

        draw_dialog_footer(f, {
            {costs ? L"Take Day Off" : L"Enter Off-Duty Mode", "sd_go", 1, [this]() {
                const int64_t now_s = now_epoch();
                if (parking_costs_a_day()) {
                    close_modal();
                    take_day_off();
                    return;
                }
                sched_.stop_active(now_s, /*log_partial=*/true);
                sched_.park_work(now_s);
                if (!settings_.off_duty) {
                    db_.add_milestone_event(MilestoneEvent{
                        0, sched_.day_bucket(now_s), now_s, "off_duty", "Off-Duty Mode", ""
                    });
                }
                settings_.off_duty = true;
                settings_.off_duty_day = sched_.day_bucket(now_s);
                persist_settings();
                reload_cache();
                play_pad_preview(settings_.default_pad);
                if (sched_.pick_free_time_suggestion(true, 60, suggestion_idx_).has_value()) shutdown_show_sugg_ = true;
                else close_modal();
            }, 170.0f, !costs || days_off_.left > 0},
            cancel_action("sd_cn"),
        });
        return;
    }

    auto close_sugg = [this]() { shutdown_show_sugg_ = false; close_modal(); };
    auto pick = sched_.pick_free_time_suggestion(true, 60, suggestion_idx_);
    draw_dialog_title(f, cy, L"Optional Activity", "sde_x", 28.0f, close_sugg);
    cy += kDlgTitleStep;
    if (pick.has_value()) {
        draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 72.0f), true, kCornerRadius);
        if (!pick->progress_cursor.empty()) {
            const float pw = std::clamp(static_cast<float>(pick->progress_cursor.size()) * 7.2f + 18.0f, 48.0f, 92.0f);
            draw_text(to_wide(pick->title), D2D1::RectF(ml + 14.0f, cy + 10.0f, mr - pw - 22.0f, cy + 36.0f), fmt_h2_.Get(), kTextPrimary);
            draw_pill(D2D1::RectF(mr - pw - 14.0f, cy + 13.0f, mr - 14.0f, cy + 33.0f),
                      to_wide(pick->progress_cursor), rgba(84, 174, 255, 0.16f), kAccentCyan);
        } else {
            draw_text(to_wide(pick->title), D2D1::RectF(ml + 14.0f, cy + 10.0f, mr - 14.0f, cy + 36.0f), fmt_h2_.Get(), kTextPrimary);
        }
        draw_text(to_wide(std::to_string(pick->est_minutes) + " min"),
                  D2D1::RectF(ml + 14.0f, cy + 40.0f, ml + 72.0f, cy + 62.0f), fmt_mono_.Get(), kTextMuted);
        if (!pick->tiny_action.empty()) {
            draw_text(to_wide(pick->tiny_action),
                      D2D1::RectF(ml + 74.0f, cy + 40.0f, mr - 14.0f, cy + 62.0f), fmt_small_.Get(), kTextSecondary);
        }

        const D2D1_RECT_F row = dialog_footer_row(f);
        draw_button(D2D1::RectF(ml, row.top, ml + 96.0f, row.bottom), L"↻ Another", "sde_nx", 0, [this]() { ++suggestion_idx_; });
        draw_dialog_footer(f, {
            {L"Create Block…", "sde_go", 1, [this, item = *pick]() {
                shutdown_show_sugg_ = false; close_modal();
                open_block_from(item);
            }, 124.0f},
            {L"Close", "sde_ch", 0, close_sugg, 96.0f},
        });
    } else {
        draw_dialog_footer(f, {{L"Close", "sde_ch", 0, close_sugg, 96.0f}});
    }
}

void AppWindow::draw_modal_emergency_exit(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_text(L"Emergency Exit", D2D1::RectF(ml, cy, mr - 200.0f, cy + 28.0f), fmt_h1_.Get(), kTextPrimary);
    draw_segmented(D2D1::RectF(mr - 196.0f, cy, mr, cy + kChoiceH), {L"Utility Access", L"Full Exit"}, exit_tab_, "ex_t",
                   [this](int i) {
        exit_tab_ = i;
        focused_field_ = (i == 1) ? TextFieldId::ExitReason : TextFieldId::None;
    }, 6.0f, {100.0f, 90.0f});
    cy += kDlgTitleStep;

    if (exit_tab_ == 0) {
        draw_text(L"Temporary 30-minute utility access", D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_h2_.Get(), kAccentCyan); cy += 24.0f;
        draw_text(L"Allows calls, email, maps, transit, and banking while keeping entertainment locked.", D2D1::RectF(ml, cy, mr, cy + 24.0f), fmt_small_.Get(), kTextSecondary); cy += 24.0f + kFormGap;
        if (utility_unlock_until_epoch_ > now_epoch()) {
            const int rem_m = std::max(1, static_cast<int>((utility_unlock_until_epoch_ - now_epoch() + 59) / 60));
            draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Already active (" + std::to_wstring(rem_m) + L" min remaining)", 3);
        }
        draw_dialog_footer(f, {
            {L"Unlock for 30 min", "ex_go0", 1, [this]() {
                utility_unlock_until_epoch_ = now_epoch() + 1800;
                close_modal();
            }, 160.0f},
            cancel_action("ex_c"),
        });
        return;
    }

    // Opened by something the running block does not allow: say what has to end first
    const std::wstring first = (after_exit_ && sched_.session().active) ? L"End “" + to_wide(sched_.session().title) + L"” first. " : L"";
    draw_text(first + L"Reason (saved to Coach Digest)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::ExitReason, in_exit_reason_, L"Brief note on why the session ended early"); cy += kFieldH + kFormGap;
    if (f.show_err) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);
        cy += kErrH + kFormGap;
    }
    if (!exits_.empty()) {
        draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 40.0f), false, kCornerRadius);
        draw_text(to_wide(exits_.front().timestamp),
                  D2D1::RectF(ml + kRowPadX, cy, ml + 120.0f, cy + 40.0f), fmt_mono_.Get(), kTextMuted);
        draw_text(to_wide(exits_.front().justification),
                  D2D1::RectF(ml + 124.0f, cy, mr - kRowPadX, cy + 40.0f), fmt_small_.Get(), kTextSecondary);
    }
    const bool can_exit = f.err.empty();
    draw_dialog_footer(f, {
        {L"End Active Block", "ex_gof", 3, [this]() { submit_active_modal(); }, 142.0f, can_exit},
        cancel_action("ex_c"),
    });
}

void AppWindow::draw_modal_quit(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Quit Lucent", "ql_x");
    cy += kDlgTitleStep;
    draw_text(L"Reminders, limits and blocking stop until Lucent reopens.", D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_small_.Get(), kTextSecondary); cy += 30.0f;

    const auto reopens = [](int64_t at) {
        const std::time_t t = static_cast<std::time_t>(at);
        std::tm tm{};
        localtime_s(&tm, &t);
        return std::format(L"Reopens at {:02}:{:02}. ", tm.tm_hour, tm.tm_min);
    };
    const auto row = [&](const wchar_t* label, const char* id, const std::wstring& note, bool allowed, std::function<void()> go) {
        draw_button(D2D1::RectF(ml, cy, ml + 128.0f, cy + kFieldH), label, id, 0, std::move(go), allowed);
        draw_text(note, D2D1::RectF(ml + 142.0f, cy, mr, cy + kFieldH), fmt_small_.Get(), kTextMuted);
        cy += kFieldH + kMediumSpacing;
    };
    const int64_t now_s = now_epoch();
    const int hours = hour_quits_left(settings_, sched_.day_bucket(now_s));
    row(L"For 1 Hour", "ql_1h", hours > 0 ? reopens(now_s + 3600) + std::to_wstring(hours) + L" of " + std::to_wstring(kHourQuitsPerDay) + L" left today" : L"Used twice today", hours > 0, [this]() { quit_for(false); });
    const int left = days_off_.left;
    row(L"Until Tomorrow", "ql_day",
        on_day_off() ? reopens(next_reset_s()) + L"Today is a day off already"
        : left > 0 ? reopens(next_reset_s()) + L"Takes 1 of " + std::to_wstring(left) + (left == 1 ? L" day off" : L" days off")
        : L"No days off left. " + next_day_off_text(), on_day_off() || left > 0, [this]() { quit_for(true); });
    row(L"Restart", "ql_again", new_version_.ready() ? L"A new version is ready. Comes back at once" : L"Comes back at once, and a running block goes on", true, [this]() { restart(); });

    draw_dialog_footer(f, {
        {L"Hide to Tray", "ql_tray", 1, [this]() {
            close_modal();
            hide_to_tray();
        }, 128.0f},
        cancel_action("ql_cn"),
    });
}

void AppWindow::draw_modal_calibrate_mouse(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Calibrate Mouse Sensitivity", "cm_x");
    cy += kDlgTitleStep;

    draw_text(L"Common presets (DPI)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"400", L"800", L"1000", L"1200", L"1600", L"3200"},
                   index_of(kCpiPresets, parse_int_or(in_mouse_cpi_, 800)), "cp_", [this](int i) {
        in_mouse_cpi_ = std::to_wstring(kCpiPresets[i]);
        cal_measured_cpi_ = static_cast<double>(kCpiPresets[i]);
    });
    cy += kChoiceH + kFormGap;

    draw_text(L"Physical reference distance", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"10 cm (Ruler)", L"8.56 cm (Card)", L"1 in (2.54 cm)"},
                   cal_ref_idx_, "cr_", [this](int i) { cal_ref_idx_ = i; });
    cy += kChoiceH + kFormGap;

    const bool measuring = win_tel_.is_calibrating();
    D2D1_RECT_F rbox = D2D1::RectF(ml, cy, mr, cy + 68.0f);
    draw_glass_well(rbox, measuring, kCornerRadius);
    const double straight_cnt = win_tel_.calibration_straight_counts();
    const double live_cpi = (straight_cnt >= 20.0) ? std::clamp(straight_cnt / kCalRefInches[cal_ref_idx_ % 3], 100.0, 30000.0) : cal_measured_cpi_;

    if (measuring) {
        draw_text(L"Slide mouse straight across the reference, then stop (or press Space).",
                  D2D1::RectF(rbox.left + kRowPadX, rbox.top + 10.0f, rbox.right - kRowPadX, rbox.top + 30.0f), fmt_small_.Get(), kAccentMint);
        const std::wstring cnt_buf = std::format(L"Raw counts: {:.0f}", straight_cnt);
        const std::wstring est_buf = std::format(L"Estimated: {:.0f} DPI", live_cpi);
        draw_text(cnt_buf, D2D1::RectF(rbox.left + kRowPadX, rbox.top + 34.0f, (rbox.left + rbox.right) * 0.5f, rbox.bottom - 10.0f), fmt_h2_.Get(), kTextSecondary);
        draw_text(est_buf, D2D1::RectF((rbox.left + rbox.right) * 0.5f, rbox.top + 34.0f, rbox.right - kRowPadX, rbox.bottom - 10.0f), fmt_h2_.Get(), kTextPrimary);
    } else {
        draw_text(L"Place mouse at the start mark, select Start Measuring, slide straight, and stop.",
                  D2D1::RectF(rbox.left + kRowPadX, rbox.top + 10.0f, rbox.right - kRowPadX, rbox.top + 30.0f), fmt_small_.Get(), kTextSecondary);
        const std::wstring mbuf = (cal_measured_cpi_ >= 100.0)
            ? std::format(L"Measured: {:.0f} DPI (select Save to apply)", cal_measured_cpi_)
            : std::format(L"Active setting: {} DPI", static_cast<int>(std::round(settings_.mouse_cpi)));
        draw_text(mbuf, D2D1::RectF(rbox.left + kRowPadX, rbox.top + 34.0f, rbox.right - kRowPadX, rbox.bottom - 10.0f), fmt_mono_.Get(), kAccentCyan);
    }
    cy += 68.0f + kFormGap;

    draw_text_input(D2D1::RectF(ml, cy, ml + 124.0f, cy + kFieldH), TextFieldId::MouseCpiInput, in_mouse_cpi_, L"800");
    draw_text(L"DPI", D2D1::RectF(ml + 124.0f + kMediumSpacing, cy, ml + 170.0f, cy + kFieldH), fmt_mono_.Get(), kTextMuted);
    draw_button(D2D1::RectF(mr - 168.0f, cy, mr, cy + kFieldH), measuring ? L"Stop Measuring" : L"Start Measuring", "cm_meas",
                measuring ? 5 : 0, [this]() { // pressed-in look while measuring; nothing is destroyed
        if (!win_tel_.is_calibrating()) {
            cal_measured_cpi_ = 0.0;
            win_tel_.start_calibration();
            animating_ = true;
        } else {
            const double counts = win_tel_.calibration_straight_counts();
            win_tel_.stop_calibration();
            if (counts >= 40.0) {
                cal_measured_cpi_ = std::clamp(counts / kCalRefInches[cal_ref_idx_ % 3], 100.0, 30000.0);
                in_mouse_cpi_ = std::to_wstring(static_cast<int>(std::round(cal_measured_cpi_)));
            } else {
                show_toast(L"Move the mouse farther across the reference to measure.");
            }
        }
    });
    cy += kFieldH + kFormGap;
    if (f.show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);

    draw_dialog_footer(f, {
        {L"Save", "cm_sv", 1, [this]() { submit_active_modal(); }, 112.0f, true},
        cancel_action("cm_cn"),
    });
}

void AppWindow::draw_modal_confirm_clear(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Delete All Local Data", "cd_x");
    cy += kDlgTitleStep;

    draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 44.0f),
                        L"Permanently delete all blocks, habits, shelf items, limits, and statistics?", 2);
    cy += 44.0f + kFormGap;
    draw_text(L"This action cannot be undone.", D2D1::RectF(ml, cy, mr, cy + kHintH), fmt_small_.Get(), kTextSecondary);

    draw_dialog_footer(f, {
        {L"Delete All Data", "cd_go", 3, [this]() { submit_active_modal(); }, 140.0f},
        cancel_action("cd_cn"),
    });
}

void AppWindow::draw_modal_edit_category_rule(const DialogFrame& f) {
    const float ml = f.ml;
    float cy = f.top;
    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_edit ? L"Edit Rule" : L"Add Rule", "ce_x");
    cy += kDlgTitleStep;

    float mr = f.mr;
    const float measured_before = modal_content_h_;
    const float body_start_y = begin_dialog_body(f, cy, 60.0f, mr);
    cy = body_start_y;
    draw_text(L"Rule name", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::CatRuleName, in_cat_rule_name_, L"Lecture sites");
    cy += kFieldH + kFormGap;
    cy = draw_rules_editor(ml, cy, mr, FormRhythm{kLabelH, kLabelStep, kFieldH, kChoiceH, kFormGap});
    cy = draw_rules_preview(ml, cy, mr);

    draw_text(L"Life bucket", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH),
                   {kRuleBuckets[0], kRuleBuckets[1], kRuleBuckets[2], kRuleBuckets[3]}, comp_cat_bucket_, "cb_",
                   [this](int i) {
        // Keep a custom label; replace one that is still a built-in default.
        const bool was_default = (in_cat_name_.empty() || in_cat_name_ == L"Work" || in_cat_name_ == L"Hobby" ||
                                  in_cat_name_ == L"Fun" || in_cat_name_ == L"Mindless Drift" ||
                                  in_cat_name_ == L"Communication" || in_cat_name_ == L"System" ||
                                  in_cat_name_ == L"Uncategorized");
        comp_cat_bucket_ = i;
        // Drift is recognized by its label, in Statistics and by the guard, so choosing it sets it
        if (was_default || i == 3) in_cat_name_ = kRuleBuckets[i];
    }, 6.0f, {0.0f, 0.0f, 0.0f, 128.0f});
    cy += kChoiceH + kFormGap;

    draw_text(L"Category label (shown in charts & breakdowns)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::CatName, in_cat_name_, L"Work, Study, 3D Art, Gaming, or Mindless Drift");
    cy += kFieldH + kFormGap;

    draw_text(L"Daily limit", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    const int limit_min = comp_limited_ ? parse_int_or(in_limit_mins_, -1) : -1;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"No Limit", L"Block Always", L"15 min", L"30 min", L"60 min"},
                   !comp_limited_ ? 0 : (index_of(kLimitMinutes, limit_min) < 0 ? -1 : index_of(kLimitMinutes, limit_min) + 1), "clm_",
                   [this](int i) {
        comp_limited_ = i > 0;
        if (i > 0) in_limit_mins_ = std::to_wstring(kLimitMinutes[i - 1]);
        if (focused_field_ == TextFieldId::LimitMins) focused_field_ = TextFieldId::None;
        reveal_limit_ = i > 1;
    }, 6.0f, {0.0f, 116.0f});
    cy += kChoiceH + kFormGap;
    if (comp_limited_ && (limit_min != 0 || focused_field_ == TextFieldId::LimitMins)) {
        draw_text_input(D2D1::RectF(ml, cy, ml + 72.0f, cy + kFieldH), TextFieldId::LimitMins, in_limit_mins_, L"45");
        draw_text(L"minutes a day for everything this rule matches. Resets at " + reset_time_label() + L".",
                  D2D1::RectF(ml + 72.0f + kFormGap, cy, mr, cy + kFieldH), fmt_small_.Get(), kTextMuted);
        cy += kFieldH + kFormGap;
        draw_text(L"Check in every", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
        draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"Off", L"5 min", L"10 min", L"15 min", L"30 min"},
                       index_of(kCheckinMinutes, comp_checkin_min_), "clc_", [this](int i) { comp_checkin_min_ = kCheckinMinutes[i]; });
        cy += kChoiceH + kFormGap;
        if (reveal_limit_ && cy > modal_body_clip_.bottom) {
            modal_scroll_target_ = modal_scroll_y_ + cy - modal_body_clip_.bottom;
            animating_ = animations_enabled();
            request_redraw();
        }
        reveal_limit_ = false;
    }
    // A problem with one rule already shows above, where it is fixed
    const bool rule_problem_shown = !rules_problem_.message.empty() && rules_problem_.field != MatchKind::None;
    if (f.show_err && !(rule_problem_shown && f.err == to_wide(rules_problem_.message))) {
        cy += draw_inline_message_wrapped(ml, cy, mr - ml, f.err, 2) + kFormGap;
    }

    end_dialog_body(f, body_start_y, cy, 4.0f);
    // The dialog is as tall as its content: draw again when the content height changed
    if (std::abs(modal_content_h_ - measured_before) > 0.5f) request_redraw();

    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Save Rule", "ce_sv", 1, [this]() { submit_active_modal(); }, 124.0f, true},
        cancel_action("ce_cn"),
    });
    if (is_edit) {
        const D2D1_RECT_F fr = dialog_footer_row(f);
        draw_button(D2D1::RectF(fr.left, fr.top, fr.left + 80.0f, fr.bottom), L"Delete", "ce_del", 6, [this, id = editing_id_]() {
            const auto it = std::find_if(category_rules_.begin(), category_rules_.end(), [&](const CategoryRule& r) { return r.id == id; });
            if (it == category_rules_.end()) return;
            const CategoryRule copy = *it;
            close_modal();
            delete_category_rule(copy);
        });
        footer_btn_hashes_.push_back(hash_cstr("ce_del"));
    }
}

void AppWindow::draw_modal_progress_goals(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Progress Goals", "pg_x");
    cy += kDlgTitleStep;

    draw_text(L"Rolling window", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"14 days", L"20 days", L"30 days"},
                   index_of(kGoalWindows, comp_goal_window_), "pgw_",
                   [this](int i) { comp_goal_window_ = kGoalWindows[i]; });
    cy += kChoiceH + kFormGap;

    draw_text(L"Consistency goal", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"Off", L"60%", L"75%", L"85%"},
                   index_of(kGoalTargets, comp_goal_target_pct_), "pgt_",
                   [this](int i) { comp_goal_target_pct_ = kGoalTargets[i]; });
    cy += kChoiceH + kHintGap;
    {
        std::wstring goal_desc;
        if (comp_goal_target_pct_ <= 0) {
            goal_desc = L"Counts active days across the rolling window without a percentage target.";
        } else {
            const int req_days = std::clamp((comp_goal_window_ * comp_goal_target_pct_ + 50) / 100, 1, comp_goal_window_);
            const int rest_days = std::max(0, comp_goal_window_ - req_days);
            goal_desc = std::to_wstring(req_days) + L" of " + std::to_wstring(comp_goal_window_) +
                        L" days meets the goal, leaving " + std::to_wstring(rest_days) +
                        (rest_days == 1 ? L" open rest day." : L" open rest days.");
        }
        draw_text(goal_desc, D2D1::RectF(ml, cy, mr, cy + kHintH), fmt_small_.Get(), kTextMuted);
    }
    cy += kHintH + kFormGap;

    draw_text(L"Daily active baseline", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"5 min", L"15 min", L"30 min", L"45 min"},
                   index_of(kGoalBaselines, comp_goal_baseline_min_), "pgb_",
                   [this](int i) { comp_goal_baseline_min_ = kGoalBaselines[i]; });
    cy += kChoiceH + kHintGap;
    draw_text(L"A day qualifies with any completed block, habit, or at least " +
              std::to_wstring(comp_goal_baseline_min_) + L" min of Work or Hobby.",
              D2D1::RectF(ml, cy, mr, cy + kHintH), fmt_small_.Get(), kTextMuted);

    draw_dialog_footer(f, {
        {L"Save Goals", "pg_sv", 1, [this]() { submit_active_modal(); }, 112.0f},
        cancel_action("pg_cn"),
    });
}

void AppWindow::draw_modal_guard_appeal(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Appeal", "ga_x");
    cy += kDlgTitleStep;

    GuardTarget atgt{};
    atgt.app_exe = appeal_event_.app_exe;
    atgt.domain = appeal_event_.domain;
    atgt.url = appeal_event_.url;
    atgt.window_title = appeal_event_.window_title;
    const bool is_web = GuardEngine::is_web_target(atgt);

    D2D1_RECT_F info = D2D1::RectF(ml, cy, mr, cy + kRowTallH);
    draw_glass_well(info, false, kCornerRadius);
    const std::wstring tgt_title = to_wide(!appeal_event_.target_label.empty() ? appeal_event_.target_label : appeal_event_.app_exe);
    const std::wstring scope_note = is_web
        ? L"Approving allows only this exact page for the task (new pages re-check)."
        : (!appeal_event_.task_id.empty()
            ? (L"Approving adds " + to_wide(appeal_event_.app_exe) + L" to this task’s whitelist.")
            : L"Approving allows this app for the current focus session.");
    draw_text(tgt_title, D2D1::RectF(info.left + kRowPadX, info.top + 7.0f, info.right - kRowPadX, info.top + 27.0f), fmt_body_bold_.Get(), kTextPrimary);
    draw_text(scope_note, D2D1::RectF(info.left + kRowPadX, info.top + 27.0f, info.right - kRowPadX, info.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
    cy += kRowTallH + kFormGap;

    draw_text(L"Why is this needed for the current block?", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::AppealReason, in_appeal_reason_,
                    L"e.g. Watching MIT 8.01 lecture for Problem 2");
    cy += kFieldH + kFormGap;

    if (appeal_pending_) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Checking the appeal…", 3);
    } else if (!appeal_feedback_.empty()) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kFieldH), appeal_feedback_, appeal_feedback_ok_ ? 3 : 2);
    }

    // Enabled whenever no check is running: a too-short reason is told inline on submit
    const bool can_submit = !appeal_pending_;
    draw_dialog_footer(f, {
        {appeal_pending_ ? L"Checking…" : L"Submit Appeal", "ga_go", 1, [this]() { submit_guard_appeal(); }, 128.0f, can_submit},
        cancel_action("ga_cn"),
    });
}

} // namespace lucent::win
