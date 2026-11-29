#pragma once
#include <memory>
#include <string>

#include "shared_mapping.h"
#include "sinks.h"

namespace vtc {

// Publishes frames into C:\ProgramData\VirtualTrainingCamera\frames.bin for the camera DLLs.
class SharedFrameSink : public IFrameSink {
 public:
  bool open(std::string& error);
  bool publish(const uint8_t* nv12, uint32_t w, uint32_t h) override;

 private:
  SharedMapping map_;
  std::unique_ptr<FrameWriter> writer_;
};

}  // namespace vtc
