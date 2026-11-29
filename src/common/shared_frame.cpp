#include "shared_frame.h"

#include <atomic>
#include <cstring>

namespace vtc {

namespace {
template <class T>
T load_acq(const T& v) {
  return std::atomic_ref<T>(const_cast<T&>(v)).load(std::memory_order_acquire);
}
template <class T>
void store_rel(T& v, T x) {
  std::atomic_ref<T>(v).store(x, std::memory_order_release);
}
}  // namespace

void FrameWriter::init(uint32_t pid, uint32_t fps_num, uint32_t fps_den, int64_t now100ns) {
  Header* h = header();
  h->version = kVersion;
  h->width = 1280;
  h->height = 720;
  h->fps_num = fps_num;
  h->fps_den = fps_den;
  h->format = kFormatNV12;
  h->stride = 1280;
  h->writer_pid = pid;
  store_rel<int64_t>(h->writer_heartbeat, now100ns);
  store_rel<uint32_t>(h->magic, kMagic);  // magic last: readers ignore the file until valid
}

bool FrameWriter::publish(const uint8_t* nv12, uint32_t w, uint32_t h, int64_t now100ns) {
  if (!nv12 || w == 0 || h == 0 || (w & 1) || (h & 1) || w > kMaxWidth || h > kMaxHeight) return false;
  Header* hd = header();
  const uint32_t next = (hd->latest_slot + 1) % kSlotCount;
  std::memcpy(slot(next), nv12, nv12_size(w, h));  // not the slot readers use right now
  const int64_t s = hd->seq;
  store_rel<int64_t>(hd->seq, s + 1);              // odd: metadata switching
  std::atomic_thread_fence(std::memory_order_seq_cst);
  hd->width = w;
  hd->height = h;
  hd->stride = w;
  hd->latest_slot = next;
  hd->frame_index = hd->frame_index + 1;
  store_rel<int64_t>(hd->writer_heartbeat, now100ns);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  store_rel<int64_t>(hd->seq, s + 2);              // even: consistent
  return true;
}

void FrameWriter::touch(int64_t now100ns) {
  store_rel<int64_t>(header()->writer_heartbeat, now100ns);
}

bool FrameReader::valid() const {
  const Header* h = reinterpret_cast<const Header*>(base_);
  return load_acq<uint32_t>(h->magic) == kMagic && h->version == kVersion && h->format == kFormatNV12;
}

bool FrameReader::read(std::vector<uint8_t>& out, Info& info) const {
  if (!valid()) return false;
  const Header* h = reinterpret_cast<const Header*>(base_);
  for (int attempt = 0; attempt < 3; ++attempt) {
    const int64_t s1 = load_acq<int64_t>(h->seq);
    if (s1 & 1) continue;
    const uint32_t sl = h->latest_slot % kSlotCount;
    const uint32_t w = h->width, ht = h->height;
    const int64_t fi = h->frame_index;
    const int64_t hb = load_acq<int64_t>(h->writer_heartbeat);
    if (w == 0 || ht == 0 || w > kMaxWidth || ht > kMaxHeight || (w & 1) || (ht & 1)) return false;
    out.resize(nv12_size(w, ht));
    std::memcpy(out.data(), base_ + kHeaderSize + size_t(sl) * kSlotSize, out.size());
    std::atomic_thread_fence(std::memory_order_acquire);
    const int64_t s2 = load_acq<int64_t>(h->seq);
    if (s1 != s2) continue;
    info.width = w;
    info.height = ht;
    info.frame_index = fi;
    info.heartbeat = hb;
    return true;
  }
  return false;
}

}  // namespace vtc
