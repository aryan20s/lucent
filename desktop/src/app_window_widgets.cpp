#include "app_window_internal.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
// ============================================================================
// ZERO-ALLOCATION DRAWING PRIMITIVES
// ============================================================================

void AppWindow::fill_cached_grad_rrect(D2D1_RECT_F r, float rad, ID2D1LinearGradientBrush* grad) {
    if (!grad) return;
    grad->SetStartPoint(D2D1::Point2F(0.0f, r.top));
    grad->SetEndPoint(D2D1::Point2F(0.0f, r.bottom));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), grad);
}

void AppWindow::draw_glass_card(D2D1_RECT_F r, float rad) {
    fill_cached_grad_rrect(r, rad, grad_card_.Get());
    const D2D1_ROUNDED_RECT rim = inset_rrect(r, rad, 1.0f);
    if (grad_card_rim_) {
        const float falloff = std::max(rad * 1.35f, 12.0f);
        grad_card_rim_->SetStartPoint(D2D1::Point2F(0.0f, r.top));
        grad_card_rim_->SetEndPoint(D2D1::Point2F(0.0f, r.top + falloff));
        dc_->DrawRoundedRectangle(rim, grad_card_rim_.Get(), 1.0f);
    } else {
        brush_->SetColor(kCardBorder);
        dc_->DrawRoundedRectangle(rim, brush_.Get(), 1.0f);
    }
}

void AppWindow::draw_glass_well(D2D1_RECT_F r, bool highlight, float rad) {
    brush_->SetColor(kWellBg);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
    const float sw = highlight ? 1.4f : 1.0f;
    brush_->SetColor(highlight ? kWellFocus : kWellBorder);
    dc_->DrawRoundedRectangle(inset_rrect(r, rad, sw), brush_.Get(), sw);
}

void AppWindow::draw_pill(D2D1_RECT_F r, std::wstring_view txt, D2D1_COLOR_F bg, D2D1_COLOR_F fg) {
    const float rad = (r.bottom - r.top) * 0.5f;
    brush_->SetColor(bg);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
    draw_text(txt, r, fmt_small_center_.Get(), fg);
}

void AppWindow::draw_text(std::wstring_view s, D2D1_RECT_F r, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    if (s.empty()) return;
    brush_->SetColor(col);
    if (const auto* entry = text_cache_.lookup_or_create(dwrite_.Get(), fmt, s, r.right - r.left, r.bottom - r.top, dpi_)) {
        TextRunCache::draw_entry(dc_.Get(), *entry, r.left, r.top, brush_.Get(), dpi_);
    } else {
        dc_->DrawTextW(s.data(), static_cast<UINT32>(s.size()), fmt, r, brush_.Get());
    }
}

void AppWindow::draw_inline_message(D2D1_RECT_F r, std::wstring_view msg, int severity) {
    D2D1_COLOR_F bg = rgba(68, 160, 255, 0.14f);
    D2D1_COLOR_F rim = rgba(130, 206, 255, 0.45f);
    if (severity == 1) { bg = kWarnBg; rim = kWarnRim; }
    else if (severity == 2) { bg = kNegBg; rim = kNegRim; }
    else if (severity == 3) { bg = kPosBg; rim = kPosRim; }

    brush_->SetColor(bg);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
    brush_->SetColor(rim);
    dc_->DrawRoundedRectangle(inset_rrect(r, kCornerRadius, 1.0f), brush_.Get(), 1.0f);
    draw_text(msg, D2D1::RectF(r.left + 12.0f, r.top, r.right - 12.0f, r.bottom), fmt_small_.Get(), kTextPrimary);
}

void AppWindow::draw_placeholder_message(
    D2D1_RECT_F r, std::wstring_view title, std::wstring_view desc,
    std::wstring_view action_label, const char* action_id, std::function<void()> on_action) {
    const float cx = (r.left + r.right) * 0.5f;
    const float cy = r.top + (r.bottom - r.top) * 0.5f;
    const bool has_btn = (!action_label.empty() && action_id && on_action);
    const float top_y = std::floor(cy - (has_btn ? 40.0f : 20.0f));

    draw_text(title, D2D1::RectF(r.left + 20.0f, top_y, r.right - 20.0f, top_y + 22.0f), fmt_small_center_.Get(), kTextPrimary);
    draw_text(desc, D2D1::RectF(r.left + 24.0f, top_y + 22.0f, r.right - 24.0f, top_y + 42.0f), fmt_small_center_.Get(), kTextMuted);
    if (has_btn) {
        const float bw = std::clamp(static_cast<float>(action_label.size()) * 7.8f + 34.0f, 128.0f, 220.0f);
        draw_button(D2D1::RectF(std::floor(cx - bw * 0.5f), top_y + 48.0f, std::floor(cx + bw * 0.5f), top_y + 48.0f + kButtonH),
                    action_label, action_id, 0, std::move(on_action));
    }
}

AppWindow::FieldLayout& AppWindow::field_layout(TextFieldId id, const std::wstring& value, float room) {
    FieldLayout& fl = field_layouts_[static_cast<int>(id)];
    if (fl.layout && fl.text == value && std::abs(fl.room - room) < 0.5f) return fl;
    const bool wrap = field_wraps(id);
    fl.layout.Reset();
    fl.text = value;
    fl.room = room;
    fl.w = fl.h = 0.0f;
    if (value.empty() || FAILED(dwrite_->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()), fmt_body_.Get(),
                                                          wrap ? std::max(20.0f, room) : 100000.0f, 100000.0f, fl.layout.GetAddressOf()))) return fl;
    fl.layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fl.layout->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_EMERGENCY_BREAK : DWRITE_WORD_WRAPPING_NO_WRAP);
    const DWRITE_TRIMMING none{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
    fl.layout->SetTrimming(&none, nullptr);
    DWRITE_TEXT_METRICS m{};
    if (SUCCEEDED(fl.layout->GetMetrics(&m))) { fl.w = m.widthIncludingTrailingWhitespace; fl.h = m.height; }
    return fl;
}

