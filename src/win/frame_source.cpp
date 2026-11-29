#include "frame_source.h"

#include "log.h"
#include "nv12_scale.h"
#include "shared_frame.h"
#include "test_pattern.h"

namespace vtc {

bool FrameSource::get(uint32_t w, uint32_t h, int64_t frame_no, std::vector<uint8_t>& out) {
  out.resize(nv12_size(w, h));
  const int64_t now = now_100ns();
  if (!map_.is_open() && now - last_open_attempt_ > 10'000'000) {  // retry once a second
    last_open_attempt_ = now;
    if (map_.open_reader() && !logged_open_) {
      logged_open_ = true;
      log_line("opened shared frame buffer");
    }
  }
  if (map_.is_open()) {
    FrameReader reader(map_.base());
    FrameReader::Info info;
    if (reader.read(src_, info) && FrameReader::alive(info.heartbeat, now)) {
      if (info.width == w && info.height == h) out = src_;
      else scale_nv12_letterbox(src_.data(), info.width, info.height, out.data(), w, h);
      return true;
    }
  }
  render_no_signal(out.data(), w, h, frame_no);
  return false;
}

}  // namespace vtc
