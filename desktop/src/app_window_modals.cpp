#include "app_window_internal.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

constexpr Strictness kStrictLevels[3] = {Strictness::L1_Gentle, Strictness::L2_Focused, Strictness::L3_Lockdown};
constexpr TriggerType kHabitTriggers[3] = {TriggerType::PcUnlock, TriggerType::IdleReturn15m, TriggerType::AfterBlock};
constexpr int kBlockDurations[4] = {15, 25, 45, 60};
constexpr int kQuotaMinutes[4] = {0, 15, 30, 60};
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
constexpr float kDlgTitleStep = 40.0f; // title row (28) + 12
constexpr float kLabelH       = 17.0f;
constexpr float kLabelStep    = 19.0f; // label + 2
constexpr float kFieldH       = 34.0f; // text inputs and in-form buttons
constexpr float kChoiceH      = 28.0f; // segmented choices
constexpr float kFormGap      = 12.0f;
constexpr float kHintGap      = 4.0f;  // control to its help line
constexpr float kHintH        = 18.0f;
constexpr float kErrH         = 32.0f;

// Dialog height for `content` below the title: top margin + title step + content + 20 gap + footer.
constexpr float dialog_h(float content, bool compact) noexcept {
    return 18.0f + kDlgTitleStep + content + (compact ? (12.0f + 48.0f) : (20.0f + 60.0f));
}

} // namespace

// ============================================================================
// DIALOG CHROME (KDE HIG: contrasting outline, field labels, live validation, right-aligned footer)
// ============================================================================

void AppWindow::draw_dialog_title(const DialogFrame& f, float y, const std::wstring& title, const char* close_id,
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
float AppWindow::modal_height(bool compact, float err_h) const {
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
    case ModalKind::NewBlock: {
        const float strict = choice + (compact ? 18.0f : (kHintGap + kHintH));
        const float rep_extra = comp_repeat_custom_ ? (compact ? 30.0f : 36.0f) : 0.0f;
        const float wl_extra = (comp_strict_ != Strictness::L1_Gentle) ? field : 0.0f;
        return composer_chrome + field * 3.0f + choice * 3.0f + strict + sound + rep_extra + wl_extra + err_h + tune_h;
    }
    case ModalKind::NewHabit:
        return composer_chrome + field * 3.0f + choice + sound + err_h + tune_h;
    case ModalKind::NewShelfItem:
        return dialog_h(kLabelStep * 4.0f + kChoiceH + kFieldH * 3.0f + kFormGap * 3.0f, compact) + err_h;
    case ModalKind::NewQuota:
        return dialog_h(kLabelStep * 3.0f + kFieldH * 3.0f + kChoiceH + kFormGap * 3.0f, compact) + err_h;
    case ModalKind::ShutdownRitual:
        return dialog_h(shutdown_show_sugg_ ? 72.0f : 56.0f, false);
    case ModalKind::EmergencyExit:
        // Fixed to the taller tab (reason field + last exit), so switching tabs never resizes the dialog
        return dialog_h(kLabelStep + kFieldH + kFormGap + 40.0f, false);
    case ModalKind::CalibrateMouse:
        return dialog_h(kLabelStep * 2.0f + kChoiceH * 2.0f + 68.0f + kFieldH + kFormGap * 3.0f, compact) + err_h;
    case ModalKind::ConfirmClearData:
        return dialog_h(44.0f + kFormGap + kHintH, false);
    case ModalKind::CategoryRules:
        return std::min(460.0f, 132.0f + std::max<float>(120.0f, static_cast<float>(category_rules_.size()) * (kRowTallH + kRowGap)));
    case ModalKind::EditCategoryRule:
        return dialog_h(kLabelStep * 4.0f + kFieldH * 2.0f + kChoiceH * 2.0f + kFormGap * 3.0f, compact) + err_h;
    case ModalKind::ProgressGoals:
        return dialog_h(kLabelStep * 3.0f + kChoiceH * 3.0f + (kHintGap + kHintH) * 2.0f + kFormGap * 2.0f, false);
    case ModalKind::GuardAppeal:
        return dialog_h(52.0f + kFormGap + kLabelStep + kFieldH +
                        ((appeal_feedback_.empty() && !appeal_pending_) ? 0.0f : (kFormGap + kFieldH)), false);
    case ModalKind::BarrierTriage:
        // No footer: 22 bottom margin, matching the sides
        return 18.0f + kDlgTitleStep + 22.0f + 8.0f + kFieldH * 3.0f + 8.0f * 2.0f + 22.0f;
    case ModalKind::SoftBlockEnd:
        // Untitled: eyebrow, title and message, then the footer
        return 18.0f + 22.0f + 38.0f + 24.0f + 20.0f + 60.0f;
    default:                          return 250.0f;
    }
}