namespace {
// Where a field's text goes; `trail` keeps the end free for a control of its own
D2D1_RECT_F field_text_rect(const D2D1_RECT_F& r, float trail) {
    return D2D1::RectF(r.left + 12.0f, r.top, trail > 0.0f ? r.right - trail - 4.0f : r.right - 12.0f, r.bottom);
}
} // namespace

// Match patterns run long, so their fields wrap and grow: all of a pattern can be read and edited.
float AppWindow::rule_field_height(TextFieldId id, float width, float one_line_h) {
    return wrapped_field_height(id, *rule_field_buffer(id), width, one_line_h, 16.0f, rule_field_trail(id));
}

bool AppWindow::field_wraps(TextFieldId id) noexcept {
    return is_rule_field(id) || is_step_field(id) || id == TextFieldId::HeroStep || id == TextFieldId::BlockDescription;
}

float AppWindow::wrapped_field_height(TextFieldId id, const std::wstring& value, float width, float one_line_h, float pad, float trail) {
    const D2D1_RECT_F tr = field_text_rect(D2D1::RectF(0.0f, 0.0f, width, one_line_h), trail);
    return std::max(one_line_h, std::ceil(field_layout(id, value, tr.right - tr.left).h) + pad);
}

void AppWindow::draw_text_input(D2D1_RECT_F r, TextFieldId id, const std::wstring& value, std::wstring_view placeholder, float trail) {
    const bool foc = (focused_field_ == id);
    const bool wrap = field_wraps(id);
    const D2D1_RECT_F tr = field_text_rect(r, trail);
    const float room = tr.right - tr.left;
    FieldLayout& fl = field_layout(id, value, room);
    if (!field_bare_ || foc) draw_glass_well(r, foc, kCornerRadius);

    // The cursor, in the text's own coordinates
    DWRITE_HIT_TEST_METRICS cm{};
    float cx = 0.0f, cy = 0.0f;
    cm.height = 18.0f;
    text_edit::State st{};
    if (foc) {
        st = edit_state();
        if (fl.layout) fl.layout->HitTestTextPosition(static_cast<UINT32>(st.caret), FALSE, &cx, &cy, &cm);
        if (wrap) edit_scroll_x_ = 0.0f;
        else edit_scroll_x_ = std::clamp(edit_scroll_x_, std::max(0.0f, cx - room + 2.0f), std::max(0.0f, std::min(cx, fl.w - room + 2.0f)));
    }
    fl.x = tr.left - (foc ? edit_scroll_x_ : 0.0f);
    fl.y = std::floor((r.top + r.bottom - (fl.layout ? fl.h : cm.height)) * 0.5f);

    if (foc && reveal_focus_ && modal_clipping_hits_) {
        // Keyboard focus and the cursor never go out of sight: the dialog scrolls to them, with the field's label
        reveal_focus_ = false;
        const float line_top = fl.y + cy;
        const float above = modal_body_clip_.top - (std::min(line_top, line_top - fl.y + r.top) - 24.0f);
        const float below = (line_top + cm.height + 16.0f) - modal_body_clip_.bottom;
        if (above > 0.0f || below > 0.0f) {
            modal_scroll_target_ = std::max(0.0f, modal_scroll_y_ + (above > 0.0f ? -above : below));
            animating_ = animations_enabled();
            request_redraw();
        }
    }

    if (value.empty()) {
        if (!foc) draw_text(placeholder, tr, fmt_body_.Get(), kTextMuted);
    } else if (!fl.layout || (!foc && !wrap && fl.w > room)) {
        draw_text(value, tr, fmt_body_.Get(), kTextPrimary); // ends in an ellipsis until the field is entered
    } else {
        dc_->PushAxisAlignedClip(D2D1::RectF(tr.left - 1.0f, r.top + 1.0f, tr.right + 2.0f, r.bottom - 1.0f), D2D1_ANTIALIAS_MODE_ALIASED);
        if (foc && text_edit::has_selection(st)) {
            const UINT32 from = static_cast<UINT32>(text_edit::first(st)), len = static_cast<UINT32>(text_edit::last(st)) - from;
            UINT32 n = 0;
            fl.layout->HitTestTextRange(from, len, fl.x, fl.y, nullptr, 0, &n);
            std::vector<DWRITE_HIT_TEST_METRICS> parts(n);
            if (n > 0 && SUCCEEDED(fl.layout->HitTestTextRange(from, len, fl.x, fl.y, parts.data(), n, &n))) {
                brush_->SetColor(rgba(84, 174, 255, 0.36f));
                for (const auto& p : parts) dc_->FillRectangle(D2D1::RectF(p.left, p.top, p.left + p.width, p.top + p.height), brush_.Get());
            }
        }
        brush_->SetColor(kTextPrimary);
        dc_->DrawTextLayout(D2D1::Point2F(fl.x, fl.y), fl.layout.Get(), brush_.Get());
        dc_->PopAxisAlignedClip();
    }
    if (foc && ((GetTickCount64() - caret_ms_) / 500ULL) % 2ULL == 0ULL) {
        const float x = std::round((fl.x + cx) * dpi_ / 96.0f) * 96.0f / dpi_;
        brush_->SetColor(kTextPrimary);
        dc_->FillRectangle(D2D1::RectF(x, fl.y + cy, x + 1.2f, fl.y + cy + cm.height), brush_.Get());
    }
    D2D1_RECT_F hr = clip_hit_rect(trail > 0.0f ? D2D1::RectF(r.left, r.top, r.right - trail, r.bottom) : r);
    if (hr.right > hr.left) fields_.push_back(HitField{hr, id});
}

void AppWindow::draw_button_dyn(D2D1_RECT_F r, std::wstring_view label, const std::string& id, int style, std::function<void()> on_click, bool enabled) {
    draw_button(r, label, id.c_str(), style, std::move(on_click), enabled);
}

