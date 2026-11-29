#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_ring.h"
#include "sinks.h"

namespace vtc {

struct AudioDeviceInfo {
  std::wstring id;
  std::wstring name;
};

// WASAPI shared-mode render to a chosen endpoint (normally "CABLE Input" from VB-Audio Virtual Cable).
class AudioOut : public IAudioSink {
 public:
  AudioOut();
  ~AudioOut() override;
  static std::vector<AudioDeviceInfo> list_devices();
  // Empty id = system default render device.
  bool open(const std::wstring& id, std::string& error);
  void close();
  bool is_open() const override { return open_; }
  int sample_rate() const override { return rate_; }
  std::wstring device_name() const { return name_; }

  // Video audio feed (decoder ring). Consumed only while `active`.
  void set_feed(std::shared_ptr<AudioRing> feed) override;
  void set_feed_active(bool active) override { feed_active_ = active; }
  // Looping background noise.
  void set_noise(std::shared_ptr<const NoiseTrack> noise) override;
  void set_mix(bool use_video, bool use_noise, float video_volume, float noise_volume) override;

 private:
  void run();

  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::thread thread_;
  std::atomic<bool> open_{false};
  std::atomic<bool> stop_{false};
  int rate_ = 48000;
  std::wstring name_;

  std::mutex mu_;  // guards feed_ / noise_ pointers
  std::shared_ptr<AudioRing> feed_;
  std::shared_ptr<const NoiseTrack> noise_;
  size_t noise_pos_ = 0;
  std::atomic<bool> feed_active_{false};
  std::atomic<bool> use_video_{true}, use_noise_{false};
  std::atomic<float> video_vol_{1.0f}, noise_vol_{0.5f};
};

}  // namespace vtc
