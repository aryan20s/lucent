#include "app_window_internal.hpp"

#include <cstring>

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
// ============================================================================
// DRAWING PRIMITIVES
// ============================================================================

void AppWindow::fill_rrect(D2D1_RECT_F r, float rad, D2D1_COLOR_F col) {
    brush_->SetColor(col);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
}

void AppWindow::draw_card(D2D1_RECT_F r) { fill_rrect(r, kCardRadius, kCard); }

// Something that opens over the page: opaque.
void AppWindow::draw_panel(D2D1_RECT_F r) { fill_rrect(r, kCardRadius, kPanel); }

// Text that stands on the page itself: the map's lines stop around it, as they do around the names on a printed one.
void AppWindow::clear_map(float l, float mid, float w) {
    fill_rrect(D2D1::RectF(l - 8.0f, mid - 12.0f, l + w + 8.0f, mid + 12.0f), kCtlRadius, kBg);
}

void AppWindow::draw_field_box(D2D1_RECT_F r, bool focus) {
    fill_rrect(r, kCtlRadius, field_on_map_ ? kPopup : kFieldFill);
    if (!focus) return;
    brush_->SetColor(kFocusRing);
    dc_->DrawRoundedRectangle(inset_rrect(r, kCtlRadius, 1.5f), brush_.Get(), 1.5f);
}

// A one-pixel line between two rows of a list.
void AppWindow::draw_line(float l, float r, float y) {
    const float px = 96.0f / dpi_, top = std::floor(y * dpi_ / 96.0f) * px;
    brush_->SetColor(kLine);
    dc_->FillRectangle(D2D1::RectF(l, top, r, top + px), brush_.Get());
}

void AppWindow::draw_dot(float l, float mid, D2D1_COLOR_F col) {
    fill_rrect(D2D1::RectF(l, mid - 5.0f, l + 10.0f, mid + 5.0f), 3.0f, col);
}

void AppWindow::draw_bar(D2D1_RECT_F r, float ratio, D2D1_COLOR_F col) {
    const float rad = (r.bottom - r.top) * 0.5f;
    fill_rrect(r, rad, kTrack);
    if (ratio > 0.005f) fill_rrect(D2D1::RectF(r.left, r.top, r.left + std::max(rad * 2.0f, (r.right - r.left) * std::min(ratio, 1.0f)), r.bottom), rad, col);
}

// A small label for a state, like Partial or Due Today. Its colour is the text's, at 17% behind it.
void AppWindow::draw_pill(D2D1_RECT_F r, std::wstring_view txt, D2D1_COLOR_F col) {
    fill_rrect(r, kCtlRadius, D2D1_COLOR_F{col.r, col.g, col.b, 0.17f});
    draw_text(txt, r, fmt_fine_bold_mid_.Get(), col);
}

float AppWindow::pill_w(std::wstring_view txt) { return std::ceil(measure_text_w(txt, fmt_fine_bold_mid_.Get())) + 20.0f; }

void AppWindow::draw_text(std::wstring_view s, D2D1_RECT_F r, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    if (s.empty()) return;
    brush_->SetColor(col);
    if (const auto* entry = text_cache_.lookup_or_create(dwrite_.Get(), fmt, s, r.right - r.left, r.bottom - r.top, dpi_)) {
        TextRunCache::draw_entry(dc_.Get(), *entry, r.left, r.top, brush_.Get(), dpi_);
    } else {
        dc_->DrawTextW(s.data(), static_cast<UINT32>(s.size()), fmt, r, brush_.Get());
    }
}

// One line of text whose capitals begin at `y`, so a gap above or below it is the gap one sees. Returns its baseline.
float AppWindow::draw_cap(std::wstring_view s, float l, float y, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    const float size = fmt->GetFontSize(), base = y + std::round(size * 0.7f), top = base - size * kAscent;
    if (r > l) draw_text(s, D2D1::RectF(l, top, r, top + size * kLineBox), fmt, col);
    return base;
}

// The same, centered on `mid`: for a row's name, value or time.
void AppWindow::draw_mid(std::wstring_view s, float l, float mid, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    draw_cap(s, l, mid - std::round(fmt->GetFontSize() * 0.7f) * 0.5f, r, fmt, col);
}