void AppWindow::draw_button(D2D1_RECT_F r, std::wstring_view label, const char* id, int style, std::function<void()> on_click, bool enabled) {
    const uint64_t hk = hash_cstr(id);
    const float h = enabled ? hover_amount(hk) : 0.0f;
    const bool down = enabled && (pressed_btn_hash_ == hk) && pt_in_rect(mouse_x_, mouse_y_, r);
    const float rad = kCornerRadius;

    if (!enabled) {
        brush_->SetColor(rgba(120, 150, 190, 0.08f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
        brush_->SetColor(rgba(160, 196, 232, 0.14f));
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
        draw_text(label, r, fmt_small_center_.Get(), kTextMuted);
        D2D1_RECT_F hr = clip_hit_rect(r);
        if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), false});
        return;
    }

    if (style == 1) {
        fill_cached_grad_rrect(r, rad, grad_jewel_.Get());
        if (down) { brush_->SetColor(rgba(0, 12, 32, 0.22f)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        else if (h > 0.01f) { brush_->SetColor(rgba(220, 244, 255, 0.14f * h)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        brush_->SetColor(lerp_col(kJewelRim, rgba(226, 246, 255, 0.88f), h));
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
    } else if (style == 2) {
        fill_cached_grad_rrect(r, rad, grad_emerald_.Get());
        if (down) { brush_->SetColor(rgba(0, 24, 18, 0.22f)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        else if (h > 0.01f) { brush_->SetColor(rgba(210, 255, 242, 0.14f * h)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        brush_->SetColor(lerp_col(kEmeraldRim, rgba(206, 255, 242, 0.88f), h));
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
    } else if (style == 3) {
        fill_cached_grad_rrect(r, rad, grad_crimson_.Get());
        if (down) { brush_->SetColor(rgba(24, 0, 8, 0.22f)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        else if (h > 0.01f) { brush_->SetColor(rgba(255, 210, 220, 0.12f * h)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        brush_->SetColor(kCrimsonRim);
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
    } else if (style == 4) {
        if (h > 0.01f) { brush_->SetColor(rgba(210, 236, 255, 0.09f * h)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
    } else if (style == 5) {
        // Cohesive segmented active option (KDE HIG: reserve loud primary fill for commit actions)
        brush_->SetColor(kSegActiveBg);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
        if (h > 0.01f) { brush_->SetColor(rgba(214, 238, 255, 0.08f * h)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        brush_->SetColor(kSegActiveRim);
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.1f), brush_.Get(), 1.1f);
    } else if (style == 6) {
        // Subtle red destructive action (KDE HIG: Icons for destructive actions)
        brush_->SetColor(lerp_col(rgba(232, 76, 108, 0.08f), rgba(232, 76, 108, 0.24f), h));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
        brush_->SetColor(lerp_col(rgba(255, 132, 156, 0.28f), rgba(255, 152, 174, 0.65f), h));
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
    } else {
        fill_cached_grad_rrect(r, rad, grad_glass_.Get());
        if (down) { brush_->SetColor(rgba(0, 12, 28, 0.24f)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        else if (h > 0.01f) { brush_->SetColor(rgba(214, 238, 255, 0.11f * h)); dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get()); }
        brush_->SetColor(lerp_col(kGlassBtnBorder, rgba(210, 238, 255, 0.44f), h));
        dc_->DrawRoundedRectangle(inset_rrect(r, rad, 1.0f), brush_.Get(), 1.0f);
    }

    D2D1_COLOR_F tc = kTextPrimary;
    if (style == 4) tc = lerp_col(kTextSecondary, kTextPrimary, h);
    else if (style == 6) tc = lerp_col(kAccentPink, kTextPrimary, h * 0.4f);

    if (style == 4) {
        draw_text(label, D2D1::RectF(r.left + 36.0f, r.top, r.right - 8.0f, r.bottom), fmt_body_.Get(), tc);
    } else {
        draw_text(label, r, fmt_small_center_.Get(), tc);
    }
    if (focused_btn_hash_ != 0 && focused_btn_hash_ == hk) {
        // Keyboard focus ring, 2 px outside the button
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - 2.5f, r.top - 2.5f, r.right + 2.5f, r.bottom + 2.5f),
                                                    rad + 2.5f, rad + 2.5f), brush_.Get(), 2.0f);
    }
    D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), true});
}

void AppWindow::draw_toggle_row(D2D1_RECT_F r, std::wstring_view label, std::wstring_view sub, bool on, const char* id, std::function<void()> on_click) {
    draw_glass_well(r, false, kCornerRadius);
    if (sub.empty()) {
        // One-line switch row: the label is centered on the row, level with the switch
        draw_text(label, D2D1::RectF(r.left + kRowPadX, r.top, r.right - 80.0f, r.bottom), fmt_body_.Get(), kTextPrimary);
    } else {
        draw_text(label, D2D1::RectF(r.left + kRowPadX, r.top + 7.0f, r.right - 80.0f, r.top + 27.0f), fmt_body_.Get(), kTextPrimary);
        draw_text(sub, D2D1::RectF(r.left + kRowPadX, r.top + 27.0f, r.right - 80.0f, r.bottom - 6.0f), fmt_small_.Get(), kTextMuted);
    }

    // True KDE HIG Switch control (instant-apply pill track + sliding circular thumb; state clear via position + fill)
    const uint64_t hk = hash_cstr(id);
    const float h = hover_amount(hk);
    const float sw = 44.0f, sh = 24.0f;
    const float cy = (r.top + r.bottom) * 0.5f;
    D2D1_RECT_F tr = D2D1::RectF(r.right - sw - kRowPadX, cy - sh * 0.5f, r.right - kRowPadX, cy + sh * 0.5f);
    const float rad = sh * 0.5f;

    brush_->SetColor(on ? lerp_col(rgba(48, 148, 240, 0.86f), rgba(74, 174, 255, 0.94f), h)
                        : lerp_col(rgba(120, 156, 198, 0.22f), rgba(154, 192, 232, 0.32f), h));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(tr, rad, rad), brush_.Get());
    brush_->SetColor(on ? kJewelRim : lerp_col(kWellBorder, rgba(190, 224, 255, 0.50f), h));
    dc_->DrawRoundedRectangle(inset_rrect(tr, rad, 1.1f), brush_.Get(), 1.1f);

    const float thumb_r = 8.5f;
    const float kx = on ? (tr.right - rad) : (tr.left + rad);
    brush_->SetColor(kTextPrimary);
    dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), thumb_r, thumb_r), brush_.Get());

    D2D1_RECT_F hit = clip_hit_rect(D2D1::RectF(tr.left - 6.0f, r.top + 4.0f, r.right - 6.0f, r.bottom - 4.0f));
    if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, std::move(on_click), true});
}

void AppWindow::draw_single_slider(D2D1_RECT_F r, SliderId id, std::wstring_view label, std::wstring_view value_str, float val, float lo, float hi) {
    draw_text(label, D2D1::RectF(r.left, r.top, r.right, r.top + 16.0f), fmt_small_.Get(), kTextMuted);
    draw_text(value_str, D2D1::RectF(r.left, r.top, r.right, r.top + 16.0f), fmt_mono_right_.Get(), kTextPrimary);

    const float cy = r.top + 26.0f;
    D2D1_RECT_F track = D2D1::RectF(r.left, cy - 2.0f, r.right, cy + 2.0f);
    brush_->SetColor(rgba(160, 206, 255, 0.20f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(track, 2.0f, 2.0f), brush_.Get());

    const float t = std::clamp((val - lo) / std::max(0.0001f, hi - lo), 0.0f, 1.0f);
    const float kx = r.left + t * (r.right - r.left);
    brush_->SetColor(kAccentCyan);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left, cy - 2.0f, kx, cy + 2.0f), 2.0f, 2.0f), brush_.Get());
    dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 6.0f, 6.0f), brush_.Get());
    brush_->SetColor(kTextPrimary);
    dc_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 6.0f, 6.0f), brush_.Get(), 1.1f);
    D2D1_RECT_F hr = clip_hit_rect(track);
    if (hr.right > hr.left) sliders_.push_back(HitSlider{track, id, lo, hi, false});
}

