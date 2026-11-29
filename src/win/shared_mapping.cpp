#include "shared_mapping.h"

#include "guids.h"
#include "log.h"

namespace vtc {

int64_t now_100ns() {
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return int64_t(u.QuadPart);
}

bool SharedMapping::map(bool write) {
  const std::wstring path = data_dir() + L"\\" VTC_FRAMES_FILE_NAME;
  if (write) {
    CreateDirectoryW(data_dir().c_str(), nullptr);
    file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  } else {
    file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  }
  if (file_ == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  GetFileSizeEx(file_, &size);
  if (write) {
    if (size.QuadPart < LONGLONG(kTotalSize)) {
      LARGE_INTEGER want;
      want.QuadPart = LONGLONG(kTotalSize);
      if (!SetFilePointerEx(file_, want, nullptr, FILE_BEGIN) || !SetEndOfFile(file_)) {
        log_line("SetEndOfFile failed: %lu", GetLastError());
        close();
        return false;
      }
    }
  } else if (size.QuadPart < LONGLONG(kTotalSize)) {
    close();
    return false;
  }
  map_ = CreateFileMappingW(file_, nullptr, write ? PAGE_READWRITE : PAGE_READONLY, 0, DWORD(kTotalSize), nullptr);
  if (!map_) {
    log_line("CreateFileMapping failed: %lu", GetLastError());
    close();
    return false;
  }
  base_ = MapViewOfFile(map_, write ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, kTotalSize);
  if (!base_) {
    log_line("MapViewOfFile failed: %lu", GetLastError());
    close();
    return false;
  }
  return true;
}

bool SharedMapping::open_writer() { close(); return map(true); }
bool SharedMapping::open_reader() { close(); return map(false); }

void SharedMapping::close() {
  if (base_) UnmapViewOfFile(base_);
  if (map_) CloseHandle(map_);
  if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
  base_ = nullptr;
  map_ = nullptr;
  file_ = INVALID_HANDLE_VALUE;
}

}  // namespace vtc
