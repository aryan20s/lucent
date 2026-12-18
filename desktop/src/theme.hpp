#pragma once

#include <d2d1.h>

namespace lucent::ui::theme {

constexpr D2D1_COLOR_F rgba(float r, float g, float b, float a) noexcept {
    return D2D1_COLOR_F{r / 255.0f, g / 255.0f, b / 255.0f, a};
}

// Frosted dark sapphire crystal palette (inspired by compal2, tailored for Lucent's workspace)
constexpr D2D1_COLOR_F kBgTop           = rgba(11,  22,  42, 1.00f);
constexpr D2D1_COLOR_F kBgMid           = rgba(9,   17,  33, 1.00f);
constexpr D2D1_COLOR_F kBgBottom        = rgba(6,   12,  24, 1.00f);

constexpr D2D1_COLOR_F kSidebarBg       = rgba(7,   14,  28, 0.82f);
constexpr D2D1_COLOR_F kSidebarBorder   = rgba(176, 218, 255, 0.12f);

constexpr D2D1_COLOR_F kCardTop         = rgba(34,  58,  96, 0.34f);
constexpr D2D1_COLOR_F kCardBottom      = rgba(18,  34,  62, 0.28f);
constexpr D2D1_COLOR_F kCardBorder      = rgba(186, 224, 255, 0.16f);
constexpr D2D1_COLOR_F kCardMidRim      = rgba(202, 232, 255, 0.23f);
constexpr D2D1_COLOR_F kCardHighlight   = rgba(220, 242, 255, 0.34f);

constexpr D2D1_COLOR_F kWellBg          = rgba(5,   12,  24, 0.62f);
constexpr D2D1_COLOR_F kWellBorder      = rgba(138, 192, 246, 0.24f);
constexpr D2D1_COLOR_F kWellFocus       = rgba(102, 192, 255, 0.68f);

constexpr D2D1_COLOR_F kJewelTop        = rgba(84,  174, 255, 0.72f);
constexpr D2D1_COLOR_F kJewelBottom     = rgba(34,  110, 224, 0.78f);
constexpr D2D1_COLOR_F kJewelRim        = rgba(186, 232, 255, 0.60f);

constexpr D2D1_COLOR_F kEmeraldTop      = rgba(48,  208, 172, 0.64f);
constexpr D2D1_COLOR_F kEmeraldBottom   = rgba(20,  152, 128, 0.72f);
constexpr D2D1_COLOR_F kEmeraldRim      = rgba(164, 255, 232, 0.62f);

constexpr D2D1_COLOR_F kCrimsonTop      = rgba(232, 84,  114, 0.58f);
constexpr D2D1_COLOR_F kCrimsonBottom   = rgba(168, 36,  68,  0.68f);
constexpr D2D1_COLOR_F kCrimsonRim      = rgba(255, 168, 188, 0.55f);

constexpr D2D1_COLOR_F kGlassBtnTop     = rgba(255, 255, 255, 0.12f);
constexpr D2D1_COLOR_F kGlassBtnBottom  = rgba(130, 184, 242, 0.05f);
constexpr D2D1_COLOR_F kGlassBtnHover   = rgba(214, 238, 255, 0.16f);
constexpr D2D1_COLOR_F kGlassBtnBorder  = rgba(200, 232, 255, 0.24f);

constexpr D2D1_COLOR_F kNavActiveTop    = rgba(84,  174, 255, 0.34f);
constexpr D2D1_COLOR_F kNavActiveBot    = rgba(36,  114, 224, 0.30f);
constexpr D2D1_COLOR_F kNavActiveRim    = rgba(164, 220, 255, 0.40f);

constexpr D2D1_COLOR_F kTextPrimary     = rgba(246, 251, 255, 0.97f);
constexpr D2D1_COLOR_F kTextSecondary   = rgba(188, 214, 242, 0.84f);
constexpr D2D1_COLOR_F kTextMuted       = rgba(154, 184, 218, 0.66f);

// KDE HIG semantic surfaces (alternating list rows, inline messages, subtle segmented selection)
constexpr D2D1_COLOR_F kRowAltBg        = rgba(16,  32,  58, 0.36f);
constexpr D2D1_COLOR_F kSegActiveBg     = rgba(66, 154, 244, 0.30f);
constexpr D2D1_COLOR_F kSegActiveRim    = rgba(140, 210, 255, 0.62f);
constexpr D2D1_COLOR_F kFocusRing       = rgba(130, 212, 255, 0.92f);
constexpr D2D1_COLOR_F kWarnBg          = rgba(255, 188,  72, 0.14f);
constexpr D2D1_COLOR_F kWarnRim         = rgba(255, 206, 112, 0.45f);
constexpr D2D1_COLOR_F kNegBg           = rgba(232,  76, 108, 0.16f);
constexpr D2D1_COLOR_F kNegRim          = rgba(255, 132, 156, 0.52f);
constexpr D2D1_COLOR_F kPosBg           = rgba( 44, 196, 158, 0.16f);
constexpr D2D1_COLOR_F kPosRim          = rgba(116, 240, 206, 0.48f);

constexpr D2D1_COLOR_F kAccentSapphire  = rgba(76,  158, 255, 0.96f);
constexpr D2D1_COLOR_F kAccentCyan      = rgba(92,  212, 255, 0.96f);
constexpr D2D1_COLOR_F kAccentMint      = rgba(110, 240, 207, 0.96f);
constexpr D2D1_COLOR_F kAccentAmber     = rgba(255, 210, 122, 0.96f);
constexpr D2D1_COLOR_F kAccentPink      = rgba(255, 146, 168, 0.96f);
constexpr D2D1_COLOR_F kAccentViolet    = rgba(176, 142, 255, 0.96f);

// Life buckets: one colour each in every chart, legend and pill. Hobby is violet so it never reads as Work's blue.
constexpr D2D1_COLOR_F kBucketWork      = kAccentSapphire;
constexpr D2D1_COLOR_F kBucketHobby     = kAccentViolet;
constexpr D2D1_COLOR_F kBucketFun       = kAccentMint;
constexpr D2D1_COLOR_F kBucketDrift     = kAccentPink;

// KDE HIG consistent spacing units (smallSpacing / mediumSpacing / largeSpacing / cornerRadius)
constexpr float kSmallSpacing           = 4.0f;
constexpr float kMediumSpacing          = 8.0f;
constexpr float kLargeSpacing           = 12.0f;
constexpr float kSectionSpacing         = 16.0f;
constexpr float kCardPadding            = 18.0f;
constexpr float kCornerRadius           = 8.0f;

// Shared layout metrics, so every page, card, row and dialog lines up on the same rhythm
constexpr float kPageHeaderH            = 34.0f;  // page title row; content follows after kSectionSpacing
constexpr float kButtonH                = 32.0f;  // standalone and header buttons
constexpr float kRowButtonH             = 30.0f;  // buttons inside list rows
constexpr float kPillH                  = 20.0f;
constexpr float kCardTitleTop           = 14.0f;  // card title band: top + 14 .. top + 38
constexpr float kCardTitleH             = 24.0f;
constexpr float kCardHeaderH            = 48.0f;  // first content row of a titled card
constexpr float kRowH                   = 44.0f;  // single-line list row
constexpr float kRowTallH               = 52.0f;  // two-line list row
constexpr float kRowGap                 = 8.0f;
constexpr float kRowPadX                = 12.0f;  // leading text and trailing controls inside a row
constexpr float kRowBtnGap              = 6.0f;

constexpr const wchar_t* kPrimaryFont   = L"Segoe UI";
constexpr const wchar_t* kFallbackFont  = L"Segoe UI";
// Segoe UI uses fixed-width (tabular) digits 0-9 natively, so timers and numbers stay aligned without another font.
constexpr const wchar_t* kMonoFont      = L"Segoe UI";
constexpr const wchar_t* kMonoFallback  = L"Segoe UI";

// Concentric inner stroke geometry so stroked rounded rects stay strictly inside `r`
// (prevents edge clipping against clip rects/window bounds and aligns 1px borders to pixel centers).
inline D2D1_ROUNDED_RECT inset_rrect(D2D1_RECT_F r, float rad, float stroke_w) noexcept {
    const float inset = stroke_w * 0.5f;
    const float rx = (rad > inset) ? (rad - inset) : 0.0f;
    return D2D1_ROUNDED_RECT{
        D2D1_RECT_F{r.left + inset, r.top + inset, r.right - inset, r.bottom - inset},
        rx, rx
    };
}

} // namespace lucent::ui::theme
