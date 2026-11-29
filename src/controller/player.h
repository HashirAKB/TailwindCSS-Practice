#pragma once
// Playback engine: transport state machine, playlist order, clocks, publishing at a steady 30 fps.
// Portable (no Windows headers); outputs go through IFrameSink / IAudioSink.
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "decoder.h"
#include "sinks.h"
#include "types.h"

namespace vtc {

struct PlayerConfig {
  int out_w = 1280, out_h = 720;
  FitMode fit = FitMode::Letterbox;
  RepeatMode repeat = RepeatMode::Off;
  bool shuffle = false;
  double gap_sec = 0;
  bool idle_test_pattern = false;
  AudioSource audio_source = AudioSource::VideoAudio;
  float video_volume = 1.0f;
  float noise_volume = 0.5f;
};

struct PlayerStatus {
  PlayState state = PlayState::Stopped;
  int index = -1;
  double pos = 0, dur = 0;
  double out_fps = 0;
  int64_t frames_published = 0;
  bool done = false;           // playlist finished (repeat off)
  bool audio_clock = false;
  bool publish_ok = true;
  std::string message;
};

class Player {
 public:
  using PlayedCallback = std::function<void(const std::string& start_iso, const std::string& end_iso, const std::string& path)>;

  Player(IFrameSink* sink, IAudioSink* audio);
  ~Player();
  void start();
  void shutdown();

  // All calls below are thread-safe and asynchronous (applied on the engine thread within ~33 ms).
  void set_config(const PlayerConfig& c);
  void set_playlist(std::vector<std::string> paths_utf8);
  void play(int index = -1);   // -1: resume / start from the beginning of the order
  void pause();
  void toggle_pause();
  void stop();
  void next();
  void prev();
  void seek(double seconds);
  void set_noise_file(const std::string& path_utf8);  // "" clears

  PlayerStatus status() const;
  std::vector<std::pair<int, std::string>> drain_errors();
  // Latest published frame for UI preview. Returns false if nothing new since `last_seen`.
  bool copy_preview(std::vector<uint8_t>& nv12, int& w, int& h, int64_t& last_seen);
  void set_played_callback(PlayedCallback cb);

 private:
  enum class CmdType { Config, Playlist, Play, Pause, TogglePause, Stop, Next, Prev, Seek };
  struct Cmd {
    explicit Cmd(CmdType t = CmdType::Stop) : type(t) {}
    CmdType type;
    PlayerConfig cfg;
    std::vector<std::string> paths;
    double value = 0;
    int index = -1;
  };
  void post(Cmd c);

  // engine thread
  void run();
  void apply(const Cmd& c);
  void tick();
  void publish_frame(const VideoFrame& f);
  void publish_black();
  void publish_idle();
  void publish_last();
  bool begin_track(int index, double start_sec);
  void stop_decoder(bool log);
  void end_of_track(bool manual);
  void advance(bool manual);
  void rebuild_order(int first_index);
  void go_to(int index, double start_sec);
  void on_track_failed(int index, const std::string& msg);
  void apply_audio_mix();
  void restart_current();
  double clock();
  double now_s() const;
  void log_begin();
  void log_end();
  void update_status();

  IFrameSink* sink_;
  IAudioSink* audio_;
  std::thread thread_;
  std::atomic<bool> quit_{false};
  std::atomic<bool> started_{false};

  std::mutex cmd_mu_;
  std::deque<Cmd> cmds_;

  // engine-thread state
  PlayerConfig cfg_;
  std::vector<std::string> paths_;
  std::vector<int> order_;
  int order_pos_ = -1;
  int cur_ = -1;
  std::string cur_path_;
  PlayState state_ = PlayState::Stopped;
  std::unique_ptr<Decoder> dec_;
  VideoFrame last_;
  bool have_last_ = false;
  bool refresh_still_ = false;
  bool use_audio_clock_ = false;
  double base_pos_ = 0, base_wall_ = 0;
  double last_audio_clock_ = 0, last_audio_wall_ = 0;
  double paused_pos_ = 0;
  double gap_end_ = 0;
  double eof_seen_ = -1;
  int consecutive_failures_ = 0;
  bool done_ = false;
  std::string message_;
  std::string log_start_;
  std::string log_path_;
  int64_t frame_counter_ = 0;
  int64_t idle_counter_ = 0;
  double fps_window_start_ = 0;
  int64_t fps_window_frames_ = 0;
  double out_fps_ = 0;
  bool publish_ok_ = true;
  std::vector<uint8_t> scratch_;

  mutable std::mutex status_mu_;
  PlayerStatus status_;
  std::mutex err_mu_;
  std::vector<std::pair<int, std::string>> errors_;
  std::mutex prev_mu_;
  std::vector<uint8_t> prev_nv12_;
  int prev_w_ = 0, prev_h_ = 0;
  int64_t prev_seq_ = 0;
  std::mutex cb_mu_;
  PlayedCallback played_cb_;
  std::thread noise_thread_;
  std::atomic<int> noise_gen_{0};
};

}  // namespace vtc
