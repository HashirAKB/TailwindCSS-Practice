#pragma once
// Output abstractions so the playback engine is independent of Windows (and testable with fakes).
#include <cstdint>
#include <memory>

#include "audio_ring.h"

namespace vtc {

struct IFrameSink {
  virtual ~IFrameSink() = default;
  // NV12, tightly packed, even dimensions. Returns false if the frame could not be published.
  virtual bool publish(const uint8_t* nv12, uint32_t w, uint32_t h) = 0;
};

struct IAudioSink {
  virtual ~IAudioSink() = default;
  virtual bool is_open() const = 0;
  virtual int sample_rate() const = 0;
  virtual void set_feed(std::shared_ptr<AudioRing> feed) = 0;
  virtual void set_feed_active(bool active) = 0;
  virtual void set_noise(std::shared_ptr<const NoiseTrack> noise) = 0;
  virtual void set_mix(bool use_video, bool use_noise, float video_volume, float noise_volume) = 0;
};

}  // namespace vtc
