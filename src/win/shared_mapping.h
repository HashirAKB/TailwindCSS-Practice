#pragma once
#include <windows.h>

#include <cstdint>

#include "shared_frame.h"

namespace vtc {

// RAII mapping of C:\ProgramData\VirtualTrainingCamera\frames.bin.
class SharedMapping {
 public:
  SharedMapping() = default;
  ~SharedMapping() { close(); }
  SharedMapping(const SharedMapping&) = delete;
  SharedMapping& operator=(const SharedMapping&) = delete;

  // Writer: creates the folder/file at full size if needed, maps read/write. Needs write access.
  bool open_writer();
  // Reader: maps read-only; fails (returns false) if the file does not exist yet.
  bool open_reader();
  void close();
  bool is_open() const { return base_ != nullptr; }
  void* base() const { return base_; }

 private:
  bool map(bool write);
  HANDLE file_ = INVALID_HANDLE_VALUE;
  HANDLE map_ = nullptr;
  void* base_ = nullptr;
};

// Current time as FILETIME 100 ns ticks (UTC).
int64_t now_100ns();

}  // namespace vtc
