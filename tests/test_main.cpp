// Plain-assert unit tests for the portable core (run on Linux CI and on Windows).
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "../src/common/convert.h"
#include "../src/common/nv12_scale.h"
#include "../src/common/shared_frame.h"
#include "../src/common/test_pattern.h"

using namespace vtc;

#define CHECK(c)                                                          \
  do {                                                                    \
    if (!(c)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
      std::exit(1);                                                       \
    }                                                                     \
  } while (0)

static std::vector<uint8_t> solid(uint32_t w, uint32_t h, uint8_t y, uint8_t u, uint8_t v) {
  std::vector<uint8_t> f(nv12_size(w, h));
  std::memset(f.data(), y, size_t(w) * h);
  for (size_t i = 0; i < size_t(w) * h / 2; i += 2) { f[size_t(w) * h + i] = u; f[size_t(w) * h + i + 1] = v; }
  return f;
}

static void test_roundtrip() {
  std::vector<uint8_t> mem(kTotalSize, 0);
  FrameReader r(mem.data());
  std::vector<uint8_t> out;
  FrameReader::Info info;
  CHECK(!r.read(out, info));  // not initialised
  FrameWriter w(mem.data());
  w.init(1234, 30, 1, 1000);
  CHECK(r.valid());
  auto f = solid(640, 480, 100, 90, 200);
  CHECK(w.publish(f.data(), 640, 480, 5000));
  CHECK(r.read(out, info));
  CHECK(info.width == 640 && info.height == 480 && info.frame_index == 1 && info.heartbeat == 5000);
  CHECK(out == f);
  CHECK(!w.publish(f.data(), 641, 480, 1));       // odd size rejected
  CHECK(!w.publish(f.data(), 4000, 480, 1));      // too big rejected
  auto g = solid(1920, 1080, 50, 60, 70);
  CHECK(w.publish(g.data(), 1920, 1080, 6000));
  CHECK(r.read(out, info) && info.width == 1920 && out == g && info.frame_index == 2);
  CHECK(FrameReader::alive(6000, 6000 + 1000));
  CHECK(!FrameReader::alive(6000, 6000 + kStaleAfter100ns + 1));
  CHECK(!FrameReader::alive(0, 10));
}

static void test_concurrent() {
  std::vector<uint8_t> mem(kTotalSize, 0);
  FrameWriter w(mem.data());
  w.init(1, 30, 1, 1);
  FrameReader r(mem.data());
  std::atomic<bool> stop{false};
  const uint32_t W = 320, H = 240;
  std::thread writer([&] {
    std::vector<uint8_t> f(nv12_size(W, H));
    for (int i = 1; i <= 20000; ++i) {
      std::memset(f.data(), uint8_t(i), f.size());  // whole frame = one value -> tearing is detectable
      w.publish(f.data(), W, H, i);
    }
    stop = true;
  });
  int reads = 0;
  std::vector<uint8_t> out;
  FrameReader::Info info;
  while (!stop) {
    if (r.read(out, info)) {
      ++reads;
      for (size_t i = 1; i < out.size(); ++i) {
        if (out[i] != out[0]) { std::fprintf(stderr, "torn frame at %zu\n", i); std::exit(1); }
      }
    }
  }
  writer.join();
  CHECK(reads > 0);
}

