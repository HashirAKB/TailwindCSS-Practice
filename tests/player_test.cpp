// Engine tests with fake sinks. Usage: player_test <clipA.mp4> <clipB.mp4> <not_a_video.txt>
// Clips are ~3 s, 30 fps, with audio.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "../src/controller/player.h"

using namespace vtc;
using namespace std::chrono_literals;

#define CHECK(c)                                                              \
  do {                                                                        \
    if (!(c)) {                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
      std::exit(1);                                                           \
    }                                                                         \
  } while (0)

struct FakeFrames : IFrameSink {
  std::atomic<int> count{0};
  std::atomic<int> w{0}, h{0};
  std::atomic<int> luma{0};  // mean of a sample of luma bytes of the last frame
  bool publish(const uint8_t* d, uint32_t fw, uint32_t fh) override {
    uint64_t s = 0; int n = 0;
    for (size_t i = 0; i < size_t(fw) * fh; i += 997) { s += d[i]; ++n; }
    luma = int(s / std::max(1, n));
    w = int(fw); h = int(fh);
    ++count;
    return true;
  }
};

// Consumes the feed in real time like a sound card would.
struct FakeAudio : IAudioSink {
  std::atomic<bool> running{true}, active{false};
  std::mutex mu;
  std::shared_ptr<AudioRing> feed;
  std::thread th;
  FakeAudio() { th = std::thread([this] {
    std::vector<float> tmp(480 * 2);
    while (running) {
      std::shared_ptr<AudioRing> f; { std::lock_guard<std::mutex> lk(mu); f = feed; }
      if (f && active) f->read(tmp.data(), 480);
      std::this_thread::sleep_for(10ms);
    }
  }); }
  ~FakeAudio() { running = false; th.join(); }
  bool is_open() const override { return true; }
  int sample_rate() const override { return 48000; }
  void set_feed(std::shared_ptr<AudioRing> r) override { std::lock_guard<std::mutex> lk(mu); feed = std::move(r); }
  void set_feed_active(bool a) override { active = a; }
  void set_noise(std::shared_ptr<const NoiseTrack>) override {}
  void set_mix(bool, bool, float, float) override {}
};

static bool wait_for(const std::function<bool()>& pred, double seconds) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(20ms);
  }
  return pred();
}

static PlayerConfig base_cfg() {
  PlayerConfig c; c.out_w = 640; c.out_h = 360; return c;
}

