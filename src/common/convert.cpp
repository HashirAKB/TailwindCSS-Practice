#include "convert.h"

#include <cstring>

namespace vtc {

void nv12_to_yuy2(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride) {
  const uint8_t* uv = src + size_t(w) * h;
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* yr = src + size_t(y) * w;
    const uint8_t* uvr = uv + size_t(y / 2) * w;
    uint8_t* d = dst + size_t(y) * dst_stride;
    for (uint32_t x = 0; x < w; x += 2) {
      d[0] = yr[x];
      d[1] = uvr[x];      // U
      d[2] = yr[x + 1];
      d[3] = uvr[x + 1];  // V
      d += 4;
    }
  }
}

void nv12_to_nv12(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride) {
  for (uint32_t y = 0; y < h; ++y) std::memcpy(dst + size_t(y) * dst_stride, src + size_t(y) * w, w);
  const uint8_t* uv = src + size_t(w) * h;
  uint8_t* duv = dst + size_t(dst_stride) * h;
  for (uint32_t y = 0; y < h / 2; ++y) std::memcpy(duv + size_t(y) * dst_stride, uv + size_t(y) * w, w);
}

void nv12_to_bgr24(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride,
                   bool bottom_up) {
  const uint8_t* uv = src + size_t(w) * h;
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* yr = src + size_t(y) * w;
    const uint8_t* uvr = uv + size_t(y / 2) * w;
    uint8_t* d = dst + size_t(bottom_up ? (h - 1 - y) : y) * dst_stride;
    for (uint32_t x = 0; x < w; ++x) {
      uint8_t r, g, b;
      yuv_to_rgb(yr[x], uvr[x & ~1u], uvr[(x & ~1u) + 1], r, g, b);
      d[0] = b;
      d[1] = g;
      d[2] = r;
      d += 3;
    }
  }
}

void nv12_to_bgra(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride) {
  const uint8_t* uv = src + size_t(w) * h;
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* yr = src + size_t(y) * w;
    const uint8_t* uvr = uv + size_t(y / 2) * w;
    uint8_t* d = dst + size_t(y) * dst_stride;
    for (uint32_t x = 0; x < w; ++x) {
      uint8_t r, g, b;
      yuv_to_rgb(yr[x], uvr[x & ~1u], uvr[(x & ~1u) + 1], r, g, b);
      d[0] = b;
      d[1] = g;
      d[2] = r;
      d[3] = 255;
      d += 4;
    }
  }
}

}  // namespace vtc