// Text over several lines, from its first capitals to its last baseline. Returns that baseline.
float AppWindow::draw_wrapped_cap(std::wstring_view s, float l, float y, float r, IDWriteTextFormat* fmt, D2D1_COLOR_F col) {
    if (s.empty()) return y;
    const float size = fmt->GetFontSize();
    return y + std::round(size * 0.7f) - size * kAscent + draw_text_wrapped(s, l, y + std::round(size * 0.7f) - size * kAscent, r - l, fmt, col) - size * (kLineBox - kAscent);
}

float AppWindow::wrapped_cap_h(std::wstring_view s, float w, IDWriteTextFormat* fmt) {
    if (s.empty()) return 0.0f;
    const float size = fmt->GetFontSize();
    return std::round(size * 0.7f) - size * kAscent + measure_text_wrapped(s, w, fmt) - size * (kLineBox - kAscent);
}

// A row's name over its details, centered on `mid`. Details may begin with an amber or pink part.
void AppWindow::draw_two_lines(float l, float mid, float r, std::wstring_view name, std::wstring_view lead, D2D1_COLOR_F lead_col, std::wstring_view details) {
    const float y = mid - kTwoLines * 0.5f, dy = y + kCap14 + kRowTwoGap;
    draw_cap(name, l, y, r, fmt_body_.Get(), kTextPrimary);
    if (!lead.empty()) {
        draw_cap(lead, l, dy, r, fmt_fine_bold_.Get(), lead_col);
        l += std::ceil(measure_text_w(lead, fmt_fine_bold_.Get())) + 10.0f;
    }
    if (l < r - 8.0f) draw_cap(details, l, dy, r, fmt_fine_.Get(), kTextSecondary);
}

namespace {

D2D1_COLOR_F message_color(int severity) {
    return severity == 1 ? kWarnBg : severity == 2 ? kNegBg : severity == 3 ? kPosBg : kInfoBg;
}

} // namespace

// Inline message that wraps; returns its height.
float AppWindow::draw_message(float l, float y, float r, std::wstring_view msg, int severity) {
    const float h = message_h(msg, r - l);
    fill_rrect(D2D1::RectF(l, y, r, y + h), kCtlRadius, message_color(severity));
    draw_wrapped_cap(msg, l + 14.0f, y + 16.0f, r - 14.0f, fmt_wrap_body_.Get(), kTextPrimary);
    return h;
}

float AppWindow::message_h(std::wstring_view msg, float w) { return std::round(wrapped_cap_h(msg, w - 28.0f, fmt_wrap_body_.Get())) + 32.0f; }

