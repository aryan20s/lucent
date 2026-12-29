#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// The map behind the app: contour lines of a made-up terrain. It is always the same one, so a larger window shows more
// of it instead of stretching it.
namespace lucent::terrain {

struct Point { float x = 0.0f, y = 0.0f; };

// Flat ground, so that no line runs behind a page's title: its centre and how far it reaches.
struct Calm { float cx = 0.0f, cy = 0.0f, rx = 1.0f, ry = 1.0f; };

// A closed outline of the ground above one level.
struct Line {
    int level = 0;
    std::vector<Point> points;
};

inline constexpr int kLevels = 29;
inline constexpr float kStep = 8.0f;    // the grid's spacing
inline constexpr float kMargin = 80.0f; // the terrain goes on this far past the window's edges

constexpr float level_height(int i) noexcept { return -0.36f + 0.055f * static_cast<float>(i); }
constexpr bool is_strong(int level) noexcept { return level % 5 == 0; } // every fifth line stands out, as on a printed map

namespace detail {

struct Hill { float x, y, rx, ry, height; };

// One sheet of the map. Sheets repeat to the right and downwards, every other one mirrored.
inline constexpr Hill kHills[] = {
    {1010.0f, 20.0f, 210.0f, 120.0f, 1.0f},  {1440.0f, 60.0f, 170.0f, 210.0f, 0.85f}, {70.0f, 470.0f, 170.0f, 200.0f, 0.9f},
    {840.0f, 420.0f, 250.0f, 150.0f, 0.8f},  {560.0f, -10.0f, 130.0f, 90.0f, 0.5f},   {1530.0f, 700.0f, 220.0f, 170.0f, 0.8f},
    {330.0f, 800.0f, 260.0f, 110.0f, 0.7f},  {620.0f, 230.0f, 200.0f, 160.0f, -0.35f}, {1180.0f, 420.0f, 150.0f, 90.0f, -0.3f},
    {150.0f, 120.0f, 130.0f, 130.0f, -0.3f},
};
inline constexpr float kSheetW = 1800.0f, kSheetH = 1080.0f;

} // namespace detail

struct Grid {
    int nx = 0, ny = 0;
    std::vector<float> z;
    float at(int i, int j) const noexcept { return z[static_cast<size_t>(j) * static_cast<size_t>(nx) + static_cast<size_t>(i)]; }
};

inline Grid heights(float w, float h, const Calm& calm) {
    Grid g;
    g.nx = static_cast<int>(std::ceil((std::max(w, 1.0f) + kMargin * 2.0f) / kStep)) + 1;
    g.ny = static_cast<int>(std::ceil((std::max(h, 1.0f) + kMargin * 2.0f) / kStep)) + 1;
    const size_t n = static_cast<size_t>(g.nx) * static_cast<size_t>(g.ny);
    g.z.assign(n, 0.0f);
    std::vector<Point> bent(n); // each place, moved about a little so that the hills are not plain ovals
    const auto index = [&](int i, int j) { return static_cast<size_t>(j) * static_cast<size_t>(g.nx) + static_cast<size_t>(i); };
    for (int j = 0; j < g.ny; ++j) {
        const float y = static_cast<float>(j) * kStep - kMargin, dx = 26.0f * std::sin(y / 71.0f) + 12.0f * std::sin(y / 29.0f + 1.0f);
        for (int i = 0; i < g.nx; ++i) {
            const float x = static_cast<float>(i) * kStep - kMargin;
            bent[index(i, j)] = {x + dx, y + 22.0f * std::sin(x / 93.0f + 2.0f) + 9.0f * std::sin(x / 37.0f)};
            g.z[index(i, j)] = 0.05f * std::sin(x / 120.0f + y / 90.0f);
        }
    }
    for (int sy = 0; static_cast<float>(sy) * detail::kSheetH < h + 400.0f; ++sy) {
        for (int sx = 0; static_cast<float>(sx) * detail::kSheetW < w + 700.0f; ++sx) {
            for (const auto& hill : detail::kHills) {
                const float cx = static_cast<float>(sx) * detail::kSheetW + ((sx + sy) % 2 ? detail::kSheetW - hill.x : hill.x);
                const float cy = static_cast<float>(sy) * detail::kSheetH + hill.y;
                const float reach_x = hill.rx * 3.0f + 40.0f, reach_y = hill.ry * 3.0f + 40.0f; // nothing left of it beyond
                const auto cell = [](float v, int most) { return std::clamp(static_cast<int>((v + kMargin) / kStep), 0, most); };
                for (int j = cell(cy - reach_y, g.ny - 1), last = cell(cy + reach_y, g.ny - 1); j <= last; ++j) {
                    for (int i = cell(cx - reach_x, g.nx - 1), end = cell(cx + reach_x, g.nx - 1); i <= end; ++i) {
                        const Point p = bent[index(i, j)];
                        const float a = (p.x - cx) / hill.rx, b = (p.y - cy) / hill.ry;
                        g.z[index(i, j)] += hill.height * std::exp(-a * a - b * b);
                    }
                }
            }
        }
    }
    for (int j = 0; j < g.ny; ++j) {
        for (int i = 0; i < g.nx; ++i) {
            float& z = g.z[index(i, j)];
            if (i == 0 || j == 0 || i == g.nx - 1 || j == g.ny - 1) { z = -9.0f; continue; } // out of sight, so every line closes
            const float a = (static_cast<float>(i) * kStep - kMargin - calm.cx) / calm.rx, b = (static_cast<float>(j) * kStep - kMargin - calm.cy) / calm.ry;
            const float q = std::min(1.0f, 1.6f * std::exp(-a * a - b * b));
            z = z * (1.0f - q) - 0.003f * q; // between two levels
        }
    }
    return g;
}

// Every contour line over a window of `w` by `h`.
inline std::vector<Line> contours(float w, float h, const Calm& calm) {
    const Grid g = heights(w, h, calm);
    const int32_t cells = g.nx * g.ny;
    // Edges between neighbours: to the right of a place first, then below it. next[e] is where the line through e goes on.
    std::vector<int32_t> next(static_cast<size_t>(cells) * 2, -1), used;
    std::vector<Point> at(static_cast<size_t>(cells) * 2);
    std::vector<Line> out;
    for (int level = 0; level < kLevels; ++level) {
        const float top = level_height(level);
        used.clear();
        const auto cross = [&](int i, int j, int i2, int j2) {
            const float a = g.at(i, j), b = g.at(i2, j2), f = (top - a) / (b - a);
            const int32_t e = j * g.nx + i + (j2 > j ? cells : 0);
            at[static_cast<size_t>(e)] = {(static_cast<float>(i) + static_cast<float>(i2 - i) * f) * kStep - kMargin,
                                          (static_cast<float>(j) + static_cast<float>(j2 - j) * f) * kStep - kMargin};
            return e;
        };
        for (int j = 0; j + 1 < g.ny; ++j) {
            for (int i = 0; i + 1 < g.nx; ++i) {
                const bool up[4] = {g.at(i, j) > top, g.at(i + 1, j) > top, g.at(i + 1, j + 1) > top, g.at(i, j + 1) > top};
                if (up[0] == up[1] && up[1] == up[2] && up[2] == up[3]) continue;
                int32_t edge[4] = {-1, -1, -1, -1}; // the cell's sides, clockwise from its top
                if (up[0] != up[1]) edge[0] = cross(i, j, i + 1, j);
                if (up[1] != up[2]) edge[1] = cross(i + 1, j, i + 1, j + 1);
                if (up[2] != up[3]) edge[2] = cross(i, j + 1, i + 1, j + 1);
                if (up[3] != up[0]) edge[3] = cross(i, j, i, j + 1);
                for (int s = 0; s < 4; ++s) {
                    if (edge[s] < 0 || !up[s]) continue; // in where the ground falls off, out where it last rose
                    for (int back = 1; back < 4; ++back) {
                        const int o = (s + 4 - back) % 4;
                        if (edge[o] < 0 || up[o]) continue;
                        next[static_cast<size_t>(edge[s])] = edge[o];
                        used.push_back(edge[s]);
                        break;
                    }
                }
            }
        }
        for (const int32_t from : used) {
            if (next[static_cast<size_t>(from)] < 0) continue; // already part of a line
            Line line{level, {}};
            for (int32_t e = from; e >= 0;) {
                line.points.push_back(at[static_cast<size_t>(e)]);
                const int32_t to = next[static_cast<size_t>(e)];
                next[static_cast<size_t>(e)] = -1;
                e = to >= 0 && next[static_cast<size_t>(to)] >= 0 ? to : -1;
            }
            if (line.points.size() > 2) out.push_back(std::move(line));
        }
    }
    return out;
}

} // namespace lucent::terrain
