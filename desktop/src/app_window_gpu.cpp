#include "app_window_internal.hpp"

namespace lucent::win {

using namespace lucent::ui::theme;
using namespace lucent::win::detail;
using Microsoft::WRL::ComPtr;
// ============================================================================
// HARDWARE D3D11 + DIRECT2D 1.1 + DXGI 1.2 FLIP-DISCARD PIPELINE
// ============================================================================

bool AppWindow::create_d2d_resources() {
    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                 &opts, reinterpret_cast<void**>(d2d_factory_.GetAddressOf())))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) return false;

    auto make_fmt = [&](ComPtr<IDWriteTextFormat>& out, const wchar_t* fam,
                        DWRITE_FONT_WEIGHT w, float sz,
                        DWRITE_TEXT_ALIGNMENT ha = DWRITE_TEXT_ALIGNMENT_LEADING) -> bool {
        if (FAILED(dwrite_->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, sz, L"en-US", out.GetAddressOf()))) return false;
        out->SetTextAlignment(ha);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        dwrite_->CreateEllipsisTrimmingSign(out.Get(), ellipsis.GetAddressOf());
        out->SetTrimming(&trim, ellipsis.Get());
        return true;
    };

    // 28 page, 24 block or dialog title and big numbers, 18 card title, 15 headings of the sidebar and calendar,
    // 14 rows, fields and messages, 13 labels and buttons, 12 details and buttons in rows
    constexpr auto kRegular = DWRITE_FONT_WEIGHT_NORMAL, kSemi = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    constexpr auto kCenter = DWRITE_TEXT_ALIGNMENT_CENTER, kRight = DWRITE_TEXT_ALIGNMENT_TRAILING;
    if (!make_fmt(fmt_timer_, kPrimaryFont, kSemi, 54.0f) || !make_fmt(fmt_page_, kPrimaryFont, kSemi, 28.0f) ||
        !make_fmt(fmt_h1_, kPrimaryFont, kSemi, 24.0f) || !make_fmt(fmt_h2_, kPrimaryFont, kSemi, 18.0f) ||
        !make_fmt(fmt_h2_center_, kPrimaryFont, kSemi, 18.0f, kCenter) ||
        !make_fmt(fmt_nav_, kPrimaryFont, kRegular, 15.0f) || !make_fmt(fmt_nav_bold_, kPrimaryFont, kSemi, 15.0f) ||
        !make_fmt(fmt_body_, kPrimaryFont, kRegular, 14.0f) || !make_fmt(fmt_body_bold_, kPrimaryFont, kSemi, 14.0f) ||
        !make_fmt(fmt_body_right_, kPrimaryFont, kRegular, 14.0f, kRight) || !make_fmt(fmt_body_mid_, kPrimaryFont, kRegular, 15.0f, kCenter) ||
        !make_fmt(fmt_body_bold_mid_, kPrimaryFont, kSemi, 15.0f, kCenter) ||
        !make_fmt(fmt_small_, kPrimaryFont, kRegular, 13.0f) || !make_fmt(fmt_label_, kPrimaryFont, kSemi, 13.0f) ||
        !make_fmt(fmt_small_center_, kPrimaryFont, kSemi, 13.0f, kCenter) || !make_fmt(fmt_small_mid_, kPrimaryFont, kRegular, 13.0f, kCenter) ||
        !make_fmt(fmt_small_right_, kPrimaryFont, kRegular, 13.0f, kRight) ||
        !make_fmt(fmt_fine_, kPrimaryFont, kRegular, 12.0f) || !make_fmt(fmt_fine_right_, kPrimaryFont, kRegular, 12.0f, kRight) ||
        !make_fmt(fmt_fine_mid_, kPrimaryFont, kRegular, 12.0f, kCenter) || !make_fmt(fmt_fine_bold_, kPrimaryFont, kSemi, 12.0f) ||
        !make_fmt(fmt_fine_bold_mid_, kPrimaryFont, kSemi, 12.0f, kCenter)) return false;
    // Wrapping text: top-aligned, measured with a text layout
    auto make_wrap = [&](ComPtr<IDWriteTextFormat>& out, DWRITE_FONT_WEIGHT w, float sz) -> bool {
        if (FAILED(dwrite_->CreateTextFormat(kPrimaryFont, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, sz, L"en-US", out.GetAddressOf()))) return false;
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
        return true;
    };
    return make_wrap(fmt_wrap_small_, kRegular, 13.0f) && make_wrap(fmt_wrap_body_, kRegular, 14.0f) &&
           make_wrap(fmt_wrap_h2_, kSemi, 18.0f) && make_wrap(fmt_wrap_h1_, kSemi, 24.0f);
}
bool AppWindow::ensure_gpu_resources() {
    if (dc_ && swapchain_ && target_bmp_) return true;
    if (!hwnd_ || in_tray_) return false;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const UINT w_px = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT h_px = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

    if (!d3d_dev_) {
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED;
        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
        };
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
            d3d_dev_.GetAddressOf(), nullptr, d3d_ctx_.GetAddressOf());
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                d3d_dev_.GetAddressOf(), nullptr, d3d_ctx_.GetAddressOf());
            if (FAILED(hr)) return false;
        }

        ComPtr<IDXGIDevice> dxgi_dev;
        if (FAILED(d3d_dev_.As(&dxgi_dev))) return false;
        if (FAILED(d2d_factory_->CreateDevice(dxgi_dev.Get(), d2d_dev_.GetAddressOf()))) return false;
        if (FAILED(d2d_dev_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.GetAddressOf()))) return false;
        dc_->SetDpi(dpi_, dpi_);
        dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);

        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory2;
        if (FAILED(dxgi_dev->GetAdapter(adapter.GetAddressOf()))) return false;
        if (FAILED(adapter->GetParent(IID_PPV_ARGS(factory2.GetAddressOf())))) return false;

        // Check tearing support for zero-latency uncapped flip-model presentation
        allow_tearing_ = false;
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(factory2.As(&factory5))) {
            BOOL tearing = FALSE;
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) {
                allow_tearing_ = (tearing != FALSE);
            }
        }

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = w_px;
        desc.Height = h_px;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 3;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        if (FAILED(factory2->CreateSwapChainForHwnd(d3d_dev_.Get(), hwnd_, &desc, nullptr, nullptr, swapchain_.GetAddressOf()))) {
            return false;
        }
        factory2->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

        if (FAILED(dc_->CreateSolidColorBrush(kTextPrimary, brush_.GetAddressOf()))) return false;
    }

    if (!target_bmp_) {
        ComPtr<IDXGISurface> backbuf;
        if (FAILED(swapchain_->GetBuffer(0, IID_PPV_ARGS(backbuf.GetAddressOf())))) return false;
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            dpi_, dpi_);
        if (FAILED(dc_->CreateBitmapFromDxgiSurface(backbuf.Get(), &props, target_bmp_.GetAddressOf()))) return false;
        dc_->SetTarget(target_bmp_.Get());
        swap_w_ = w_px;
        swap_h_ = h_px;
    }

    return true;
}

