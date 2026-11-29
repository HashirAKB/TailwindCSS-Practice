#include "test_pattern.h"

#include <cstring>
#include <string>

#include "font5x7.h"
#include "nv12_scale.h"

namespace vtc {

uint32_t text_width(int scale, const char* text) {
  uint32_t n = 0;
  for (const char* p = text; *p; ++p) ++n;
  return n ? uint32_t(n * 6 * scale - scale) : 0;
}

uint32_t draw_text_nv12(uint8_t* nv12, uint32_t w, uint32_t h, int x, int y, int scale, const char* text,
                        uint8_t luma) {
  int cx = x;
  for (const char* p = text; *p; ++p) {
    const Glyph* g = find_glyph(*p);
    for (int row = 0; row < 7; ++row) {
      for (int col = 0; col < 5; ++col) {
        if (!(g->rows[row] & (1 << (4 - col)))) continue;
        for (int sy = 0; sy < scale; ++sy) {
          const int py = y + row * scale + sy;
          if (py < 0 || py >= int(h)) continue;
          for (int sx = 0; sx < scale; ++sx) {
            const int px = cx + col * scale + sx;
            if (px < 0 || px >= int(w)) continue;
            nv12[size_t(py) * w + px] = luma;
          }
        }
      }
    }
    cx += 6 * scale;
  }
  return text_width(scale, text);
}

namespace {
struct Yuv { uint8_t y, u, v; };
void fill_rect(uint8_t* nv12, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
               Yuv c) {
  if (x1 > w) x1 = w;
  if (y1 > h) y1 = h;
  x0 &= ~1u; y0 &= ~1u;
  for (uint32_t y = y0; y < y1; ++y) {
    std::memset(nv12 + size_t(y) * w + x0, c.y, x1 - x0);
  }
  uint8_t* uv = nv12 + size_t(w) * h;
  for (uint32_t y = y0 / 2; y < (y1 + 1) / 2; ++y)
    for (uint32_t x = x0; x < x1; x += 2) {
      uv[size_t(y) * w + x] = c.u;
      uv[size_t(y) * w + x + 1] = c.v;
    }
}
}  // namespace

void render_test_pattern(uint8_t* nv12, uint32_t w, uint32_t h, int64_t frame) {
  static const Yuv bars[7] = {{235, 128, 128}, {210, 16, 146}, {170, 166, 16}, {145, 54, 34},
                              {106, 202, 222}, {81, 90, 240},  {41, 240, 110}};
  fill_black_nv12(nv12, w, h);
  const uint32_t barsH = h * 2 / 3;
  for (uint32_t i = 0; i < 7; ++i) fill_rect(nv12, w, h, w * i / 7, 0, w * (i + 1) / 7, barsH, bars[i]);
  // moving block along the bottom third
  const uint32_t bw = w / 10;
  const uint32_t span = w - bw;
  const uint32_t pos = uint32_t((frame * 8) % (2 * span));
  const uint32_t bx = pos < span ? pos : 2 * span - pos;
  fill_rect(nv12, w, h, bx, barsH + h / 40, bx + bw, barsH + h / 40 + h / 12, {235, 128, 128});
  const int s = int(h / 120) > 0 ? int(h / 120) : 1;
  draw_text_nv12(nv12, w, h, int(w / 40), int(h * 2 / 3 + h / 6), s * 2, "VIRTUAL TRAINING CAMERA", 235);
  const std::string f = "TEST PATTERN  FRAME " + std::to_string(frame);
  draw_text_nv12(nv12, w, h, int(w / 40), int(h * 2 / 3 + h / 6 + 16 * s), s * 2, f.c_str(), 180);
}

void render_no_signal(uint8_t* nv12, uint32_t w, uint32_t h, int64_t frame) {
  fill_rect(nv12, w, h, 0, 0, w, h, {40, 128, 128});
  const int s = int(h / 90) > 0 ? int(h / 90) : 1;
  const char* t1 = "NO SIGNAL";
  const char* t2 = "VIRTUAL TRAINING CAMERA";
  draw_text_nv12(nv12, w, h, int((w - text_width(s * 2, t1)) / 2), int(h / 2 - 9 * s * 2), s * 2, t1, 220);
  draw_text_nv12(nv12, w, h, int((w - text_width(s, t2)) / 2), int(h / 2 + 4 * s), s, t2, 150);
  const uint32_t dot = (uint32_t(h / 36) + 1) & ~1u;
  const uint32_t x = uint32_t((frame * 4) % (w - dot));
  fill_rect(nv12, w, h, x, h - dot * 3, x + dot, h - dot * 2, {180, 128, 128});
}

}  // namespace vtc
