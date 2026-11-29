#pragma once
// Shared frame buffer contract between the controller (writer) and the camera DLLs (readers).
// Portable: operates on a raw pointer, contains no OS headers.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vtc {

constexpr uint32_t kMagic = 0x31435456;  // 'VTC1'
constexpr uint32_t kVersion = 1;
constexpr uint32_t kFormatNV12 = 1;
constexpr uint32_t kMaxWidth = 1920;
constexpr uint32_t kMaxHeight = 1080;
constexpr size_t kHeaderSize = 4096;
constexpr size_t kSlotCount = 3;
constexpr size_t kSlotSize = ((size_t(kMaxWidth) * kMaxHeight * 3 / 2) + 4095) / 4096 * 4096;
constexpr size_t kTotalSize = kHeaderSize + kSlotCount * kSlotSize;
// Writer considered gone when its heartbeat is older than this (100 ns units = 2 s).
constexpr int64_t kStaleAfter100ns = 20'000'000;

struct Header {
  uint32_t magic;
  uint32_t version;
  uint32_t width;
  uint32_t height;
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t format;
  uint32_t stride;
  int64_t seq;               // seqlock; odd while metadata is being switched
  uint32_t latest_slot;
  uint32_t writer_pid;
  int64_t frame_index;
  int64_t writer_heartbeat;  // 100 ns UTC (FILETIME) of last publish / touch
};
static_assert(sizeof(Header) <= kHeaderSize, "header must fit in the header page");
static_assert(offsetof(Header, seq) % 8 == 0, "seq must be 8-byte aligned");

inline size_t nv12_size(uint32_t w, uint32_t h) { return size_t(w) * h * 3 / 2; }

class FrameWriter {
 public:
  explicit FrameWriter(void* base) : base_(static_cast<uint8_t*>(base)) {}
  // Initialises the header (does not clear slots). Safe to call on an existing file.
  void init(uint32_t pid, uint32_t fps_num, uint32_t fps_den, int64_t now100ns);
  // Publishes one NV12 frame (w,h even, <= max). Returns false on invalid size.
  bool publish(const uint8_t* nv12, uint32_t w, uint32_t h, int64_t now100ns);
  // Keeps the heartbeat alive without a new frame.
  void touch(int64_t now100ns);
  Header* header() { return reinterpret_cast<Header*>(base_); }

 private:
  uint8_t* slot(uint32_t i) { return base_ + kHeaderSize + size_t(i) * kSlotSize; }
  uint8_t* base_;
};

class FrameReader {
 public:
  explicit FrameReader(const void* base) : base_(static_cast<const uint8_t*>(base)) {}
  struct Info {
    uint32_t width = 0, height = 0;
    int64_t frame_index = 0;
    int64_t heartbeat = 0;
  };
  // False if the header is invalid or no consistent snapshot could be taken.
  // On success `out` holds an NV12 frame of info.width x info.height.
  bool read(std::vector<uint8_t>& out, Info& info) const;
  // Header-only validity check.
  bool valid() const;
  // Returns true if the writer's heartbeat is fresh relative to `now100ns`.
  static bool alive(int64_t heartbeat, int64_t now100ns) {
    return heartbeat != 0 && now100ns - heartbeat < kStaleAfter100ns;
  }

 private:
  const uint8_t* base_;
};

}  // namespace vtc
