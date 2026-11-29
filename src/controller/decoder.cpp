#include "decoder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include "nv12_scale.h"

namespace vtc {

namespace {

std::string av_err(int e) {
  char b[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(e, b, sizeof(b));
  return b;
}

int even(double v) {
  int i = int(std::lround(v)) & ~1;
  return i < 2 ? 2 : i;
}

// Rotates a tightly packed NV12 image clockwise by `deg` (90/180/270). dst is (rotated dims).
template <class T>
void rotate_plane(const T* src, int w, int h, T* dst, int deg) {
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      int dx, dy, dw;
      switch (deg) {
        case 90: dx = h - 1 - y; dy = x; dw = h; break;
        case 180: dx = w - 1 - x; dy = h - 1 - y; dw = w; break;
        default: dx = y; dy = w - 1 - x; dw = h; break;  // 270
      }
      dst[size_t(dy) * dw + dx] = src[size_t(y) * w + x];
    }
}

void rotate_nv12(const uint8_t* src, int w, int h, uint8_t* dst, int deg) {
  rotate_plane<uint8_t>(src, w, h, dst, deg);
  const int ow = (deg == 180) ? w : h, oh = (deg == 180) ? h : w;
  rotate_plane<uint16_t>(reinterpret_cast<const uint16_t*>(src + size_t(w) * h), w / 2, h / 2,
                         reinterpret_cast<uint16_t*>(dst + size_t(ow) * oh), deg);
}

// Copies a (cw x ch) window of NV12 `src` (sw x sh) at (sx,sy) into `dst` (dw x dh) at (dx,dy). All even.
void blit_nv12(const uint8_t* src, int sw, int sh, int sx, int sy, uint8_t* dst, int dw, int dh, int dx, int dy,
               int cw, int ch) {
  for (int y = 0; y < ch; ++y)
    std::memcpy(dst + size_t(dy + y) * dw + dx, src + size_t(sy + y) * sw + sx, size_t(cw));
  const uint8_t* suv = src + size_t(sw) * sh;
  uint8_t* duv = dst + size_t(dw) * dh;
  for (int y = 0; y < ch / 2; ++y)
    std::memcpy(duv + size_t(dy / 2 + y) * dw + dx, suv + size_t(sy / 2 + y) * sw + sx, size_t(cw));
}

int rotation_of(AVStream* st) {
  const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data,
                                                       AV_PKT_DATA_DISPLAYMATRIX);
  if (!sd || sd->size < 9 * sizeof(int32_t)) return 0;
  const double theta = av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
  if (std::isnan(theta)) return 0;
  int cw = ((int(std::lround(-theta)) % 360) + 360) % 360;
  cw = (cw + 45) / 90 * 90 % 360;
  return cw;
}

}  // namespace

bool probe_media(const std::string& path, MediaInfo& info, std::string& error) {
  AVFormatContext* fmt = nullptr;
  int r = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
  if (r < 0) { error = av_err(r); return false; }
  r = avformat_find_stream_info(fmt, nullptr);
  if (r < 0) { error = av_err(r); avformat_close_input(&fmt); return false; }
  const int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  const int a = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (v < 0) { error = "no video stream"; avformat_close_input(&fmt); return false; }
  info.width = fmt->streams[v]->codecpar->width;
  info.height = fmt->streams[v]->codecpar->height;
  const int rot = rotation_of(fmt->streams[v]);
  if (rot == 90 || rot == 270) std::swap(info.width, info.height);
  info.has_audio = a >= 0;
  info.duration = fmt->duration > 0 ? double(fmt->duration) / AV_TIME_BASE : 0;
  avformat_close_input(&fmt);
  return true;
}