// An empty list: what is missing, what to do about it, and the one button for it. Returns the y below.
float AppWindow::draw_empty(float l, float y, float r, std::wstring_view title, std::wstring_view desc,
                            std::wstring_view action, const char* id, std::function<void()> on_action) {
    draw_cap(title, l, y, r, fmt_body_.Get(), kTextPrimary);
    y += kCap14 + kGapItem;
    draw_cap(desc, l, y, r, fmt_small_.Get(), kTextSecondary);
    y += kCap13;
    if (action.empty()) return y;
    y += kGapCard;
    draw_button(D2D1::RectF(l, y, l + button_w(action), y + kButtonH), action, id, kBtn, std::move(on_action));
    return y + kButtonH;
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
    return wrapped_field_height(id, *rule_field_buffer(id), width, one_line_h, 12.0f, rule_field_trail(id));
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
    if (!field_bare_ || foc) draw_field_box(r, foc);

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
        const float under = modal_submit_attempted_ ? 100.0f : 16.0f; // with what is wrong with it
        const float below = (line_top + cm.height + under) - modal_body_clip_.bottom;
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
                brush_->SetColor(kSelection);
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

float AppWindow::button_w(std::wstring_view label) { return std::ceil(measure_text_w(label, fmt_small_center_.Get())) + 28.0f; }

void AppWindow::draw_button(D2D1_RECT_F r, std::wstring_view label, const char* id, int style, std::function<void()> on_click, bool enabled) {
    const uint64_t hk = hash_cstr(id);
    const float h = enabled ? hover_amount(hk) : 0.0f;
    const bool down = enabled && (pressed_btn_hash_ == hk) && pt_in_rect(mouse_x_, mouse_y_, r);

    D2D1_COLOR_F bg = kButton, fg = kTextPrimary;
    bool bold = true;
    switch (style) {
    case kBtnPrimary:    bg = kPrimary; fg = kOnPrimary; break;
    case kBtnDelete:     bg = kDelete; fg = kKnob; break;
    case kBtnDeleteSoft: bg = kDeleteSoft; fg = kDeleteText; break;
    case kBtnOn:         bg = kSegOn; break;
    case kBtnQuiet:
    case kBtnSeg:        bg = rgba(255, 255, 255, 0.0f); fg = lerp_col(kTextSecondary, kTextPrimary, h); bold = false; break;
    default: break;
    }
    if (!enabled) { if (bg.a > 0.0f) bg = kButtonOff; fg = kTextMuted; }
    if (bg.a > 0.0f) fill_rrect(r, kCtlRadius, bg);
    if (down) fill_rrect(r, kCtlRadius, rgba(0, 8, 22, 0.24f));
    else if (h > 0.01f) fill_rrect(r, kCtlRadius, rgba(255, 255, 255, 0.07f * h));

    if (style == kBtnAdd) { // last in a list, with a plus before its name
        const float mid = (r.top + r.bottom) * 0.5f, cx = r.left + 18.0f;
        brush_->SetColor(fg);
        dc_->DrawLine(D2D1::Point2F(cx - 5.0f, mid), D2D1::Point2F(cx + 5.0f, mid), brush_.Get(), 1.5f);
        dc_->DrawLine(D2D1::Point2F(cx, mid - 5.0f), D2D1::Point2F(cx, mid + 5.0f), brush_.Get(), 1.5f);
        draw_text(label, D2D1::RectF(r.left + 34.0f, r.top, r.right - 8.0f, r.bottom), fmt_label_.Get(), fg);
    } else {
        const bool in_row = r.bottom - r.top < kButtonH - 0.5f; // lower than on its own, with smaller text
        draw_text(label, r, (in_row ? (bold ? fmt_fine_bold_mid_ : fmt_fine_mid_) : (bold ? fmt_small_center_ : fmt_small_mid_)).Get(), fg);
    }
    if (enabled && focused_btn_hash_ != 0 && focused_btn_hash_ == hk) { // keyboard focus, 2 px outside
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - 2.5f, r.top - 2.5f, r.right + 2.5f, r.bottom + 2.5f),
                                                    kCtlRadius + 2.5f, kCtlRadius + 2.5f), brush_.Get(), 2.0f);
    }
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), enabled});
}

D2D1_COLOR_F AppWindow::icon_button(D2D1_RECT_F r, const std::string& id, std::function<void()> on_click) {
    const uint64_t hk = hash_cstr(id.c_str());
    const float h = hover_amount(hk);
    if (h > 0.01f) fill_rrect(r, kCtlRadius, rgba(255, 255, 255, 0.08f * h));
    if (focused_btn_hash_ != 0 && focused_btn_hash_ == hk) {
        brush_->SetColor(kFocusRing);
        dc_->DrawRoundedRectangle(inset_rrect(r, kCtlRadius, 2.0f), brush_.Get(), 2.0f);
    }
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), true});
    return lerp_col(kTextSecondary, kTextPrimary, h);
}

// The × that ends a row, or closes a dialog: its cross ends at `right`.
void AppWindow::draw_remove(float right, float mid, const std::string& id, std::function<void()> on_click) {
    const float cx = right - 5.0f;
    brush_->SetColor(icon_button(D2D1::RectF(cx - 14.0f, mid - 16.0f, cx + 14.0f, mid + 16.0f), id, std::move(on_click)));
    dc_->DrawLine(D2D1::Point2F(cx - 4.5f, mid - 4.5f), D2D1::Point2F(cx + 4.5f, mid + 4.5f), brush_.Get(), 1.4f);
    dc_->DrawLine(D2D1::Point2F(cx + 4.5f, mid - 4.5f), D2D1::Point2F(cx - 4.5f, mid + 4.5f), brush_.Get(), 1.4f);
}

