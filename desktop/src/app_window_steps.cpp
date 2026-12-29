// The steps of a task: written one a line in the block and shelf dialogs, shown on Today, and ticked off
// while its block runs. Ticks are only reminders: nothing waits for them.
#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

constexpr int kFirstStepField = static_cast<int>(TextFieldId::Step0);
constexpr float kStepRow = 34.0f;    // editor
constexpr float kCheckRow = 32.0f;   // checklist of the running block
constexpr float kCheckHead = 24.0f;
constexpr float kLineRow = 23.0f;    // steps that are only read
constexpr size_t kPreviewLines = 6;

bool blank(const std::wstring& s) { return text::trim_ascii(PlatformWin::to_utf8(s)).empty(); }

} // namespace

// ----------------------------------------------------------------------------
// Writing them
// ----------------------------------------------------------------------------

bool AppWindow::is_step_field(TextFieldId id) noexcept {
    const int i = static_cast<int>(id) - kFirstStepField;
    return i >= 0 && i < static_cast<int>(checklist::kMaxSteps);
}

std::wstring* AppWindow::step_field_buffer(TextFieldId id) {
    const size_t i = static_cast<size_t>(static_cast<int>(id) - kFirstStepField);
    return is_step_field(id) && i < in_steps_.size() ? &in_steps_[i] : nullptr;
}

void AppWindow::load_steps(const std::string& first, const std::string& more) {
    in_steps_.clear();
    for (const auto& s : checklist::steps_of(first, more)) in_steps_.push_back(to_wide(s));
    steps_tail();
}

// There is always an empty line at the end to go on with.
void AppWindow::steps_tail() {
    if (in_steps_.empty() || (!blank(in_steps_.back()) && in_steps_.size() < checklist::kMaxSteps)) in_steps_.emplace_back();
}

std::vector<std::string> AppWindow::typed_steps() const {
    std::vector<std::string> out;
    for (const auto& s : in_steps_) {
        if (std::string t = text::trim_ascii(PlatformWin::to_utf8(s)); !t.empty()) out.push_back(std::move(t));
    }
    return out;
}

void AppWindow::focus_step(size_t i) {
    focused_field_ = static_cast<TextFieldId>(kFirstStepField + static_cast<int>(std::min(i, in_steps_.size() - 1)));
    focused_btn_hash_ = 0;
    reveal_focus_ = true;
    caret_to_end();
}

// Lines pasted at step `at`: the first goes into it when it is empty, the rest after it.
void AppWindow::paste_steps(size_t at, const std::vector<std::string>& lines) {
    size_t to = blank(in_steps_[at]) ? at : at + 1;
    if (to == at) in_steps_.erase(in_steps_.begin() + static_cast<std::ptrdiff_t>(at));
    for (const auto& l : lines) {
        if (in_steps_.size() >= checklist::kMaxSteps) break;
        in_steps_.insert(in_steps_.begin() + static_cast<std::ptrdiff_t>(to++), to_wide(l).substr(0, checklist::kMaxStepChars));
    }
    steps_tail();
    focus_step(to);
}

// Keys that work on the list and not on the text of one step. False leaves the key to the field.
bool AppWindow::steps_key(WPARAM vk, bool ctrl, bool shift) {
    if (!is_step_field(focused_field_)) return false;
    const size_t i = static_cast<size_t>(static_cast<int>(focused_field_) - kFirstStepField);
    if (i >= in_steps_.size()) return false;
    const bool paste = (ctrl && vk == 'V') || (shift && vk == VK_INSERT);
    if (vk == VK_RETURN && !blank(in_steps_[i])) {
        const bool next_is_free = i + 1 < in_steps_.size() && blank(in_steps_[i + 1]);
        if (!next_is_free && in_steps_.size() < checklist::kMaxSteps) in_steps_.insert(in_steps_.begin() + static_cast<std::ptrdiff_t>(i + 1), std::wstring{});
        focus_step(i + 1);
    } else if (vk == VK_BACK && in_steps_[i].empty() && i > 0) {
        if (i + 1 < in_steps_.size()) in_steps_.erase(in_steps_.begin() + static_cast<std::ptrdiff_t>(i));
        steps_tail();
        focus_step(i - 1);
    } else if (vk == VK_UP && i > 0 && caret_on_edge_line(/*top=*/true)) {
        focus_step(i - 1);
    } else if (vk == VK_DOWN && i + 1 < in_steps_.size() && caret_on_edge_line(/*top=*/false)) {
        focus_step(i + 1);
    } else if (paste) {
        const auto lines = checklist::split_list(PlatformWin::to_utf8(PlatformWin::paste_from_clipboard(hwnd_)));
        if (lines.size() < 2) return false;
        paste_steps(i, lines);
    } else {
        return false;
    }
    request_redraw();
    return true;
}

