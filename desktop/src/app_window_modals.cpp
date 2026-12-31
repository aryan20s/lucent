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

} // namespace

// ============================================================================
// THE DIALOG TEMPLATE
// Title and close, a body that says how tall it is and scrolls when the window is shorter, and the buttons:
// what deletes or shows another at the left, the main action and Cancel at the right.
// ============================================================================

AppWindow::DialogSpec AppWindow::dialog_spec() {
    switch (modal_) {
    case ModalKind::NewBlock:         return dialog_block();
    case ModalKind::NewHabit:         return dialog_habit();
    case ModalKind::NewShelfItem:     return dialog_shelf_item();
    case ModalKind::EditShelf:        return dialog_shelf_list();
    case ModalKind::PauseBlock:       return dialog_pause();
    case ModalKind::BarrierTriage:    return dialog_adjust();
    case ModalKind::ShutdownRitual:   return dialog_shutdown();
    case ModalKind::EmergencyExit:    return dialog_emergency_exit();
    case ModalKind::QuitLucent:       return dialog_quit();
    case ModalKind::CalibrateMouse:   return dialog_calibrate_mouse();
    case ModalKind::ConfirmClearData: return dialog_confirm_clear();
    case ModalKind::EditCategoryRule: return dialog_category_rule();
    case ModalKind::CountIdle:        return dialog_count_idle();
    case ModalKind::Terminals:        return dialog_terminals();
    case ModalKind::ProgressGoals:    return dialog_progress_goals();
    case ModalKind::GuardAppeal:      return dialog_guard_appeal();
    case ModalKind::None:             break;
    }
    return {};
}

void AppWindow::draw_modal(float w, float h) {
    // Prevent background page fields/sliders/buttons from ever intercepting modal clicks or focus
    buttons_.clear();
    fields_.clear();
    sliders_.clear();
    footer_btn_hashes_.clear();

    const float alpha = std::clamp(modal_anim_, 0.0f, 1.0f);
    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    brush_->SetColor(D2D1_COLOR_F{kScrim.r, kScrim.g, kScrim.b, kScrim.a * alpha});
    dc_->FillRectangle(D2D1::RectF(0, 0, modal_scrim_baked_ ? modal_scrim_split_x_ : w, h), brush_.Get());
    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    buttons_.push_back(HitButton{D2D1::RectF(0, 0, w, h), hash_id("scrim", 5), [this]() { close_modal(); }, true});

    dialog_err_ = validate_active_modal();
    const bool show_err = modal_submit_attempted_ || modal_ == ModalKind::CalibrateMouse;
    DialogSpec d = dialog_spec();
    if (!d.body) return;
    if (!show_err) dialog_err_.clear();

    constexpr float kPad = 28.0f, kUnderTitle = 8.0f; // the body scrolls up to 8 below the title
    const float gap = d.brief ? 18.0f : kGapPart, tail = d.brief ? 12.0f : 16.0f;
    const float mw = std::floor(std::min(d.brief || d.narrow ? 440.0f : 600.0f, w - 36.0f)), l = std::floor((w - mw) * 0.5f) + kPad, r = l + mw - kPad * 2.0f;
    const bool footer = !d.left.empty() || !d.right.empty();
    const float footer_h = footer ? button_row(l, 0.0f, r, d.left, d.right, /*draw=*/false) : 0.0f;

    if (modal_content_h_ <= 0.0f) {
        // Just opened: go through the body once without drawing it, for its height
        const bool reveal = std::exchange(reveal_focus_, false), reveal_limit = std::exchange(reveal_limit_, false);
        const size_t nb = buttons_.size();
        modal_body_clip_ = D2D1::RectF(0, 0, 0, 0);
        modal_clipping_hits_ = true;
        dc_->PushAxisAlignedClip(modal_body_clip_, D2D1_ANTIALIAS_MODE_ALIASED);
        modal_content_h_ = gap - kUnderTitle + d.body(l, 0.0f, r) + tail;
        dc_->PopAxisAlignedClip();
        modal_clipping_hits_ = false;
        buttons_.resize(nb);
        fields_.clear();
        sliders_.clear();
        reveal_focus_ = reveal;
        reveal_limit_ = reveal_limit;
    }
    const float chrome = kPad + kCap24 + kUnderTitle + (footer ? 16.0f + footer_h + kPad : kPad - tail);
    const float mh = std::min(chrome + modal_content_h_, h - 28.0f);
    const float top = std::floor((h - mh) * 0.5f + (1.0f - alpha) * 14.0f);
    modal_rect_ = D2D1::RectF(l - kPad, top, r + kPad, top + mh);
    draw_panel(modal_rect_);
    buttons_.push_back(HitButton{modal_rect_, hash_id("modal_eat", 9), []() {}, true});
    draw_cap(d.title, l, top + kPad, r - 32.0f, fmt_h1_.Get(), kTextPrimary);
    draw_remove(r, top + kPad + kCap24 * 0.5f, d.close_id, d.on_close ? d.on_close : [this]() { close_modal(); });

    const float body_top = top + kPad + kCap24 + kUnderTitle;
    const float footer_top = modal_rect_.bottom - kPad - footer_h;
    modal_body_clip_ = D2D1::RectF(modal_rect_.left + 4.0f, body_top, modal_rect_.right - 4.0f, footer ? footer_top - 16.0f : modal_rect_.bottom - (kPad - tail));
    modal_viewport_h_ = std::max(40.0f, modal_body_clip_.bottom - modal_body_clip_.top);
    const float before = modal_content_h_, start = body_top + gap - kUnderTitle - modal_scroll_y_;
    dc_->PushAxisAlignedClip(modal_body_clip_, D2D1_ANTIALIAS_MODE_ALIASED);
    modal_clipping_hits_ = true;
    modal_content_h_ = gap - kUnderTitle + (d.body(l, start, r) - start) + tail;
    modal_clipping_hits_ = false;
    dc_->PopAxisAlignedClip();
    if (std::abs(modal_content_h_ - before) > 0.5f) request_redraw(); // as tall as its content: draw it again
    modal_scrollbar_track_ = D2D1::RectF(0, 0, 0, 0);
    if (modal_content_h_ > modal_viewport_h_ + 2.0f) {
        modal_scrollbar_track_ = D2D1::RectF(modal_rect_.right - 13.0f, modal_body_clip_.top, modal_rect_.right - 8.0f, modal_body_clip_.bottom);
        draw_scroll_thumb(modal_scrollbar_track_, modal_scroll_y_, modal_content_h_, modal_viewport_h_, 24.0f, dragging_modal_scrollbar_);
    }
    if (footer) {
        for (const auto* side : {&d.right, &d.left}) for (const auto& b : *side) if (b.enabled) footer_btn_hashes_.push_back(hash_cstr(b.id));
        button_row(l, footer_top, r, std::move(d.left), std::move(d.right));
    }

    if (modal_ == ModalKind::NewBlock && (strict_help_pinned_ || strict_help_hovered_)) draw_strictness_help();
    if (mm_.open && mm_.target != MiniMonthTarget::CalendarRange) draw_mini_month(w, h);
    if (suggest_.open) draw_app_suggestions(h);
}

AppWindow::RowButton AppWindow::cancel_button(const char* id) { return {L"Cancel", id, kBtn, [this]() { close_modal(); }}; }

// The parts of a form. Each takes the y of its first visible line; a label and a heading return where their control
// goes, everything else its own bottom. Between fields goes kGapCard, between groups kGapGroup.
float AppWindow::form_label(float l, float y, float r, std::wstring_view text, std::wstring_view aside) {
    draw_cap(aside, l + 60.0f, y, r, fmt_small_right_.Get(), kTextSecondary);
    return draw_cap(text, l, y, r, fmt_label_.Get(), kTextPrimary) + kGapItem;
}

float AppWindow::form_heading(float l, float y, float r, std::wstring_view text, std::wstring_view aside) {
    const float base = draw_cap(text, l, y, r, fmt_h2_.Get(), kTextPrimary);
    draw_cap(aside, l + 120.0f, base - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    return base + kGapPart;
}

float AppWindow::form_note(float l, float y, float r, std::wstring_view text) {
    return text.empty() ? y : std::round(draw_wrapped_cap(text, l, y + kGapItem, r, fmt_wrap_small_.Get(), kTextSecondary));
}

float AppWindow::form_text(float l, float y, float r, std::wstring_view text) {
    return std::round(draw_wrapped_cap(text, l, y, r, fmt_wrap_body_.Get(), kTextPrimary));
}

float AppWindow::form_error(float l, float y, float r, std::wstring_view text, float gap) {
    return text.empty() ? y : y + gap + draw_message(l, y + gap, r, text, 2);
}

float AppWindow::form_field(float l, float y, float r, std::wstring_view label, TextFieldId id, const std::wstring& value, std::wstring_view placeholder) {
    y = form_label(l, y, r, label);
    const float h = field_wraps(id) ? wrapped_field_height(id, value, r - l, kButtonH, 12.0f) : kButtonH;
    draw_text_input(D2D1::RectF(l, y, r, y + h), id, value, placeholder);
    return y + h;
}

float AppWindow::form_choice(float l, float y, float r, std::wstring_view label, std::initializer_list<std::wstring_view> labels, int selected, const char* id_prefix, std::function<void(int)> on_select) {
    y = form_label(l, y, r, label);
    draw_segmented(D2D1::RectF(l, y, r, y + kButtonH), labels, selected, id_prefix, std::move(on_select));
    return y + kButtonH;
}

float AppWindow::form_check(float l, float y, float r, std::wstring_view label, std::wstring_view note, bool on, const char* id, std::function<void()> on_click) {
    constexpr float kBox = 18.0f, kText = 28.0f;
    const uint64_t hk = hash_cstr(id);
    draw_check_box(l, y, on, lerp_col(kCheckOff, kTextSecondary, 0.35f * hover_amount(hk)));
    draw_mid(label, l + kText, y + kBox * 0.5f, r, fmt_body_.Get(), kTextPrimary);
    const D2D1_RECT_F hr = clip_hit_rect(D2D1::RectF(l - 4.0f, y - 7.0f, std::min(r, l + kText + std::ceil(measure_text_w(label, fmt_body_.Get())) + 8.0f), y + kBox + 7.0f));
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), true});
    return form_note(l + kText, y + (kBox + kCap14) * 0.5f, r, note);
}

