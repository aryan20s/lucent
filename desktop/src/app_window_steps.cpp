// The steps of a task: written one a line in the block and shelf dialogs, shown on Today, and ticked off
// while its block runs. Ticks are only reminders: nothing waits for them.
#include "app_window_internal.hpp"
#include "lucent/text_util.hpp"

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;

namespace {

constexpr int kFirstStepField = static_cast<int>(TextFieldId::Step0);
constexpr float kStepRow = 36.0f;    // editor
constexpr float kCheckRow = 34.0f;   // checklist of the running block
constexpr float kLineRow = 24.0f;    // steps that are only read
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

// The numbered list, with its title and hint. Returns its bottom.
float AppWindow::draw_steps_editor(float l, float y, float r, bool required, bool heading) {
    y = heading ? form_heading(l, y, r, L"Steps", L"Enter adds a step") : form_label(l, y, r, L"Steps", L"Enter adds a step");
    // What a line keeps free at its end: the note of the first, the buttons of a written one
    const auto trailing = [&](size_t i) { return i == 0 ? 84.0f : blank(in_steps_[i]) ? 0.0f : 64.0f; };
    const auto field_id = [](size_t i) { return static_cast<TextFieldId>(kFirstStepField + static_cast<int>(i)); };
    constexpr float kNumW = 24.0f;
    std::vector<float> heights;
    float all = 0.0f;
    for (size_t i = 0; i < in_steps_.size(); ++i) {
        heights.push_back(wrapped_field_height(field_id(i), in_steps_[i], r - l - kNumW - trailing(i), kStepRow - 4.0f, 12.0f) + 4.0f);
        all += heights.back();
    }
    const D2D1_RECT_F box = D2D1::RectF(l, y, r, y + all);
    draw_field_box(box);
    for (size_t i = 0; i < in_steps_.size(); ++i) {
        const float mid = y + kStepRow * 0.5f;
        if (i > 0) draw_line(l, r, y);
        draw_mid(std::to_wstring(i + 1), l, mid, l + kNumW - 5.0f, fmt_fine_right_.Get(), kTextSecondary);
        if (i > 0 && !blank(in_steps_[i])) {
            const std::string n = std::to_string(i);
            draw_remove(r - 12.0f, mid, "stx_" + n, [this, i]() {
                if (i >= in_steps_.size()) return;
                in_steps_.erase(in_steps_.begin() + static_cast<std::ptrdiff_t>(i));
                steps_tail();
                if (is_step_field(focused_field_)) focus_step(i);
            });
            draw_button_dyn(D2D1::RectF(r - 60.0f, mid - 14.0f, r - 34.0f, mid + 14.0f), L"↑", "stu_" + n, kBtnQuiet, [this, i]() {
                if (i >= in_steps_.size()) return;
                std::swap(in_steps_[i], in_steps_[i - 1]);
                if (is_step_field(focused_field_)) focus_step(i - 1);
            });
        } else if (i == 0) {
            draw_mid(L"First 5 min", r - 90.0f, mid, r - 12.0f, fmt_fine_right_.Get(), kAccent);
        }
        field_bare_ = true; // the list is one box
        draw_text_input(D2D1::RectF(l + kNumW, y + 2.0f, r - trailing(i), y + heights[i] - 2.0f), field_id(i), in_steps_[i], i == 0 ? L"Something that takes 5 minutes" : L"Add a step");
        field_bare_ = false;
        y += heights[i];
    }
    return form_note(l, y, r, required ? L"Only the first is required. Reminders and “5 min” begin with it." : L"Optional. Reminders and “5 min” begin with the first one.");
}

// ----------------------------------------------------------------------------
// The checklist of the running block
// ----------------------------------------------------------------------------

bool AppWindow::shows_checklist() const noexcept {
    const ActiveSession& s = sched_.session();
    return s.active && s.source_kind != "habit" && !s.checklist.empty();
}

float AppWindow::check_row_height(const ChecklistItem& item, float w) {
    return std::max(kCheckRow, wrapped_cap_h(to_wide(item.text), w - 30.0f, fmt_wrap_body_.Get()) + kCheckRow - kCap14);
}

float AppWindow::hero_field_h(float w) { return wrapped_field_height(TextFieldId::HeroStep, in_hero_step_, w, kButtonH, 12.0f); }

float AppWindow::checklist_card_h(float w) {
    const auto& items = sched_.session().checklist;
    const float pad = card_pad(w), in = w - pad * 2.0f;
    float h = pad * 2.0f + kCap18 + kGapPart - (kCheckRow - 18.0f);
    for (const auto& i : items) h += check_row_height(i, in);
    return items.size() < checklist::kMaxSteps ? h + kGapCard + hero_field_h(in) : h;
}

void AppWindow::draw_check_box(float l, float y, bool on, D2D1_COLOR_F off) {
    fill_rrect(D2D1::RectF(l, y, l + 18.0f, y + 18.0f), kCtlRadius, on ? kAccent : off);
    if (!on) return;
    brush_->SetColor(kOnPrimary);
    dc_->DrawLine(D2D1::Point2F(l + 5.0f, y + 9.3f), D2D1::Point2F(l + 7.8f, y + 12.0f), brush_.Get(), 2.0f);
    dc_->DrawLine(D2D1::Point2F(l + 7.6f, y + 12.0f), D2D1::Point2F(l + 13.0f, y + 6.4f), brush_.Get(), 2.0f);
}

void AppWindow::draw_checklist_card(D2D1_RECT_F c) {
    const std::vector<ChecklistItem>& items = sched_.session().checklist;
    const float pad = card_pad(c.right - c.left), l = c.left + pad, r = c.right - pad;
    const int next = checklist::next_index(items, sched_.session().pickup);
    const auto done = std::count_if(items.begin(), items.end(), [](const ChecklistItem& i) { return i.done; });
    draw_card(c);
    float y = draw_cap(L"Checklist", l, c.top + pad, r, fmt_h2_.Get(), kTextPrimary);
    draw_cap(std::to_wstring(done) + L" of " + std::to_wstring(items.size()), l, y - kCap13, r, fmt_small_right_.Get(), kTextSecondary);
    y += kGapPart - (kCheckRow - 18.0f) * 0.5f;
    for (size_t i = 0; i < items.size(); ++i) {
        const bool on = items[i].done, is_next = static_cast<int>(i) == next;
        const float row_h = check_row_height(items[i], r - l);
        const D2D1_RECT_F row = D2D1::RectF(l - kRowOverhang, y, r + kRowOverhang, y + row_h);
        const std::wstring t = to_wide(items[i].text);
        const std::string id = "chk_" + std::to_string(i);
        const uint64_t hk = hash_cstr(id.c_str());
        const float hv = hover_amount(hk);
        if (is_next) fill_rrect(row, kCtlRadius, kRowOn);
        if (hv > 0.01f) fill_rrect(row, kCtlRadius, rgba(255, 255, 255, 0.04f * hv));
        const float text_y = y + (kCheckRow - kCap14) * 0.5f, by = y + (kCheckRow - 18.0f) * 0.5f; // the box is level with the first line
        draw_check_box(l, by, on, kCheckOff);
        if (is_next && !on) { // its row is nearly the box's colour
            brush_->SetColor(kTextSecondary);
            dc_->DrawRoundedRectangle(inset_rrect(D2D1::RectF(l, by, l + 18.0f, by + 18.0f), kCtlRadius, 1.5f), brush_.Get(), 1.5f);
        }
        Microsoft::WRL::ComPtr<IDWriteTextLayout> struck;
        const float tx = l + 30.0f;
        if (on && SUCCEEDED(dwrite_->CreateTextLayout(t.data(), static_cast<UINT32>(t.size()), fmt_wrap_body_.Get(), r - tx, 4000.0f, struck.GetAddressOf()))) {
            struck->SetStrikethrough(TRUE, DWRITE_TEXT_RANGE{0, static_cast<UINT32>(t.size())});
            brush_->SetColor(kTextMuted);
            dc_->DrawTextLayout(D2D1::Point2F(tx, text_y + kCap14 - 14.0f * kAscent), struck.Get(), brush_.Get());
        } else {
            draw_wrapped_cap(t, tx, text_y, r, fmt_wrap_body_.Get(), on ? kTextMuted : kTextPrimary);
        }
        const D2D1_RECT_F hr = clip_hit_rect(row);
        if (hr.right > hr.left) buttons_.push_back(HitButton{hr, hk, [this, i]() { sched_.toggle_step(i); }, true});
        y += row_h;
    }
    if (items.size() < checklist::kMaxSteps) {
        const D2D1_RECT_F f = D2D1::RectF(l, c.bottom - pad - hero_field_h(r - l), r, c.bottom - pad);
        draw_text_input(f, TextFieldId::HeroStep, in_hero_step_, L"Add a step for now");
        if (focused_field_ == TextFieldId::HeroStep) scroll_into_view(f.top - 40.0f, f.bottom + pad);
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
    return std::max(kLineRow, wrapped_cap_h(to_wide(step), w - 20.0f, fmt_wrap_body_.Get()) + kLineRow - kCap14);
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
        const float base = y + (kLineRow + kCap14) * 0.5f;
        draw_cap(std::to_wstring(i + 1), l, base - kCap12, l + 18.0f, fmt_fine_.Get(), kTextSecondary);
        draw_wrapped_cap(to_wide(steps[i]), l + 20.0f, base - kCap14, r, fmt_wrap_body_.Get(), kTextPrimary);
        y += step_line_height(steps[i], r - l);
    }
    if (steps.size() > shown) draw_mid(std::to_wstring(steps.size() - shown) + L" more", l + 20.0f, y + kLineRow * 0.5f, r, fmt_fine_.Get(), kTextSecondary);
}

// "4 steps ▾", which opens the list below its row; only the number where there is little room.
void AppWindow::draw_steps_button(D2D1_RECT_F r, const std::string& id, size_t n, bool narrow) {
    const std::wstring label = std::to_wstring(n) + (narrow ? L"" : n == 1 ? L" step" : L" steps") + (steps_open_ == id ? L" ▴" : L" ▾");
    draw_button_dyn(r, label, "stp_" + id, kBtnQuiet, [this, id]() { steps_open_ = steps_open_ == id ? std::string() : id; });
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
