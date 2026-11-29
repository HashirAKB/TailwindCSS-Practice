#pragma once
// FFmpeg-based file decoder. Portable (no Windows headers) so it is unit-tested on Linux CI.
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_ring.h"
#include "types.h"

struct AVFormatContext;
struct AVCodecContext;
struct AVFrame;
struct SwsContext;
struct SwrContext;

namespace vtc {

struct VideoFrame {
  std::vector<uint8_t> nv12;  // out_w x out_h
  double pts = 0;             // seconds from file start
  int w = 0, h = 0;
};

struct DecoderParams {
  std::string path_utf8;
  int out_w = 1280, out_h = 720;
  FitMode fit = FitMode::Letterbox;
  double start_sec = 0;
  bool want_audio = false;
  int audio_rate = 48000;
};

struct MediaInfo {
  double duration = 0;
  int width = 0, height = 0;
  bool has_audio = false;
};

// Quick probe (opens the container, reads stream info).
bool probe_media(const std::string& path_utf8, MediaInfo& info, std::string& error);

// Decodes a whole (short) audio file to interleaved stereo float at `rate`; at most `max_seconds`.
bool decode_audio_file(const std::string& path_utf8, int rate, double max_seconds, NoiseTrack& out,
                       std::string& error);

class Decoder {
 public:
  explicit Decoder(DecoderParams p);
  ~Decoder();
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  bool open(std::string& error);
  void start();
  void stop();

  double duration() const { return duration_; }
  bool has_audio_stream() const { return audio_ctx_ != nullptr; }
  double start_sec() const { return params_.start_sec; }
  std::shared_ptr<AudioRing> ring() const { return ring_; }

  // Returns the newest queued frame with pts <= clock (older ones are dropped).
  bool take_video(double clock, VideoFrame& out);
  bool eof() const { return eof_.load(); }
  size_t video_queued() const;
  // Pops the oldest queued frame regardless of its timestamp (used to show a still after seeking while paused).
  bool take_any_one(VideoFrame& out);
  // Everything decoded, delivered and played.
  bool finished() const;
  const std::string& error() const { return error_; }

 private:
  void run();
  bool should_wait();
  void handle_video(AVFrame* f);
  void handle_audio(AVFrame* f);
  void drain_video(AVCodecContext* ctx, AVFrame* f);
  void drain_audio(AVCodecContext* ctx, AVFrame* f);
  void push_audio(const float* data, size_t frames);

  DecoderParams params_;
  AVFormatContext* fmt_ = nullptr;
  AVCodecContext* video_ctx_ = nullptr;
  AVCodecContext* audio_ctx_ = nullptr;
  int vidx_ = -1, aidx_ = -1;
  SwsContext* sws_ = nullptr;
  SwrContext* swr_ = nullptr;
  int sws_src_w_ = 0, sws_src_h_ = 0, sws_src_fmt_ = -1, sws_src_cs_ = -1, sws_src_range_ = -1;
  int sws_dst_w_ = 0, sws_dst_h_ = 0;
  double duration_ = 0;
  double container_start_ = 0;
  int rotation_cw_ = 0;
  double last_pts_ = 0;
  double frame_dur_ = 1.0 / 30.0;
  bool seeking_ = false;

  std::shared_ptr<AudioRing> ring_;
  mutable std::mutex vmu_;
  std::deque<VideoFrame> vq_;
  size_t soft_cap_ = 15, hard_cap_ = 40;

  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> eof_{false};
  std::atomic<bool> audio_done_{false};
  std::string error_;
};

}  // namespace vtc
