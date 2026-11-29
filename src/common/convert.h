#pragma once
#include <cstdint>

namespace vtc {

// All inputs are tightly packed NV12 (w,h even). Colour matrix: BT.601 limited range.
// dst stride is given in bytes so callers can write into padded DirectShow/MF buffers.
void nv12_to_yuy2(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride);
void nv12_to_nv12(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride);
// 24-bit BGR, rows written bottom-up (standard DIB layout) when bottom_up is true.
void nv12_to_bgr24(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride,
                   bool bottom_up);
// 32-bit BGRA (alpha = 255), top-down.
void nv12_to_bgra(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dst, uint32_t dst_stride);

inline void yuv_to_rgb(int y, int u, int v, uint8_t& r, uint8_t& g, uint8_t& b) {
  const int c = y - 16, d = u - 128, e = v - 128;
  int rr = (298 * c + 409 * e + 128) >> 8;
  int gg = (298 * c - 100 * d - 208 * e + 128) >> 8;
  int bb = (298 * c + 516 * d + 128) >> 8;
  r = uint8_t(rr < 0 ? 0 : rr > 255 ? 255 : rr);
  g = uint8_t(gg < 0 ? 0 : gg > 255 ? 255 : gg);
  b = uint8_t(bb < 0 ? 0 : bb > 255 ? 255 : bb);
}

}  // namespace vtc