void AppWindow::draw_dual_pitch_slider(D2D1_RECT_F r, const PadConfig& cfg) {
    const std::wstring vbuf = std::format(L"{}\u2013{} Hz", static_cast<int>(cfg.min_hz), static_cast<int>(cfg.max_hz));
    draw_text(L"Pitch range", D2D1::RectF(r.left, r.top, r.right, r.top + 16.0f), fmt_small_.Get(), kTextMuted);
    draw_text(vbuf, D2D1::RectF(r.left, r.top, r.right, r.top + 16.0f), fmt_mono_right_.Get(), kAccentCyan);

    const float cy = r.top + 26.0f;
    const float lo = 120.0f, hi = 1100.0f;
    D2D1_RECT_F track = D2D1::RectF(r.left, cy - 2.0f, r.right, cy + 2.0f);
    brush_->SetColor(rgba(160, 206, 255, 0.20f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(track, 2.0f, 2.0f), brush_.Get());

    const float w = r.right - r.left;
    const float x1 = r.left + ((cfg.min_hz - lo) / (hi - lo)) * w;
    const float x2 = r.left + ((cfg.max_hz - lo) / (hi - lo)) * w;
    brush_->SetColor(kAccentMint);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x1, cy - 2.0f, x2, cy + 2.0f), 2.0f, 2.0f), brush_.Get());
    for (float kx : {x1, x2}) {
        brush_->SetColor(kAccentCyan);
        dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 6.2f, 6.2f), brush_.Get());
        brush_->SetColor(kTextPrimary);
        dc_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 6.2f, 6.2f), brush_.Get(), 1.2f);
    }
    D2D1_RECT_F hr = clip_hit_rect(track);
    if (hr.right > hr.left) sliders_.push_back(HitSlider{track, SliderId::PitchMin, lo, hi, true});
}

// ============================================================================
// MAIN RENDER (Zero-Allocation GPU Fast Path)
// ============================================================================