// The arrow that takes something back: it ends at `right`.
void AppWindow::draw_undo(float right, float mid, const std::string& id, std::function<void()> on_click) {
    const float cx = right - 7.0f;
    const D2D1_COLOR_F col = icon_button(D2D1::RectF(cx - 15.0f, mid - 16.0f, cx + 15.0f, mid + 16.0f), id, std::move(on_click));
    if (!undo_arrow_) { // drawn around 0, 0: the head at the left, and a bow over to the right and back
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> s;
        if (FAILED(d2d_factory_->CreatePathGeometry(undo_arrow_.GetAddressOf())) || FAILED(undo_arrow_->Open(s.GetAddressOf()))) {
            undo_arrow_.Reset();
            return;
        }
        s->BeginFigure(D2D1::Point2F(-2.7f, -6.3f), D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLine(D2D1::Point2F(-6.3f, -2.7f));
        s->AddLine(D2D1::Point2F(-2.7f, 0.9f));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->BeginFigure(D2D1::Point2F(-6.3f, -2.7f), D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLine(D2D1::Point2F(2.3f, -2.7f));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(2.3f, 5.5f), D2D1::SizeF(4.1f, 4.1f), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(-1.8f, 5.5f));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
    }
    brush_->SetColor(col);
    D2D1_MATRIX_3X2_F was{};
    dc_->GetTransform(&was);
    dc_->SetTransform(D2D1::Matrix3x2F::Translation(cx, mid) * *D2D1::Matrix3x2F::ReinterpretBaseType(&was));
    dc_->DrawGeometry(undo_arrow_.Get(), brush_.Get(), 1.4f);
    dc_->SetTransform(was);
}

// Buttons at the two ends of a line; when they do not fit side by side, they flow from the left onto more lines.
// Returns the height used. With `draw` off it only measures.
float AppWindow::button_row(float l, float y, float r, std::vector<RowButton> left, std::vector<RowButton> right, bool draw) {
    const auto total = [&](const std::vector<RowButton>& v) {
        float w = 0.0f;
        for (const auto& b : v) w += button_w(b.label) + kGapTight;
        return w;
    };
    const auto put = [&](RowButton& b, float x, float w, float at) {
        if (draw) draw_button(D2D1::RectF(x, at, x + w, at + kButtonH), b.label, b.id, b.style, std::move(b.on_click), b.enabled);
    };
    const float rw = total(right);
    if (total(left) + rw - kGapTight <= r - l + 0.5f) {
        float x = l;
        for (auto& b : left) { const float w = button_w(b.label); put(b, x, w, y); x += w + kGapTight; }
        x = r - rw + kGapTight;
        for (auto& b : right) { const float w = button_w(b.label); put(b, x, w, y); x += w + kGapTight; }
        return kButtonH;
    }
    const float top = y;
    float x = l;
    std::reverse(right.begin(), right.end()); // the main action first
    for (auto* v : {&right, &left}) {
        for (auto& b : *v) {
            const float w = std::min(button_w(b.label), r - l);
            if (x > l && x + w > r + 0.5f) { x = l; y += kButtonH + kGapTight; }
            put(b, x, w, y);
            x += w + kGapTight;
        }
    }
    return y + kButtonH - top;
}

float AppWindow::segmented_w(std::span<const std::wstring_view> labels) {
    float w = 0.0f;
    for (const std::wstring_view s : labels) w += button_w(s);
    return w;
}

void AppWindow::draw_segmented(D2D1_RECT_F row, std::span<const std::wstring_view> labels, int selected, const char* id_prefix, std::function<void(int)> on_select) {
    if (labels.empty()) return;
    fill_rrect(row, kCtlRadius, kSegTrack);
    float need = 0.0f, widest = 0.0f;
    for (const std::wstring_view s : labels) { const float w = button_w(s); need += w; widest = std::max(widest, w); }
    const float n = static_cast<float>(labels.size()), avail = row.right - row.left, share = avail / n;
    const bool equal = widest <= share + 12.0f;
    char id[32]{};
    float x = row.left;
    int i = 0;
    for (const std::wstring_view s : labels) {
        const float w = equal ? share : button_w(s) + (avail - need) / n;
        std::snprintf(id, sizeof(id), "%s%d", id_prefix, i);
        draw_button(D2D1::RectF(x, row.top, x + w, row.bottom), s, id, selected == i ? kBtnOn : kBtnSeg, [on_select, i]() { on_select(i); });
        x += w;
        ++i;
    }
}

void AppWindow::draw_switch(float right, float mid, bool on, const std::string& id, std::function<void()> on_click) {
    const uint64_t hk = hash_cstr(id.c_str());
    const float h = hover_amount(hk);
    const D2D1_RECT_F tr = D2D1::RectF(right - 44.0f, mid - 12.0f, right, mid + 12.0f);
    fill_rrect(tr, 12.0f, on ? kPrimary : kSwitchOff);
    if (h > 0.01f) fill_rrect(tr, 12.0f, rgba(255, 255, 255, 0.08f * h));
    brush_->SetColor(on ? kOnPrimary : kKnob);
    dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(on ? tr.right - 12.0f : tr.left + 12.0f, mid), 9.0f, 9.0f), brush_.Get());
    const D2D1_RECT_F hit = clip_hit_rect(D2D1::RectF(tr.left - 8.0f, mid - 20.0f, tr.right + 8.0f, mid + 20.0f));
    if (hit.right > hit.left) buttons_.push_back(HitButton{hit, hk, std::move(on_click), true});
}