bool decode_audio_file(const std::string& path, int rate, double max_seconds, NoiseTrack& out, std::string& error) {
  AVFormatContext* fmt = nullptr;
  int r = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
  if (r < 0) { error = av_err(r); return false; }
  avformat_find_stream_info(fmt, nullptr);
  const int a = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (a < 0) { error = "no audio stream"; avformat_close_input(&fmt); return false; }
  const AVCodec* codec = avcodec_find_decoder(fmt->streams[a]->codecpar->codec_id);
  AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
  if (!ctx || avcodec_parameters_to_context(ctx, fmt->streams[a]->codecpar) < 0 || avcodec_open2(ctx, codec, nullptr) < 0) {
    error = "cannot open audio decoder";
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return false;
  }
  SwrContext* swr = nullptr;
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  AVPacket* pkt = av_packet_alloc();
  AVFrame* fr = av_frame_alloc();
  const size_t max_frames = size_t(max_seconds * rate);
  out.samples.clear();
  std::vector<float> tmp;
  auto convert = [&](AVFrame* f) {
    if (!swr) {
      if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_FLT, rate, &f->ch_layout, AVSampleFormat(f->format),
                              f->sample_rate, 0, nullptr) < 0 || swr_init(swr) < 0)
        return;
    }
    const int cap = int(av_rescale_rnd(swr_get_delay(swr, f->sample_rate) + f->nb_samples, rate, f->sample_rate, AV_ROUND_UP)) + 32;
    tmp.resize(size_t(cap) * 2);
    uint8_t* o[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
    const int n = swr_convert(swr, o, cap, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
    if (n > 0 && out.frames() < max_frames) {
      const size_t take = std::min<size_t>(size_t(n), max_frames - out.frames());
      out.samples.insert(out.samples.end(), tmp.begin(), tmp.begin() + take * 2);
    }
  };
  while (out.frames() < max_frames && av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == a && avcodec_send_packet(ctx, pkt) >= 0)
      while (avcodec_receive_frame(ctx, fr) >= 0) { convert(fr); av_frame_unref(fr); }
    av_packet_unref(pkt);
  }
  av_frame_free(&fr);
  av_packet_free(&pkt);
  swr_free(&swr);
  avcodec_free_context(&ctx);
  avformat_close_input(&fmt);
  if (out.frames() == 0) { error = "no audio decoded"; return false; }
  return true;
}

// ---------------------------------------------------------------------------------------------------

Decoder::Decoder(DecoderParams p) : params_(std::move(p)) {
  const size_t frame_bytes = size_t(params_.out_w) * params_.out_h * 3 / 2;
  hard_cap_ = std::max<size_t>(12, (96u << 20) / frame_bytes);
  soft_cap_ = std::max<size_t>(8, std::min<size_t>(hard_cap_ / 2, 24));
  ring_ = std::make_shared<AudioRing>(size_t(params_.audio_rate) * 2);
}

Decoder::~Decoder() {
  stop();
  if (sws_) sws_freeContext(sws_);
  if (swr_) swr_free(&swr_);
  if (video_ctx_) avcodec_free_context(&video_ctx_);
  if (audio_ctx_) avcodec_free_context(&audio_ctx_);
  if (fmt_) avformat_close_input(&fmt_);
}

bool Decoder::open(std::string& error) {
  int r = avformat_open_input(&fmt_, params_.path_utf8.c_str(), nullptr, nullptr);
  if (r < 0) { error = av_err(r); return false; }
  r = avformat_find_stream_info(fmt_, nullptr);
  if (r < 0) { error = av_err(r); return false; }
  vidx_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (vidx_ < 0) { error = "no video stream"; return false; }
  AVStream* vs = fmt_->streams[vidx_];
  const AVCodec* vc = avcodec_find_decoder(vs->codecpar->codec_id);
  if (!vc) { error = "unsupported video codec"; return false; }
  video_ctx_ = avcodec_alloc_context3(vc);
  avcodec_parameters_to_context(video_ctx_, vs->codecpar);
  video_ctx_->thread_count = 0;
  video_ctx_->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
  r = avcodec_open2(video_ctx_, vc, nullptr);
  if (r < 0) { error = "video decoder: " + av_err(r); return false; }
  rotation_cw_ = rotation_of(vs);
  if (vs->avg_frame_rate.num > 0 && vs->avg_frame_rate.den > 0) frame_dur_ = 1.0 / av_q2d(vs->avg_frame_rate);

  if (params_.want_audio) {
    aidx_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (aidx_ >= 0) {
      const AVCodec* ac = avcodec_find_decoder(fmt_->streams[aidx_]->codecpar->codec_id);
      if (ac) {
        audio_ctx_ = avcodec_alloc_context3(ac);
        avcodec_parameters_to_context(audio_ctx_, fmt_->streams[aidx_]->codecpar);
        if (avcodec_open2(audio_ctx_, ac, nullptr) < 0) avcodec_free_context(&audio_ctx_);
      }
    }
  }
  if (!audio_ctx_) { aidx_ = -1; audio_done_ = true; }

  container_start_ = fmt_->start_time != AV_NOPTS_VALUE ? double(fmt_->start_time) / AV_TIME_BASE : 0.0;
  duration_ = fmt_->duration > 0 ? double(fmt_->duration) / AV_TIME_BASE : 0.0;

  if (params_.start_sec > 0.05) {
    const int64_t ts = int64_t((container_start_ + params_.start_sec) * AV_TIME_BASE);
    if (av_seek_frame(fmt_, -1, ts, AVSEEK_FLAG_BACKWARD) >= 0) {
      avcodec_flush_buffers(video_ctx_);
      if (audio_ctx_) avcodec_flush_buffers(audio_ctx_);
      seeking_ = true;
    }
  }
  return true;
}