void AppWindow::render(bool uncapped_present) {
    if (in_tray_ || !ensure_gpu_resources()) return;

    buttons_.clear();
    sliders_.clear();
    fields_.clear();
    key_rects_.clear();

    const D2D1_SIZE_F sz = dc_->GetSize();
    const float w = sz.width, h = sz.height;
    const float sb_w = (w < 860.0f) ? 148.0f : 182.0f;

    // Pre-bake backdrop + blooms ONCE per resize into VRAM!
    rebuild_backdrop_bitmap(w, h);

    const bool modal_open = !plan_open_ && (modal_ != ModalKind::None || modal_anim_ > 0.02f);
    if (!modal_open && modal_page_bmp_) {
        modal_page_bmp_.Reset();
        modal_page_key_.valid = false;
    }
    modal_scrim_baked_ = false;
    modal_scrim_split_x_ = 0.0f;
    if (page_ != NavPage::Schedule || cal_view_ != 2) {
        if (cal_month_bmp_) {
            cal_month_bmp_.Reset();
            cal_month_key_.valid = false;
        }
        cal_month_pending_bake_ = false;
    }

    const float pad_x = (w < 860.0f) ? 16.0f : 28.0f;
    const float avail_w = std::max(200.0f, (w - sb_w) - pad_x * 2.0f);
    // The calendar uses the width it is given; reading pages keep a comfortable measure
    const float col_w = std::min(avail_w, page_ == NavPage::Schedule ? 1680.0f : 1020.0f);
    const float col_l = std::floor(sb_w + pad_x + (avail_w - col_w) * 0.5f);
    content_clip_ = D2D1::RectF(col_l, 18.0f, col_l + col_w, h - 18.0f);
    viewport_height_ = std::max(100.0f, content_clip_.bottom - content_clip_.top);

    const float ease = 1.0f - (1.0f - page_anim_) * (1.0f - page_anim_);
    const float slide_y = (1.0f - ease) * 10.0f;
    const float start_y = content_clip_.top - scroll_y_ + slide_y;

    // Pad visual clip beyond layout bounds so flush card/button borders and AA fringes are never sliced off
    const D2D1_RECT_F visual_clip = D2D1::RectF(
        content_clip_.left - 3.0f, content_clip_.top - 2.0f,
        content_clip_.right + 3.0f, content_clip_.bottom + 2.0f);

    auto draw_active_page = [&]() {
        dc_->PushAxisAlignedClip(visual_clip, D2D1_ANTIALIAS_MODE_ALIASED);
        clipping_hits_ = true;
        float end_y = start_y;
        switch (page_) {
        case NavPage::Today:    end_y = draw_page_today(content_clip_, start_y); break;
        case NavPage::Schedule: end_y = draw_page_schedule(content_clip_, start_y); break;
        case NavPage::Shelves:  end_y = draw_page_shelves(content_clip_, start_y); break;
        case NavPage::Stats:    end_y = draw_page_stats(content_clip_, start_y); break;
        case NavPage::Settings: end_y = draw_page_settings(content_clip_, start_y); break;
        }
        content_height_ = std::max(0.0f, (end_y - start_y) + 16.0f);
        clipping_hits_ = false;
        dc_->PopAxisAlignedClip();
        draw_scrollbar(content_clip_);
        if (page_ == NavPage::Schedule && modal_ == ModalKind::None) draw_cal_popovers(w, h);
    };

    // Compositor layer for the frozen background page while a modal dialog is open
    // (sidebar and modal still render 100% dynamically every frame!)
    bool used_modal_page_cache = false;
    if (modal_open && modal_ != ModalKind::None && page_anim_ >= 0.999f && backdrop_bmp_ && target_bmp_) {
        const auto& sess = sched_.session();
        const float dpi_scale = dpi_ / 96.0f;
        const float split_x = std::floor((sb_w + 2.0f) * dpi_scale) / dpi_scale;
        const bool bake_scrim = (modal_anim_ >= 0.999f);
        ModalPageKey cur{};
        cur.valid = true;
        cur.w_px = swap_w_;
        cur.h_px = swap_h_;
        cur.page = page_;
        cur.data_gen = data_gen_;
        cur.scroll_y = scroll_y_;
        cur.page_anim = page_anim_;
        cur.off_duty = settings_.off_duty;
        cur.sess_active = sess.active;
        cur.sess_rem = sess.active ? sess.remaining_seconds : 0;
        cur.cal_view = cal_view_;
        cur.cal_anchor = cal_anchor_;
        cur.cal_scroll_y = cal_scroll_y_;
        cur.cal_has_sel = cal_has_sel_;
        cur.cal_overview = cal_overview_open_;
        cur.stats_mode = stats_mode_;
        cur.stats_range = stats_range_;
        cur.stats_tab = stats_tab_;
        cur.shelf_tab = shelf_id_;
        cur.clock_min = now_epoch() / 60;
        cur.scrim_baked = bake_scrim;
        cur.scrim_split_x = split_x;
        if (!modal_page_bmp_ || !(cur == modal_page_key_)) {
            if (!modal_page_bmp_ || modal_page_bmp_->GetPixelSize().width != swap_w_ || modal_page_bmp_->GetPixelSize().height != swap_h_) {
                modal_page_bmp_.Reset();
                const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_TARGET,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                    dpi_, dpi_);
                dc_->CreateBitmap(D2D1::SizeU(swap_w_, swap_h_), nullptr, 0, &props, modal_page_bmp_.GetAddressOf());
            }
            if (modal_page_bmp_ && SUCCEEDED(modal_page_bmp_->CopyFromBitmap(nullptr, backdrop_bmp_.Get(), nullptr))) {
                dc_->SetTarget(modal_page_bmp_.Get());
                dc_->BeginDraw();
                dc_->SetTransform(D2D1::Matrix3x2F::Identity());
                draw_active_page();
                if (bake_scrim) {
                    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                    brush_->SetColor(rgba(2, 6, 14, 0.74f));
                    dc_->FillRectangle(D2D1::RectF(split_x, 0.0f, w, h), brush_.Get());
                    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                }
                if (SUCCEEDED(dc_->EndDraw())) {
                    modal_page_key_ = cur;
                } else {
                    modal_page_key_.valid = false;
                }
                dc_->SetTarget(target_bmp_.Get());
            }
        }
        if (modal_page_bmp_ && modal_page_key_.valid && cur == modal_page_key_) {
            used_modal_page_cache = SUCCEEDED(target_bmp_->CopyFromBitmap(nullptr, modal_page_bmp_.Get(), nullptr));
            if (used_modal_page_cache && bake_scrim) {
                modal_scrim_baked_ = true;
                modal_scrim_split_x_ = split_x;
            }
        }
    }

    const bool fast_bg_copied = used_modal_page_cache ||
        (backdrop_bmp_ && target_bmp_ && SUCCEEDED(target_bmp_->CopyFromBitmap(nullptr, backdrop_bmp_.Get(), nullptr)));
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());

    if (!fast_bg_copied) {
        if (backdrop_bmp_) {
            dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
            dc_->DrawBitmap(backdrop_bmp_.Get(), D2D1::RectF(0, 0, w, h), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        } else {
            dc_->Clear(kBgBottom);
        }
    }

    if (plan_open_) {
        draw_plan(w, h);
    } else {
        draw_sidebar(sb_w, h);
        if (!used_modal_page_cache) draw_active_page();
        if (modal_open) draw_modal(w, h);
    }
    if (!toast_msg_.empty() && GetTickCount64() < toast_until_ms_) draw_toast(w, h);

    const HRESULT hr = dc_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        discard_gpu_resources();
        return;
    }
    if (cal_month_pending_bake_) {
        bake_cal_month_cache();
    }
    if (!qa_capture_path_.empty()) qa_capture_ok_ = readback_target_bmp(qa_capture_path_);

    const UINT sync = uncapped_present ? 0 : 1;
    const UINT pflags = (uncapped_present && allow_tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const HRESULT phr = swapchain_->Present(sync, pflags);
    if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
        discard_gpu_resources();
    }
}

