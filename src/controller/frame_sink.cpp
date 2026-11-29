#include "frame_sink.h"

#include "log.h"

namespace vtc {

bool SharedFrameSink::open(std::string& error) {
  if (!map_.open_writer()) {
    error = "Cannot open C:\\ProgramData\\VirtualTrainingCamera\\frames.bin for writing (is the camera installed? are permissions OK?)";
    return false;
  }
  writer_ = std::make_unique<FrameWriter>(map_.base());
  writer_->init(GetCurrentProcessId(), 30, 1, now_100ns());
  return true;
}

bool SharedFrameSink::publish(const uint8_t* nv12, uint32_t w, uint32_t h) {
  if (!writer_) return false;
  return writer_->publish(nv12, w, h, now_100ns());
}

}  // namespace vtc
