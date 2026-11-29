#include "nv12_scale.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace vtc {

namespace {

// Scales a plane with `ch` interleaved channels (1 = Y, 2 = UV).
void scale_plane(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw, uint32_t dh,
                 uint32_t ch, uint32_t dst_stride_px) {
  if (sw == dw && sh == dh) {
    for (uint32_t y = 0; y < dh; ++y)
      std::memcpy(dst + size_t(y) * dst_stride_px * ch, src + size_t(y) * sw * ch, size_t(dw) * ch);
    return;
  }
  // 16.16 fixed point, pixel-centre aligned.
  const uint64_t xr = (uint64_t(sw) << 16) / dw;
  const uint64_t yr = (uint64_t(sh) << 16) / dh;
  std::vector<uint32_t> x0(dw), x1(dw), xf(dw);
  for (uint32_t x = 0; x < dw; ++x) {
    int64_t fx = int64_t((uint64_t(x) * xr + xr / 2)) - 32768;
    if (fx < 0) fx = 0;
    uint32_t ix = uint32_t(fx >> 16);
    if (ix >= sw - 1) {
      ix = sw - 1;
      x0[x] = x1[x] = ix;
      xf[x] = 0;
    } else {
      x0[x] = ix;
      x1[x] = ix + 1;
      xf[x] = uint32_t(fx & 0xFFFF);
    }
  }
  for (uint32_t y = 0; y < dh; ++y) {
    int64_t fy = int64_t((uint64_t(y) * yr + yr / 2)) - 32768;
    if (fy < 0) fy = 0;
    uint32_t iy = uint32_t(fy >> 16), iy1;
    uint32_t yf;
    if (iy >= sh - 1) {
      iy = iy1 = sh - 1;
      yf = 0;
    } else {
      iy1 = iy + 1;
      yf = uint32_t(fy & 0xFFFF);
    }
    const uint8_t* r0 = src + size_t(iy) * sw * ch;
    const uint8_t* r1 = src + size_t(iy1) * sw * ch;
    uint8_t* d = dst + size_t(y) * dst_stride_px * ch;
    for (uint32_t x = 0; x < dw; ++x) {
      for (uint32_t c = 0; c < ch; ++c) {
        const uint64_t a = r0[x0[x] * ch + c], b = r0[x1[x] * ch + c];
        const uint64_t cc = r1[x0[x] * ch + c], dd = r1[x1[x] * ch + c];
        const uint64_t top = a * (65536 - xf[x]) + b * xf[x];
        const uint64_t bot = cc * (65536 - xf[x]) + dd * xf[x];
        const uint64_t v = (top * (65536 - yf) + bot * yf + (uint64_t(1) << 31)) >> 32;
        d[x * ch + c] = uint8_t(v);
      }
    }
  }
}

}  // namespace

void scale_nv12(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw, uint32_t dh) {
  scale_plane(src, sw, sh, dst, dw, dh, 1, dw);
  scale_plane(src + size_t(sw) * sh, sw / 2, sh / 2, dst + size_t(dw) * dh, dw / 2, dh / 2, 2, dw / 2);
}

void fill_black_nv12(uint8_t* dst, uint32_t w, uint32_t h) {
  std::memset(dst, 16, size_t(w) * h);
  std::memset(dst + size_t(w) * h, 128, size_t(w) * h / 2);
}

void scale_nv12_letterbox(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw,
                          uint32_t dh) {
  if (sw == dw && sh == dh) {
    std::memcpy(dst, src, size_t(dw) * dh * 3 / 2);
    return;
  }
  uint32_t fw = dw, fh = dh;
  if (uint64_t(sw) * dh > uint64_t(dw) * sh) {  // source wider than destination
    fh = uint32_t(uint64_t(dw) * sh / sw) & ~1u;
  } else {
    fw = uint32_t(uint64_t(dh) * sw / sh) & ~1u;
  }
  fw = std::max(2u, std::min(fw, dw));
  fh = std::max(2u, std::min(fh, dh));
  fill_black_nv12(dst, dw, dh);
  const uint32_t ox = ((dw - fw) / 2) & ~1u, oy = ((dh - fh) / 2) & ~1u;
  std::vector<uint8_t> tmp(size_t(fw) * fh * 3 / 2);
  scale_nv12(src, sw, sh, tmp.data(), fw, fh);
  for (uint32_t y = 0; y < fh; ++y) std::memcpy(dst + size_t(oy + y) * dw + ox, tmp.data() + size_t(y) * fw, fw);
  uint8_t* duv = dst + size_t(dw) * dh;
  const uint8_t* suv = tmp.data() + size_t(fw) * fh;
  for (uint32_t y = 0; y < fh / 2; ++y)
    std::memcpy(duv + size_t(oy / 2 + y) * dw + ox, suv + size_t(y) * fw, fw);
}

}  // namespace vtc