float AppWindow::form_target(float l, float y, float r, TextFieldId id, std::wstring& value, std::wstring_view placeholder, const char* browse_id) {
    y = form_label(l, y, r, L"Link or file to open (optional)");
    const float bw = button_w(L"Browse…");
    draw_text_input(D2D1::RectF(l, y, r - bw - kGapTight, y + kButtonH), id, value, placeholder);
    draw_button(D2D1::RectF(r - bw, y, r, y + kButtonH), L"Browse…", browse_id, kBtn, [this, &value]() {
        std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
        if (!picked.empty()) value = std::move(picked);
    });
    return y + kButtonH;
}

// The reminder sound: heard and tuned only here, where a block or habit is written.
float AppWindow::form_sound(float l, float y, float r) {
    draw_mid(L"Reminder sound", l, y + kButtonH * 0.5f, r, fmt_label_.Get(), kTextPrimary);
    button_row(l + 120.0f, y, r, {}, {
        {L"♪ Preview", "mc_pl", kBtn, [this]() { play_pad_preview(comp_pad_); }},
        {tune_open_modal_ ? L"Tune ▴" : L"Tune ▾", "mc_tn", kBtn, [this]() {
            tune_open_modal_ = !tune_open_modal_;
            if (tune_open_modal_) modal_scroll_target_ += kTuneH + kGapPart;
            animating_ = animations_enabled();
        }}});
    y += kButtonH;
    const float th = (kTuneH + kGapPart) * tune_modal_anim_;
    if (th <= 4.0f) return y;
    dc_->PushAxisAlignedClip(D2D1::RectF(l - 4.0f, y, r + 4.0f, y + th + 4.0f), D2D1_ANTIALIAS_MODE_ALIASED);
    draw_tune(l, y + kGapPart, r, comp_pad_);
    dc_->PopAxisAlignedClip();
    return y + th;
}