void AppWindow::draw_modal(float w, float h) {
    // Prevent background page fields/sliders/buttons from ever intercepting modal clicks or focus
    buttons_.clear();
    fields_.clear();
    sliders_.clear();

    const float alpha = std::clamp(modal_anim_, 0.0f, 1.0f);
    brush_->SetColor(rgba(2, 6, 14, 0.74f * alpha));
    dc_->FillRectangle(D2D1::RectF(0, 0, w, h), brush_.Get());
    buttons_.push_back(HitButton{D2D1::RectF(0, 0, w, h), hash_id("scrim", 5), [this]() { close_modal(); }, true});

    DialogFrame f;
    f.compact = (h < 520.0f);
    f.err = validate_active_modal();
    f.show_err = !f.err.empty() &&
        (modal_submit_attempted_ ||
         (modal_ == ModalKind::NewBlock && !in_block_time_.empty() && !in_block_title_.empty()) ||
         (modal_ == ModalKind::NewQuota && (!in_quota_name_.empty() || !in_quota_links_.empty())) ||
         (modal_ == ModalKind::EditCategoryRule && (!in_cat_pattern_.empty() || !in_cat_name_.empty())) ||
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

    fill_cached_grad_rrect(f.m, 14.0f, grad_modal_.Get());
    brush_->SetColor(rgba(186, 224, 255, 0.34f));
    dc_->DrawRoundedRectangle(inset_rrect(f.m, 14.0f, 1.25f), brush_.Get(), 1.25f);
    buttons_.push_back(HitButton{f.m, hash_id("modal_eat", 9), []() {}, true});

    switch (modal_) {
    case ModalKind::NewBlock:
    case ModalKind::NewHabit:         draw_modal_composer(f); break;
    case ModalKind::NewShelfItem:     draw_modal_shelf_item(f); break;
    case ModalKind::NewQuota:         draw_modal_quota(f); break;
    case ModalKind::SoftBlockEnd:     draw_modal_soft_block_end(f); break;
    case ModalKind::BarrierTriage:    draw_modal_barrier_triage(f); break;
    case ModalKind::ShutdownRitual:   draw_modal_shutdown(f); break;
    case ModalKind::EmergencyExit:    draw_modal_emergency_exit(f); break;
    case ModalKind::CalibrateMouse:   draw_modal_calibrate_mouse(f); break;
    case ModalKind::ConfirmClearData: draw_modal_confirm_clear(f); break;
    case ModalKind::CategoryRules:    draw_modal_category_rules(f); break;
    case ModalKind::EditCategoryRule: draw_modal_edit_category_rule(f); break;
    case ModalKind::ProgressGoals:    draw_modal_progress_goals(f); break;
    case ModalKind::GuardAppeal:      draw_modal_guard_appeal(f); break;
    case ModalKind::None:             break;
    }
}

// ============================================================================
// DIALOGS
// ============================================================================

void AppWindow::draw_modal_composer(const DialogFrame& f) {
    const bool is_h = (modal_ == ModalKind::NewHabit);
    const bool compact = f.compact;
    const float ml = f.ml;
    const float ih = compact ? 28.0f : kFieldH;
    const float bh = compact ? 24.0f : kChoiceH;
    const float gap = compact ? 6.0f : kFormGap;
    const float lbl_h = compact ? 14.0f : kLabelH;
    const float lbl_gap = compact ? 3.0f : (kLabelStep - kLabelH);
    float cy = compact ? (f.m.top + 12.0f) : f.top;

    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_h ? (is_edit ? L"Edit Habit" : L"New Habit") : (is_edit ? L"Edit Block" : L"New Block"),
                      "mc_x", compact ? 24.0f : 28.0f);
    cy += compact ? 28.0f : kDlgTitleStep;

    float br = f.mr;
    const float body_start_y = begin_dialog_body(f, cy, 60.0f, br);
    cy = body_start_y;
    auto label = [&](const wchar_t* text, float right) {
        draw_text(text, D2D1::RectF(ml, cy, right, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
    };

    if (!is_h) {
        label(L"Title", br - 92.0f);
        draw_text(L"Start time", D2D1::RectF(br - 84.0f, cy, br, cy + lbl_h), fmt_small_.Get(), kTextSecondary);
        cy += lbl_h + lbl_gap;
        draw_text_input(D2D1::RectF(ml, cy, br - 92.0f, cy + ih), TextFieldId::BlockTitle, in_block_title_, L"Study Physics, Ch. 4");
        draw_text_input(D2D1::RectF(br - 84.0f, cy, br, cy + ih), TextFieldId::BlockTime, in_block_time_, L"19:00");
    } else {
        label(L"Habit title", br);
        cy += lbl_h + lbl_gap;
        draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTitle, in_block_title_, L"Drink water and stretch");
    }
    cy += ih + gap;

    if (!is_h) {
        label(L"Category", br);
        cy += lbl_h + lbl_gap;
        draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"Work", L"Hobby", L"Fun"}, comp_bucket_, "mb_",
                       [this](int i) { comp_bucket_ = i; });
        cy += bh + gap;

        label(L"Strictness", br - 30.0f);
        D2D1_RECT_F help_r = D2D1::RectF(br - 20.0f, cy - 2.0f, br, cy + lbl_h + 1.0f);
        strict_help_rect_ = clip_hit_rect(help_r);
        draw_button(help_r, L"?", "ms_hlp", strict_help_pinned_ ? 5 : 0, [this]() {
            strict_help_pinned_ = !strict_help_pinned_;
        });
        cy += lbl_h + lbl_gap;
        draw_segmented(D2D1::RectF(ml, cy, br, cy + bh),
                       {strict_word(kStrictLevels[0]), strict_word(kStrictLevels[1]), strict_word(kStrictLevels[2])},
                       index_of(kStrictLevels, comp_strict_), "ms_", [this](int i) { comp_strict_ = kStrictLevels[i]; });
        cy += bh + (compact ? 3.0f : kHintGap);
        // Inline help directly below Strictness (KDE HIG: never hide important explanation exclusively in hover tooltips)
        const wchar_t* strict_summary = L"Topmost reminder and contextual app & site guard during the block.";
        if (comp_strict_ == Strictness::L1_Gentle) {
            strict_summary = L"Topmost reminder, warm pad chime, and 1-click open. No blocking.";
        } else if (comp_strict_ == Strictness::L3_Lockdown) {
            strict_summary = L"Topmost reminder, app & site guard, and anti-bypass lockdown.";
        }
        const float hint_h = compact ? 15.0f : kHintH;
        draw_text(strict_summary, D2D1::RectF(ml, cy, br, cy + hint_h), fmt_small_.Get(), kTextMuted);
        cy += hint_h + gap;

        label(L"Duration", br);
        cy += lbl_h + lbl_gap;
        draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"15 min", L"25 min", L"45 min", L"60 min"},
                       index_of(kBlockDurations, comp_dur_min_), "md_",
                       [this](int i) { comp_dur_min_ = kBlockDurations[i]; });
        cy += bh + gap;

        // Repeat schedule (progressive disclosure: custom weekday pills only shown when Custom is selected)
        label(L"Repeat", br);
        cy += lbl_h + lbl_gap;
        const int rep_sel = comp_repeat_custom_ ? 3
            : (comp_repeat_mask_ == 0 ? 0 : (comp_repeat_mask_ == 0x7Fu ? 1 : (comp_repeat_mask_ == 0x3Eu ? 2 : 3)));
        draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"Once", L"Daily", L"Weekdays", L"Custom"}, rep_sel, "mrp_",
                       [this](int i) {
            if (i == 0) { comp_repeat_mask_ = 0; comp_repeat_custom_ = false; }
            else if (i == 1) { comp_repeat_mask_ = 0x7Fu; comp_repeat_custom_ = false; }
            else if (i == 2) { comp_repeat_mask_ = 0x3Eu; comp_repeat_custom_ = false; }
            else {
                comp_repeat_custom_ = true;
                if (comp_repeat_mask_ == 0) comp_repeat_mask_ = 0x3Eu;
            }
        });
        cy += bh + (comp_repeat_custom_ ? (compact ? 6.0f : 8.0f) : gap);

        if (comp_repeat_custom_) {
            // Weekday toggles are multi-select, so they are independent toggle buttons rather than a segmented control.
            static constexpr int kDayBits[7] = {1, 2, 3, 4, 5, 6, 0}; // Mon..Sun
            const wchar_t* dlbls[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
            const char* dids7[7] = {"mrd_0", "mrd_1", "mrd_2", "mrd_3", "mrd_4", "mrd_5", "mrd_6"};
            constexpr float kDayGap = 6.0f; // same gap as the segmented rows above
            const float bw7 = (br - ml - kDayGap * 6.0f) / 7.0f;
            for (int i = 0; i < 7; ++i) {
                const uint8_t bit = static_cast<uint8_t>(1u << kDayBits[i]);
                const bool on = (comp_repeat_mask_ & bit) != 0;
                draw_button(D2D1::RectF(ml + i * (bw7 + kDayGap), cy, ml + i * (bw7 + kDayGap) + bw7, cy + bh),
                            dlbls[i], dids7[i], on ? 5 : 0, [this, bit]() { comp_repeat_mask_ ^= bit; });
            }
            cy += bh + gap;
        }
    } else {
        label(L"Trigger event", br);
        cy += lbl_h + lbl_gap;
        draw_segmented(D2D1::RectF(ml, cy, br, cy + bh), {L"System Unlock", L"Idle 15 min", L"After Block"},
                       index_of(kHabitTriggers, comp_habit_trigger_), "mh_",
                       [this](int i) { comp_habit_trigger_ = kHabitTriggers[i]; });
        cy += bh + gap;
    }

    label(L"First 5-minute step (optional)", br);
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockTiny, in_block_tiny_, L"Write Problem 1 variables");
    cy += ih + gap;

    label(L"Link or file to open (optional)", br);
    cy += lbl_h + lbl_gap;
    draw_text_input(D2D1::RectF(ml, cy, br - 94.0f, cy + ih), TextFieldId::BlockLaunch, in_block_launch_, L"https://ocw.mit.edu or local file path");
    draw_button(D2D1::RectF(br - 86.0f, cy, br, cy + ih), L"Browse…", "mb_brw", 0, [this]() {
        const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
        if (!picked.empty()) in_block_launch_ = picked;
    });
    cy += ih + gap;

    if (!is_h && comp_strict_ != Strictness::L1_Gentle) {
        label(L"Allowed apps (optional)", br);
        cy += lbl_h + lbl_gap;
        draw_text_input(D2D1::RectF(ml, cy, br, cy + ih), TextFieldId::BlockAllowedApps, in_block_allowed_,
                        L"e.g. code.exe, blender.exe, wikipedia.org");
        cy += ih + gap;
    }

    // Tidy single-row Reminder sound controls so the entire form fits cleanly without orphan labels
    const float snd_h = bh + 2.0f;
    draw_text(L"Reminder sound", D2D1::RectF(ml, cy, br - 196.0f, cy + snd_h), fmt_small_.Get(), kTextSecondary);
    draw_button(D2D1::RectF(br - 188.0f, cy, br - 84.0f, cy + snd_h), L"♪ Preview", "mc_pl", 0, [this]() { play_pad_preview(comp_pad_); });
    draw_button(D2D1::RectF(br - 76.0f, cy, br, cy + snd_h), tune_open_modal_ ? L"Tune ▴" : L"Tune ▾", "mc_tn", 0, [this]() {
        tune_open_modal_ = !tune_open_modal_;
        if (tune_open_modal_) modal_scroll_target_ += 196.0f;
        animating_ = animations_enabled();
    });
    cy += snd_h + gap;

    if (f.show_err) {
        draw_inline_message(D2D1::RectF(ml, cy, br, cy + kErrH), f.err, 2);
        cy += kErrH + gap;
    }

    const float th = 190.0f * tune_modal_anim_;
    if (th > 4.0f) {
        D2D1_RECT_F tr = D2D1::RectF(ml, cy, br, cy + th);
        D2D1_RECT_F tr_clip = D2D1::RectF(tr.left - 2.0f, tr.top - 2.0f, tr.right + 2.0f, tr.bottom + 2.0f);
        dc_->PushAxisAlignedClip(tr_clip, D2D1_ANTIALIAS_MODE_ALIASED);
        draw_tune_panel(D2D1::RectF(tr.left, tr.top, tr.right, tr.top + 188.0f), comp_pad_, true);
        dc_->PopAxisAlignedClip();
        cy += th + gap * tune_modal_anim_;
    }

    // Last row's gap + 4 tail + 4 clip margin = 20 above the footer
    end_dialog_body(f, body_start_y, cy, 4.0f);

    const std::wstring save_lbl = is_edit ? L"Save Changes" : (is_h ? L"Save Habit" : L"Save Block");
    draw_dialog_footer(f, {
        {save_lbl, "mc_sv", 1, [this]() { submit_active_modal(); }, 124.0f, f.err.empty()},
        cancel_action("mc_cn"),
    });

    if (!is_h && (strict_help_pinned_ || strict_help_hovered_)) draw_strictness_help(f);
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
        L"Cross-device lockdown & anti-bypass"
    };
    const wchar_t* titles[3] = {L"Gentle", L"Focused", L"Lockdown"};

    const D2D1_RECT_F& m = f.m;
    const float pop_w = 278.0f;
    const float pop_h = 114.0f;
    const float px = std::clamp(anchor.right - pop_w, m.left + 12.0f, m.right - pop_w - 12.0f);
    const bool place_below = (anchor.bottom + pop_h + 10.0f <= m.bottom);
    const float py = place_below ? (anchor.bottom + 8.0f) : (anchor.top - pop_h - 8.0f);
    D2D1_RECT_F pop = D2D1::RectF(std::floor(px), std::floor(py), std::floor(px + pop_w), std::floor(py + pop_h));

    brush_->SetColor(rgba(2, 6, 14, 0.52f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pop.left + 2.0f, pop.top + 4.0f, pop.right + 2.0f, pop.bottom + 4.0f), 10.0f, 10.0f), brush_.Get());

    fill_cached_grad_rrect(pop, 10.0f, grad_modal_.Get());
    brush_->SetColor(kSegActiveRim);
    dc_->DrawRoundedRectangle(inset_rrect(pop, 10.0f, 1.1f), brush_.Get(), 1.1f);

    draw_text(titles[sel_idx], D2D1::RectF(pop.left + 12.0f, pop.top + 8.0f, pop.right - 12.0f, pop.top + 26.0f), fmt_mono_.Get(), kAccentCyan);
    float iy = pop.top + 28.0f;
    for (int k = 0; k < 4; ++k) {
        const bool on = k < sel_idx + 2;
        draw_text(on ? L"✓" : L"×", D2D1::RectF(pop.left + 12.0f, iy, pop.left + 28.0f, iy + 19.0f),
                  fmt_mono_.Get(), on ? kAccentMint : kTextMuted);
        draw_text(items[k], D2D1::RectF(pop.left + 28.0f, iy, pop.right - 12.0f, iy + 19.0f),
                  fmt_small_.Get(), on ? kTextPrimary : kTextMuted);
        iy += 19.5f;
    }
}