int main(int argc, char** argv) {
  CHECK(argc >= 4);
  const std::string A = argv[1], B = argv[2], BAD = argv[3];

  // 1. single clip, video-only clock (no audio sink): ~3 s, ~30 fps, non-black, then done.
  {
    FakeFrames fr; Player p(&fr, nullptr); p.start();
    p.set_config(base_cfg()); p.set_playlist({A}); p.play(0);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(wait_for([&] { return p.status().state == PlayState::Playing; }, 3));
    CHECK(wait_for([&] { return p.status().done; }, 6));
    const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[1] finished after %.2fs, %d frames\n", el, fr.count.load());
    CHECK(el > 2.6 && el < 4.5);
    CHECK(p.status().state == PlayState::Stopped);
    CHECK(fr.w == 640 && fr.h == 360);
    // while playing the luma must have been non-black at some point (testsrc is colourful) -> checked next test
  }

  // 2. two clips + audio clock, played log
  {
    FakeFrames fr; FakeAudio au; Player p(&fr, &au); p.start();
    std::vector<std::string> log; std::mutex lm;
    p.set_played_callback([&](const std::string& s, const std::string& e, const std::string& path) { std::lock_guard<std::mutex> lk(lm); log.push_back(path); CHECK(!s.empty() && !e.empty()); });
    p.set_config(base_cfg()); p.set_playlist({A, B}); p.play(0);
    CHECK(wait_for([&] { return p.status().state == PlayState::Playing && p.status().audio_clock; }, 3));
    std::this_thread::sleep_for(1s);
    CHECK(fr.luma > 40);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(wait_for([&] { return p.status().done; }, 10));
    const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[2] remaining %.2fs, log entries %zu\n", el, log.size());
    CHECK(el > 3.5 && el < 6.5);  // 1 s already played of 6 s total
    std::lock_guard<std::mutex> lk(lm);
    CHECK(log.size() == 2 && log[0] == A && log[1] == B);
  }

  // 3. pause freezes position; resume continues; seek
  {
    FakeFrames fr; FakeAudio au; Player p(&fr, &au); p.start();
    p.set_config(base_cfg()); p.set_playlist({A}); p.play(0);
    CHECK(wait_for([&] { return p.status().pos > 0.5; }, 3));
    p.pause();
    CHECK(wait_for([&] { return p.status().state == PlayState::Paused; }, 1));
    const double p0 = p.status().pos;
    std::this_thread::sleep_for(700ms);
    CHECK(std::abs(p.status().pos - p0) < 0.05);
    const int f0 = fr.count;
    std::this_thread::sleep_for(500ms);
    CHECK(fr.count - f0 >= 10);             // heartbeat frames keep flowing while paused
    p.seek(2.0);
    CHECK(wait_for([&] { return std::abs(p.status().pos - 2.0) < 0.2; }, 2));
    p.play(-1);
    CHECK(wait_for([&] { return p.status().state == PlayState::Playing; }, 1));
    CHECK(wait_for([&] { return p.status().done; }, 4));   // only ~1 s left
    std::puts("[3] pause/resume/seek ok");
  }

  // 4. repeat one keeps going; repeat all with two clips; stop
  {
    FakeFrames fr; Player p(&fr, nullptr); p.start();
    auto c = base_cfg(); c.repeat = RepeatMode::One; p.set_config(c); p.set_playlist({A, B}); p.play(0);
    std::this_thread::sleep_for(4500ms);
    CHECK(p.status().state == PlayState::Playing && p.status().index == 0 && !p.status().done);
    c.repeat = RepeatMode::All; p.set_config(c);
    CHECK(wait_for([&] { return p.status().index == 1; }, 5));
    p.stop();
    CHECK(wait_for([&] { return p.status().state == PlayState::Stopped; }, 1));
    std::puts("[4] repeat ok");
  }

  // 5. next/prev
  {
    FakeFrames fr; Player p(&fr, nullptr); p.start();
    p.set_config(base_cfg()); p.set_playlist({A, B}); p.play(0);
    CHECK(wait_for([&] { return p.status().pos > 0.3; }, 3));
    p.next();
    CHECK(wait_for([&] { return p.status().index == 1 && p.status().state == PlayState::Playing; }, 3));
    std::this_thread::sleep_for(4s * 0 + 300ms);
    p.prev();   // pos <= 3 s -> previous item
    CHECK(wait_for([&] { return p.status().index == 0; }, 3));
    p.stop();
    std::puts("[5] next/prev ok");
  }

  // 6. gap between items shows black and delays the next item
  {
    FakeFrames fr; Player p(&fr, nullptr); p.start();
    auto c = base_cfg(); c.gap_sec = 1.5; p.set_config(c); p.set_playlist({A, B}); p.play(0);
    CHECK(wait_for([&] { return p.status().state == PlayState::Gap; }, 6));
    std::this_thread::sleep_for(300ms);
    CHECK(fr.luma <= 20);
    CHECK(wait_for([&] { return p.status().state == PlayState::Playing && p.status().index == 1; }, 3));
    p.stop();
    std::puts("[6] gap ok");
  }

  // 7. broken file is skipped, error reported; all-broken stops with done
  {
    FakeFrames fr; Player p(&fr, nullptr); p.start();
    p.set_config(base_cfg()); p.set_playlist({BAD, A}); p.play(0);
    CHECK(wait_for([&] { return p.status().state == PlayState::Playing && p.status().index == 1; }, 3));
    auto errs = p.drain_errors();
    CHECK(!errs.empty() && errs[0].first == 0);
    p.stop();
    p.set_playlist({BAD}); p.play(0);
    CHECK(wait_for([&] { return p.status().done && p.status().state == PlayState::Stopped; }, 3));
    std::puts("[7] bad file handling ok");
  }

  // 8. output size change mid-play, idle frames while stopped
  {
    FakeFrames fr; Player p(&fr, nullptr); p.start();
    p.set_config(base_cfg());
    CHECK(wait_for([&] { return fr.count > 5; }, 2));      // idle (black) heartbeat while stopped
    CHECK(fr.w == 640);
    p.set_playlist({A}); p.play(0);
    CHECK(wait_for([&] { return p.status().pos > 0.4; }, 3));
    auto c = base_cfg(); c.out_w = 1280; c.out_h = 720; p.set_config(c);
    CHECK(wait_for([&] { return fr.w == 1280 && fr.h == 720; }, 3));
    p.stop();
    std::puts("[8] resize ok");
  }
  std::puts("player tests passed");
  return 0;
}