void Decoder::start() { thread_ = std::thread([this] { run(); }); }

void Decoder::stop() {
  stop_ = true;
  if (thread_.joinable()) thread_.join();
}

bool Decoder::finished() const {
  if (!eof_.load()) return false;
  {
    std::lock_guard<std::mutex> lk(vmu_);
    if (!vq_.empty()) return false;
  }
  return !audio_ctx_ || ring_->size() == 0;
}

size_t Decoder::video_queued() const {
  std::lock_guard<std::mutex> lk(vmu_);
  return vq_.size();
}

bool Decoder::take_any_one(VideoFrame& out) {
  std::lock_guard<std::mutex> lk(vmu_);
  if (vq_.empty()) return false;
  out = std::move(vq_.front());
  vq_.pop_front();
  return true;
}

bool Decoder::take_video(double clock, VideoFrame& out) {
  std::lock_guard<std::mutex> lk(vmu_);
  bool got = false;
  while (!vq_.empty() && vq_.front().pts <= clock) {
    out = std::move(vq_.front());
    vq_.pop_front();
    got = true;
  }
  return got;
}

bool Decoder::should_wait() {
  size_t vq;
  {
    std::lock_guard<std::mutex> lk(vmu_);
    vq = vq_.size();
  }
  if (vq >= hard_cap_) return true;
  if (vq < soft_cap_) return false;
  if (!audio_ctx_) return true;
  return ring_->free_frames() < size_t(params_.audio_rate) / 10;  // audio also well stocked
}