void AppWindow::draw_scroll_thumb(D2D1_RECT_F track, float scroll, float content, float viewport,
                                  float min_thumb, bool dragging) {
    const float track_h = track.bottom - track.top;
    const float thumb_h = std::max(min_thumb, track_h * (viewport / std::max(1.0f, content)));
    const float ratio = std::clamp(scroll / std::max(1.0f, content - viewport), 0.0f, 1.0f);
    const float ty = track.top + ratio * (track_h - thumb_h);
    brush_->SetColor(dragging ? rgba(180, 224, 255, 0.55f) : rgba(180, 220, 255, 0.30f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, ty, track.right, ty + thumb_h), 2.5f, 2.5f), brush_.Get());
}

void AppWindow::draw_scrollbar(D2D1_RECT_F view) {
    if (content_height_ <= viewport_height_ + 2.0f) {
        scrollbar_track_ = D2D1::RectF(0, 0, 0, 0);
        return;
    }
    scrollbar_track_ = D2D1::RectF(view.right + 5.0f, view.top, view.right + 10.0f, view.bottom);
    draw_scroll_thumb(scrollbar_track_, scroll_y_, content_height_, viewport_height_, 28.0f, dragging_scrollbar_);
}

float AppWindow::draw_kpi_grid(D2D1_RECT_F view, float y, std::span<const KpiCard> cards, float wrap_below_w) {
    const float w = view.right - view.left;
    const int n = static_cast<int>(cards.size());
    if (n == 0) return y;
    // One row, or two columns below wrap_below_w
    const int cols = (w < wrap_below_w) ? std::min(2, n) : n;
    const int rows = (n + cols - 1) / cols;
    constexpr float kGap = kSectionSpacing;
    constexpr float kCardH = 72.0f;
    const float cw = (w - kGap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    for (int i = 0; i < n; ++i) {
        const int col = i % cols;
        const int row = i / cols;
        const float cx = view.left + static_cast<float>(col) * (cw + kGap);
        const float cy = y + static_cast<float>(row) * (kCardH + kGap);
        const D2D1_RECT_F c = D2D1::RectF(cx, cy, cx + cw, cy + kCardH);
        const KpiCard& k = cards[static_cast<size_t>(i)];

        draw_glass_card(c, 12.0f);
        const float meta_w = k.meta.empty() ? 0.0f : 84.0f;
        draw_text(k.label, D2D1::RectF(c.left + 14.0f, c.top + 10.0f, c.right - 14.0f - meta_w, c.top + 27.0f),
                  fmt_small_.Get(), kTextMuted);
        if (!k.meta.empty()) {
            draw_text(k.meta, D2D1::RectF(c.right - 14.0f - meta_w, c.top + 10.0f, c.right - 14.0f, c.top + 27.0f),
                      fmt_small_right_.Get(), k.meta_col);
        }
        // Values share one baseline across a row, whether or not a card carries a bar
        const bool has_bar = (k.bar_ratio >= 0.0f);
        const float val_top = c.top + 27.0f;
        draw_text(k.value, D2D1::RectF(c.left + 14.0f, val_top, c.right - 14.0f, val_top + 28.0f), fmt_h1_.Get(), k.value_col);
        if (!has_bar) continue;

        const D2D1_RECT_F tr = D2D1::RectF(c.left + 14.0f, c.bottom - 11.0f, c.right - 14.0f, c.bottom - 7.0f);
        brush_->SetColor(rgba(255, 255, 255, 0.08f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(tr, 2.0f, 2.0f), brush_.Get());
        const float tw = tr.right - tr.left;
        const float fw = tw * std::clamp(k.bar_ratio, 0.0f, 1.0f);
        if (fw > 1.0f) {
            brush_->SetColor(k.bar_col);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.left, tr.top, tr.left + std::max(4.0f, fw), tr.bottom), 2.0f, 2.0f), brush_.Get());
        }
        if (k.target_tick > 0.01f && k.target_tick < 0.99f) {
            const float tx = std::floor(tr.left + tw * k.target_tick) + 0.5f;
            brush_->SetColor(rgba(246, 251, 255, 0.68f));
            dc_->DrawLine(D2D1::Point2F(tx, tr.top - 2.0f), D2D1::Point2F(tx, tr.bottom + 2.0f), brush_.Get(), 1.5f);
        }
    }
    return y + static_cast<float>(rows) * (kCardH + kGap);
}

