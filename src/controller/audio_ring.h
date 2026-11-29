#pragma once
// Thread-safe ring of interleaved stereo float frames (decoder -> audio device).
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace vtc {

class AudioRing {
 public:
  explicit AudioRing(size_t capacity_frames) : buf_(capacity_frames * 2), cap_(capacity_frames) {}

  size_t write(const float* src, size_t frames) {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t n = frames < (cap_ - count_) ? frames : (cap_ - count_);
    for (size_t i = 0; i < n; ++i) {
      buf_[w_ * 2] = src[i * 2];
      buf_[w_ * 2 + 1] = src[i * 2 + 1];
      w_ = (w_ + 1) % cap_;
    }
    count_ += n;
    return n;
  }
  size_t read(float* dst, size_t frames) {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t n = frames < count_ ? frames : count_;
    for (size_t i = 0; i < n; ++i) {
      dst[i * 2] = buf_[r_ * 2];
      dst[i * 2 + 1] = buf_[r_ * 2 + 1];
      r_ = (r_ + 1) % cap_;
    }
    count_ -= n;
    total_read_ += n;
    return n;
  }
  size_t size() const { std::lock_guard<std::mutex> lk(mu_); return count_; }
  size_t free_frames() const { std::lock_guard<std::mutex> lk(mu_); return cap_ - count_; }
  uint64_t total_read() const { return total_read_.load(); }

 private:
  mutable std::mutex mu_;
  std::vector<float> buf_;
  size_t cap_, r_ = 0, w_ = 0, count_ = 0;
  std::atomic<uint64_t> total_read_{0};
};

// Decoded background-noise clip (interleaved stereo float at the device rate).
struct NoiseTrack {
  std::vector<float> samples;
  size_t frames() const { return samples.size() / 2; }
};

}  // namespace vtc