void Decoder::run() {
  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  while (!stop_) {
    if (should_wait()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
      continue;
    }
    const int r = av_read_frame(fmt_, pkt);
    if (r < 0) break;
    if (pkt->stream_index == vidx_) {
      if (avcodec_send_packet(video_ctx_, pkt) >= 0) drain_video(video_ctx_, frame);
    } else if (pkt->stream_index == aidx_ && audio_ctx_) {
      if (avcodec_send_packet(audio_ctx_, pkt) >= 0) drain_audio(audio_ctx_, frame);
    }
    av_packet_unref(pkt);
  }
  if (!stop_) {
    avcodec_send_packet(video_ctx_, nullptr);
    drain_video(video_ctx_, frame);
    if (audio_ctx_) {
      avcodec_send_packet(audio_ctx_, nullptr);
      drain_audio(audio_ctx_, frame);
      if (swr_) {  // flush resampler tail
        std::vector<float> tmp(size_t(params_.audio_rate) * 2);
        uint8_t* o[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
        const int n = swr_convert(swr_, o, params_.audio_rate, nullptr, 0);
        if (n > 0) push_audio(tmp.data(), size_t(n));
      }
    }
  }
  av_frame_free(&frame);
  av_packet_free(&pkt);
  eof_ = true;
}

void Decoder::drain_video(AVCodecContext* ctx, AVFrame* f) {
  while (!stop_ && avcodec_receive_frame(ctx, f) >= 0) {
    handle_video(f);
    av_frame_unref(f);
  }
}
void Decoder::drain_audio(AVCodecContext* ctx, AVFrame* f) {
  while (!stop_ && avcodec_receive_frame(ctx, f) >= 0) {
    handle_audio(f);
    av_frame_unref(f);
  }
}

void Decoder::handle_video(AVFrame* f) {
  AVStream* vs = fmt_->streams[vidx_];
  double pts;
  const int64_t ts = f->best_effort_timestamp;
  if (ts == AV_NOPTS_VALUE) pts = last_pts_ + frame_dur_;
  else pts = double(ts) * av_q2d(vs->time_base) - container_start_;
  last_pts_ = pts;
  if (seeking_ && pts < params_.start_sec - 0.0005) return;
  seeking_ = false;

  // Display geometry
  const bool swap_wh = (rotation_cw_ == 90 || rotation_cw_ == 270);
  const int sw = f->width, sh = f->height;
  const double dispw = swap_wh ? sh : sw, disph = swap_wh ? sw : sh;
  const int ow = params_.out_w, oh = params_.out_h;
  int fit_w = ow, fit_h = oh;
  if (params_.fit == FitMode::Letterbox) {
    const double s = std::min(ow / dispw, oh / disph);
    fit_w = std::min(ow, even(dispw * s));
    fit_h = std::min(oh, even(disph * s));
  } else if (params_.fit == FitMode::Crop) {
    const double s = std::max(ow / dispw, oh / disph);
    fit_w = std::max(ow, even(dispw * s + 1));
    fit_h = std::max(oh, even(disph * s + 1));
  }
  const int tw = swap_wh ? fit_h : fit_w, th = swap_wh ? fit_w : fit_h;  // sws target before rotation

  // (Re)create the scaler when the source changes.
  if (!sws_ || sws_src_w_ != sw || sws_src_h_ != sh || sws_src_fmt_ != f->format || sws_src_cs_ != int(f->colorspace) ||
      sws_src_range_ != int(f->color_range) || sws_dst_w_ != tw || sws_dst_h_ != th) {
    if (sws_) sws_freeContext(sws_);
    sws_ = sws_getContext(sw, sh, AVPixelFormat(f->format), tw, th, AV_PIX_FMT_NV12, SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!sws_) return;
    const bool full = f->color_range == AVCOL_RANGE_JPEG;
    const bool bt709 = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && sh >= 720);
    const int* src_coef = sws_getCoefficients(bt709 ? SWS_CS_ITU709 : SWS_CS_ITU601);
    const int* dst_coef = sws_getCoefficients(SWS_CS_ITU601);  // output is BT.601 limited
    sws_setColorspaceDetails(sws_, src_coef, full ? 1 : 0, dst_coef, 0, 0, 1 << 16, 1 << 16);
    sws_src_w_ = sw; sws_src_h_ = sh; sws_src_fmt_ = f->format; sws_src_cs_ = int(f->colorspace);
    sws_src_range_ = int(f->color_range); sws_dst_w_ = tw; sws_dst_h_ = th;
  }
  std::vector<uint8_t> scaled(size_t(tw) * th * 3 / 2);
  uint8_t* dst[4] = {scaled.data(), scaled.data() + size_t(tw) * th, nullptr, nullptr};
  int dst_stride[4] = {tw, tw, 0, 0};
  sws_scale(sws_, f->data, f->linesize, 0, sh, dst, dst_stride);

  const uint8_t* img = scaled.data();
  std::vector<uint8_t> rotated;
  if (rotation_cw_ != 0) {
    rotated.resize(scaled.size());
    rotate_nv12(scaled.data(), tw, th, rotated.data(), rotation_cw_);
    img = rotated.data();
  }
  // img is fit_w x fit_h now.
  VideoFrame vf;
  vf.pts = pts;
  vf.w = ow;
  vf.h = oh;
  vf.nv12.resize(size_t(ow) * oh * 3 / 2);
  if (fit_w == ow && fit_h == oh) {
    std::memcpy(vf.nv12.data(), img, vf.nv12.size());
  } else if (params_.fit == FitMode::Crop) {
    blit_nv12(img, fit_w, fit_h, ((fit_w - ow) / 2) & ~1, ((fit_h - oh) / 2) & ~1, vf.nv12.data(), ow, oh, 0, 0, ow, oh);
  } else {  // letterbox
    fill_black_nv12(vf.nv12.data(), uint32_t(ow), uint32_t(oh));
    blit_nv12(img, fit_w, fit_h, 0, 0, vf.nv12.data(), ow, oh, ((ow - fit_w) / 2) & ~1, ((oh - fit_h) / 2) & ~1, fit_w, fit_h);
  }
  {
    std::lock_guard<std::mutex> lk(vmu_);
    vq_.push_back(std::move(vf));
  }
}

void Decoder::handle_audio(AVFrame* f) {
  AVStream* as = fmt_->streams[aidx_];
  if (seeking_ || params_.start_sec > 0.05) {
    // drop audio that ends before the requested start
    if (f->pts != AV_NOPTS_VALUE) {
      const double end = (double(f->pts) + double(f->nb_samples) * as->time_base.den / std::max(1, f->sample_rate) / std::max(1, as->time_base.num)) *
                             av_q2d(as->time_base) - container_start_;
      if (end < params_.start_sec) return;
    }
  }
  if (!swr_) {
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    if (swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLT, params_.audio_rate, &f->ch_layout, AVSampleFormat(f->format),
                            f->sample_rate, 0, nullptr) < 0 || swr_init(swr_) < 0) {
      if (swr_) swr_free(&swr_);
      return;
    }
  }
  const int cap = int(av_rescale_rnd(swr_get_delay(swr_, f->sample_rate) + f->nb_samples, params_.audio_rate, f->sample_rate, AV_ROUND_UP)) + 32;
  std::vector<float> tmp(size_t(cap) * 2);
  uint8_t* o[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
  const int n = swr_convert(swr_, o, cap, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
  if (n > 0) push_audio(tmp.data(), size_t(n));
}

void Decoder::push_audio(const float* data, size_t frames) {
  size_t done = 0;
  while (done < frames && !stop_) {
    done += ring_->write(data + done * 2, frames - done);
    if (done < frames) std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
}

}  // namespace vtc