void AppWindow::draw_slider_track(float l, float cy, float r, float from, float to) {
    fill_rrect(D2D1::RectF(l, cy - 3.0f, r, cy + 3.0f), 3.0f, kTrack);
    fill_rrect(D2D1::RectF(from, cy - 3.0f, std::max(from, to), cy + 3.0f), 3.0f, kAccent);
}

void AppWindow::draw_slider_knob(float x, float cy) {
    brush_->SetColor(kKnob);
    dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), 7.0f, 7.0f), brush_.Get());
}

// A label and its value over a track: kSliderH in all.
void AppWindow::draw_single_slider(float l, float y, float r, SliderId id, std::wstring_view label, std::wstring_view value_str, float val, float lo, float hi) {
    draw_cap(label, l, y, r, fmt_small_.Get(), kTextSecondary);
    draw_cap(value_str, l, y, r, fmt_small_right_.Get(), kTextPrimary);
    const float cy = y + kSliderH - 7.0f;
    const float kx = l + 7.0f + std::clamp((val - lo) / std::max(0.0001f, hi - lo), 0.0f, 1.0f) * (r - l - 14.0f);
    draw_slider_track(l, cy, r, l, kx);
    draw_slider_knob(kx, cy);
    const D2D1_RECT_F track = D2D1::RectF(l + 7.0f, cy - 3.0f, r - 7.0f, cy + 3.0f), hr = clip_hit_rect(track);
    if (hr.right > hr.left) sliders_.push_back(HitSlider{track, id, lo, hi, false});
}