bool AppWindow::resize_swapchain(UINT w_px, UINT h_px) {
    if (!swapchain_ || !dc_ || w_px == 0 || h_px == 0) return false;
    if (w_px == swap_w_ && h_px == swap_h_ && target_bmp_) return true;

    dc_->SetTarget(nullptr);
    target_bmp_.Reset();
    backdrop_bmp_.Reset();
    modal_page_bmp_.Reset();
    modal_page_key_.valid = false;
    cal_month_bmp_.Reset();
    cal_month_key_.valid = false;
    if (d3d_ctx_) d3d_ctx_->Flush();

    const UINT flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (FAILED(swapchain_->ResizeBuffers(0, w_px, h_px, DXGI_FORMAT_UNKNOWN, flags))) {
        discard_gpu_resources();
        return false;
    }
    swap_w_ = w_px;
    swap_h_ = h_px;
    return ensure_gpu_resources();
}

void AppWindow::discard_gpu_resources() {
    text_cache_.clear();
    if (dc_) dc_->SetTarget(nullptr);
    backdrop_bmp_.Reset();
    modal_page_bmp_.Reset();
    modal_page_key_.valid = false;
    cal_month_bmp_.Reset();
    cal_month_key_.valid = false;
    move_heat_bmp_.Reset();
    click_heat_bmp_.Reset();
    move_heat_dirty_ = true;
    click_heat_dirty_ = true;
    target_bmp_.Reset();
    brush_.Reset();
    swapchain_.Reset();
    dc_.Reset();
    d2d_dev_.Reset();
    d3d_ctx_.Reset();
    d3d_dev_.Reset();
    swap_w_ = 0;
    swap_h_ = 0;
    backdrop_w_ = 0.0f;
    backdrop_h_ = 0.0f;
}