void AppWindow::draw_modal_shelf_item(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_edit ? L"Edit Shelf Item" : L"Add Shelf Item", "ms_x");
    cy += kDlgTitleStep;

    draw_text(L"Shelf", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"Pending", L"To-Watch", L"To-Play", L"Hobbies"},
                   comp_shelf_kind_, "msk_", [this](int i) { comp_shelf_kind_ = i; });
    cy += kChoiceH + kFormGap;

    draw_text(L"Title", D2D1::RectF(ml, cy, mr - 118.0f, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    draw_text(L"Progress", D2D1::RectF(mr - 110.0f, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary);
    cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr - 118.0f, cy + kFieldH), TextFieldId::ShelfTitle, in_shelf_title_, L"Title of show, game, hobby, or task");
    draw_text_input(D2D1::RectF(mr - 110.0f, cy, mr, cy + kFieldH), TextFieldId::ShelfProgress, in_shelf_progress_, L"Ep 1");
    cy += kFieldH + kFormGap;

    draw_text(L"First 5-minute step (optional)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::ShelfTiny, in_shelf_tiny_, L"Start for 5 minutes"); cy += kFieldH + kFormGap;
    draw_text(L"Link or file to open (optional)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr - 94.0f, cy + kFieldH), TextFieldId::ShelfLaunch, in_shelf_launch_, L"Web link or local file path");
    draw_button(D2D1::RectF(mr - 86.0f, cy, mr, cy + kFieldH), L"Browse…", "ms_brw", 0, [this]() {
        const std::wstring picked = PlatformWin::browse_file_dialog(hwnd_);
        if (!picked.empty()) in_shelf_launch_ = picked;
    });

    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Add Item", "ms_sv", 1, [this]() { submit_active_modal(); }, 124.0f, f.err.empty()},
        cancel_action("ms_cn"),
    });
}