void AppWindow::draw_dual_pitch_slider(float l, float y, float r, const PadConfig& cfg) {
    draw_cap(L"Pitch range", l, y, r, fmt_small_.Get(), kTextSecondary);
    draw_cap(std::format(L"{} – {} Hz", static_cast<int>(cfg.min_hz), static_cast<int>(cfg.max_hz)), l, y, r, fmt_small_right_.Get(), kTextPrimary);
    constexpr float lo = 120.0f, hi = 1100.0f;
    const float cy = y + kSliderH - 7.0f, w = r - l - 14.0f;
    const float x1 = l + 7.0f + ((cfg.min_hz - lo) / (hi - lo)) * w, x2 = l + 7.0f + ((cfg.max_hz - lo) / (hi - lo)) * w;
    draw_slider_track(l, cy, r, x1, x2);
    draw_slider_knob(x1, cy);
    draw_slider_knob(x2, cy);
    const D2D1_RECT_F track = D2D1::RectF(l + 7.0f, cy - 3.0f, r - 7.0f, cy + 3.0f), hr = clip_hit_rect(track);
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
    const float sb_w = sidebar_width(w);

    // The map and the sidebar's panel are drawn once per window size, then copied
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

    // Every page has the same edges. The page scrolls behind the whole height of the window.
    const float left = sb_w + page_gap(w), avail_w = std::max(200.0f, w - left - page_gap(w));
    const float col_w = std::min(avail_w, 1680.0f);
    const float col_l = std::floor(left + (avail_w - col_w) * 0.5f);
    const D2D1_RECT_F view = D2D1::RectF(col_l, kPageTop, col_l + col_w, h - kPageTop);
    content_clip_ = D2D1::RectF(col_l, 0.0f, col_l + col_w, h);
    viewport_height_ = std::max(100.0f, h);
    const float ease = 1.0f - (1.0f - page_anim_) * (1.0f - page_anim_);
    const float slide_y = (1.0f - ease) * 10.0f;
    const float start_y = view.top - scroll_y_ + slide_y;

    // A little wider than the page, for focus rings
    const D2D1_RECT_F visual_clip = D2D1::RectF(content_clip_.left - 4.0f, 0.0f, content_clip_.right + 4.0f, h);

    auto draw_active_page = [&]() {
        dc_->PushAxisAlignedClip(visual_clip, D2D1_ANTIALIAS_MODE_ALIASED);
        clipping_hits_ = true;
        float end_y = start_y;
        switch (page_) {
        case NavPage::Today:    end_y = draw_page_today(view, start_y); break;
        case NavPage::Schedule: end_y = draw_page_schedule(view, start_y); break;
        case NavPage::Shelves:  end_y = draw_page_shelves(view, start_y); break;
        case NavPage::Stats:    end_y = draw_page_stats(view, start_y); break;
        case NavPage::Settings: end_y = draw_page_settings(view, start_y); break;
        }
        content_height_ = std::max(0.0f, (end_y - start_y) + kPageTop * 2.0f);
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
                    brush_->SetColor(kScrim);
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
            dc_->Clear(kBg);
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
    if (!qa_capture_path_.empty()) qa_capture_ok_ = readback_target_png(qa_capture_path_);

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
    brush_->SetColor(dragging ? rgba(143, 192, 242, 0.60f) : rgba(143, 192, 242, 0.40f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, ty, track.right, ty + thumb_h), 2.5f, 2.5f), brush_.Get());
}

void AppWindow::draw_scrollbar(D2D1_RECT_F view) {
    if (content_height_ <= viewport_height_ + 2.0f) {
        scrollbar_track_ = D2D1::RectF(0, 0, 0, 0);
        return;
    }
    scrollbar_track_ = D2D1::RectF(view.right + 6.0f, view.top + 8.0f, view.right + 11.0f, view.bottom - 8.0f);
    draw_scroll_thumb(scrollbar_track_, scroll_y_, content_height_, viewport_height_, 28.0f, dragging_scrollbar_);
}

