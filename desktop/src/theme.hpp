#pragma once

#include <d2d1.h>

namespace lucent::ui::theme {

constexpr D2D1_COLOR_F rgba(float r, float g, float b, float a) noexcept {
    return D2D1_COLOR_F{r / 255.0f, g / 255.0f, b / 255.0f, a};
}

// Midnight blue with the contour lines of a map (lucent/terrain.hpp), baked with the sidebar in rebuild_backdrop_bitmap.
constexpr D2D1_COLOR_F kBg              = rgba(8,   13,  24, 1.00f);
constexpr D2D1_COLOR_F kMapLine         = rgba(29,  46,  77, 1.00f);
constexpr D2D1_COLOR_F kMapLineStrong   = rgba(64,  104, 159, 1.00f); // every fifth
constexpr D2D1_COLOR_F kMapLineOff      = rgba(26,  58,  68, 1.00f);  // the same two after Park & Close: a little teal
constexpr D2D1_COLOR_F kMapLineOffStrong = rgba(54, 128, 136, 1.00f);

// Surfaces: one flat colour each, no outlines and no gradients.
constexpr D2D1_COLOR_F kCard            = rgba(19,  29,  48, 0.87f);  // cards and the sidebar: the map shows through a little
constexpr D2D1_COLOR_F kPanel           = rgba(19,  29,  48, 1.00f);  // dialogs, pop-ups and reminder cards: opaque
constexpr D2D1_COLOR_F kPopup           = rgba(28,  42,  68, 1.00f);  // opens over a dialog, or a message over anything: a little lighter
constexpr D2D1_COLOR_F kScrim           = rgba(3,   6,   12, 0.74f);
constexpr D2D1_COLOR_F kFieldFill       = rgba(10,  16,  28, 1.00f);  // darker than its card: only where one types or picks
constexpr D2D1_COLOR_F kTrack           = rgba(10,  16,  28, 1.00f);  // under progress bars and sliders
constexpr D2D1_COLOR_F kRowOn           = rgba(34,  61,  102, 1.00f); // the active row, and the open page in the sidebar
constexpr D2D1_COLOR_F kLine            = rgba(38,  52,  76, 1.00f);
constexpr D2D1_COLOR_F kSegTrack        = rgba(33,  47,  73, 1.00f);
constexpr D2D1_COLOR_F kSegOn           = rgba(46,  80,  130, 1.00f);
constexpr D2D1_COLOR_F kFocusRing       = rgba(169, 210, 251, 0.95f);
constexpr D2D1_COLOR_F kSelection       = rgba(143, 192, 242, 0.36f); // selected text

constexpr D2D1_COLOR_F kButton          = rgba(36,  51,  78, 1.00f);
constexpr D2D1_COLOR_F kButtonOff       = rgba(26,  38,  60, 1.00f);
constexpr D2D1_COLOR_F kPrimary         = rgba(143, 192, 242, 1.00f);
constexpr D2D1_COLOR_F kOnPrimary       = rgba(8,   25,  46, 1.00f);  // text and ticks on it, and on the accent
constexpr D2D1_COLOR_F kDeleteSoft      = rgba(61,  37,  58, 1.00f);
constexpr D2D1_COLOR_F kDeleteText      = rgba(255, 163, 181, 1.00f);
constexpr D2D1_COLOR_F kDelete          = rgba(166, 47,  80,  1.00f);
constexpr D2D1_COLOR_F kSwitchOff       = rgba(71,  86,  111, 1.00f);
constexpr D2D1_COLOR_F kCheckOff        = rgba(71,  86,  111, 1.00f); // an empty check box
constexpr D2D1_COLOR_F kKnob            = rgba(244, 249, 255, 1.00f);

// Messages: the accent at 13% over a card
constexpr D2D1_COLOR_F kInfoBg          = rgba(35,  50,  73, 1.00f);
constexpr D2D1_COLOR_F kWarnBg          = rgba(50,  53,  58, 1.00f);
constexpr D2D1_COLOR_F kNegBg           = rgba(50,  44,  64, 1.00f);
constexpr D2D1_COLOR_F kPosBg           = rgba(31,  56,  69, 1.00f);

constexpr D2D1_COLOR_F kTextPrimary     = rgba(232, 238, 248, 1.00f);
constexpr D2D1_COLOR_F kTextSecondary   = rgba(163, 180, 206, 1.00f);
constexpr D2D1_COLOR_F kTextMuted       = rgba(132, 147, 173, 1.00f); // placeholders, done and disabled only

constexpr D2D1_COLOR_F kAccent          = rgba(143, 192, 242, 1.00f); // active or now
constexpr D2D1_COLOR_F kDue             = rgba(169, 210, 251, 1.00f); // when something is due
constexpr D2D1_COLOR_F kAccentSapphire  = rgba(76,  142, 230, 1.00f);
constexpr D2D1_COLOR_F kAccentMint      = rgba(110, 240, 207, 1.00f);
constexpr D2D1_COLOR_F kAccentAmber     = rgba(255, 210, 122, 1.00f); // missed, or needs a look
constexpr D2D1_COLOR_F kAccentPink      = rgba(255, 146, 168, 1.00f); // over a limit, or deletes something
constexpr D2D1_COLOR_F kAccentViolet    = rgba(176, 142, 255, 1.00f);

// Life buckets: one colour each in every chart, legend and dot. Hobby is violet so it never reads as Work's blue.
constexpr D2D1_COLOR_F kBucketWork      = kAccentSapphire;
constexpr D2D1_COLOR_F kBucketHobby     = kAccentViolet;
constexpr D2D1_COLOR_F kBucketFun       = kAccentMint;
constexpr D2D1_COLOR_F kBucketDrift     = kAccentPink;
constexpr D2D1_COLOR_F kAway            = rgba(93,  114, 144, 1.00f);

// Gaps grow outward, and are measured to the letters or the box one sees (see AppWindow::draw_cap).
constexpr float kGapTight               = 8.0f;   // between buttons
constexpr float kGapItem                = 12.0f;  // inside one item: label to control, title to its second line
constexpr float kGapPart                = 24.0f;  // under a title, and between rows or parts
constexpr float kGapCard                = 28.0f;  // card edges, between cards, and between the fields of a dialog
constexpr float kGapGroup               = 40.0f;  // between the groups of a dialog

constexpr float kCardRadius             = 4.0f;
constexpr float kCtlRadius              = 4.0f;   // buttons, fields, check boxes, rows

constexpr float kButtonH                = 32.0f;  // every button, field and choice
constexpr float kPillH                  = 24.0f;
// Every list has rows of one of two kinds. Their text is 14, their details and buttons 12.
constexpr float kRowH                   = 52.0f;  // one line
constexpr float kRowBtnH                = 30.0f;
constexpr float kRowTwoH                = 46.0f;  // a name over its details
constexpr float kRowTwoBtnH             = 28.0f;
constexpr float kRowTwoGap              = 9.0f;   // between those two lines
constexpr float kRowOverhang            = 10.0f;  // the active row reaches out this far, so its text stays in line
constexpr float kPageHeaderH            = 32.0f;
constexpr float kPageTop                = 24.0f;

// Heights of capitals, which is what a gap runs to
constexpr float kCap54                  = 38.0f;
constexpr float kCap28                  = 20.0f;
constexpr float kCap24                  = 17.0f;
constexpr float kCap18                  = 13.0f;
constexpr float kCap15                  = 11.0f;
constexpr float kCap14                  = 10.0f;
constexpr float kCap13                  = 9.0f;
constexpr float kCap12                  = 8.0f;
constexpr float kAscent                 = 1.079f; // Segoe UI: baseline below the line box's top, and the line box, per unit of size
constexpr float kLineBox                = 1.330f;
constexpr float kTwoLines               = kCap14 + kRowTwoGap + kCap12; // a row's name over its details

// Sidebar and page columns
constexpr float sidebar_width(float window_w) noexcept { return window_w < 860.0f ? 160.0f : 184.0f; }
// From the sidebar's edge to the page, as wide as the gap at the window's other edge
constexpr float page_gap(float window_w) noexcept { return window_w < 860.0f ? 16.0f : 24.0f; }
constexpr float kNavTop                 = 80.0f;
constexpr float kNavStep                = 40.0f;
constexpr float kNavH                   = 36.0f;

// Its digits 0-9 are all one width, so timers and numbers stay aligned.
constexpr const wchar_t* kPrimaryFont   = L"Segoe UI";

// A stroked outline that stays strictly inside `r`, for focus and hover only.
inline D2D1_ROUNDED_RECT inset_rrect(D2D1_RECT_F r, float rad, float stroke_w) noexcept {
    const float inset = stroke_w * 0.5f;
    const float rx = (rad > inset) ? (rad - inset) : 0.0f;
    return D2D1_ROUNDED_RECT{
        D2D1_RECT_F{r.left + inset, r.top + inset, r.right - inset, r.bottom - inset},
        rx, rx
    };
}

} // namespace lucent::ui::theme