// The map's lines, kept for all windows up to a size: while a window is being resized they are not worked out again.
void AppWindow::ensure_map_lines(float w_dip, float h_dip) {
    // Flat ground behind the title, wherever the page has it
    terrain::Calm calm;
    if (plan_open_) {
        calm = {std::floor((w_dip - std::min(w_dip - 48.0f, 900.0f)) * 0.5f) + 190.0f, h_dip > 900.0f ? 84.0f : 52.0f, 250.0f, 80.0f};
    } else {
        const float left = sidebar_width(w_dip) + page_gap(w_dip), avail = w_dip - left - page_gap(w_dip);
        calm = {left + std::floor(std::max(0.0f, avail - 1680.0f) * 0.5f) + 82.0f, 40.0f, 170.0f, 75.0f};
    }
    if (map_lines_ && w_dip <= map_w_ && h_dip <= map_h_ && calm.cx == map_calm_.cx && calm.cy == map_calm_.cy && calm.rx == map_calm_.rx) return;
    map_lines_.Reset();
    map_strong_.Reset();
    map_w_ = std::ceil(w_dip / 256.0f) * 256.0f;
    map_h_ = std::ceil(h_dip / 256.0f) * 256.0f;
    map_calm_ = calm;
    ComPtr<ID2D1GeometrySink> thin, strong;
    if (FAILED(d2d_factory_->CreatePathGeometry(map_lines_.GetAddressOf())) || FAILED(map_lines_->Open(thin.GetAddressOf()))) return;
    if (FAILED(d2d_factory_->CreatePathGeometry(map_strong_.GetAddressOf())) || FAILED(map_strong_->Open(strong.GetAddressOf()))) return;
    static_assert(sizeof(terrain::Point) == sizeof(D2D1_POINT_2F));
    for (const terrain::Line& line : terrain::contours(map_w_, map_h_, calm)) {
        ID2D1GeometrySink* sink = terrain::is_strong(line.level) ? strong.Get() : thin.Get();
        const auto* pts = reinterpret_cast<const D2D1_POINT_2F*>(line.points.data());
        sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(pts + 1, static_cast<UINT32>(line.points.size() - 1));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    }
    thin->Close();
    strong->Close();
}

