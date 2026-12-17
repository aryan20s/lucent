#include "qa_capture_win.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

namespace lucent::win {

bool write_bmp24(const std::wstring& path, const uint8_t* bgra, int width, int height, int stride_bytes,
                 RECT crop) {
    if (!bgra || width <= 0 || height <= 0) return false;
    const int l = std::clamp<int>(crop.left, 0, width);
    const int t = std::clamp<int>(crop.top, 0, height);
    const int r = std::clamp<int>(crop.right, l, width);
    const int b = std::clamp<int>(crop.bottom, t, height);
    const int w = r - l;
    const int h = b - t;
    if (w <= 0 || h <= 0) return false;

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = -h; // top-down
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;

    const int out_stride = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + static_cast<DWORD>(out_stride * h);

    std::vector<uint8_t> row(static_cast<size_t>(out_stride), 0);
    std::ofstream ofs(std::filesystem::path(path), std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
    ofs.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    for (int y = t; y < b; ++y) {
        const uint8_t* src = bgra + static_cast<size_t>(y) * static_cast<size_t>(stride_bytes) + static_cast<size_t>(l) * 4;
        for (int x = 0; x < w; ++x) {
            row[static_cast<size_t>(x) * 3 + 0] = src[x * 4 + 0];
            row[static_cast<size_t>(x) * 3 + 1] = src[x * 4 + 1];
            row[static_cast<size_t>(x) * 3 + 2] = src[x * 4 + 2];
        }
        ofs.write(reinterpret_cast<const char*>(row.data()), out_stride);
    }
    return static_cast<bool>(ofs);
}

} // namespace lucent::win