void AppWindow::draw_modal_quota(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_edit ? L"Edit Limit" : L"Add Limit", "mq_x");
    cy += kDlgTitleStep;
    draw_text(L"Service name", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::QuotaName, in_quota_name_, L"Short-Form Video"); cy += kFieldH + kFormGap;
    draw_text(L"Domains or apps", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::QuotaLinks, in_quota_links_, L"x.com, tiktok.com, discord.exe"); cy += kFieldH + kFormGap;

    draw_text(L"Daily limit", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"Block Always", L"15 min", L"30 min", L"60 min"},
                   index_of(kQuotaMinutes, parse_int_or(in_quota_mins_, -1)), "mqp_",
                   [this](int i) { in_quota_mins_ = std::to_wstring(kQuotaMinutes[i]); }, 6.0f, {132.0f});
    cy += kChoiceH + kFormGap;

    draw_text_input(D2D1::RectF(ml, cy, ml + 104.0f, cy + kFieldH), TextFieldId::QuotaMins, in_quota_mins_, L"0");
    draw_text(L"minutes per day (0 blocks always; resets at 04:00)",
              D2D1::RectF(ml + 104.0f + kFormGap, cy, mr, cy + kFieldH), fmt_small_.Get(), kTextMuted);
    cy += kFieldH + kFormGap;
    if (f.show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);

    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Save Limit", "mq_sv", 1, [this]() { submit_active_modal(); }, 124.0f, f.err.empty()},
        cancel_action("mq_cn"),
    });
}