void AppWindow::rebuild_backdrop_bitmap(float w_dip, float h_dip) {
    if (!dc_ || w_dip < 1.0f || h_dip < 1.0f) return;
    if (backdrop_bmp_ && std::abs(backdrop_w_ - w_dip) < 0.5f &&
        std::abs(backdrop_h_ - h_dip) < 0.5f && backdrop_off_duty_ == settings_.off_duty && backdrop_plan_ == plan_open_) {
        return;
    }

    backdrop_bmp_.Reset();
    modal_page_bmp_.Reset();
    modal_page_key_.valid = false;
    cal_month_bmp_.Reset();
    cal_month_key_.valid = false;
    const UINT32 pw = std::max<UINT32>(1, swap_w_);
    const UINT32 ph = std::max<UINT32>(1, swap_h_);
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        dpi_, dpi_);
    if (FAILED(dc_->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0, &props, backdrop_bmp_.GetAddressOf()))) return;

    dc_->SetTarget(backdrop_bmp_.Get());
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());

    dc_->Clear(kBg);
    const float sb_w = plan_open_ ? 0.0f : sidebar_width(w_dip);
    ensure_map_lines(w_dip, h_dip);
    const auto draw_lines = [&](ID2D1PathGeometry* lines, D2D1_COLOR_F col, float width) {
        if (!lines) return;
        brush_->SetColor(col);
        dc_->DrawGeometry(lines, brush_.Get(), width);
    };
    draw_lines(map_lines_.Get(), settings_.off_duty ? kMapLineOff : kMapLine, 1.0f);
    draw_lines(map_strong_.Get(), settings_.off_duty ? kMapLineOffStrong : kMapLineStrong, 1.1f);
    if (sb_w > 0.0f) { // the sidebar: a card over the window's whole height
        brush_->SetColor(kCard);
        dc_->FillRectangle(D2D1::RectF(0.0f, 0.0f, sb_w, h_dip), brush_.Get());
    }
    dc_->EndDraw();
    dc_->SetTarget(target_bmp_.Get());
    backdrop_w_ = w_dip;
    backdrop_h_ = h_dip;
    backdrop_off_duty_ = settings_.off_duty;
    backdrop_plan_ = plan_open_;
}

