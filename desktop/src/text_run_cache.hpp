#pragma once

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lucent::win {

// ============================================================================
// HIGH-SPEED DIRECTWRITE GLYPH-RUN CACHE
// Captures the exact shaped DWRITE_GLYPH_RUNs produced by IDWriteTextLayout
// (including font fallback and ellipsis trimming inline objects) and replays
// them directly via ID2D1DeviceContext::DrawGlyphRun with zero per-frame
// shaping, line-breaking, or COM allocations.
// ============================================================================

class TextRunCache {
public:
    struct CachedRun {
        Microsoft::WRL::ComPtr<IDWriteFontFace> font_face;
        float em_size = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        BOOL is_sideways = FALSE;
        UINT32 bidi_level = 0;
        DWRITE_MEASURING_MODE measuring_mode = DWRITE_MEASURING_MODE_NATURAL;
        std::vector<UINT16> indices;
        std::vector<FLOAT> advances;
        std::vector<DWRITE_GLYPH_OFFSET> offsets;
    };

    struct Entry {
        uint64_t hash = 0;
        uint64_t stamp = 0;
        IDWriteTextFormat* fmt = nullptr;
        uint32_t w_bits = 0;
        uint32_t h_bits = 0;
        std::wstring text;
        std::vector<CachedRun> runs;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> fallback_layout;
        float width_inc_ws = 0.0f;
        float height = 0.0f;
        bool valid = false;
        bool use_fallback = false;
    };

    void clear() {
        for (auto& s : slots_) {
            s.valid = false;
            s.fmt = nullptr;
            s.text.clear();
            s.runs.clear();
            s.fallback_layout.Reset();
            s.use_fallback = false;
        }
        clock_ = 0;
    }

    const Entry* lookup_or_create(IDWriteFactory* dwrite,
                                  IDWriteTextFormat* fmt,
                                  std::wstring_view text,
                                  float max_w,
                                  float max_h,
                                  float dpi) {
        if (!dwrite || !fmt || text.empty()) return nullptr;
        const float cw = std::max(0.0f, max_w);
        const float ch = std::max(0.0f, max_h);
        const uint32_t wb = std::bit_cast<uint32_t>(cw);
        const uint32_t hb = std::bit_cast<uint32_t>(ch);
        const uint64_t h = compute_hash(fmt, wb, hb, text);

        const size_t set_base = static_cast<size_t>(h & kSetMask) * kWays;
        size_t victim = set_base;
        uint64_t oldest = UINT64_MAX;

        for (size_t w = 0; w < kWays; ++w) {
            Entry& e = slots_[set_base + w];
            if (e.valid && e.hash == h && e.fmt == fmt && e.w_bits == wb && e.h_bits == hb &&
                e.text.size() == text.size() && e.text == text) {
                e.stamp = ++clock_;
                return &e;
            }
            if (!e.valid) {
                victim = set_base + w;
                oldest = 0;
            } else if (e.stamp < oldest) {
                oldest = e.stamp;
                victim = set_base + w;
            }
        }

        Entry& dst = slots_[victim];
        dst.valid = false;
        dst.runs.clear();
        dst.fallback_layout.Reset();
        dst.use_fallback = false;

        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                            fmt, cw, ch, layout.GetAddressOf()))) {
            return nullptr;
        }

        DWRITE_TEXT_METRICS metrics{};
        layout->GetMetrics(&metrics);

        Recorder rec(dst.runs, dpi / 96.0f);
        const HRESULT hr = layout->Draw(nullptr, &rec, 0.0f, 0.0f);
        if (FAILED(hr) || rec.needs_fallback) {
            dst.runs.clear();
            dst.fallback_layout = std::move(layout);
            dst.use_fallback = true;
        }

        dst.hash = h;
        dst.stamp = ++clock_;
        dst.fmt = fmt;
        dst.w_bits = wb;
        dst.h_bits = hb;
        dst.text.assign(text.data(), text.size());
        dst.width_inc_ws = metrics.widthIncludingTrailingWhitespace;
        dst.height = metrics.height;
        dst.valid = true;
        return &dst;
    }

    static void draw_entry(ID2D1DeviceContext* dc,
                           const Entry& e,
                           float ox,
                           float oy,
                           ID2D1Brush* brush,
                           float dpi) {
        if (e.use_fallback) {
            if (e.fallback_layout) {
                dc->DrawTextLayout(D2D1::Point2F(ox, oy), e.fallback_layout.Get(), brush);
            }
            return;
        }
        const float scale = dpi / 96.0f;
        const float inv_scale = 96.0f / dpi;
        for (const CachedRun& r : e.runs) {
            if (!r.font_face || r.indices.empty()) continue;
            DWRITE_GLYPH_RUN gr{};
            gr.fontFace = r.font_face.Get();
            gr.fontEmSize = r.em_size;
            gr.glyphCount = static_cast<UINT32>(r.indices.size());
            gr.glyphIndices = r.indices.data();
            gr.glyphAdvances = r.advances.empty() ? nullptr : r.advances.data();
            gr.glyphOffsets = r.offsets.empty() ? nullptr : r.offsets.data();
            gr.isSideways = r.is_sideways;
            gr.bidiLevel = r.bidi_level;
            // Match Direct2D's default DrawText/DrawTextLayout baseline pixel snapping
            const float bx = ox + r.x;
            const float by = std::floor((oy + r.y) * scale + 0.5f) * inv_scale;
            dc->DrawGlyphRun(D2D1::Point2F(bx, by), &gr, brush, r.measuring_mode);
        }
    }

