#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace lucent::win {

// Writes the crop of a top-down 32-bit BGRA (or BGRX) image as a 24-bit BMP. Alpha is dropped,
// so premultiplied pixels come out composited over black. The crop is clamped to the image.
bool write_bmp24(const std::wstring& path, const uint8_t* bgra, int width, int height, int stride_bytes,
                 RECT crop);

inline bool write_bmp24(const std::wstring& path, const uint8_t* bgra, int width, int height, int stride_bytes) {
    return write_bmp24(path, bgra, width, height, stride_bytes, RECT{0, 0, width, height});
}

} // namespace lucent::win