static void test_scale() {
  auto f = solid(64, 48, 120, 100, 150);
  std::vector<uint8_t> d(nv12_size(128, 96));
  scale_nv12(f.data(), 64, 48, d.data(), 128, 96);
  for (size_t i = 0; i < size_t(128) * 96; ++i) CHECK(d[i] == 120);
  for (size_t i = 0; i < size_t(128) * 96 / 2; i += 2) { CHECK(d[size_t(128) * 96 + i] == 100); CHECK(d[size_t(128) * 96 + i + 1] == 150); }
  // downscale
  std::vector<uint8_t> s(nv12_size(32, 24));
  scale_nv12(f.data(), 64, 48, s.data(), 32, 24);
  CHECK(s[0] == 120 && s[32 * 24 - 1] == 120);
  // gradient stays monotonic
  std::vector<uint8_t> grad(nv12_size(64, 48), 128);
  for (int y = 0; y < 48; ++y) for (int x = 0; x < 64; ++x) grad[y * 64 + x] = uint8_t(16 + x * 3);
  std::vector<uint8_t> up(nv12_size(256, 192));
  scale_nv12(grad.data(), 64, 48, up.data(), 256, 192);
  for (int x = 1; x < 256; ++x) CHECK(up[x] >= up[x - 1]);
  // letterbox: 4:3 source into 16:9 dest -> black bars left/right
  std::vector<uint8_t> lb(nv12_size(160, 90));
  auto white = solid(64, 48, 235, 128, 128);
  scale_nv12_letterbox(white.data(), 64, 48, lb.data(), 160, 90);
  CHECK(lb[0] == 16 && lb[159] == 16);                // bars
  CHECK(lb[45 * 160 + 80] == 235);                     // centre
}

static void test_convert() {
  uint8_t r, g, b;
  yuv_to_rgb(16, 128, 128, r, g, b);  CHECK(r == 0 && g == 0 && b == 0);
  yuv_to_rgb(235, 128, 128, r, g, b); CHECK(r == 255 && g == 255 && b == 255);
  yuv_to_rgb(81, 90, 240, r, g, b);   CHECK(r > 230 && g < 30 && b < 30);  // red bar
  auto f = solid(4, 2, 235, 128, 128);
  uint8_t yuy2[4 * 2 * 2];
  nv12_to_yuy2(f.data(), 4, 2, yuy2, 8);
  CHECK(yuy2[0] == 235 && yuy2[1] == 128 && yuy2[2] == 235 && yuy2[3] == 128);
  uint8_t bgr[4 * 2 * 3];
  nv12_to_bgr24(f.data(), 4, 2, bgr, 12, true);
  CHECK(bgr[0] == 255 && bgr[11] == 255);
  uint8_t bgra[4 * 2 * 4];
  nv12_to_bgra(f.data(), 4, 2, bgra, 16);
  CHECK(bgra[3] == 255 && bgra[0] == 255);
  // bottom-up: make top row black, bottom white
  std::vector<uint8_t> t(nv12_size(2, 2), 128);
  t[0] = t[1] = 16; t[2] = t[3] = 235;
  uint8_t o[2 * 2 * 3];
  nv12_to_bgr24(t.data(), 2, 2, o, 6, true);
  CHECK(o[0] == 255);       // first memory row = bottom image row = white
  CHECK(o[6] == 0);         // second memory row = top image row = black
  nv12_to_bgr24(t.data(), 2, 2, o, 6, false);
  CHECK(o[0] == 0 && o[6] == 255);
}

static void test_pattern() {
  std::vector<uint8_t> a(nv12_size(640, 360)), b(a.size()), c(a.size());
  render_test_pattern(a.data(), 640, 360, 5);
  render_test_pattern(b.data(), 640, 360, 5);
  render_test_pattern(c.data(), 640, 360, 6);
  CHECK(a == b);
  CHECK(a != c);
  render_no_signal(a.data(), 640, 360, 0);
  render_no_signal(b.data(), 640, 360, 0);
  CHECK(a == b);
  bool anyText = false;
  for (size_t i = 0; i < size_t(640) * 360; ++i) if (a[i] > 200) anyText = true;
  CHECK(anyText);
  // odd sizes must not crash
  std::vector<uint8_t> s(nv12_size(2, 2));
  render_no_signal(s.data(), 2, 2, 3);
  render_test_pattern(s.data(), 2, 2, 3);
}

int main() {
  test_roundtrip();
  test_concurrent();
  test_scale();
  test_convert();
  test_pattern();
  std::puts("all tests passed");
  return 0;
}
