#pragma once

#include "lucent/guard_engine.hpp"
#include "theme.hpp"

#include <d2d1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace lucent::win {

// Draws a daily-limit progress bar, split into one proportional capsule segment per check-in
// interval (or a single bar when check-ins are off, always blocked, or too dense to read).
inline void draw_quota_meter(ID2D1RenderTarget* rt,
                             ID2D1SolidColorBrush* br,
                             D2D1_RECT_F bar,
                             int64_t used_sec,
                             int64_t limit_sec,
                             int step_sec,
                             D2D1_COLOR_F fill_col,
                             D2D1_COLOR_F track_col = lucent::ui::theme::rgba(255, 255, 255, 0.12f)) {
    if (!rt || !br) return;
    const float total_w = bar.right - bar.left;
    const float h = bar.bottom - bar.top;
    if (total_w <= 0.5f || h <= 0.5f) return;

    std::vector<MeterSegment> segs = compute_meter_segments(used_sec, limit_sec, step_sec);
    float gap = 4.0f;
    if (segs.size() > 1) {
        const float n = static_cast<float>(segs.size());
        if (total_w - gap * (n - 1.0f) < n * 6.0f) gap = 2.0f;
        const float span_try = total_w - gap * (n - 1.0f);
        float min_w = span_try;
        for (const auto& s : segs) min_w = std::min(min_w, span_try * s.width_frac);
        if (span_try < n * 4.0f || min_w < 2.5f) {
            segs = compute_meter_segments(used_sec, limit_sec, 0);
        }
    }

    const size_t count = segs.size();
    const float span = total_w - gap * static_cast<float>(count - 1);
    float x = bar.left;
    for (size_t i = 0; i < count; ++i) {
        const MeterSegment& s = segs[i];
        const float raw_x1 = (i + 1 == count) ? bar.right : (x + span * s.width_frac);
        const float sx0 = (i == 0) ? bar.left : std::round(x);
        const float sx1 = (i + 1 == count) ? bar.right : std::max(sx0 + 1.0f, std::round(raw_x1));
        const float w = sx1 - sx0;
        const float rad = std::min(h * 0.5f, w * 0.5f);
        const D2D1_RECT_F seg_r = D2D1::RectF(sx0, bar.top, sx1, bar.bottom);

        br->SetColor(track_col);
        rt->FillRoundedRectangle(D2D1::RoundedRect(seg_r, rad, rad), br);

        if (s.fill_frac > 0.0f) {
            br->SetColor(fill_col);
            if (s.fill_frac >= 0.999f) {
                rt->FillRoundedRectangle(D2D1::RoundedRect(seg_r, rad, rad), br);
            } else {
                const float fw = w * s.fill_frac;
                if (fw >= 2.0f * rad) {
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(sx0, bar.top, sx0 + fw, bar.bottom), rad, rad), br);
                } else if (fw > 0.25f) {
                    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
                    rt->GetFactory(&factory);
                    Microsoft::WRL::ComPtr<ID2D1RoundedRectangleGeometry> clip_geo;
                    if (factory && SUCCEEDED(factory->CreateRoundedRectangleGeometry(
                                       D2D1::RoundedRect(seg_r, rad, rad), &clip_geo))) {
                        rt->PushLayer(D2D1::LayerParameters(seg_r, clip_geo.Get()), nullptr);
                        rt->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(sx0, bar.top, sx0 + std::max(fw, 1.5f), bar.bottom), rad, rad),
                            br);
                        rt->PopLayer();
                    } else {
                        const float cw = std::min(w, std::max(2.0f * rad, fw));
                        rt->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(sx0, bar.top, sx0 + cw, bar.bottom), rad, rad), br);
                    }
                }
            }
        }
        x = raw_x1 + gap;
    }
}

} // namespace lucent::win
