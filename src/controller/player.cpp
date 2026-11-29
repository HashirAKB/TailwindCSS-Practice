#include "player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <random>

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif

#include "nv12_scale.h"
#include "shared_frame.h"
#include "test_pattern.h"

namespace vtc {

namespace {

constexpr double kTick = 1.0 / 30.0;

std::string iso_now() {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const std::time_t t = system_clock::to_time_t(now);
  const int ms = int(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char b[96];
  std::snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
  return b;
}

bool wants_video_audio(const PlayerConfig& c) {
  return c.audio_source == AudioSource::VideoAudio || c.audio_source == AudioSource::Both;
}
bool wants_noise(const PlayerConfig& c) {
  return c.audio_source == AudioSource::NoiseFile || c.audio_source == AudioSource::Both;
}

}  // namespace

Player::Player(IFrameSink* sink, IAudioSink* audio) : sink_(sink), audio_(audio) {}

Player::~Player() { shutdown(); }

void Player::start() {
  if (started_.exchange(true)) return;
  thread_ = std::thread([this] { run(); });
}

void Player::shutdown() {
  quit_ = true;
  if (thread_.joinable()) thread_.join();
  if (noise_thread_.joinable()) noise_thread_.join();
  stop_decoder(true);
  started_ = false;
}

void Player::post(Cmd c) {
  std::lock_guard<std::mutex> lk(cmd_mu_);
  cmds_.push_back(std::move(c));
}

void Player::set_config(const PlayerConfig& c) { Cmd m(CmdType::Config); m.cfg = c; post(std::move(m)); }
void Player::set_playlist(std::vector<std::string> p) { Cmd m(CmdType::Playlist); m.paths = std::move(p); post(std::move(m)); }
void Player::play(int index) { Cmd m(CmdType::Play); m.index = index; post(std::move(m)); }
void Player::pause() { post(Cmd(CmdType::Pause)); }
void Player::toggle_pause() { post(Cmd(CmdType::TogglePause)); }
void Player::stop() { post(Cmd(CmdType::Stop)); }
void Player::next() { post(Cmd(CmdType::Next)); }
void Player::prev() { post(Cmd(CmdType::Prev)); }
void Player::seek(double s) { Cmd m(CmdType::Seek); m.value = s; post(std::move(m)); }

void Player::set_noise_file(const std::string& path) {
  if (!audio_) return;
  ++noise_gen_;
  if (noise_thread_.joinable()) noise_thread_.join();
  if (path.empty()) {
    audio_->set_noise(nullptr);
    return;
  }
  const int gen = noise_gen_.load();
  const int rate = audio_->is_open() ? audio_->sample_rate() : 48000;
  noise_thread_ = std::thread([this, path, gen, rate] {
    auto track = std::make_shared<NoiseTrack>();
    std::string err;
    if (decode_audio_file(path, rate, 60.0, *track, err)) {
      if (gen == noise_gen_.load()) audio_->set_noise(track);
    } else {
      std::lock_guard<std::mutex> lk(err_mu_);
      errors_.emplace_back(-1, "Noise file: " + err);
    }
  });
}

PlayerStatus Player::status() const {
  std::lock_guard<std::mutex> lk(status_mu_);
  return status_;
}

std::vector<std::pair<int, std::string>> Player::drain_errors() {
  std::lock_guard<std::mutex> lk(err_mu_);
  auto v = std::move(errors_);
  errors_.clear();
  return v;
}

bool Player::copy_preview(std::vector<uint8_t>& nv12, int& w, int& h, int64_t& last_seen) {
  std::lock_guard<std::mutex> lk(prev_mu_);
  if (prev_seq_ == last_seen || prev_nv12_.empty()) return false;
  nv12 = prev_nv12_;
  w = prev_w_;
  h = prev_h_;
  last_seen = prev_seq_;
  return true;
}

void Player::set_played_callback(PlayedCallback cb) {
  std::lock_guard<std::mutex> lk(cb_mu_);
  played_cb_ = std::move(cb);
}

double Player::now_s() const {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- engine thread ------------------------------------------------------------------------------

void Player::run() {
#ifdef _WIN32
  timeBeginPeriod(1);
#endif
  double next = now_s();
  fps_window_start_ = next;
  while (!quit_) {
    const double now = now_s();
    if (now < next) {
      std::this_thread::sleep_for(std::chrono::duration<double>(std::min(next - now, 0.05)));
      continue;
    }
    next += kTick;
    if (now_s() > next + 0.2) next = now_s();  // fell behind: resync instead of bursting

    std::deque<Cmd> local;
    {
      std::lock_guard<std::mutex> lk(cmd_mu_);
      local.swap(cmds_);
    }
    for (auto& c : local) apply(c);
    tick();
    update_status();
  }
  stop_decoder(true);
#ifdef _WIN32
  timeEndPeriod(1);
#endif
}

void Player::apply_audio_mix() {
  if (audio_) audio_->set_mix(wants_video_audio(cfg_), wants_noise(cfg_), cfg_.video_volume, cfg_.noise_volume);
}

void Player::rebuild_order(int first_index) {
  const int n = int(paths_.size());
  order_.resize(size_t(n));
  for (int i = 0; i < n; ++i) order_[size_t(i)] = i;
  if (cfg_.shuffle && n > 1) {
    std::mt19937 rng{std::random_device{}()};
    std::shuffle(order_.begin(), order_.end(), rng);
    if (first_index >= 0 && first_index < n) {
      auto it = std::find(order_.begin(), order_.end(), first_index);
      std::iter_swap(order_.begin(), it);
    }
  }
  order_pos_ = -1;
  for (int i = 0; i < n; ++i)
    if (order_[size_t(i)] == first_index) order_pos_ = i;
}

void Player::apply(const Cmd& c) {
  switch (c.type) {
    case CmdType::Config: {
      const PlayerConfig old = cfg_;
      cfg_ = c.cfg;
      apply_audio_mix();
      if (old.shuffle != cfg_.shuffle) rebuild_order(cur_);
      const bool restart = old.out_w != cfg_.out_w || old.out_h != cfg_.out_h || old.fit != cfg_.fit ||
                           wants_video_audio(old) != wants_video_audio(cfg_);
      if (restart && dec_ && (state_ == PlayState::Playing || state_ == PlayState::Paused)) restart_current();
      break;
    }
    case CmdType::Playlist: {
      paths_ = c.paths;
      cur_ = -1;
      if (state_ != PlayState::Stopped) {
        for (size_t i = 0; i < paths_.size(); ++i)
          if (paths_[i] == cur_path_) cur_ = int(i);
      }
      rebuild_order(cur_);
      if (paths_.empty() && state_ != PlayState::Stopped) {
        stop_decoder(true);
        state_ = PlayState::Stopped;
        have_last_ = false;
      }
      break;
    }
    case CmdType::Play: {
      done_ = false;
      int index = c.index;
      if (index < 0) {
        if (state_ == PlayState::Paused) {
          const double now = now_s();
          base_pos_ = paused_pos_;
          base_wall_ = now;
          last_audio_wall_ = now;
          state_ = PlayState::Playing;
          if (audio_ && dec_) audio_->set_feed_active(use_audio_clock_);
          break;
        }
        if (state_ != PlayState::Stopped) break;
        if (paths_.empty()) { message_ = "Playlist is empty"; break; }
        rebuild_order(-1);
        index = order_.empty() ? 0 : order_[0];
      }
      if (index >= int(paths_.size())) break;
      if (cfg_.shuffle) rebuild_order(index);
      go_to(index, 0);
      break;
    }
    case CmdType::Pause:
    case CmdType::TogglePause: {
      if (state_ == PlayState::Playing) {
        paused_pos_ = clock();
        state_ = PlayState::Paused;
        if (audio_) audio_->set_feed_active(false);
      } else if (state_ == PlayState::Paused && c.type == CmdType::TogglePause) {
        Cmd p(CmdType::Play);
        p.index = -1;
        apply(p);
      } else if (state_ == PlayState::Stopped && c.type == CmdType::TogglePause) {
        Cmd p(CmdType::Play);
        p.index = -1;
        apply(p);
      }
      break;
    }
    case CmdType::Stop: {
      stop_decoder(true);
      state_ = PlayState::Stopped;
      have_last_ = false;
      done_ = false;
      message_.clear();
      break;
    }
    case CmdType::Next: {
      if (state_ == PlayState::Stopped) break;
      stop_decoder(true);
      advance(true);
      break;
    }
    case CmdType::Prev: {
      if (state_ == PlayState::Stopped || cur_ < 0) break;
      const double pos = state_ == PlayState::Paused ? paused_pos_ : (dec_ ? clock() : 0.0);
      int target = cur_;
      if (pos <= 3.0 && order_pos_ > 0) {
        target = order_[size_t(order_pos_ - 1)];
      } else if (pos <= 3.0 && order_pos_ == 0 && cfg_.repeat == RepeatMode::All && !order_.empty()) {
        target = order_.back();
      }
      stop_decoder(true);
      go_to(target, 0);
      break;
    }
    case CmdType::Seek: {
      if (!dec_ || cur_ < 0 || (state_ != PlayState::Playing && state_ != PlayState::Paused)) break;
      double s = std::max(0.0, c.value);
      const double dur = dec_->duration();
      if (dur > 0.2) s = std::min(s, dur - 0.1);
      const bool paused = state_ == PlayState::Paused;
      stop_decoder(false);
      if (!begin_track(cur_, s)) { on_track_failed(cur_, message_); break; }
      if (paused) {
        state_ = PlayState::Paused;
        paused_pos_ = s;
        refresh_still_ = true;
        if (audio_) audio_->set_feed_active(false);
      }
      break;
    }
  }
}

void Player::restart_current() {
  if (cur_ < 0) return;
  const bool paused = state_ == PlayState::Paused;
  const double pos = paused ? paused_pos_ : clock();
  stop_decoder(false);
  if (!begin_track(cur_, pos)) { on_track_failed(cur_, message_); return; }
  if (paused) {
    state_ = PlayState::Paused;
    paused_pos_ = pos;
    refresh_still_ = true;
    if (audio_) audio_->set_feed_active(false);
  }
}

void Player::go_to(int index, double start_sec) {
  stop_decoder(true);
  cur_ = index;
  cur_path_ = paths_[size_t(index)];
  order_pos_ = -1;
  for (size_t i = 0; i < order_.size(); ++i)
    if (order_[i] == index) order_pos_ = int(i);
  consecutive_failures_ = 0;
  state_ = PlayState::Playing;
  if (!begin_track(index, start_sec)) on_track_failed(index, message_);
}

bool Player::begin_track(int index, double start_sec) {
  DecoderParams p;
  p.path_utf8 = paths_[size_t(index)];
  p.out_w = cfg_.out_w;
  p.out_h = cfg_.out_h;
  p.fit = cfg_.fit;
  p.start_sec = start_sec;
  const bool audio_ok = audio_ && audio_->is_open();
  p.want_audio = audio_ok && wants_video_audio(cfg_);
  p.audio_rate = audio_ok ? audio_->sample_rate() : 48000;
  auto d = std::make_unique<Decoder>(p);
  std::string err;
  if (!d->open(err)) {
    message_ = err;
    return false;
  }
  d->start();
  dec_ = std::move(d);
  use_audio_clock_ = p.want_audio && dec_->has_audio_stream();
  if (audio_) {
    audio_->set_feed(use_audio_clock_ ? dec_->ring() : nullptr);
    audio_->set_feed_active(use_audio_clock_ && state_ == PlayState::Playing);
  }
  const double now = now_s();
  base_pos_ = start_sec;
  base_wall_ = now;
  last_audio_clock_ = start_sec;
  last_audio_wall_ = now;
  eof_seen_ = -1;
  refresh_still_ = false;
  message_.clear();
  log_begin();
  return true;
}

void Player::stop_decoder(bool log) {
  if (log) log_end();
  if (dec_) {
    if (audio_) {
      audio_->set_feed_active(false);
      audio_->set_feed(nullptr);
    }
    dec_->stop();
    dec_.reset();
  }
}

void Player::on_track_failed(int index, const std::string& msg) {
  {
    std::lock_guard<std::mutex> lk(err_mu_);
    errors_.emplace_back(index, msg);
  }
  stop_decoder(false);
  ++consecutive_failures_;
  if (consecutive_failures_ >= int(paths_.size())) {
    state_ = PlayState::Stopped;
    done_ = true;
    message_ = "No playable files in playlist";
    return;
  }
  advance(true);
}

void Player::advance(bool manual) {
  const int n = int(paths_.size());
  if (n == 0) { state_ = PlayState::Stopped; return; }
  int next_idx = cur_;
  if (!manual && cfg_.repeat == RepeatMode::One && cur_ >= 0) {
    next_idx = cur_;
  } else {
    int pos = order_pos_ + 1;
    if (pos >= n) {
      if (cfg_.repeat == RepeatMode::All) {
        if (cfg_.shuffle) rebuild_order(-1);
        pos = 0;
      } else if (manual && state_ != PlayState::Stopped && cur_ >= 0) {
        // manual "next" past the end with repeat off: restart the current item's playback state as stopped
        state_ = PlayState::Stopped;
        have_last_ = false;
        return;
      } else {
        state_ = PlayState::Stopped;
        done_ = true;
        have_last_ = false;
        message_ = "Playlist finished";
        return;
      }
    }
    next_idx = order_[size_t(pos)];
    order_pos_ = pos;
  }
  cur_ = next_idx;
  cur_path_ = paths_[size_t(cur_)];
  if (!manual && cfg_.gap_sec > 0.001) {
    state_ = PlayState::Gap;
    gap_end_ = now_s() + cfg_.gap_sec;
    return;
  }
  state_ = PlayState::Playing;
  if (!begin_track(cur_, 0)) on_track_failed(cur_, message_);
  else consecutive_failures_ = 0;
}

void Player::end_of_track(bool manual) {
  stop_decoder(true);
  advance(manual);
}

double Player::clock() {
  if (!dec_) return 0;
  const double now = now_s();
  if (use_audio_clock_) {
    auto ring = dec_->ring();
    const int rate = audio_ ? std::max(1, audio_->sample_rate()) : 48000;
    const double c = dec_->start_sec() + double(ring->total_read()) / rate;
    const bool audio_over = dec_->eof() && ring->size() == 0;
    if (!audio_over) {
      last_audio_clock_ = c;
      last_audio_wall_ = now;
      return c;
    }
    return last_audio_clock_ + (now - last_audio_wall_);
  }
  return base_pos_ + (now - base_wall_);
}

void Player::log_begin() {
  log_start_ = iso_now();
  log_path_ = cur_ >= 0 && cur_ < int(paths_.size()) ? paths_[size_t(cur_)] : std::string();
}

void Player::log_end() {
  if (log_start_.empty()) return;
  PlayedCallback cb;
  {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb = played_cb_;
  }
  if (cb) cb(log_start_, iso_now(), log_path_);
  log_start_.clear();
}

void Player::tick() {
  switch (state_) {
    case PlayState::Stopped:
      publish_idle();
      break;
    case PlayState::Gap:
      if (now_s() >= gap_end_) {
        state_ = PlayState::Playing;
        if (!begin_track(cur_, 0)) on_track_failed(cur_, message_);
        else consecutive_failures_ = 0;
      }
      publish_black();
      break;
    case PlayState::Paused:
      if (refresh_still_ && dec_) {
        VideoFrame vf;
        if (dec_->take_any_one(vf)) {
          last_ = std::move(vf);
          have_last_ = true;
          refresh_still_ = false;
        }
      }
      publish_last();
      break;
    case PlayState::Playing: {
      if (!dec_) { publish_last(); break; }
      const double c = clock();
      VideoFrame vf;
      if (dec_->take_video(c, vf)) {
        last_ = std::move(vf);
        have_last_ = true;
      }
      if (dec_->eof() && dec_->video_queued() == 0) {
        const double now = now_s();
        if (eof_seen_ < 0) eof_seen_ = now;
        if (dec_->finished() || now - eof_seen_ > 3.0) {
          end_of_track(false);
        }
      }
      publish_last();
      break;
    }
  }
}

void Player::publish_frame(const VideoFrame& f) {
  publish_ok_ = sink_ ? sink_->publish(f.nv12.data(), uint32_t(f.w), uint32_t(f.h)) : true;
  ++frame_counter_;
  ++fps_window_frames_;
  if ((frame_counter_ & 1) == 0) {
    std::lock_guard<std::mutex> lk(prev_mu_);
    prev_nv12_ = f.nv12;
    prev_w_ = f.w;
    prev_h_ = f.h;
    prev_seq_ = frame_counter_;
  }
  const double now = now_s();
  if (now - fps_window_start_ >= 1.0) {
    out_fps_ = double(fps_window_frames_) / (now - fps_window_start_);
    fps_window_start_ = now;
    fps_window_frames_ = 0;
  }
}

void Player::publish_black() {
  VideoFrame f;
  f.w = cfg_.out_w;
  f.h = cfg_.out_h;
  f.nv12.resize(nv12_size(uint32_t(f.w), uint32_t(f.h)));
  fill_black_nv12(f.nv12.data(), uint32_t(f.w), uint32_t(f.h));
  publish_frame(f);
}

void Player::publish_idle() {
  if (!cfg_.idle_test_pattern) { publish_black(); return; }
  VideoFrame f;
  f.w = cfg_.out_w;
  f.h = cfg_.out_h;
  f.nv12.resize(nv12_size(uint32_t(f.w), uint32_t(f.h)));
  render_test_pattern(f.nv12.data(), uint32_t(f.w), uint32_t(f.h), idle_counter_++);
  publish_frame(f);
}

void Player::publish_last() {
  if (have_last_ && !last_.nv12.empty()) publish_frame(last_);
  else publish_black();
}

void Player::update_status() {
  PlayerStatus s;
  s.state = state_;
  s.index = cur_;
  if (state_ == PlayState::Playing && dec_) s.pos = std::max(0.0, clock());
  else if (state_ == PlayState::Paused) s.pos = paused_pos_;
  s.dur = dec_ ? dec_->duration() : 0.0;
  if (s.dur > 0 && s.pos > s.dur) s.pos = s.dur;
  s.out_fps = out_fps_;
  s.frames_published = frame_counter_;
  s.done = done_;
  s.audio_clock = use_audio_clock_;
  s.publish_ok = publish_ok_;
  s.message = message_;
  std::lock_guard<std::mutex> lk(status_mu_);
  status_ = std::move(s);
}

}  // namespace vtc