// Figures in one row of cards, or two columns below `wrap_below_w`. All cards share a height. Returns the y after them.
float AppWindow::draw_kpi_grid(D2D1_RECT_F view, float y, std::span<const KpiCard> cards, float wrap_below_w) {
    const float w = view.right - view.left;
    const int n = static_cast<int>(cards.size());
    if (n == 0) return y;
    const int cols = (w < wrap_below_w) ? std::min(2, n) : n;
    const int rows = (n + cols - 1) / cols;
    const bool notes = std::any_of(cards.begin(), cards.end(), [](const KpiCard& k) { return !k.meta.empty(); });
    const bool bars = std::any_of(cards.begin(), cards.end(), [](const KpiCard& k) { return k.bar_ratio >= 0.0f; });
    const float pad = w / static_cast<float>(cols) < 180.0f ? 16.0f : kGapCard;
    const float card_h = pad * 2.0f + kCap13 + kGapItem + kCap24 + (notes ? kGapItem + kCap13 : 0.0f) + (bars ? 16.0f + 6.0f : 0.0f);
    const float cw = (w - kGapCard * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    for (int i = 0; i < n; ++i) {
        const float cx = view.left + static_cast<float>(i % cols) * (cw + kGapCard);
        const float cy = y + static_cast<float>(i / cols) * (card_h + kGapCard);
        const D2D1_RECT_F c = D2D1::RectF(cx, cy, cx + cw, cy + card_h);
        const KpiCard& k = cards[static_cast<size_t>(i)];
        draw_card(c);
        const float l = c.left + pad, r = c.right - pad;
        float ty = draw_cap(k.label, l, c.top + pad, r, fmt_small_.Get(), kTextSecondary) + kGapItem;
        ty = draw_cap(k.value, l, ty, r, fmt_h1_.Get(), k.value_col) + kGapItem;
        if (!k.meta.empty()) draw_cap(k.meta, l, ty, r, fmt_small_.Get(), k.meta_col);
        if (k.bar_ratio < 0.0f) continue;
        const D2D1_RECT_F tr = D2D1::RectF(l, c.bottom - pad - 6.0f, r, c.bottom - pad);
        draw_bar(tr, k.bar_ratio, k.bar_col);
        if (k.target_tick > 0.01f && k.target_tick < 0.99f) {
            const float tx = std::floor(l + (r - l) * k.target_tick);
            brush_->SetColor(kTextPrimary);
            dc_->FillRectangle(D2D1::RectF(tx, tr.top - 3.0f, tx + 2.0f, tr.bottom + 3.0f), brush_.Get());
        }
    }
    return y + static_cast<float>(rows) * (card_h + kGapCard);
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
    struct NavDef { const wchar_t* name; NavPage p; const char* id; };
    static constexpr NavDef navs[5] = {
        {L"Today",      NavPage::Today,    "n0"},
        {L"Schedule",   NavPage::Schedule, "n1"},
        {L"Shelves",    NavPage::Shelves,  "n2"},
        {L"Statistics", NavPage::Stats,    "n3"},
        {L"Settings",   NavPage::Settings, "n4"}
    };
    constexpr float kInset = 12.0f;
    draw_mid(L"Lucent", kInset * 2.0f, 40.0f, sb_w - kInset, fmt_h2_.Get(), kTextPrimary);
    fill_rrect(D2D1::RectF(kInset, nav_pill_y_, sb_w - kInset, nav_pill_y_ + kNavH), kCtlRadius, kRowOn); // glides to the open page
    for (int i = 0; i < 5; ++i) {
        const float y = kNavTop + static_cast<float>(i) * kNavStep, mid = y + kNavH * 0.5f;
        const D2D1_RECT_F r = D2D1::RectF(kInset, y, sb_w - kInset, y + kNavH);
        const uint64_t hk = hash_cstr(navs[i].id);
        const float hv = hover_amount(hk);
        const bool is_cur = (page_ == navs[i].p);
        if (hv > 0.01f) fill_rrect(r, kCtlRadius, rgba(255, 255, 255, 0.06f * hv));
        draw_nav_icon(navs[i].p, r.left + 20.0f, mid, is_cur ? kAccent : kTextSecondary);
        draw_mid(navs[i].name, r.left + 40.0f, mid, r.right - 8.0f, is_cur ? fmt_nav_bold_.Get() : fmt_nav_.Get(),
                 is_cur ? kTextPrimary : lerp_col(kTextSecondary, kTextPrimary, hv));
        buttons_.push_back(HitButton{r, hk, [this, p = navs[i].p]() { switch_page(p); }, true});
    }

    const float exit_top = h - kPageTop - kButtonH, park_top = exit_top - kGapTight - kButtonH;
    // A new version was put in place while this one runs; the running block goes on in it
    if (new_version_.ready()) {
        const float up_top = park_top - kGapPart - kButtonH;
        draw_button(D2D1::RectF(kInset, up_top, sb_w - kInset, up_top + kButtonH), L"Restart to Update", "sb_update", kBtnOn, [this]() { restart(); });
    }
    draw_button(D2D1::RectF(kInset, park_top, sb_w - kInset, park_top + kButtonH), L"Park & Close…", "sb_park", kBtn, [this]() {
        when_unlocked([this]() {
            shutdown_show_sugg_ = false;
            park_count_gen_ = ~0ULL;
            open_modal(ModalKind::ShutdownRitual);
        });
    });
    draw_button(D2D1::RectF(kInset, exit_top, sb_w - kInset, exit_top + kButtonH), L"Emergency Exit…", "sb_exit", kBtn, [this]() {
        open_modal(ModalKind::EmergencyExit);
    });
}

// The sound's settings, kTuneH in all: in the block and habit dialogs only.
void AppWindow::draw_tune(float l, float y, float r, PadConfig& cfg) {
    constexpr float kGap = 20.0f;
    const float half = (r - l - kGapPart) * 0.5f;
    draw_mid(L"Warm pad tuning", l, y + kButtonH * 0.5f, r, fmt_label_.Get(), kTextPrimary);
    button_row(l + 130.0f, y, r, {}, {
        {L"New Melody", "t_rand", kBtn, [this, &cfg]() { cfg.seed = PadSynth::random_seed(); play_pad_preview(cfg); }},
        {L"Reset", "t_rst", kBtn, [this, &cfg]() {
            std::string keep = cfg.seed;
            cfg = PadConfig{};
            cfg.seed = std::move(keep);
            play_pad_preview(cfg);
        }}});
    y += kButtonH + kGap;
    draw_dual_pitch_slider(l, y, r, cfg);
    y += kSliderH + kGap;
    draw_single_slider(l, y, l + half, SliderId::Speed, L"Note spacing", std::format(L"{:.2f} s", cfg.step_sec), cfg.step_sec, 0.14f, 0.85f);
    draw_single_slider(r - half, y, r, SliderId::Notes, L"Notes", std::format(L"{}", cfg.note_count), static_cast<float>(cfg.note_count), 2.0f, 7.0f);
    y += kSliderH + kGap;
    draw_single_slider(l, y, l + half, SliderId::Attack, L"Attack", std::format(L"{:.2f} s", cfg.attack_sec), cfg.attack_sec, 0.03f, 0.55f);
    draw_single_slider(r - half, y, r, SliderId::Tail, L"Tail", std::format(L"{:.1f} s", cfg.release_sec), cfg.release_sec, 0.6f, 3.5f);
    y += kSliderH + kGap;
    draw_single_slider(l, y, r, SliderId::Warmth, L"Warmth filter", std::format(L"{} Hz", static_cast<int>(cfg.warmth_hz)), cfg.warmth_hz, 300.0f, 3200.0f);
}

// Separate facts at the right end of a line, each in a column of its own.
void AppWindow::draw_segments_right(const std::vector<std::wstring>& parts, float l, float y, float r, D2D1_COLOR_F col) {
    for (auto it = parts.rbegin(); it != parts.rend() && r > l; ++it) {
        if (it->empty()) continue;
        const float left = std::max(l, r - std::ceil(measure_text_w(*it, fmt_small_.Get())) - 1.0f);
        draw_cap(*it, left, y, r, fmt_small_.Get(), col);
        r = left - 18.0f;
    }
}

void AppWindow::draw_toast(float w, float h) {
    constexpr float kToastH = 52.0f, kPad = 20.0f;
    const float undo_w = toast_has_undo_ ? button_w(L"Undo") : 0.0f;
    const float tail = toast_has_undo_ ? kPad + undo_w + 10.0f : kPad;
    const float tw = std::min(w - 32.0f - (plan_open_ ? 0.0f : sidebar_width(w)), std::ceil(measure_text_w(toast_msg_, fmt_body_.Get())) + 2.0f + kPad + tail);
    float top = h - kPageTop - kToastH;
    if (modal_ != ModalKind::None && top < modal_rect_.bottom + 10.0f) {
        // Never cover the open dialog (its footer sits right where the toast would): below it if it fits, else above it
        if (modal_rect_.bottom + 10.0f + kToastH <= h - 8.0f) top = modal_rect_.bottom + 10.0f;
        else top = std::max(8.0f, modal_rect_.top - 10.0f - kToastH);
    }
    const float from = plan_open_ || modal_ != ModalKind::None ? 0.0f : sidebar_width(w) + 8.0f; // never over the sidebar
    const float l = std::floor(from + std::max(0.0f, w - from - tw) * 0.5f);
    const D2D1_RECT_F r = D2D1::RectF(l, top, l + tw, top + kToastH);
    fill_rrect(r, kCardRadius, kPopup);
    draw_mid(toast_msg_, r.left + kPad, top + kToastH * 0.5f, r.right - tail, fmt_body_.Get(), kTextPrimary);
    if (toast_has_undo_) {
        draw_button(D2D1::RectF(r.right - 10.0f - undo_w, r.top + 10.0f, r.right - 10.0f, r.bottom - 10.0f), L"Undo", "tst_undo", kBtn, [this]() { perform_undo(); });
    }
}
} // namespace lucent::win