void AppWindow::draw_nav_icon(NavPage p, float cx, float cy, D2D1_COLOR_F col) {
    brush_->SetColor(col);
    switch (p) {
    case NavPage::Today:
        // Focus target circle + center dot
        dc_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.0f, 6.0f), brush_.Get(), 1.35f);
        dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.1f, 2.1f), brush_.Get());
        break;
    case NavPage::Schedule:
        // Calendar box + top bar + 2 dots
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.0f, cy - 5.0f, cx + 6.0f, cy + 6.0f), 2.0f, 2.0f), brush_.Get(), 1.3f);
        dc_->DrawLine(D2D1::Point2F(cx - 5.5f, cy - 1.5f), D2D1::Point2F(cx + 5.5f, cy - 1.5f), brush_.Get(), 1.15f);
        dc_->DrawLine(D2D1::Point2F(cx - 3.0f, cy - 7.0f), D2D1::Point2F(cx - 3.0f, cy - 4.0f), brush_.Get(), 1.3f);
        dc_->DrawLine(D2D1::Point2F(cx + 3.0f, cy - 7.0f), D2D1::Point2F(cx + 3.0f, cy - 4.0f), brush_.Get(), 1.3f);
        break;
    case NavPage::Shelves:
        // Three clean horizontal shelf lines
        dc_->DrawLine(D2D1::Point2F(cx - 6.0f, cy - 4.5f), D2D1::Point2F(cx + 6.0f, cy - 4.5f), brush_.Get(), 1.4f);
        dc_->DrawLine(D2D1::Point2F(cx - 6.0f, cy), D2D1::Point2F(cx + 6.0f, cy), brush_.Get(), 1.4f);
        dc_->DrawLine(D2D1::Point2F(cx - 6.0f, cy + 4.5f), D2D1::Point2F(cx + 3.0f, cy + 4.5f), brush_.Get(), 1.4f);
        break;
    case NavPage::Stats:
        // Three ascending bar-chart pillars
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.0f, cy + 0.5f, cx - 3.2f, cy + 6.0f), 1.0f, 1.0f), brush_.Get());
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 1.4f, cy - 3.0f, cx + 1.4f, cy + 6.0f), 1.0f, 1.0f), brush_.Get());
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 3.2f, cy - 6.0f, cx + 6.0f, cy + 6.0f), 1.0f, 1.0f), brush_.Get());
        break;
    case NavPage::Settings:
        // Sliders / tuning icon (2 horizontal rails with knobs)
        dc_->DrawLine(D2D1::Point2F(cx - 6.0f, cy - 3.0f), D2D1::Point2F(cx + 6.0f, cy - 3.0f), brush_.Get(), 1.3f);
        dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 2.0f, cy - 3.0f), 2.2f, 2.2f), brush_.Get());
        dc_->DrawLine(D2D1::Point2F(cx - 6.0f, cy + 3.0f), D2D1::Point2F(cx + 6.0f, cy + 3.0f), brush_.Get(), 1.3f);
        dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 2.5f, cy + 3.0f), 2.2f, 2.2f), brush_.Get());
        break;
    }
}

void AppWindow::draw_sidebar(float sb_w, float h) {
    if (!backdrop_bmp_) {
        brush_->SetColor(kSidebarBg);
        dc_->FillRectangle(D2D1::RectF(0, 0, sb_w, h), brush_.Get());
        brush_->SetColor(kSidebarBorder);
        dc_->DrawLine(D2D1::Point2F(sb_w, 0), D2D1::Point2F(sb_w, h), brush_.Get(), 1.0f);
    }

    // Smoothly gliding active nav pill (cached gradient!)
    D2D1_RECT_F pill = D2D1::RectF(12.0f, nav_pill_y_, sb_w - 12.0f, nav_pill_y_ + 34.0f);
    fill_cached_grad_rrect(pill, kCornerRadius, grad_nav_.Get());
    brush_->SetColor(kNavActiveRim);
    dc_->DrawRoundedRectangle(inset_rrect(pill, kCornerRadius, 1.0f), brush_.Get(), 1.0f);

    struct NavDef { const wchar_t* name; NavPage p; const char* id; };
    static constexpr NavDef navs[5] = {
        {L"Today",      NavPage::Today,    "n0"},
        {L"Schedule",   NavPage::Schedule, "n1"},
        {L"Shelves",    NavPage::Shelves,  "n2"},
        {L"Statistics", NavPage::Stats,    "n3"},
        {L"Settings",   NavPage::Settings, "n4"}
    };

    // Pass 1: all nav hover highlights + icons + footer button chrome (no text interleaving!)
    float nav_hov[5]{};
    for (int i = 0; i < 5; ++i) {
        const float y = 64.0f + static_cast<float>(i) * 40.0f;
        const D2D1_RECT_F r = D2D1::RectF(12.0f, y, sb_w - 12.0f, y + 34.0f);
        const uint64_t hk = hash_cstr(navs[i].id);
        const float hv = hover_amount(hk);
        nav_hov[i] = hv;
        if (hv > 0.01f) {
            brush_->SetColor(rgba(210, 236, 255, 0.09f * hv));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kCornerRadius, kCornerRadius), brush_.Get());
        }
        const bool is_cur = (page_ == navs[i].p);
        draw_nav_icon(navs[i].p, r.left + 17.0f, (r.top + r.bottom) * 0.5f, is_cur ? kAccentCyan : kTextSecondary);
        buttons_.push_back(HitButton{r, hk, [this, p = navs[i].p]() { switch_page(p); }, true});
    }

    // Pass 2: all sidebar nav/brand text labels consecutively
    draw_text(L"Lucent", D2D1::RectF(18.0f, 16.0f, sb_w - 12.0f, 44.0f), fmt_h2_.Get(), kTextPrimary);
    for (int i = 0; i < 5; ++i) {
        const float y = 64.0f + static_cast<float>(i) * 40.0f;
        const D2D1_RECT_F r = D2D1::RectF(12.0f, y, sb_w - 12.0f, y + 34.0f);
        const bool is_cur = (page_ == navs[i].p);
        draw_text(navs[i].name, D2D1::RectF(r.left + 36.0f, r.top, r.right - 8.0f, r.bottom),
                  is_cur ? fmt_body_bold_.Get() : fmt_body_.Get(),
                  is_cur ? kTextPrimary : lerp_col(kTextSecondary, kTextPrimary, nav_hov[i]));
    }

    // Calm secondary sidebar footer actions (KDE HIG Color rule: don't pull attention with bright permanent badges)
    // Equal-height footer buttons, inset 12 like the nav items
    const float exit_top = h - 12.0f - kButtonH;
    const float park_top = exit_top - kMediumSpacing - kButtonH;
    if (!backdrop_bmp_) {
        const float bot = park_top - 12.0f;
        brush_->SetColor(kSidebarBorder);
        dc_->DrawLine(D2D1::Point2F(12.0f, bot), D2D1::Point2F(sb_w - 12.0f, bot), brush_.Get(), 1.0f);
    }

    // A new version was put in place while this one runs; the running block goes on in it
    if (new_version_.ready()) {
        const float up_top = park_top - 24.0f - kButtonH;
        draw_button(D2D1::RectF(12.0f, up_top, sb_w - 12.0f, up_top + kButtonH), L"Restart to Update", "sb_update", 5, [this]() { restart(); });
    }
    draw_button(D2D1::RectF(12.0f, park_top, sb_w - 12.0f, park_top + kButtonH), L"Park & Close…", "sb_park", 0, [this]() {
        when_unlocked([this]() {
            shutdown_show_sugg_ = false;
            park_count_gen_ = ~0ULL;
            open_modal(ModalKind::ShutdownRitual);
        });
    });
    draw_button(D2D1::RectF(12.0f, exit_top, sb_w - 12.0f, exit_top + kButtonH), L"Emergency Exit…", "sb_exit", 0, [this]() {
        open_modal(ModalKind::EmergencyExit);
    });
}