void AppWindow::draw_modal_soft_block_end(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_text(L"Block Complete", D2D1::RectF(ml, cy, mr, cy + 20.0f), fmt_small_.Get(), kAccentMint); cy += 22.0f;
    draw_text(to_wide(sched_.session().active ? sched_.session().title : "Focus Block"), D2D1::RectF(ml, cy, mr, cy + 30.0f), fmt_h1_.Get(), kTextPrimary); cy += 38.0f;
    draw_text(L"Extend for 15 minutes to keep flowing, or wrap up this block.", D2D1::RectF(ml, cy, mr, cy + 24.0f), fmt_body_.Get(), kTextSecondary);

    draw_dialog_footer(f, {
        {L"Extend 15 min", "se_fl", 0, [this]() {
            sched_.extend_minutes(15);
            close_modal();
            refresh_sightline();
        }, 160.0f},
        {L"Complete Block", "se_wr", 1, [this]() {
            sched_.complete_active(now_epoch());
            ++telemetry_.shipped_blocks_total;
            telemetry_dirty_ = true;
            persist_telemetry();
            reload_cache();
            close_modal();
            auto after = sched_.fire_anchor_event(TriggerType::AfterBlock, now_epoch());
            if (!after.empty()) dispatch_reminders(after);
        }, 126.0f},
    });
}