// Things to choose from: each has a name, what it does, and one button.
float AppWindow::form_options(float l, float y, float r, std::initializer_list<FormOption> options) {
    constexpr float kTrim = (kRowTwoH - kRowTwoBtnH) * 0.5f, kBw = 104.0f;
    y -= kTrim;
    bool first = true;
    for (const FormOption& o : options) {
        const float mid = y + kRowTwoH * 0.5f;
        if (!first) draw_line(l, r, y);
        first = false;
        draw_two_lines(l, mid, r - kBw - kGapItem, o.name, {}, kTextSecondary, o.details);
        draw_button(D2D1::RectF(r - kBw, mid - kRowTwoBtnH * 0.5f, r, mid + kRowTwoBtnH * 0.5f), o.button, o.id, o.style, o.on_click, o.enabled);
        y += kRowTwoH;
    }
    return y - kTrim;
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

void AppWindow::draw_duration_choices(float l, float y, float r) {
    static constexpr const wchar_t* kDurLabels[4] = {L"15 min", L"25 min", L"45 min", L"60 min"};
    const char* dids[4] = {"md_0", "md_1", "md_2", "md_3"};
    const float dw = (r - l) / 5.0f;
    fill_rrect(D2D1::RectF(l, y, r, y + kButtonH), kCtlRadius, kSegTrack);
    for (int i = 0; i < 4; ++i) {
        const float x = l + dw * static_cast<float>(i);
        const bool on = !comp_dur_custom_ && comp_dur_min_ == kBlockDurations[i];
        draw_button(D2D1::RectF(x, y, x + dw, y + kButtonH), kDurLabels[i], dids[i], on ? kBtnOn : kBtnSeg, [this, i]() {
            comp_dur_custom_ = false;
            comp_dur_min_ = kBlockDurations[i];
            if (focused_field_ == TextFieldId::BlockDuration) focused_field_ = TextFieldId::None;
        });
    }
    const D2D1_RECT_F cr = D2D1::RectF(r - dw, y, r, y + kButtonH);
    if (comp_dur_custom_) {
        draw_suffix_field(cr, TextFieldId::BlockDuration, in_block_dur_, L"min");
    } else {
        draw_button(cr, L"Custom", "md_c", kBtnSeg, [this]() {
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
    t.exceptions = comp_exceptions_;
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
            const std::string next = next_days_text(preview, now_s);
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
            if (!find_exception(preview, d)) days.push_back(d); // a day changed on its own does not run at this time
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

// A field-like button that opens a picker.
void AppWindow::draw_dropdown_button(D2D1_RECT_F r, std::wstring_view label, const char* id, std::function<void()> on_click) {
    const uint64_t hk = hash_cstr(id);
    const float mid = (r.top + r.bottom) * 0.5f;
    draw_field_box(r);
    if (const float hv = hover_amount(hk); hv > 0.01f) fill_rrect(r, kCtlRadius, rgba(255, 255, 255, 0.05f * hv));
    draw_mid(label, r.left + 12.0f, mid, r.right - 28.0f, fmt_body_.Get(), kTextPrimary);
    draw_mid(L"▾", r.right - 28.0f, mid, r.right - 8.0f, fmt_small_mid_.Get(), kTextSecondary);
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), true});
}

// A chosen segment that is typed in: "10 times", "35 min".
void AppWindow::draw_suffix_field(D2D1_RECT_F r, TextFieldId id, std::wstring_view value, std::wstring_view suffix) {
    const bool foc = (focused_field_ == id);
    fill_rrect(r, kCtlRadius, kSegOn);
    if (foc) {
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(inset_rrect(r, kCtlRadius, 1.5f), brush_.Get(), 1.5f);
    }
    IDWriteTextFormat* fmt = (r.bottom - r.top < kButtonH - 0.5f ? fmt_fine_bold_ : fmt_label_).Get(); // smaller in a row
    const float mid = (r.top + r.bottom) * 0.5f;
    const float wn = value.empty() ? 0.0f : measure_text_w(value, fmt), ws = measure_text_w(suffix, fmt);
    const float gx = std::floor((r.left + r.right - (wn + 4.0f + ws)) * 0.5f);
    const auto x_of = [&](size_t pos) { return pos == 0 ? gx : gx + measure_text_w(value.substr(0, pos), fmt); };
    const text_edit::State st = foc ? edit_state() : text_edit::State{0, 0};
    if (text_edit::has_selection(st)) {
        brush_->SetColor(kSelection);
        dc_->FillRectangle(D2D1::RectF(x_of(text_edit::first(st)), mid - 9.0f, x_of(text_edit::last(st)) + 1.0f, mid + 9.0f), brush_.Get());
    }
    draw_mid(value, gx, mid, gx + wn + 2.0f, fmt, kTextPrimary);
    if (foc && ((GetTickCount64() - caret_ms_) / 500ULL) % 2ULL == 0ULL) {
        const float x = x_of(st.caret) + 0.5f;
        brush_->SetColor(kTextPrimary);
        dc_->DrawLine(D2D1::Point2F(x, mid - 7.0f), D2D1::Point2F(x, mid + 7.0f), brush_.Get(), 1.0f);
    }
    draw_mid(suffix, gx + wn + 4.0f, mid, r.right, fmt, kTextPrimary);
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) fields_.push_back(HitField{hr, id});
}

AppWindow::DialogSpec AppWindow::dialog_block() {
    refresh_composer_hints();
    const bool is_edit = !editing_id_.empty();
    DialogSpec d{is_edit ? L"Edit Block" : L"New Block", "mc_x"};
    d.body = [this](float l, float y, float r) { return draw_block_form(l, y, r); };
    d.right = {{is_edit ? L"Save Changes" : L"Save Block", "mc_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("mc_cn")};
    if (is_edit) d.left = {{L"Delete", "mc_del", kBtnDeleteSoft, [this]() {
        const auto ex = db_.get_task(editing_id_);
        close_modal();
        if (!ex) return;
        cal_clear_selection();
        const TaskBlock copy = *ex;
        delete_with_undo(to_wide(copy.title) + L" deleted",
            [this, id = copy.id]() { db_.delete_task(id); reload_cache(); },
            [this, copy]() { db_.upsert_task(copy); reload_cache(); });
    }}};
    return d;
}

float AppWindow::draw_block_form(float l, float y, float r) {
    y = form_field(l, y, r, L"Title", TextFieldId::BlockTitle, in_block_title_, L"Study Physics, Ch. 4");
    // Every problem is told where it is
    if (modal_submit_attempted_ && text::trim_ascii(PlatformWin::to_utf8(in_block_title_)).empty()) y = form_error(l, y, r, L"Enter a title for this block.");
    y = form_field(l, y + kGapCard, r, L"Description (optional)", TextFieldId::BlockDescription, in_block_desc_, L"What it involves. Gemini reads it to judge apps and sites.");
    y = draw_block_days(l, y + kGapGroup, r);
    y = draw_block_time(l, y + kGapGroup, r);

    y = form_heading(l, y + kGapGroup, r, L"Focus");
    y = form_choice(l, y, r, L"Life bucket", {L"Work", L"Hobby", L"Fun"}, comp_bucket_, "mb_", [this](int i) { comp_bucket_ = i; }) + kGapCard;
    const D2D1_RECT_F help = D2D1::RectF(r - 22.0f, y - 7.0f, r, y + 15.0f);
    strict_help_rect_ = clip_hit_rect(help);
    draw_button(help, L"?", "ms_hlp", strict_help_pinned_ ? kBtnOn : kBtn, [this]() { strict_help_pinned_ = !strict_help_pinned_; });
    y = form_choice(l, y, r, L"Strictness", {strict_word(kStrictLevels[0]), strict_word(kStrictLevels[1]), strict_word(kStrictLevels[2])},
                    index_of(kStrictLevels, comp_strict_), "ms_", [this](int i) { comp_strict_ = kStrictLevels[i]; });
    y = form_note(l, y, r, comp_strict_ == Strictness::L1_Gentle ? L"Topmost reminder, warm pad chime, and 1-click open. No blocking."
                           : comp_strict_ == Strictness::L3_Lockdown ? L"App and site guard with no pausing. Only Emergency Exit ends it early."
                           : L"Topmost reminder and contextual app and site guard during the block.");

    y = draw_steps_editor(l, y + kGapGroup, r, /*required=*/true, /*heading=*/true);
    if (dialog_err_ == L"Write the first 5-minute step.") y = form_error(l, y, r, dialog_err_);
    return draw_block_options(l, y + kGapGroup, r);
}

// Which days: once, or a repeat with its first day, its end, and the whole rule in words.
float AppWindow::draw_block_days(float l, float y, float r) {
    const int64_t today = local_day_of(now_epoch());
    y = form_heading(l, y, r, L"Days");
    y = form_choice(l, y, r, L"Repeat", {L"Once", L"Daily", L"Weekdays", L"Custom"}, comp_rep_kind_, "mrp_", [this](int i) { set_composer_repeat_kind(i); });

    if (comp_rep_kind_ == 3) {
        y = form_label(l, y + kGapCard, r, L"Every");
        draw_text_input(D2D1::RectF(l, y, l + 64.0f, y + kButtonH), TextFieldId::RepeatEvery, in_rep_every_, L"1");
        const bool plural = in_rep_every_ != L"1";
        draw_segmented(D2D1::RectF(l + 72.0f, y, r, y + kButtonH), {plural ? L"Days" : L"Day", plural ? L"Weeks" : L"Week", plural ? L"Months" : L"Month"},
                       comp_rep_unit_, "mru_", [this](int i) { comp_rep_unit_ = i; });
        y += kButtonH;
        if (comp_rep_unit_ == 1) {
            // Any number of days, so seven switches and not one choice
            static constexpr int kDayBits[7] = {1, 2, 3, 4, 5, 6, 0}; // Mon..Sun
            const char* ids[7] = {"mrd_0", "mrd_1", "mrd_2", "mrd_3", "mrd_4", "mrd_5", "mrd_6"};
            y = form_label(l, y + kGapCard, r, L"On");
            const float dw = (r - l - kGapTight * 6.0f) / 7.0f;
            for (int i = 0; i < 7; ++i) {
                const auto bit = static_cast<uint8_t>(1u << kDayBits[i]);
                const float x = l + static_cast<float>(i) * (dw + kGapTight);
                const D2D1_RECT_F b = D2D1::RectF(x, y, x + dw, y + kButtonH);
                const bool on = (comp_rep_days_ & bit) != 0;
                if (!on) fill_rrect(b, kCtlRadius, kSegTrack);
                draw_button(b, to_wide(weekday_short(kDayBits[i])), ids[i], on ? kBtnOn : kBtnSeg, [this, bit]() { comp_rep_days_ = static_cast<uint8_t>(comp_rep_days_ ^ bit); });
            }
            y += kButtonH;
        } else if (comp_rep_unit_ == 2) {
            // "The third Friday" and "the last Friday" depend on the first day
            if (!monthly_by_available(comp_rep_monthly_, comp_date_)) {
                if (comp_rep_monthly_ == MonthlyBy::NthWeekday && monthly_by_available(MonthlyBy::LastWeekday, comp_date_)) comp_rep_monthly_ = MonthlyBy::LastWeekday;
                else if (comp_rep_monthly_ == MonthlyBy::LastWeekday && monthly_by_available(MonthlyBy::NthWeekday, comp_date_)) comp_rep_monthly_ = MonthlyBy::NthWeekday;
                else comp_rep_monthly_ = MonthlyBy::DayOfMonth;
            }
            std::vector<MonthlyBy> opts;
            std::vector<std::wstring> names;
            for (MonthlyBy by : {MonthlyBy::DayOfMonth, MonthlyBy::NthWeekday, MonthlyBy::LastWeekday}) {
                if (!monthly_by_available(by, comp_date_)) continue;
                opts.push_back(by);
                names.push_back(to_wide(monthly_by_label(by, comp_date_)));
            }
            const std::vector<std::wstring_view> labels(names.begin(), names.end());
            y = form_label(l, y + kGapCard, r, L"On");
            draw_segmented(D2D1::RectF(l, y, r, y + kButtonH), std::span<const std::wstring_view>(labels), static_cast<int>(std::find(opts.begin(), opts.end(), comp_rep_monthly_) - opts.begin()), "mrm_",
                           [this, opts](int i) { comp_rep_monthly_ = opts[static_cast<size_t>(i)]; });
            y += kButtonH;
        }
    }

    if (comp_date_word_day_ != comp_date_ || comp_date_word_today_ != today) {
        comp_date_word_day_ = comp_date_;
        comp_date_word_today_ = today;
        comp_date_word_cache_ = to_wide(date_word(comp_date_, today));
    }
    y += kGapCard;
    const bool once = comp_rep_kind_ == 0;
    const float date_r = once ? r : l + std::floor((r - l - 16.0f) / 2.2f), end_l = date_r + 16.0f;
    if (!once) form_label(end_l, y, r, L"Stop repeating");
    y = form_label(l, y, date_r, once ? L"Date" : L"First day");
    const D2D1_RECT_F dr = D2D1::RectF(l, y, date_r, y + kButtonH);
    draw_dropdown_button(dr, comp_date_word_cache_, "mc_date", [this, dr]() { open_mini_month(MiniMonthTarget::FirstDay, comp_date_, dr); });
    if (mm_.open && mm_.target == MiniMonthTarget::FirstDay) mm_.anchor = dr;
    if (once) return y + kButtonH;

    // Never, on a date (which it then shows), or after a number of times (which is then typed)
    fill_rrect(D2D1::RectF(end_l, y, r, y + kButtonH), kCtlRadius, kSegTrack);
    const float never_r = end_l + std::floor((r - end_l) * 0.29f), until_r = never_r + std::floor((r - end_l) * 0.37f);
    const auto leave_count = [this]() { if (focused_field_ == TextFieldId::RepeatCount) focused_field_ = TextFieldId::None; };
    draw_button(D2D1::RectF(end_l, y, never_r, y + kButtonH), L"Never", "mce_0", comp_rep_end_ == 0 ? kBtnOn : kBtnSeg, [this, leave_count]() {
        comp_rep_end_ = 0;
        leave_count();
    });
    const D2D1_RECT_F ur = D2D1::RectF(never_r, y, until_r, y + kButtonH);
    const bool until = comp_rep_end_ == 1;
    draw_button(ur, until ? to_wide(day_month(comp_until_, today)) + L" ▾" : std::wstring(L"On Date"), "mce_1", until ? kBtnOn : kBtnSeg, [this, ur, leave_count]() {
        if (comp_rep_end_ != 1) {
            comp_rep_end_ = 1;
            leave_count();
            if (comp_until_ < comp_date_) comp_until_ = comp_date_ + 28;
        }
        open_mini_month(MiniMonthTarget::UntilDay, comp_until_, ur);
    });
    if (mm_.open && mm_.target == MiniMonthTarget::UntilDay) mm_.anchor = ur;
    const D2D1_RECT_F ar = D2D1::RectF(until_r, y, r, y + kButtonH);
    if (comp_rep_end_ == 2) {
        draw_suffix_field(ar, TextFieldId::RepeatCount, in_rep_count_, in_rep_count_ == L"1" ? L"time" : L"times");
    } else {
        draw_button(ar, L"After", "mce_2", kBtnSeg, [this]() {
            comp_rep_end_ = 2;
            focused_field_ = TextFieldId::RepeatCount;
            select_all_text();
        });
    }
    y += kButtonH;
    if (comp_hint_rule_error_) return form_error(l, y, r, comp_hint_summary_);
    return form_note(l, form_note(l, y, r, comp_hint_summary_), r, comp_hint_next_);
}

float AppWindow::draw_block_time(float l, float y, float r) {
    constexpr float kStartW = 104.0f;
    const float dl = l + kStartW + 16.0f;
    const int st = composer_start_min(), du = composer_duration();
    y = form_heading(l, y, r, L"Time");
    form_label(dl, y, r, L"Duration");
    y = form_label(l, y, dl, L"Start time");
    draw_text_input(D2D1::RectF(l, y, l + kStartW, y + kButtonH), TextFieldId::BlockTime, in_block_time_, L"19:00");
    draw_duration_choices(dl, y, r);
    y += kButtonH;
    if (st < 0) return form_error(l, y, r, L"Use 24-hour time for the start, for example 19:00.");
    if (du < 0) return form_error(l, y, r, L"Set a duration from 5 to 480 min.");
    const int en = st + du;
    const int64_t now_s = now_epoch(), today = local_day_of(now_s);
    const std::string moved = moved_today_text(composer_preview(), today); // what is edited here does not change that day
    y = form_note(dl, y, r, L"Ends " + to_wide(hhmm_of(en % (24 * 60))) + (en >= 24 * 60 ? L" the next day" : L"") + (moved.empty() ? L"" : L". Today it starts at " + to_wide(moved) + L" instead."));
    std::wstring warn = comp_hint_overlap_;
    if (warn.empty() && comp_rep_kind_ == 0 && comp_date_ == today && st < static_cast<int>((now_s - local_epoch_at(today, 0)) / 60)) {
        warn = to_wide(hhmm_of(st)) + L" has already passed today.";
    }
    return warn.empty() ? y : y + 16.0f + draw_message(l, y + 16.0f, r, warn, 1);
}

// More options: link, allowed apps and the reminder sound (KDE HIG progressive disclosure)
float AppWindow::draw_block_options(float l, float y, float r) {
    const uint64_t hk = hash_cstr("mc_more");
    const float base = y + kCap18;
    const D2D1_COLOR_F col = lerp_col(kTextPrimary, kAccent, hover_amount(hk) * 0.5f);
    draw_cap(comp_more_open_ ? L"▾" : L"▸", l, base - kCap14, l + 18.0f, fmt_body_.Get(), col);
    draw_cap(L"More options", l + 20.0f, y, r, fmt_h2_.Get(), col);
    if (!comp_more_open_) {
        std::string sum;
        const auto add = [&](const std::string& s) { sum += (sum.empty() ? "" : ", ") + s; };
        if (!in_block_launch_.empty()) add("link");
        if (comp_strict_ != Strictness::L1_Gentle && rule_match::has_rules(rule_fields())) add("allowed apps");
        if (pad_tuned(comp_pad_)) add("tuned sound");
        if (!sum.empty()) sum[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(sum[0])));
        draw_cap(to_wide(sum), l + 150.0f, base - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    }
    if (const D2D1_RECT_F hr = clip_hit_rect(D2D1::RectF(l, y - 10.0f, r, base + 10.0f)); hr.right > hr.left) {
        buttons_.push_back(HitButton{hr, hk, [this]() {
            comp_more_open_ = !comp_more_open_;
            if (comp_more_open_) {
                load_rule_activity(); // the apps its fields suggest
            } else {
                tune_open_modal_ = false;
                if (focused_field_ == TextFieldId::BlockLaunch || is_rule_field(focused_field_)) focused_field_ = TextFieldId::None;
            }
            animating_ = animations_enabled();
        }, true});
    }
    if (!comp_more_open_) return base;
    y = form_target(l, base + kGapPart, r, TextFieldId::BlockLaunch, in_block_launch_, L"https://ocw.mit.edu or local file path", "mb_brw");
    if (comp_strict_ != Strictness::L1_Gentle) y = draw_rules_editor(l, y + kGapCard, r);
    return form_sound(l, y + kGapCard, r);
}

AppWindow::DialogSpec AppWindow::dialog_habit() {
    const bool is_edit = !editing_id_.empty();
    DialogSpec d{is_edit ? L"Edit Habit" : L"New Habit", "mc_x"};
    d.body = [this](float l, float y, float r) {
        y = form_field(l, y, r, L"Habit title", TextFieldId::BlockTitle, in_block_title_, L"Drink water and stretch");
        y = form_choice(l, y + kGapCard, r, L"Trigger event", {L"System Unlock", L"Idle 15 min", L"After Block"}, index_of(kHabitTriggers, comp_habit_trigger_), "mh_",
                        [this](int i) { comp_habit_trigger_ = kHabitTriggers[i]; });
        // A habit saved with a clock time keeps it until another trigger is picked
        const bool clock = comp_habit_trigger_ == TriggerType::Clock, bad_time = clock && !in_block_title_.empty() && composer_start_min() < 0;
        if (clock) {
            y = form_label(l, y + kGapCard, r, L"Every day at");
            draw_text_input(D2D1::RectF(l, y, l + 104.0f, y + kButtonH), TextFieldId::BlockTime, in_block_time_, L"19:00");
            y += kButtonH;
            if (bad_time) y = form_error(l, y, r, dialog_err_);
        }
        y = form_field(l, y + kGapCard, r, L"First 5-minute step", TextFieldId::BlockTiny, in_block_tiny_, L"Fill the bottle");
        y = form_target(l, y + kGapCard, r, TextFieldId::BlockLaunch, in_block_launch_, L"https://ocw.mit.edu or local file path", "mb_brw");
        y = form_sound(l, y + kGapCard, r);
        return bad_time ? y : form_error(l, y, r, dialog_err_, kGapPart);
    };
    d.right = {{is_edit ? L"Save Changes" : L"Save Habit", "mc_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("mc_cn")};
    if (is_edit) d.left = {{L"Delete", "mc_del", kBtnDeleteSoft, [this]() {
        const auto h = std::find_if(habits_.begin(), habits_.end(), [&](const HabitTrigger& x) { return x.id == editing_id_; });
        if (h == habits_.end()) { close_modal(); return; }
        const HabitTrigger copy = *h;
        close_modal();
        delete_with_undo(to_wide(copy.title) + L" deleted",
            [this, id = copy.id]() { db_.delete_habit(id); reload_cache(); },
            [this, copy]() { db_.upsert_habit(copy); reload_cache(); });
    }}};
    return d;
}

// What the chosen strictness does, from the ? beside it (hovered, or clicked to stay)
void AppWindow::draw_strictness_help() {
    const D2D1_RECT_F anchor = strict_help_rect_;
    if (anchor.right <= anchor.left) return;
    const int level = std::max(0, index_of(kStrictLevels, comp_strict_));
    // Each level adds one capability on top of the previous: level i enables the first i + 2 items.
    const wchar_t* items[4] = {L"Topmost reminder and warm pad chime", L"1-click open and 5-minute start",
                               L"Contextual app and site guard", L"No pausing or finishing early"};
    constexpr float kPad = 20.0f, kStep = kCap14 + kGapItem, pw = 330.0f, ph = kPad * 2.0f + kCap18 + kGapPart + kStep * 4.0f - kGapItem;
    const float px = std::floor(std::clamp(anchor.right - pw, modal_rect_.left + 12.0f, modal_rect_.right - pw - 12.0f));
    const float py = std::floor(anchor.bottom + ph + 10.0f <= modal_rect_.bottom ? anchor.bottom + 8.0f : anchor.top - ph - 8.0f);
    const D2D1_RECT_F pop = D2D1::RectF(px, py, px + pw, py + ph);
    strict_help_pop_rect_ = pop; // a pinned popover eats clicks (see on_mouse_down)
    fill_rrect(pop, kCardRadius, kPopup);
    float y = draw_cap(strict_word(kStrictLevels[level]), px + kPad, py + kPad, pop.right - kPad, fmt_h2_.Get(), kTextPrimary) + kGapPart;
    for (int k = 0; k < 4; ++k) {
        const D2D1_COLOR_F col = k < level + 2 ? kTextPrimary : kTextMuted;
        draw_cap(k < level + 2 ? L"✓" : L"×", px + kPad, y, px + kPad + 18.0f, fmt_body_.Get(), col);
        draw_cap(items[k], px + kPad + 22.0f, y, pop.right - kPad, fmt_body_.Get(), col);
        y += kStep;
    }
}

AppWindow::DialogSpec AppWindow::dialog_shelf_list() {
    const Shelf* editing = shelf_list(editing_shelf_list());
    DialogSpec d{editing ? L"Edit Shelf" : L"Add Shelf", "sl_x"};
    d.body = [this, id = editing ? editing->id : -1](float l, float y, float r) {
        y = form_field(l, y, r, L"Shelf name", TextFieldId::ShelfName, in_shelf_name_, L"To-Read");
        y = form_error(l, y, r, dialog_err_);
        y = form_choice(l, y + kGapCard, r, L"Time on its items counts as", {L"Work", L"Hobby", L"Fun"}, comp_shelf_bucket_, "slb_", [this](int i) { comp_shelf_bucket_ = i; });
        const auto n = std::count_if(shelves_.begin(), shelves_.end(), [&](const ShelfItem& i) { return i.shelf == id; });
        return n == 0 ? y : form_note(l, y, r, L"Deleting this shelf also deletes its " + (n == 1 ? std::wstring(L"item.") : std::to_wstring(n) + L" items."));
    };
    d.right = {{editing ? L"Save Changes" : L"Add Shelf", "sl_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("sl_cn")};
    if (editing) d.left = {{L"Delete", "sl_del", kBtnDeleteSoft, [this, s = *editing]() {
        close_modal();
        delete_shelf_list(s);
    }}};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_shelf_item() {
    const bool is_edit = !editing_id_.empty();
    DialogSpec d{is_edit ? L"Edit Shelf Item" : L"Add Shelf Item", "ms_x"};
    d.body = [this](float l, float y, float r) { return draw_shelf_item_form(l, y, r); };
    d.right = {{is_edit ? L"Save Changes" : L"Add Item", "ms_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("ms_cn")};
    return d;
}

float AppWindow::draw_shelf_item_form(float l, float y, float r) {
    constexpr float kProgressW = 132.0f;
    y = draw_shelf_choices(l, form_label(l, y, r, L"Shelf"), r, /*fill=*/true, comp_shelf_id_, "msk_", [this](int id) { comp_shelf_id_ = id; }) + kGapCard;
    form_field(r - kProgressW, y, r, L"Progress", TextFieldId::ShelfProgress, in_shelf_progress_, L"Ep 1");
    y = form_field(l, y, r - kProgressW - 16.0f, L"Title", TextFieldId::ShelfTitle, in_shelf_title_, L"Title of show, game, hobby, or task");
    // Each problem is told where it is
    const bool dur_err = composer_duration() < 0 && dialog_err_ == L"Set a duration from 5 to 480 min.", step_err = dialog_err_ == L"Write the first 5-minute step.";
    if (!dur_err && !step_err) y = form_error(l, y, r, dialog_err_);
    y = form_label(l, y + kGapCard, r, L"Duration");
    draw_duration_choices(l, y, r);
    y += kButtonH;
    if (dur_err) y = form_error(l, y, r, dialog_err_);

    const Shelf* on = shelf_list(comp_shelf_id_);
    const bool work = on && on->bucket == LifeBucket::Work; // something to do has a first step and may be due
    y = draw_steps_editor(l, y + kGapCard, r, /*required=*/work, /*heading=*/false);
    if (step_err) y = form_error(l, y, r, dialog_err_);
    if (work) {
        const int64_t today = local_day_of(now_epoch());
        const std::string d0 = day_key(today), d1 = day_key(today + 1);
        int64_t due = 0;
        const bool dated = parse_day_key(comp_due_day_, due) && comp_due_day_ != d0 && comp_due_day_ != d1;
        const std::wstring date = dated ? to_wide(day_month(due, today)) + L" ▾" : std::wstring(L"On Date ▾");
        y = form_label(l, y + kGapCard, r, L"Due");
        const D2D1_RECT_F date_r = D2D1::RectF(r - (r - l) * 0.25f, y, r, y + kButtonH);
        draw_segmented(D2D1::RectF(l, y, r, y + kButtonH), {L"None", L"Today", L"Tomorrow", date}, comp_due_day_.empty() ? 0 : comp_due_day_ == d0 ? 1 : comp_due_day_ == d1 ? 2 : 3, "msd_",
                       [this, d0, d1, date_r, day = dated ? due : today](int i) {
            if (i == 3) open_mini_month(MiniMonthTarget::DueDay, day, date_r);
            else comp_due_day_ = i == 0 ? std::string() : i == 1 ? d0 : d1;
        });
        if (mm_.open && mm_.target == MiniMonthTarget::DueDay) mm_.anchor = date_r;
        y += kButtonH;
    }
    return form_target(l, y + kGapCard, r, TextFieldId::ShelfLaunch, in_shelf_launch_, L"Web link or local file path", "ms_brw");
}

AppWindow::DialogSpec AppWindow::dialog_pause() {
    static constexpr int kPauses[3] = {5, 10, 15}, kGentlePauses[5] = {0, 5, 15, 30, 60};
    DialogSpec d{L"Pause Block", "pb_x"};
    d.narrow = true;
    d.body = [this](float l, float y, float r) {
        constexpr float kLabelMore = 4.0f; // with so little in the dialog, labels stand a little freer
        const bool gentle = session_is_gentle(sched_.session());
        y = form_label(l, y, r, gentle ? L"Next step, to pick this up again (optional)" : L"Next step, to pick this up again") + kLabelMore;
        draw_text_input(D2D1::RectF(l, y, r, y + kButtonH), TextFieldId::PauseNote, in_pause_note_, L"Solve problem 4");
        y = form_error(l, y + kButtonH, r, dialog_err_);
        y = form_label(l, y + kGapCard, r, L"For") + kLabelMore;
        const D2D1_RECT_F choices = D2D1::RectF(l, y, r, y + kButtonH);
        y += kButtonH;
        if (gentle) {
            draw_segmented(choices, {L"No Limit", L"5 min", L"15 min", L"30 min", L"60 min"}, index_of(kGentlePauses, pause_minutes_), "pb_m", [this](int i) { pause_minutes_ = kGentlePauses[i]; });
            return y;
        }
        draw_segmented(choices, {L"5 min", L"10 min", L"15 min"}, index_of(kPauses, pause_minutes_), "pb_m", [this](int i) { pause_minutes_ = kPauses[i]; });
        const int more = pause_state(sched_.session()).left - 1;
        return form_note(l, y, r, more <= 0 ? std::wstring(L"The last pause of this block.")
                                            : std::to_wstring(more) + (more == 1 ? L" more pause" : L" more pauses") + L" after this one, once you have worked for as long as you paused.");
    };
    d.right = {{L"Pause", "pb_ok", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("pb_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_adjust() {
    DialogSpec d{L"Adjust Block", "bt_x"};
    const auto t = std::find_if(tasks_.begin(), tasks_.end(), [&](const TaskBlock& b) { return b.id == adjust_task_id_; });
    if (!adjust_task_id_.empty() && t != tasks_.end()) {
        // Opened by a second delay: nothing of this block runs yet, so it can start shorter
        const auto start_for = [this, id = t->id, launch = t->launch_target](int secs) {
            close_modal();
            start_session([this, id, secs]() {
                if (!sched_.start_task(id, false, now_epoch())) return false;
                sched_.session().remaining_seconds = sched_.session().total_seconds = secs;
                return true;
            }, launch);
            refresh_sightline();
        };
        d.body = [this, start_for, title = to_wide(t->title)](float l, float y, float r) {
            y = form_text(l, y, r, title + L" was delayed twice. Start smaller?");
            return form_options(l, y + kGapCard, r, {
                {L"10-minute step", L"Start now, for 10 minutes", L"Start", "bt1", kBtnPrimary, [start_for]() { start_for(600); }},
                {L"20-minute sprint", L"Start now, for 20 minutes", L"Start", "bt3", kBtn, [start_for]() { start_for(1200); }},
                {L"Keep the delay", L"It reminds again later", L"Keep", "bt2", kBtn, [this]() { close_modal(); }}});
        };
        return d;
    }
    const auto shrink_to = [this](int secs) {
        sched_.shorten_to(secs);
        close_modal();
        refresh_sightline();
    };
    d.body = [this, shrink_to](float l, float y, float r) {
        y = form_text(l, y, r, L"Time already spent still counts.");
        const std::string why = pause_problem(sched_.session());
        return form_options(l, y + kGapCard, r, {
            {L"10-minute step", L"Shrink what is left to 10 minutes", L"Shrink", "bt1", kBtnPrimary, [shrink_to]() { shrink_to(600); }},
            {L"20-minute sprint", L"Set what is left to 20 minutes", L"Switch", "bt3", kBtn, [shrink_to]() { shrink_to(1200); }},
            {L"Pause", !why.empty() ? to_wide(why) : session_is_gentle(sched_.session()) ? std::wstring(L"For as long as you like") : std::wstring(L"Note the next step, for up to 15 minutes"), L"Pause…", "bt2", kBtn, [this]() {
                close_modal();
                open_pause();
            }, why.empty() && sched_.session().running}});
    };
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_shutdown() {
    if (shutdown_show_sugg_) {
        const auto close = [this]() { shutdown_show_sugg_ = false; close_modal(); };
        const auto pick = sched_.pick_free_time_suggestion(suggestion_idx_);
        DialogSpec d{L"Optional Activity", "sde_x", /*brief=*/true};
        d.on_close = close;
        d.right = {{L"Close", "sde_ch", kBtn, close}};
        if (!pick) {
            d.body = [this](float l, float y, float r) { return form_text(l, y, r, L"Nothing is on the shelves."); };
            return d;
        }
        d.body = [this, item = *pick](float l, float y, float r) {
            y = draw_cap(to_wide(item.title), l, y, r, fmt_h2_.Get(), kTextPrimary) + kGapItem;
            return draw_cap(to_wide(shelf_item_details(item, /*with_progress=*/true)), l, y, r, fmt_small_.Get(), kTextSecondary);
        };
        d.left = {{L"Another", "sde_nx", kBtn, [this]() { ++suggestion_idx_; }}};
        d.right.insert(d.right.begin(), {L"Create Block…", "sde_go", kBtnPrimary, [this, item = *pick]() {
            shutdown_show_sugg_ = false;
            close_modal();
            open_block_from(item);
        }});
        return d;
    }
    if (park_count_gen_ != data_gen_) { // counted once, not every frame
        park_count_gen_ = data_gen_;
        park_count_ = sched_.count_unfinished_work(now_epoch());
    }
    const bool costs = parking_costs_a_day();
    const int n = park_count_, left = days_off_.left;
    DialogSpec d{L"Park & Close", "sd_x", /*brief=*/true};
    d.body = [this, costs, n, left](float l, float y, float r) {
        y = form_text(l, y, r, costs && left == 0 ? L"Under 15 min of work today and no days off left. " + next_day_off_text() + L"."
            : costs ? L"Under 15 min of work today, so this takes 1 of " + std::to_wstring(left) + (left == 1 ? L" day off." : L" days off.")
            : n == 0 ? std::wstring(L"Nothing to move. Repeating blocks still remind this evening.")
            : std::to_wstring(n) + (n == 1 ? L" unfinished work block" : L" unfinished work blocks") + L" will move to tomorrow.");
        const std::string open = costs && left == 0 ? std::string() : categories::off_duty_names(category_rules_);
        return open.empty() ? y : form_text(l, y + kGapItem, r, to_wide(open) + (open.find(" and ") == std::string::npos ? L" is" : L" are") + L" allowed until " + reset_time_label() + L".");
    };
    d.right = {{costs ? L"Take Day Off" : L"Enter Off-Duty Mode", "sd_go", kBtnPrimary, [this]() {
        const int64_t now_s = now_epoch();
        if (parking_costs_a_day()) {
            close_modal();
            take_day_off();
            return;
        }
        after_this_.clear();
        sched_.stop_all(now_s, /*log_partial=*/true);
        sched_.park_work(now_s);
        if (!settings_.off_duty) {
            db_.add_milestone_event(MilestoneEvent{0, sched_.day_bucket(now_s), now_s, "off_duty", "Off-Duty Mode", ""});
        }
        settings_.off_duty = true;
        settings_.off_duty_day = sched_.day_bucket(now_s);
        persist_settings();
        reload_cache();
        play_pad_preview(settings_.default_pad);
        if (!sched_.pick_free_time_suggestion(suggestion_idx_ = SchedulerEngine::random_pick()).has_value()) { close_modal(); return; }
        shutdown_show_sugg_ = true;
        modal_content_h_ = 0.0f; // another body: measure it
    }, !costs || left > 0}, cancel_button("sd_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_emergency_exit() {
    DialogSpec d{L"Emergency Exit", "ex_x"};
    d.body = [this](float l, float y, float r) {
        // As tall as the taller of the two, so choosing never resizes the dialog
        const float end = y + kButtonH + kGapCard + kCap13 + kGapItem + kButtonH + (exits_.empty() ? 0.0f : kGapItem + kCap13);
        draw_segmented(D2D1::RectF(l, y, r, y + kButtonH), {L"Utility Access", L"Full Exit"}, exit_tab_, "ex_t", [this](int i) {
            exit_tab_ = i;
            focused_field_ = (i == 1) ? TextFieldId::ExitReason : TextFieldId::None;
        });
        y += kButtonH + kGapCard;
        if (exit_tab_ == 0) {
            const int64_t left_s = utility_unlock_until_epoch_ - now_epoch();
            y = form_text(l, y, r, L"Unlocks calls, email, maps, transit and banking for 30 minutes. Entertainment stays locked.");
            if (left_s > 0) y = form_note(l, y, r, L"Unlocked now, for " + std::to_wstring(std::max<int64_t>(1, (left_s + 59) / 60)) + L" more min.");
            return std::max(y, end);
        }
        // Opened by something the running block does not allow: say what has to end first
        const std::wstring first = (after_exit_ && sched_.guarded().active) ? L"End “" + to_wide(sched_.guarded().title) + L"” first. " : L"";
        y = form_field(l, y, r, first + L"Reason (saved to Coach Digest)", TextFieldId::ExitReason, in_exit_reason_, L"Brief note on why the session ended early");
        y = form_error(l, y, r, dialog_err_);
        if (!exits_.empty()) {
            draw_cap(to_wide("Last time, " + exits_.front().timestamp + ": " + exits_.front().justification), l, y + kGapItem, r, fmt_small_.Get(), kTextSecondary);
            y += kGapItem + kCap13;
        }
        return std::max(y, end);
    };
    if (exit_tab_ == 0) d.right = {{L"Unlock for 30 min", "ex_go0", kBtnPrimary, [this]() {
        utility_unlock_until_epoch_ = now_epoch() + 1800;
        close_modal();
    }}};
    else d.right = {{L"End Active Block", "ex_gof", kBtnDelete, [this]() { submit_active_modal(); }, dialog_err_.empty()}};
    d.right.push_back(cancel_button("ex_c"));
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_quit() {
    DialogSpec d{L"Quit Lucent", "ql_x"};
    d.body = [this](float l, float y, float r) {
        const auto reopens = [](int64_t at) { return L"Reopens at " + to_wide(hhmm_of(static_cast<int>((at - local_epoch_at(local_day_of(at), 0)) / 60))) + L". "; };
        const int64_t now_s = now_epoch();
        const int per_day = hour_quits_per_day(), hours = hour_quits_left(settings_, sched_.day_bucket(now_s), per_day), left = days_off_.left;
        const std::wstring hour = hours > 0 ? reopens(now_s + 3600) + std::to_wstring(hours) + L" of " + std::to_wstring(per_day) + L" left today"
            : per_day < kHourQuitsPerDay ? L"Used today. Only once when a limit is reached" : L"Used twice today";
        const std::wstring day = days_off_.today ? reopens(next_reset_s()) + L"Today is a day off already"
            : left > 0 ? reopens(next_reset_s()) + L"Takes 1 of " + std::to_wstring(left) + (left == 1 ? L" day off" : L" days off")
            : L"No days off left. " + next_day_off_text();
        y = form_text(l, y, r, L"Reminders, limits and blocking stop until Lucent reopens.");
        return form_options(l, y + kGapCard, r, {
            {L"For 1 hour", hour, L"Quit", "ql_1h", kBtn, [this]() { quit_for(false); }, hours > 0},
            {L"Until tomorrow", day, L"Quit", "ql_day", kBtn, [this]() { quit_for(true); }, days_off_.today || left > 0},
            {L"Restart", new_version_.ready() ? L"A new version is ready. Comes back at once" : L"Comes back at once, and a running block goes on", L"Restart", "ql_again", kBtn, [this]() { restart(); }}});
    };
    d.right = {{L"Hide to Tray", "ql_tray", kBtnPrimary, [this]() {
        close_modal();
        hide_to_tray();
    }}, cancel_button("ql_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_calibrate_mouse() {
    DialogSpec d{L"Calibrate Mouse Sensitivity", "cm_x"};
    d.body = [this](float l, float y, float r) {
        constexpr float kOtherW = 104.0f;
        const bool measuring = win_tel_.is_calibrating();
        y = form_heading(l, y, r, L"Set it");
        form_field(r - kOtherW, y, r, L"Other (DPI)", TextFieldId::MouseCpiInput, in_mouse_cpi_, L"800");
        y = form_choice(l, y, r - kOtherW - 16.0f, L"Common presets (DPI)", {L"400", L"800", L"1000", L"1200", L"1600", L"3200"}, index_of(kCpiPresets, parse_int_or(in_mouse_cpi_, 800)), "cp_", [this](int i) {
            in_mouse_cpi_ = std::to_wstring(kCpiPresets[i]);
            cal_measured_cpi_ = static_cast<double>(kCpiPresets[i]);
        });
        y = form_note(l, y, r, std::format(L"Active setting: {} DPI", static_cast<int>(std::round(settings_.mouse_cpi))));
        y = form_error(l, y, r, dialog_err_);

        y = form_heading(l, y + kGapGroup, r, L"Or measure it");
        y = form_choice(l, y, r, L"Reference distance", {L"10 cm (Ruler)", L"8.56 cm (Card)", L"1 in (2.54 cm)"}, cal_ref_idx_, "cr_", [this](int i) { cal_ref_idx_ = i; });
        const double counts = win_tel_.calibration_straight_counts();
        const double now_cpi = counts >= 20.0 ? std::clamp(counts / kCalRefInches[cal_ref_idx_ % 3], 100.0, 30000.0) : 0.0;
        y = form_note(l, y, r, measuring ? std::format(L"Slide the mouse straight across, then stop or press Space. So far: {:.0f} DPI", now_cpi)
                               : cal_measured_cpi_ >= 100.0 ? std::format(L"Measured: {:.0f} DPI. Save applies it.", cal_measured_cpi_)
                               : std::wstring(L"Place the mouse at the start mark, select Start Measuring, slide straight, and stop."));
        y += kGapCard;
        const std::wstring_view label = measuring ? L"Stop Measuring" : L"Start Measuring";
        draw_button(D2D1::RectF(l, y, l + button_w(label), y + kButtonH), label, "cm_meas", measuring ? kBtnOn : kBtn, [this]() {
            if (!win_tel_.is_calibrating()) {
                cal_measured_cpi_ = 0.0;
                win_tel_.start_calibration();
                animating_ = true;
                return;
            }
            const double n = win_tel_.calibration_straight_counts();
            win_tel_.stop_calibration();
            if (n < 40.0) {
                show_toast(L"Move the mouse farther across the reference to measure.");
                return;
            }
            cal_measured_cpi_ = std::clamp(n / kCalRefInches[cal_ref_idx_ % 3], 100.0, 30000.0);
            in_mouse_cpi_ = std::to_wstring(static_cast<int>(std::round(cal_measured_cpi_)));
        });
        return y + kButtonH;
    };
    d.right = {{L"Save", "cm_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("cm_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_confirm_clear() {
    DialogSpec d{L"Delete All Local Data", "cd_x", /*brief=*/true};
    d.body = [this](float l, float y, float r) {
        return form_text(l, y, r, L"Permanently delete all blocks, habits, shelf items, limits and statistics? This cannot be undone.");
    };
    d.right = {{L"Delete All Data", "cd_go", kBtnDelete, [this]() { submit_active_modal(); }}, cancel_button("cd_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_count_idle() {
    DialogSpec d{L"Count Without Input", "ci_x"};
    d.body = [this](float l, float y, float r) {
        if (count_idle_.due_s > 0) {
            y = form_text(l, y, r, L"This list starts " + starts_label(count_idle_.due_s) + L". Until then, what you took out still counts.") + kGapItem;
            draw_button(D2D1::RectF(l, y, l + button_w(L"Cancel Change"), y + kButtonH), L"Cancel Change", "ci_keep", kBtn, [this]() {
                set_count_idle({count_idle_.now, {}, 0});
                set_rule_fields(count_idle_.now);
            });
            y += kButtonH + kGapGroup;
        }
        const int minutes = std::max(1, settings_.afk_threshold_sec / 60);
        y = form_text(l, y, r, L"While one of these is in front, its time counts even after " + std::to_wstring(minutes) + (minutes == 1 ? L" minute" : L" minutes") + L" without mouse or keyboard input.") + kGapCard;
        y = draw_rules_editor(l, y, r);
        const MatchRules edited = rule_fields();
        const categories::CountIdle after = categories::edit_count_idle(count_idle_, edited, has_limits(), now_epoch(), settings_.daily_reset_hour);
        if (after.due_s > 0 && !(count_idle_.due_s > 0 && categories::same_matches(edited, count_idle_.later)) && rules_problem_.message.empty()) {
            y = form_text(l, y + kGapCard, r, L"What you take out keeps counting until " + starts_label(after.due_s) + L".");
        }
        return rule_match::has_rules(edited) ? draw_rules_preview(l, y, r) : y;
    };
    d.right = {{L"Save", "ci_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("ci_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_terminals() {
    DialogSpec d{L"Programs in Terminals", "tm_x"};
    d.body = [this](float l, float y, float r) {
        refresh_terminal_preview();
        if (terminals_.due_s > 0) {
            y = form_text(l, y, r, L"These lists start " + starts_label(terminals_.due_s) + L". Until then, the earlier ones count.") + kGapItem;
            draw_button(D2D1::RectF(l, y, l + button_w(L"Cancel Change"), y + kButtonH), L"Cancel Change", "tm_keep", kBtn, [this]() {
                const terminals::Lists now = terminals_.now;
                set_terminals({now, {}, 0});
                show_terminal_lists(now);
            });
            y += kButtonH + kGapGroup;
        }
        y = form_text(l, y, r, L"While a terminal is in front, its time goes to the program running inside it.") + kGapCard;
        const auto list = [&](const wchar_t* label, TextFieldId id, const wchar_t* hint, const std::string& names) {
            y = form_label(l, y, r, label);
            const float h = rule_field_height(id, r - l, kButtonH);
            draw_rule_input(D2D1::RectF(l, y, r, y + h), id, hint);
            y += h;
            const bool typing = suggest_.open && suggest_.typing && suggest_.field == id && !app_suggestions().empty();
            if (const std::string p = terminals::problem(names); !p.empty() && !typing) y = form_error(l, y, r, to_wide(p));
            y += kGapCard;
        };
        const terminals::Lists typed = typed_terminals();
        list(L"Terminals", TextFieldId::TerminalApps, L"alacritty.exe", typed.terminals);
        list(L"Shells", TextFieldId::TerminalShells, L"pwsh.exe, cmd.exe", typed.shells);

        y = form_label(l, y, r, L"Preview");
        if (terminal_rows_.empty()) {
            y = draw_cap(L"No terminal from this list is open.", l, y, r, fmt_small_.Get(), kTextSecondary);
        } else {
            constexpr float kSpare = (kRowTwoH - kTwoLines) * 0.5f;
            y += 8.0f - kSpare;
            for (size_t i = 0; i < terminal_rows_.size(); ++i) {
                if (i > 0) draw_line(l, r, y);
                draw_two_lines(l, y + kRowTwoH * 0.5f, r, terminal_rows_[i].first, {}, kTextSecondary, terminal_rows_[i].second);
                y += kRowTwoH;
            }
            y -= kSpare;
        }
        if (terminals_after_.due_s > 0 && !(terminals_.due_s > 0 && terminals_after_.later == terminals_.later)) {
            y = form_text(l, y + kGapCard, r, to_wide(terminals_because_) + L" has a limit, so this changes " + starts_label(terminals_after_.due_s) + L".");
        }
        return y;
    };
    d.right = {{L"Save", "tm_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("tm_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_category_rule() {
    const bool is_edit = !editing_id_.empty();
    DialogSpec d{is_edit ? L"Edit Rule" : L"Add Rule", "ce_x"};
    d.body = [this](float l, float y, float r) { return draw_rule_form(l, y, r); };
    d.right = {{is_edit ? L"Save Changes" : L"Save Rule", "ce_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("ce_cn")};
    const categories::RuleChange* change = waiting_change(editing_id_);
    if (is_edit && !(change && change->remove)) d.left = {{L"Delete", "ce_del", kBtnDeleteSoft, [this, id = editing_id_]() {
        const auto it = std::find_if(category_rules_.begin(), category_rules_.end(), [&](const CategoryRule& r) { return r.id == id; });
        if (it == category_rules_.end()) return;
        const CategoryRule copy = *it;
        close_modal();
        delete_category_rule(copy);
    }}};
    return d;
}

CategoryRule AppWindow::rule_from_form() const {
    CategoryRule r{};
    r.id = editing_id_;
    r.name = text::trim_ascii(PlatformWin::to_utf8(in_cat_rule_name_));
    r.rules = rule_fields();
    r.category = PlatformWin::to_utf8(in_cat_name_);
    if (comp_cat_bucket_ == 3) {
        r.bucket = LifeBucket::Fun;
        r.category = categories::kDrift;
    } else {
        r.bucket = static_cast<LifeBucket>(std::clamp(comp_cat_bucket_, 0, 2));
    }
    if (comp_limited_) {
        r.daily_limit_sec = std::max(0, parse_int_or(in_limit_mins_, 0)) * 60;
        r.checkin_every_sec = r.daily_limit_sec > 0 ? comp_checkin_min_ * 60 : 0;
        r.allow_off_duty = comp_off_duty_;
    }
    return r;
}

namespace {

std::wstring limit_words(const CategoryRule& r) {
    return r.daily_limit_sec == 0 ? std::wstring(L"always blocked") : std::to_wstring(r.daily_limit_sec / 60) + L" min a day";
}

} // namespace

// At the top of a rule's dialog: what waits, and a way to take it back.
float AppWindow::draw_waiting_change(float l, float y, float r) {
    const categories::RuleChange* c = waiting_change(editing_id_);
    const auto rule = std::find_if(category_rules_.begin(), category_rules_.end(), [&](const CategoryRule& x) { return x.id == editing_id_; });
    if (!c || rule == category_rules_.end()) return y;
    const std::wstring at = starts_label(c->due_s);
    y = form_text(l, y, r, (c->remove ? L"This rule is deleted " + at : L"These settings start " + at) + L". Until then: " + limit_words(*rule) + L".") + kGapItem;
    const std::wstring_view label = c->remove ? L"Keep Rule" : L"Cancel Change";
    draw_button(D2D1::RectF(l, y, l + button_w(label), y + kButtonH), label, "ce_keep", kBtn, [this, copy = *rule]() {
        cancel_rule_change(copy.id);
        open_edit_category_rule(copy);
    });
    return y + kButtonH + kGapGroup;
}

float AppWindow::draw_rule_form(float l, float y, float r) {
    y = draw_waiting_change(l, y, r);
    y = form_field(l, y, r, L"Rule name", TextFieldId::CatRuleName, in_cat_rule_name_, L"Lecture sites");
    y = form_heading(l, y + kGapGroup, r, L"Matches");
    y = draw_rules_editor(l, y, r);
    y = draw_rules_preview(l, y, r);

    y = form_heading(l, y + kGapGroup, r, L"Category");
    y = form_choice(l, y, r, L"Life bucket", {kRuleBuckets[0], kRuleBuckets[1], kRuleBuckets[2], kRuleBuckets[3]}, comp_cat_bucket_, "cb_", [this](int i) {
        // Keep a custom label; replace one that is still a built-in default.
        static constexpr const wchar_t* kDefaults[] = {L"", L"Work", L"Hobby", L"Fun", L"Mindless Drift", L"Communication", L"System", L"Uncategorized"};
        const bool was_default = std::any_of(std::begin(kDefaults), std::end(kDefaults), [&](const wchar_t* s) { return in_cat_name_ == s; });
        comp_cat_bucket_ = i;
        // Drift is recognized by its label, in Statistics and by the guard, so choosing it sets it
        if (was_default || i == 3) in_cat_name_ = kRuleBuckets[i];
    });
    y = form_field(l, y + kGapCard, r, L"Label", TextFieldId::CatName, in_cat_name_, L"Work, Study, 3D Art, Gaming, or Mindless Drift");
    y = form_note(l, y, r, L"Shown in charts and breakdowns.");

    y = form_heading(l, y + kGapGroup, r, L"Limit");
    const int limit_min = comp_limited_ ? parse_int_or(in_limit_mins_, -1) : -1, usual = index_of(kLimitMinutes, limit_min);
    y = form_choice(l, y, r, L"Minutes a day", {L"No Limit", L"Block Always", L"15 min", L"30 min", L"60 min"}, !comp_limited_ ? 0 : usual < 0 ? -1 : usual + 1, "clm_", [this](int i) {
        comp_limited_ = i > 0;
        if (i > 0) in_limit_mins_ = std::to_wstring(kLimitMinutes[i - 1]);
        if (focused_field_ == TextFieldId::LimitMins) focused_field_ = TextFieldId::None;
        reveal_limit_ = i > 0;
    });
    if (comp_limited_ && (limit_min != 0 || focused_field_ == TextFieldId::LimitMins)) {
        y += kGapItem;
        draw_text_input(D2D1::RectF(l, y, l + 72.0f, y + kButtonH), TextFieldId::LimitMins, in_limit_mins_, L"45");
        draw_mid(L"for everything this rule matches. Resets at " + reset_time_label() + L".", l + 72.0f + kGapItem, y + kButtonH * 0.5f, r, fmt_small_.Get(), kTextSecondary);
        y = form_choice(l, y + kButtonH + kGapCard, r, L"Check in every", {L"Off", L"5 min", L"10 min", L"15 min", L"30 min"}, index_of(kCheckinMinutes, comp_checkin_min_), "clc_",
                        [this](int i) { comp_checkin_min_ = kCheckinMinutes[i]; });
    }
    if (comp_limited_) {
        y = form_check(l, y + kGapCard, r, L"Allow after Park & Close", L"Unblocked from then until " + reset_time_label() + L", or until you go back to work.", comp_off_duty_, "clo", [this]() { comp_off_duty_ = !comp_off_duty_; });
        if (reveal_limit_ && y + 16.0f > modal_body_clip_.bottom) {
            modal_scroll_target_ = modal_scroll_y_ + y + 16.0f - modal_body_clip_.bottom;
            animating_ = animations_enabled();
            request_redraw();
        }
        reveal_limit_ = false;
    }
    if (const auto old = std::find_if(category_rules_.begin(), category_rules_.end(), [&](const CategoryRule& x) { return x.id == editing_id_; });
        old != category_rules_.end() && old->has_limit()) {
        const CategoryRule edited = rule_from_form();
        const categories::RuleChange* waiting = waiting_change(editing_id_);
        const categories::RuleEdit e = categories::split_edit(&*old, edited, now_epoch(), settings_.daily_reset_hour);
        if (e.later && !(waiting && !waiting->remove && categories::same_rule(waiting->to, edited))) {
            y = form_text(l, y + kGapCard, r, L"This is looser, so it starts " + starts_label(e.later->due_s) + L". Until then: " + limit_words(e.now) + L".");
        }
    }
    // A problem with one rule already shows above, where it is fixed
    const bool shown = !rules_problem_.message.empty() && rules_problem_.field != MatchKind::None && dialog_err_ == to_wide(rules_problem_.message);
    return shown ? y : form_error(l, y, r, dialog_err_, kGapPart);
}

AppWindow::DialogSpec AppWindow::dialog_progress_goals() {
    DialogSpec d{L"Progress Goals", "pg_x"};
    d.body = [this](float l, float y, float r) {
        y = form_choice(l, y, r, L"Rolling window", {L"14 days", L"20 days", L"30 days"}, index_of(kGoalWindows, comp_goal_window_), "pgw_", [this](int i) { comp_goal_window_ = kGoalWindows[i]; });
        y = form_choice(l, y + kGapCard, r, L"Consistency goal", {L"Off", L"60%", L"75%", L"85%"}, index_of(kGoalTargets, comp_goal_target_pct_), "pgt_", [this](int i) { comp_goal_target_pct_ = kGoalTargets[i]; });
        std::wstring goal = L"Counts active days across the rolling window without a percentage target.";
        if (comp_goal_target_pct_ > 0) {
            const int need = std::clamp((comp_goal_window_ * comp_goal_target_pct_ + 50) / 100, 1, comp_goal_window_), rest = std::max(0, comp_goal_window_ - need);
            goal = std::to_wstring(need) + L" of " + std::to_wstring(comp_goal_window_) + L" days meets the goal, leaving " + std::to_wstring(rest) + (rest == 1 ? L" open rest day." : L" open rest days.");
        }
        y = form_note(l, y, r, goal);
        y = form_choice(l, y + kGapCard, r, L"Daily active baseline", {L"5 min", L"15 min", L"30 min", L"45 min"}, index_of(kGoalBaselines, comp_goal_baseline_min_), "pgb_", [this](int i) { comp_goal_baseline_min_ = kGoalBaselines[i]; });
        return form_note(l, y, r, L"A day qualifies with any completed block, habit, or at least " + std::to_wstring(comp_goal_baseline_min_) + L" min of Work or Hobby.");
    };
    d.right = {{L"Save Goals", "pg_sv", kBtnPrimary, [this]() { submit_active_modal(); }}, cancel_button("pg_cn")};
    return d;
}

AppWindow::DialogSpec AppWindow::dialog_guard_appeal() {
    DialogSpec d{L"Appeal", "ga_x"};
    d.body = [this](float l, float y, float r) {
        const GuardTarget t = appeal_event_.target();
        const std::wstring app = to_wide(t.app_exe);
        y = draw_cap(!appeal_event_.target_label.empty() ? to_wide(appeal_event_.target_label) : app, l, y, r, fmt_body_bold_.Get(), kTextPrimary) + kGapItem;
        y = form_field(l, y + kGapPart - kGapItem, r, sched_.session().active ? L"Why is this needed for the current block?" : L"Why is this needed?", TextFieldId::AppealReason, in_appeal_reason_, L"e.g. Watching MIT 8.01 lecture for Problem 2");
        const bool web = GuardEngine::is_web_target(t), block = sched_.session().active;
        y = form_choice(l, y + kGapCard, r, L"Ask for", {L"Allow Once", L"Allow Always"}, appeal_always_ ? 1 : 0, "ga_a", [this](int i) { if (!appeal_pending_ && !appeal_done_) appeal_always_ = i == 1; });
        const std::wstring what = web ? std::wstring(L"Only this page") : app;
        y = form_note(l, y, r, !appeal_always_ ? what + (block ? L", until this block ends." : L", until " + reset_time_label() + L".")
                               : what + (block ? L", whenever this task runs." : L", every day.") + L" It may be allowed only once.");
        if (!appeal_pending_ && appeal_feedback_.empty()) return y;
        return y + kGapPart + draw_message(l, y + kGapPart, r, appeal_pending_ ? std::wstring(L"Checking the appeal…") : appeal_feedback_, appeal_pending_ ? 0 : appeal_feedback_ok_ ? 3 : 2);
    };
    // Enabled whenever no check is running: a too-short reason is told inline on submit
    if (appeal_done_) {
        d.right = {{L"Done", "ga_ok", kBtnPrimary, [this]() { leave_appeal(); }}};
        return d;
    }
    d.right = {{appeal_pending_ ? L"Checking…" : L"Submit Appeal", "ga_go", kBtnPrimary, [this]() { submit_guard_appeal(); }, !appeal_pending_}, cancel_button("ga_cn")};
    return d;
}

} // namespace lucent::win