void AppWindow::draw_tune_panel(D2D1_RECT_F r, PadConfig& target_cfg, bool is_composer) {
    draw_glass_well(r, false, 10.0f);
    const float pad = 12.0f, l = r.left + pad, rr = r.right - pad, mid = (l + rr) * 0.5f;

    draw_text(L"Warm Pad Tuning", D2D1::RectF(l, r.top + 8.0f, mid, r.top + 26.0f), fmt_small_.Get(), kTextSecondary);
    draw_button(D2D1::RectF(rr - 180.0f, r.top + 6.0f, rr - 60.0f, r.top + 28.0f), L"↻ Randomize", "t_rand", 0, [this, &target_cfg, is_composer]() {
        target_cfg.seed = PadSynth::random_seed();
        if (!is_composer) {
            if (sched_.session().active) sched_.session().pad.seed = target_cfg.seed;
            persist_settings();
        }
        play_pad_preview(target_cfg);
    });
    draw_button(D2D1::RectF(rr - 54.0f, r.top + 6.0f, rr, r.top + 28.0f), L"Reset", "t_rst", 0, [this, &target_cfg, is_composer]() {
        const std::string keep = target_cfg.seed;
        target_cfg = PadConfig{};
        target_cfg.seed = keep;
        if (!is_composer) persist_settings();
        play_pad_preview(target_cfg);
    });

    draw_dual_pitch_slider(D2D1::RectF(l, r.top + 34.0f, rr, r.top + 68.0f), target_cfg);
    draw_single_slider(D2D1::RectF(l, r.top + 72.0f, mid - 8.0f, r.top + 106.0f), SliderId::Speed, L"Note spacing", std::format(L"{:.2f} s", target_cfg.step_sec), target_cfg.step_sec, 0.14f, 0.85f);
    draw_single_slider(D2D1::RectF(mid + 8.0f, r.top + 72.0f, rr, r.top + 106.0f), SliderId::Notes, L"Notes", std::format(L"{}", target_cfg.note_count), static_cast<float>(target_cfg.note_count), 2.0f, 7.0f);
    draw_single_slider(D2D1::RectF(l, r.top + 110.0f, mid - 8.0f, r.top + 144.0f), SliderId::Attack, L"Attack", std::format(L"{:.2f} s", target_cfg.attack_sec), target_cfg.attack_sec, 0.03f, 0.55f);
    draw_single_slider(D2D1::RectF(mid + 8.0f, r.top + 110.0f, rr, r.top + 144.0f), SliderId::Tail, L"Tail", std::format(L"{:.1f} s", target_cfg.release_sec), target_cfg.release_sec, 0.6f, 3.5f);
    draw_single_slider(D2D1::RectF(l, r.top + 148.0f, rr, r.top + 182.0f), SliderId::Warmth, L"Warmth filter", std::format(L"{} Hz", static_cast<int>(target_cfg.warmth_hz)), target_cfg.warmth_hz, 300.0f, 3200.0f);
}

void AppWindow::draw_segments_right(const std::vector<std::wstring>& parts, D2D1_RECT_F band, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    constexpr float kSegGap = 18.0f;
    float x = band.right;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (it->empty()) continue;
        const float tw = std::ceil(measure_text_w(*it, fmt));
        const float left = std::max(band.left, x - tw);
        if (left >= x) break;
        draw_text(*it, D2D1::RectF(left, band.top, x, band.bottom), fmt, col);
        x = left - kSegGap;
        if (x <= band.left) break;
    }
}

void AppWindow::draw_toast(float w, float h) {
    const float extra_undo = toast_has_undo_ ? 74.0f : 0.0f;
    const float tw = std::min(460.0f, std::max(210.0f, static_cast<float>(toast_msg_.size()) * 7.6f + 40.0f + extra_undo));
    constexpr float kToastH = 36.0f;
    float top = h - 54.0f;
    if (modal_ != ModalKind::None && top < modal_rect_.bottom + 10.0f) {
        // Never cover the open dialog (its footer sits right where the toast would): below it if it fits, else above it
        if (modal_rect_.bottom + 10.0f + kToastH <= h - 8.0f) top = modal_rect_.bottom + 10.0f;
        else top = std::max(8.0f, modal_rect_.top - 10.0f - kToastH);
    }
    D2D1_RECT_F r = D2D1::RectF((w - tw) * 0.5f, top, (w + tw) * 0.5f, top + kToastH);
    fill_cached_grad_rrect(r, 10.0f, grad_modal_.Get());
    brush_->SetColor(toast_has_undo_ ? kNavActiveRim : kEmeraldRim);
    dc_->DrawRoundedRectangle(inset_rrect(r, 10.0f, 1.1f), brush_.Get(), 1.1f);
    if (toast_has_undo_) {
        draw_text(toast_msg_, D2D1::RectF(r.left + 16.0f, r.top, r.right - 78.0f, r.bottom), fmt_small_.Get(), kTextPrimary);
        draw_button(D2D1::RectF(r.right - 70.0f, r.top + 5.0f, r.right - 6.0f, r.bottom - 5.0f), L"Undo", "tst_undo", 0, [this]() { perform_undo(); });
    } else {
        draw_text(toast_msg_, r, fmt_small_center_.Get(), kTextPrimary);
    }
}

} // namespace lucent::win