void AppWindow::draw_modal_barrier_triage(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Adjust Block", "bt_x");
    cy += kDlgTitleStep;
    draw_text(L"Choose a lighter option without losing progress:", D2D1::RectF(ml, cy, mr, cy + 22.0f), fmt_small_.Get(), kTextSecondary); cy += 30.0f;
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
    draw_button(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Pause Block for Now", "bt2", 0, [this]() {
        sched_.pause(); close_modal(); refresh_sightline();
    });
}

void AppWindow::draw_modal_shutdown(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    if (!shutdown_show_sugg_) {
        draw_dialog_title(f, cy, L"Park & Close", "sd_x");
        cy += kDlgTitleStep;
        int open_cnt = 0;
        for (const auto& t : tasks_) if (!t.completed && t.bucket == LifeBucket::Work) ++open_cnt;
        draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 56.0f), false, kCornerRadius);
        const std::wstring msg = (open_cnt == 0)
            ? L"No unfinished work blocks remain. Enter Off-Duty mode for the evening."
            : (std::to_wstring(open_cnt) + (open_cnt == 1 ? L" unfinished work block" : L" unfinished work blocks") + L" will be parked for tomorrow.");
        draw_text(msg, D2D1::RectF(ml + 14.0f, cy, mr - 14.0f, cy + 56.0f), fmt_body_.Get(), kTextSecondary);

        draw_dialog_footer(f, {
            {L"Enter Off-Duty Mode", "sd_go", 1, [this]() {
                const int64_t now_s = now_epoch();
                for (const auto& t : tasks_) if (!t.completed && t.bucket == LifeBucket::Work) db_.set_task_status(t.id, "parked_tomorrow");
                sched_.stop_active(now_s, /*log_partial=*/true);
                if (!settings_.off_duty) {
                    db_.add_milestone_event(MilestoneEvent{
                        0, sched_.day_bucket(now_s), now_s, "off_duty", "Off-Duty Mode", ""
                    });
                }
                settings_.off_duty = true;
                persist_settings();
                reload_cache();
                play_pad_preview(settings_.default_pad);
                if (sched_.pick_free_time_suggestion(true, 60, suggestion_idx_).has_value()) shutdown_show_sugg_ = true;
                else close_modal();
            }, 170.0f},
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
            {L"Open Now", "sde_go", 1, [this, item = *pick]() {
                shutdown_show_sugg_ = false; close_modal();
                if (!item.launch_target.empty()) PlatformWin::launch_target(item.launch_target);
            }, 112.0f},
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
                show_toast(L"Utility access unlocked for 30 minutes");
            }, 160.0f},
            cancel_action("ex_c"),
        });
        return;
    }

    draw_text(L"Reason (saved to Coach Digest)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::ExitReason, in_exit_reason_, L"Brief note on why the session ended early"); cy += kFieldH + kFormGap;
    if (!exits_.empty()) {
        draw_glass_well(D2D1::RectF(ml, cy, mr, cy + 40.0f), false, kCornerRadius);
        draw_text(to_wide(exits_.front().timestamp),
                  D2D1::RectF(ml + kRowPadX, cy, ml + 120.0f, cy + 40.0f), fmt_mono_.Get(), kTextMuted);
        draw_text(to_wide(exits_.front().justification),
                  D2D1::RectF(ml + 124.0f, cy, mr - kRowPadX, cy + 40.0f), fmt_small_.Get(), kTextSecondary);
    }
    const bool can_exit = PlatformWin::to_utf8(in_exit_reason_).size() >= 4;
    draw_dialog_footer(f, {
        {L"End Active Block", "ex_gof", 3, [this]() {
            const std::string reason = PlatformWin::to_utf8(in_exit_reason_);
            if (reason.size() < 4) return;
            const std::vector<EmergencyExitRecord> prior = exits_;
            const bool is_repeat = !prior.empty();
            const std::string task_title = sched_.session().active ? sched_.session().title : "General";
            const int64_t row_id = db_.add_emergency_exit_returning_id({
                now_timestamp_short(),
                task_title,
                reason,
                is_repeat
            });
            sched_.stop_active(now_epoch(), /*log_partial=*/true);
            reload_cache();
            close_modal();
            if (is_repeat) {
                refresh_gemini_key_status();
                dispatch_async_hydrogen_exit_reflection(row_id, task_title, reason, prior);
            }
        }, 142.0f, can_exit},
        cancel_action("ex_c"),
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
        wchar_t cnt_buf[48]{};
        wchar_t est_buf[48]{};
        std::swprintf(cnt_buf, 48, L"Raw counts: %.0f", straight_cnt);
        std::swprintf(est_buf, 48, L"Estimated: %.0f DPI", live_cpi);
        draw_text(cnt_buf, D2D1::RectF(rbox.left + kRowPadX, rbox.top + 34.0f, (rbox.left + rbox.right) * 0.5f, rbox.bottom - 10.0f), fmt_h2_.Get(), kTextSecondary);
        draw_text(est_buf, D2D1::RectF((rbox.left + rbox.right) * 0.5f, rbox.top + 34.0f, rbox.right - kRowPadX, rbox.bottom - 10.0f), fmt_h2_.Get(), kTextPrimary);
    } else {
        draw_text(L"Place mouse at the start mark, select Start Measuring, slide straight, and stop.",
                  D2D1::RectF(rbox.left + kRowPadX, rbox.top + 10.0f, rbox.right - kRowPadX, rbox.top + 30.0f), fmt_small_.Get(), kTextSecondary);
        wchar_t mbuf[96]{};
        if (cal_measured_cpi_ >= 100.0) {
            std::swprintf(mbuf, 96, L"Measured: %.0f DPI (select Save to apply)", cal_measured_cpi_);
        } else {
            std::swprintf(mbuf, 96, L"Active setting: %d DPI", static_cast<int>(std::round(settings_.mouse_cpi)));
        }
        draw_text(mbuf, D2D1::RectF(rbox.left + kRowPadX, rbox.top + 34.0f, rbox.right - kRowPadX, rbox.bottom - 10.0f), fmt_mono_.Get(), kAccentCyan);
    }
    cy += 68.0f + kFormGap;

    draw_text_input(D2D1::RectF(ml, cy, ml + 124.0f, cy + kFieldH), TextFieldId::MouseCpiInput, in_mouse_cpi_, L"800");
    draw_text(L"DPI", D2D1::RectF(ml + 124.0f + kMediumSpacing, cy, ml + 170.0f, cy + kFieldH), fmt_mono_.Get(), kTextMuted);
    draw_button(D2D1::RectF(mr - 168.0f, cy, mr, cy + kFieldH), measuring ? L"Stop Measuring" : L"Start Measuring", "cm_meas",
                measuring ? 3 : 0, [this]() {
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
        {L"Save", "cm_sv", 1, [this]() { submit_active_modal(); }, 112.0f, f.err.empty()},
        cancel_action("cm_cn"),
    });
}

void AppWindow::draw_modal_confirm_clear(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Delete All Local Data", "cd_x");
    cy += kDlgTitleStep;

    draw_inline_message(D2D1::RectF(ml, cy, mr, cy + 44.0f),
                        L"Permanently delete all blocks, habits, shelf items, quotas, and statistics?", 2);
    cy += 44.0f + kFormGap;
    draw_text(L"This action cannot be undone.", D2D1::RectF(ml, cy, mr, cy + kHintH), fmt_small_.Get(), kTextSecondary);

    draw_dialog_footer(f, {
        {L"Delete All Data", "cd_go", 3, [this]() { submit_active_modal(); }, 140.0f},
        cancel_action("cd_cn"),
    });
}

void AppWindow::draw_modal_category_rules(const DialogFrame& f) {
    const float ml = f.ml;
    float cy = f.top;
    draw_dialog_title(f, cy, L"Activity Categories", "cr_x");
    cy += kDlgTitleStep;

    float br = f.mr;
    const float body_start_y = begin_dialog_body(f, cy, 80.0f, br);
    cy = body_start_y;

    if (category_rules_.empty()) {
        draw_placeholder_message(
            D2D1::RectF(ml, cy, br, cy + modal_viewport_h_ - 8.0f),
            L"No custom category rules",
            L"Override default categories or click any category badge in Top Apps and Top Websites.",
            L"Add Rule…", "cr_emp_add", [this]() { open_modal(ModalKind::EditCategoryRule); });
        cy += modal_viewport_h_;
    } else {
        for (const auto& r : category_rules_) {
            D2D1_RECT_F row = D2D1::RectF(ml, cy, br, cy + kRowTallH);
            draw_glass_well(row, false, kCornerRadius);

            const wchar_t* flbl = L"Any";
            if (r.match_field == "exe") flbl = L"App";
            else if (r.match_field == "domain") flbl = L"Website";
            else if (r.match_field == "title") flbl = L"Title";

            // Trailing controls, right to left: [×][Edit][category pill]
            const D2D1_RECT_F del_r = centered_in_row(row, row.right - kRowPadX, kRowButtonH, kRowButtonH);
            const D2D1_RECT_F edit_r = centered_in_row(row, del_r.left - kRowBtnGap, 48.0f, kRowButtonH);
            const D2D1_RECT_F cat_r = centered_in_row(row, edit_r.left - kLargeSpacing, 102.0f, kPillH);
            draw_text(to_wide(r.pattern), D2D1::RectF(row.left + kRowPadX, row.top + 7.0f, cat_r.left - kLargeSpacing, row.top + 27.0f), fmt_body_.Get(), kTextPrimary);
            draw_text(flbl, D2D1::RectF(row.left + kRowPadX, row.top + 27.0f, cat_r.left - kLargeSpacing, row.bottom - 6.0f), fmt_small_.Get(), kTextMuted);

            const D2D1_COLOR_F pcol = (r.category == "Mindless Drift") ? kAccentPink
                : (r.bucket == LifeBucket::Hobby ? kAccentCyan : (r.bucket == LifeBucket::Fun ? kAccentMint : kAccentSapphire));
            draw_pill(cat_r, to_wide(r.category), D2D1_COLOR_F{pcol.r, pcol.g, pcol.b, 0.16f}, pcol);

            draw_button_dyn(edit_r, L"Edit", "cre_" + r.id, 0, [this, copy = r]() {
                return_to_categories_modal_ = true;
                open_edit_category_rule(copy);
            });
            draw_button_dyn(del_r, L"×", "crd_" + r.id, 6, [this, copy = r]() {
                delete_with_undo(L"Category rule removed",
                    [this, id = copy.id]() { db_.delete_category_rule(id); reclassify_and_refresh(); },
                    [this, copy]() { db_.upsert_category_rule(copy); reclassify_and_refresh(); });
            });
            cy += kRowTallH + kRowGap;
        }
    }

    // Last row's gap + 8 tail + 4 clip margin = 20 above the footer
    end_dialog_body(f, body_start_y, cy, 8.0f);

    draw_dialog_footer(f, {
        {L"Add Rule…", "cr_add", 1, [this]() {
            return_to_categories_modal_ = true;
            open_modal(ModalKind::EditCategoryRule);
        }, 112.0f},
        cancel_action("cr_cl", L"Close"),
    });
}

void AppWindow::draw_modal_edit_category_rule(const DialogFrame& f) {
    const float ml = f.ml, mr = f.mr;
    float cy = f.top;
    const bool is_edit = !editing_id_.empty();
    draw_dialog_title(f, cy, is_edit ? L"Edit Category Rule" : L"Categorize Activity", "ce_x");
    cy += kDlgTitleStep;

    draw_text(L"Match app, website, or keyword", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::CatPattern, in_cat_pattern_, L"Discord.exe, youtube.com, or Blender"); cy += kFieldH + kFormGap;

    draw_text(L"Match against", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_segmented(D2D1::RectF(ml, cy, mr, cy + kChoiceH), {L"Any", L"App", L"Website", L"Title"},
                   comp_cat_field_, "cf_", [this](int i) { comp_cat_field_ = i; });
    cy += kChoiceH + kFormGap;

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
        if (was_default) in_cat_name_ = kRuleBuckets[i];
    }, 6.0f, {0.0f, 0.0f, 0.0f, 128.0f});
    cy += kChoiceH + kFormGap;

    draw_text(L"Category label (shown in charts & breakdowns)", D2D1::RectF(ml, cy, mr, cy + kLabelH), fmt_small_.Get(), kTextSecondary); cy += kLabelStep;
    draw_text_input(D2D1::RectF(ml, cy, mr, cy + kFieldH), TextFieldId::CatName, in_cat_name_, L"Work, Study, 3D Art, Gaming, or Mindless Drift");
    cy += kFieldH + kFormGap;
    if (f.show_err) draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kErrH), f.err, 2);

    draw_dialog_footer(f, {
        {is_edit ? L"Save Changes" : L"Save Rule", "ce_sv", 1, [this]() { submit_active_modal(); }, 124.0f, f.err.empty()},
        cancel_action("ce_cn"),
    });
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
    draw_dialog_title(f, cy, L"Appeal to Tier 4", "ga_x");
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
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kFieldH), L"Evaluating appeal with Gemini 4 Hydrogen…", 3);
    } else if (!appeal_feedback_.empty()) {
        draw_inline_message(D2D1::RectF(ml, cy, mr, cy + kFieldH), appeal_feedback_, appeal_feedback_ok_ ? 3 : 2);
    }

    const bool can_submit = !appeal_pending_ && PlatformWin::to_utf8(in_appeal_reason_).size() >= 4;
    draw_dialog_footer(f, {
        {appeal_pending_ ? L"Checking…" : L"Submit Appeal", "ga_go", 1, [this]() { submit_guard_appeal(); }, 128.0f, can_submit},
        cancel_action("ga_cn"),
    });
}

} // namespace lucent::win