void AppWindow::rebuild_heatmap_bitmap(bool clicks) {
    if (!dc_) return;
    bool& dirty_flag = clicks ? click_heat_dirty_ : move_heat_dirty_;
    ComPtr<ID2D1Bitmap1>& bmp = clicks ? click_heat_bmp_ : move_heat_bmp_;
    if (bmp && !dirty_flag) return;

    constexpr int GW = SqliteStore::PersistedTelemetry::kHeatW; // 64
    constexpr int GH = SqliteStore::PersistedTelemetry::kHeatH; // 36
    constexpr int TW = 256;
    constexpr int TH = 144;

    const auto& src = clicks ? telemetry_.click_grid : telemetry_.move_grid;

    // 1. Separable 2-pass Gaussian blur over 64x36 grid for smooth organic thermal contours
    const float sigma = clicks ? 1.85f : 2.35f;
    const int rad = clicks ? 5 : 6;
    float kern[13]{};
    float ksum = 0.0f;
    for (int i = -rad; i <= rad; ++i) {
        const float w = std::exp(-0.5f * static_cast<float>(i * i) / (sigma * sigma));
        kern[i + rad] = w;
        ksum += w;
    }
    for (int i = 0; i <= rad * 2; ++i) kern[i] /= ksum;

    std::array<float, GW * GH> tmp{};
    std::array<float, GW * GH> blur{};

    for (int y = 0; y < GH; ++y) {
        for (int x = 0; x < GW; ++x) {
            float acc = 0.0f;
            for (int k = -rad; k <= rad; ++k) {
                const int sx = std::clamp(x + k, 0, GW - 1);
                acc += src[static_cast<size_t>(y * GW + sx)] * kern[k + rad];
            }
            tmp[static_cast<size_t>(y * GW + x)] = acc;
        }
    }
    float max_v = 0.0f;
    for (int y = 0; y < GH; ++y) {
        for (int x = 0; x < GW; ++x) {
            float acc = 0.0f;
            for (int k = -rad; k <= rad; ++k) {
                const int sy = std::clamp(y + k, 0, GH - 1);
                acc += tmp[static_cast<size_t>(sy * GW + x)] * kern[k + rad];
            }
            blur[static_cast<size_t>(y * GW + x)] = acc;
            if (acc > max_v) max_v = acc;
        }
    }

    // 2. Thermal colormap matching the reference (cool blue -> cyan -> mint green -> yellow -> orange -> red)
    struct Stop { float t; float r, g, b; };
    static constexpr Stop kStops[6] = {
        {0.00f,  74.0f, 102.0f, 232.0f},
        {0.24f,  66.0f, 230.0f, 255.0f},
        {0.48f,  92.0f, 245.0f, 138.0f},
        {0.72f, 255.0f, 224.0f,  52.0f},
        {0.88f, 255.0f, 104.0f,  26.0f},
        {1.00f, 255.0f,  22.0f,  16.0f}
    };

    auto eval_color = [&](float t) -> uint32_t {
        t = std::clamp(t, 0.0f, 1.0f);
        int idx = 0;
        while (idx < 4 && t > kStops[idx + 1].t) ++idx;
        const Stop& a = kStops[idx];
        const Stop& b = kStops[idx + 1];
        const float f = std::clamp((t - a.t) / std::max(0.0001f, b.t - a.t), 0.0f, 1.0f);
        const uint32_t rr = static_cast<uint32_t>(std::clamp(a.r + (b.r - a.r) * f, 0.0f, 255.0f));
        const uint32_t gg = static_cast<uint32_t>(std::clamp(a.g + (b.g - a.g) * f, 0.0f, 255.0f));
        const uint32_t bb = static_cast<uint32_t>(std::clamp(a.b + (b.b - a.b) * f, 0.0f, 255.0f));
        return (0xFFu << 24) | (rr << 16) | (gg << 8) | bb; // BGRA little-endian
    };

    // 3. Bilinear upsample 64x36 -> 256x144 with log1p dynamic range compression
    std::vector<uint32_t> pixels(static_cast<size_t>(TW * TH));
    const float gain = (max_v > 0.0001f) ? (12.0f / max_v) : 0.0f;
    const float denom = (max_v > 0.0001f) ? std::log1p(12.0f) : 1.0f;

    for (int py = 0; py < TH; ++py) {
        const float gy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(TH)) * static_cast<float>(GH) - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(gy)), 0, GH - 1);
        const int y1 = std::clamp(y0 + 1, 0, GH - 1);
        const float fy = std::clamp(gy - static_cast<float>(y0), 0.0f, 1.0f);
        for (int px = 0; px < TW; ++px) {
            const float gx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(TW)) * static_cast<float>(GW) - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(gx)), 0, GW - 1);
            const int x1 = std::clamp(x0 + 1, 0, GW - 1);
            const float fx = std::clamp(gx - static_cast<float>(x0), 0.0f, 1.0f);

            const float v00 = blur[static_cast<size_t>(y0 * GW + x0)];
            const float v10 = blur[static_cast<size_t>(y0 * GW + x1)];
            const float v01 = blur[static_cast<size_t>(y1 * GW + x0)];
            const float v11 = blur[static_cast<size_t>(y1 * GW + x1)];
            const float v = (v00 * (1.0f - fx) + v10 * fx) * (1.0f - fy) +
                            (v01 * (1.0f - fx) + v11 * fx) * fy;

            const float norm = (max_v > 0.0001f) ? std::pow(std::log1p(v * gain) / denom, 0.92f) : 0.0f;
            pixels[static_cast<size_t>(py * TW + px)] = eval_color(norm);
        }
    }

    if (!bmp) {
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            96.0f, 96.0f);
        dc_->CreateBitmap(D2D1::SizeU(TW, TH), pixels.data(), TW * 4, &props, bmp.GetAddressOf());
    } else {
        D2D1_RECT_U dst{0, 0, TW, TH};
        bmp->CopyFromMemory(&dst, pixels.data(), TW * 4);
    }
    dirty_flag = false;
}

} // namespace lucent::win
