#pragma once
#include <cstdint>
#include <vector>

#include "shared_mapping.h"

namespace vtc {

// Reader-side helper shared by both camera DLLs: returns the controller's latest frame scaled to the
// requested size, or the "no signal" card when the controller is not running.
class FrameSource {
 public:
  // Fills `out` with a w x h NV12 frame. Returns true when a live controller frame was used.
  bool get(uint32_t w, uint32_t h, int64_t frame_no, std::vector<uint8_t>& out);

 private:
  SharedMapping map_;
  int64_t last_open_attempt_ = 0;
  bool logged_open_ = false;
  std::vector<uint8_t> src_;
};

}  // namespace vtc