// The numbered list, with its label and hint. Returns where the next control goes.
float AppWindow::draw_steps_editor(float l, float y, float r, bool required) {
    draw_text(L"Steps", D2D1::RectF(l, y, l + 80.0f, y + kLabelH), fmt_small_.Get(), kTextSecondary);
    draw_text(L"Enter adds a step", D2D1::RectF(l + 80.0f, y, r, y + kLabelH), fmt_small_right_.Get(), kTextMuted);
    y += kLabelStep;
    // What a line keeps free at its end: the badge of the first, the buttons of a written one
    const auto trailing = [&](size_t i) { return i == 0 ? 86.0f : blank(in_steps_[i]) ? 0.0f : 58.0f; };
    const auto field_id = [](size_t i) { return static_cast<TextFieldId>(kFirstStepField + static_cast<int>(i)); };
    std::vector<float> heights;
    float all = 8.0f;
    for (size_t i = 0; i < in_steps_.size(); ++i) {
        heights.push_back(wrapped_field_height(field_id(i), in_steps_[i], r - l - 40.0f - trailing(i), kStepRow - 2.0f, 14.0f) + 2.0f);
        all += heights.back();
    }
    const D2D1_RECT_F box = D2D1::RectF(l, y, r, y + all);
    draw_glass_well(box, false, kCornerRadius);
    float cy = y + 4.0f;
    for (size_t i = 0; i < in_steps_.size(); ++i) {
        const D2D1_RECT_F row = D2D1::RectF(l + 4.0f, cy, r - 4.0f, cy + kStepRow);
        const bool written = !blank(in_steps_[i]);
        draw_text(std::to_wstring(i + 1), D2D1::RectF(row.left, row.top, row.left + 24.0f, row.bottom), fmt_small_right_.Get(), kTextMuted);
        const float right = row.right - trailing(i);
        if (i > 0 && written) {
            const std::string n = std::to_string(i);
            const D2D1_RECT_F del = centered_in_row(row, row.right, 26.0f, 26.0f);
            draw_glyph_button(del, L"×", "stx_" + n, kAccentPink, [this, i]() {
                if (i >= in_steps_.size()) return;
                in_steps_.erase(in_steps_.begin() + static_cast<std::ptrdiff_t>(i));
                steps_tail();
                if (is_step_field(focused_field_)) focus_step(i);
            });
            const D2D1_RECT_F up = centered_in_row(row, del.left - 2.0f, 26.0f, 26.0f);
            draw_glyph_button(up, L"↑", "stu_" + n, kTextSecondary, [this, i]() {
                if (i >= in_steps_.size()) return;
                std::swap(in_steps_[i], in_steps_[i - 1]);
                if (is_step_field(focused_field_)) focus_step(i - 1);
            });
        } else if (i == 0) {
            const D2D1_RECT_F pill = centered_in_row(row, row.right - 4.0f, 76.0f, kPillH);
            draw_pill(pill, L"First 5 min", rgba(84, 174, 255, 0.18f), kAccentCyan);
        }
        field_bare_ = true; // the list has one frame
        draw_text_input(D2D1::RectF(row.left + 32.0f, cy + 1.0f, right, cy + heights[i] - 1.0f), field_id(i), in_steps_[i],
                        i == 0 ? L"Something that takes 5 minutes" : L"Add a step");
        field_bare_ = false;
        cy += heights[i];
    }
    y = box.bottom + kHintGap;
    draw_text(required ? L"Only the first is required. Reminders and “5 min” begin with it." : L"Optional. Reminders and “5 min” begin with the first one.",
              D2D1::RectF(l, y, r, y + kHintH), fmt_small_.Get(), kTextMuted);
    return y + kHintH + kFormGap;
}

