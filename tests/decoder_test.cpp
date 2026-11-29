// Linux/Windows test for the FFmpeg decoder: decodes a generated clip and checks frames, audio, fit modes, seek.
// Usage: decoder_test <clip.mp4> [rotated_clip.mp4]
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "../src/controller/decoder.h"

using namespace vtc;

#define CHECK(c)                                                          \
  do {                                                                    \
    if (!(c)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
      std::exit(1);                                                       \
    }                                                                     \
  } while (0)

static double mean_luma(const VideoFrame& f, int w, int h, int x0, int y0, int x1, int y1) {
  double s = 0; int n = 0;
  for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) { s += f.nv12[size_t(y) * w + x]; ++n; }
  return s / n;
}

static int run(const std::string& path, int ow, int oh, FitMode fit, double start, bool audio, int& frames_out,
               VideoFrame* last, double* audio_secs) {
  DecoderParams p;
  p.path_utf8 = path; p.out_w = ow; p.out_h = oh; p.fit = fit; p.start_sec = start; p.want_audio = audio; p.audio_rate = 48000;
  Decoder d(p);
  std::string err;
  CHECK(d.open(err));
  d.start();
  int frames = 0;
  double clock = start;
  uint64_t audio_frames = 0;
  std::vector<float> tmp(4800 * 2);
  VideoFrame vf;
  for (int guard = 0; guard < 4000 && !d.finished(); ++guard) {
    clock += 0.01;
    if (d.take_video(clock, vf)) { ++frames; if (last) *last = vf; }
    if (audio) audio_frames += d.ring()->read(tmp.data(), 480);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  d.stop();
  frames_out = frames;
  if (audio_secs) *audio_secs = double(audio_frames) / 48000.0;
  return 0;
}

int main(int argc, char** argv) {
  CHECK(argc >= 2);
  MediaInfo mi; std::string err;
  CHECK(probe_media(argv[1], mi, err));
  std::printf("probe: %dx%d dur=%.2f audio=%d\n", mi.width, mi.height, mi.duration, mi.has_audio);
  CHECK(mi.width == 640 && mi.height == 360 && mi.has_audio && std::fabs(mi.duration - 3.0) < 0.3);

  int frames = 0; VideoFrame last; double asecs = 0;
  run(argv[1], 1280, 720, FitMode::Letterbox, 0, true, frames, &last, &asecs);
  std::printf("full play: %d frames, %.2f s audio\n", frames, asecs);
  CHECK(frames >= 80 && frames <= 91);     // 3 s at 30 fps (a few dropped by clock stepping is fine)
  CHECK(asecs > 2.5 && asecs < 3.3);
  CHECK(last.nv12.size() == size_t(1280) * 720 * 3 / 2);

  // Letterbox: 16:9 clip into 4:3 canvas -> black bars top/bottom
  run(argv[1], 640, 480, FitMode::Letterbox, 0, false, frames, &last, nullptr);
  CHECK(frames > 10);
  CHECK(mean_luma(last, 640, 480, 0, 0, 640, 20) < 20);        // top bar black
  CHECK(mean_luma(last, 640, 480, 0, 200, 640, 280) > 25);     // content in middle

  // Crop: no black bars anywhere
  run(argv[1], 640, 480, FitMode::Crop, 0, false, frames, &last, nullptr);
  CHECK(mean_luma(last, 640, 480, 0, 0, 640, 20) > 25);

  // Seek: start at 1.5 s -> roughly half the frames
  run(argv[1], 640, 360, FitMode::Stretch, 1.5, true, frames, &last, &asecs);
  std::printf("seek 1.5: %d frames, %.2f s audio\n", frames, asecs);
  CHECK(frames >= 35 && frames <= 50);
  CHECK(asecs > 1.0 && asecs < 1.9);

  // Noise decode
  NoiseTrack nt;
  CHECK(decode_audio_file(argv[1], 48000, 10.0, nt, err));
  CHECK(nt.frames() > 48000 * 2 && nt.frames() < 48000 * 4);

  if (argc >= 3) {  // clip stored 640x360 with a 90-degree display matrix -> shows as 360x640
    MediaInfo r;
    CHECK(probe_media(argv[2], r, err));
    std::printf("rotated probe: %dx%d\n", r.width, r.height);
    CHECK(r.width == 360 && r.height == 640);
    run(argv[2], 640, 360, FitMode::Letterbox, 0, false, frames, &last, nullptr);
    CHECK(frames > 10);
    CHECK(mean_luma(last, 640, 360, 0, 0, 100, 360) < 20);   // pillarbox bars
  }
  std::puts("decoder tests passed");
  return 0;
}