private:
    static constexpr size_t kSets = 512;
    static constexpr size_t kSetMask = kSets - 1;
    static constexpr size_t kWays = 4;

    static uint64_t compute_hash(IDWriteTextFormat* fmt, uint32_t wb, uint32_t hb, std::wstring_view text) noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&h](uint64_t v) noexcept {
            h ^= v;
            h *= 1099511628211ULL;
        };
        mix(reinterpret_cast<uintptr_t>(fmt));
        mix((static_cast<uint64_t>(wb) << 32) | hb);
        const size_t n = text.size();
        const wchar_t* p = text.data();
        size_t i = 0;
        for (; i + 4 <= n; i += 4) {
            const uint64_t chunk = static_cast<uint64_t>(p[i]) |
                                   (static_cast<uint64_t>(p[i + 1]) << 16) |
                                   (static_cast<uint64_t>(p[i + 2]) << 32) |
                                   (static_cast<uint64_t>(p[i + 3]) << 48);
            mix(chunk);
        }
        for (; i < n; ++i) {
            mix(static_cast<uint64_t>(p[i]));
        }
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        return h;
    }

    struct Recorder final : public IDWriteTextRenderer {
        std::vector<CachedRun>& out;
        float ppd;
        bool needs_fallback = false;

        Recorder(std::vector<CachedRun>& runs, float pixels_per_dip) : out(runs), ppd(pixels_per_dip) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) || riid == __uuidof(IDWriteTextRenderer)) {
                *ppv = static_cast<IDWriteTextRenderer*>(this);
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
        ULONG STDMETHODCALLTYPE Release() override { return 1; }

        HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* isDisabled) override {
            *isDisabled = TRUE;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override {
            *transform = DWRITE_MATRIX{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixelsPerDip) override {
            *pixelsPerDip = ppd;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE DrawGlyphRun(
            void*,
            FLOAT baselineOriginX,
            FLOAT baselineOriginY,
            DWRITE_MEASURING_MODE measuringMode,
            DWRITE_GLYPH_RUN const* glyphRun,
            DWRITE_GLYPH_RUN_DESCRIPTION const*,
            IUnknown* clientDrawingEffect) override {
            if (clientDrawingEffect != nullptr) {
                needs_fallback = true;
                return S_OK;
            }
            if (!glyphRun || !glyphRun->fontFace || glyphRun->glyphCount == 0) return S_OK;
            CachedRun r{};
            r.font_face = glyphRun->fontFace;
            r.em_size = glyphRun->fontEmSize;
            r.x = baselineOriginX;
            r.y = baselineOriginY;
            r.is_sideways = glyphRun->isSideways;
            r.bidi_level = glyphRun->bidiLevel;
            r.measuring_mode = measuringMode;
            const size_t cnt = glyphRun->glyphCount;
            if (glyphRun->glyphIndices) {
                r.indices.assign(glyphRun->glyphIndices, glyphRun->glyphIndices + cnt);
            }
            if (glyphRun->glyphAdvances) {
                r.advances.assign(glyphRun->glyphAdvances, glyphRun->glyphAdvances + cnt);
            }
            if (glyphRun->glyphOffsets) {
                r.offsets.assign(glyphRun->glyphOffsets, glyphRun->glyphOffsets + cnt);
            }
            out.push_back(std::move(r));
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, DWRITE_UNDERLINE const*, IUnknown*) override {
            needs_fallback = true;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, DWRITE_STRIKETHROUGH const*, IUnknown*) override {
            needs_fallback = true;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE DrawInlineObject(
            void* clientDrawingContext,
            FLOAT originX,
            FLOAT originY,
            IDWriteInlineObject* inlineObject,
            BOOL isSideways,
            BOOL isRightToLeft,
            IUnknown* clientDrawingEffect) override {
            if (!inlineObject) return S_OK;
            return inlineObject->Draw(clientDrawingContext, this, originX, originY,
                                      isSideways, isRightToLeft, clientDrawingEffect);
        }
    };

    std::array<Entry, kSets * kWays> slots_{};
    uint64_t clock_ = 0;
};

} // namespace lucent::win