// A small button without a frame, for controls that repeat on every line.
void AppWindow::draw_glyph_button(D2D1_RECT_F r, std::wstring_view glyph, const std::string& id, D2D1_COLOR_F col, std::function<void()> on_click) {
    const uint64_t hk = hash_cstr(id.c_str());
    if (const float hv = hover_amount(hk); hv > 0.01f) {
        brush_->SetColor(rgba(214, 238, 255, 0.10f * hv));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brush_.Get());
    }
    draw_text(glyph, r, fmt_small_center_.Get(), col);
    const D2D1_RECT_F hr = clip_hit_rect(r);
    if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, std::move(on_click), true});
}

// ----------------------------------------------------------------------------
// The checklist of the running block
// ----------------------------------------------------------------------------

bool AppWindow::shows_checklist() const noexcept {
    const ActiveSession& s = sched_.session();
    return s.active && s.source_kind != "habit" && !s.checklist.empty();
}

float AppWindow::check_row_height(const ChecklistItem& item, bool is_next, float w) {
    return std::max(kCheckRow, measure_text_wrapped(to_wide(item.text), w - 44.0f, (is_next ? fmt_wrap_body_bold_ : fmt_wrap_body_).Get()) + 14.0f);
}

float AppWindow::checklist_height(float w) {
    const auto& items = sched_.session().checklist;
    const int next = checklist::next_index(items, sched_.session().pickup);
    float h = kCheckHead;
    for (size_t i = 0; i < items.size(); ++i) h += check_row_height(items[i], static_cast<int>(i) == next, w);
    if (items.size() < checklist::kMaxSteps) h += wrapped_field_height(TextFieldId::HeroStep, in_hero_step_, w - 24.0f, kCheckRow - 2.0f, 12.0f) + 2.0f;
    return h;
}

void AppWindow::draw_checklist(float l, float y, float r) {
    const std::vector<ChecklistItem>& items = sched_.session().checklist;
    const int next = checklist::next_index(items, sched_.session().pickup);
    const auto done = std::count_if(items.begin(), items.end(), [](const ChecklistItem& i) { return i.done; });
    draw_text(L"Checklist", D2D1::RectF(l, y, l + 120.0f, y + 20.0f), fmt_small_.Get(), kTextSecondary);
    draw_text(std::to_wstring(done) + L" of " + std::to_wstring(items.size()), D2D1::RectF(r - 120.0f, y, r, y + 20.0f), fmt_small_right_.Get(), kTextMuted);
    y += kCheckHead;
    for (size_t i = 0; i < items.size(); ++i) {
        const bool is_next = static_cast<int>(i) == next, on = items[i].done;
        const float row_h = check_row_height(items[i], is_next, r - l);
        const D2D1_RECT_F row = D2D1::RectF(l, y, r, y + row_h - 2.0f);
        const std::wstring t = to_wide(items[i].text);
        const float tx = l + 36.0f, tw = r - l - 44.0f;
        IDWriteTextFormat* fmt = (is_next ? fmt_wrap_body_bold_ : fmt_wrap_body_).Get();
        const float ty = row.top + std::floor((row_h - 2.0f - measure_text_wrapped(t, tw, fmt)) * 0.5f);
        const std::string id = "chk_" + std::to_string(i);
        const uint64_t hk = hash_cstr(id.c_str());
        const float hv = hover_amount(hk);
        if (is_next || hv > 0.01f) {
            brush_->SetColor(is_next ? rgba(84, 174, 255, 0.13f + 0.05f * hv) : rgba(214, 238, 255, 0.06f * hv));
            dc_->FillRoundedRectangle(D2D1::RoundedRect(row, kCornerRadius, kCornerRadius), brush_.Get());
        }
        const float by = ty + 1.0f; // level with the first line
        const D2D1_RECT_F box = D2D1::RectF(l + 8.0f, by, l + 24.0f, by + 16.0f);
        if (on) {
            brush_->SetColor(kAccentCyan);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 4.0f, 4.0f), brush_.Get());
            brush_->SetColor(kBgBottom);
            dc_->DrawLine(D2D1::Point2F(box.left + 3.8f, by + 8.4f), D2D1::Point2F(box.left + 6.9f, by + 11.6f), brush_.Get(), 1.9f);
            dc_->DrawLine(D2D1::Point2F(box.left + 6.9f, by + 11.6f), D2D1::Point2F(box.left + 12.4f, by + 4.9f), brush_.Get(), 1.9f);
        } else {
            brush_->SetColor(is_next ? kAccentCyan : kTextMuted);
            dc_->DrawRoundedRectangle(inset_rrect(box, 4.0f, 1.4f), brush_.Get(), 1.4f);
        }
        Microsoft::WRL::ComPtr<IDWriteTextLayout> struck;
        if (on && SUCCEEDED(dwrite_->CreateTextLayout(t.data(), static_cast<UINT32>(t.size()), fmt, tw, 4000.0f, struck.GetAddressOf()))) {
            struck->SetStrikethrough(TRUE, DWRITE_TEXT_RANGE{0, static_cast<UINT32>(t.size())});
            brush_->SetColor(kTextMuted);
            dc_->DrawTextLayout(D2D1::Point2F(tx, ty), struck.Get(), brush_.Get());
        } else {
            draw_text_wrapped(t, tx, ty, tw, fmt, on ? kTextMuted : kTextPrimary);
        }
        const D2D1_RECT_F hr = clip_hit_rect(row);
        if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, [this, i]() { sched_.toggle_step(i); }, true});
        y += row_h;
    }
    if (items.size() < checklist::kMaxSteps) {
        draw_text(L"+", D2D1::RectF(l + 8.0f, y, l + 24.0f, y + kCheckRow), fmt_small_center_.Get(), kTextMuted);
        field_bare_ = true;
        const float fh = wrapped_field_height(TextFieldId::HeroStep, in_hero_step_, r - l - 24.0f, kCheckRow - 2.0f, 12.0f);
        draw_text_input(D2D1::RectF(l + 24.0f, y + 1.0f, r, y + 1.0f + fh), TextFieldId::HeroStep, in_hero_step_, L"Add a step for now");
        field_bare_ = false;
        if (focused_field_ == TextFieldId::HeroStep) scroll_into_view(y - 40.0f, y + fh + 14.0f);
    }
}

void AppWindow::add_hero_steps(const std::string& typed) {
    for (const auto& s : checklist::split_list(typed)) sched_.add_step(s);
    in_hero_step_.clear();
    caret_to_end();
    reveal_focus_ = true;
    request_redraw();
}

// ----------------------------------------------------------------------------
// The steps of a task that is not running
// ----------------------------------------------------------------------------

float AppWindow::step_line_height(const std::string& step, float w) {
    return std::max(kLineRow, measure_text_wrapped(to_wide(step), w - 26.0f, fmt_wrap_body_.Get()) + 5.0f);
}

float AppWindow::step_lines_height(const std::vector<std::string>& steps, float w) {
    float h = steps.size() > kPreviewLines ? kLineRow : 0.0f;
    for (size_t i = 0; i < std::min(steps.size(), kPreviewLines); ++i) h += step_line_height(steps[i], w);
    return h;
}

// Numbered lines, to read.
void AppWindow::draw_step_lines(float l, float y, float r, const std::vector<std::string>& steps) {
    const size_t shown = std::min(steps.size(), kPreviewLines);
    for (size_t i = 0; i < shown; ++i) {
        draw_text(std::to_wstring(i + 1), D2D1::RectF(l, y, l + 16.0f, y + kLineRow), fmt_small_right_.Get(), kTextMuted);
        draw_text_wrapped(to_wide(steps[i]), l + 26.0f, y + 2.0f, r - l - 26.0f, fmt_wrap_body_.Get(), kTextSecondary);
        y += step_line_height(steps[i], r - l);
    }
    if (steps.size() > shown) {
        draw_text(std::to_wstring(steps.size() - shown) + L" more", D2D1::RectF(l + 26.0f, y, r, y + kLineRow), fmt_small_.Get(), kTextMuted);
    }
}

// "4 steps ▾", which opens the list below its row; only the number where there is little room.
void AppWindow::draw_steps_button(D2D1_RECT_F r, const std::string& id, size_t n, bool narrow) {
    const bool open = steps_open_ == id;
    const std::wstring label = std::to_wstring(n) + (narrow ? L"" : n == 1 ? L" step" : L" steps") + (open ? L" ▴" : L" ▾");
    draw_button_dyn(r, label, "stp_" + id, open ? 5 : 0, [this, id]() { steps_open_ = steps_open_ == id ? std::string() : id; });
}

void AppWindow::edit_plan_item(const PlanItem& item) {
    if (item.is_task) {
        if (const auto t = db_.get_task(item.id)) open_edit_task(*t);
        return;
    }
    const auto s = std::find_if(shelves_.begin(), shelves_.end(), [&](const ShelfItem& i) { return i.id == item.id; });
    if (s != shelves_.end()) open_edit_shelf(ShelfItem(*s));
}

} // namespace lucent::win
