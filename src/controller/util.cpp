#include "util.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <filesystem>

namespace vtc {

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring utf8_to_wide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

std::wstring appdata_dir() {
  wchar_t buf[MAX_PATH] = {};
  const DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
  std::wstring base = (n > 0 && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L".");
  std::wstring dir = base + L"\\VirtualTrainingCamera";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

std::string iso_utc_now() {
  SYSTEMTIME st;
  GetSystemTime(&st);
  char b[40];
  snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
           st.wSecond, st.wMilliseconds);
  return b;
}

std::wstring file_name_of(const std::wstring& path) {
  const size_t p = path.find_last_of(L"\\/");
  return p == std::wstring::npos ? path : path.substr(p + 1);
}

bool has_video_extension(const std::wstring& path) {
  const size_t dot = path.find_last_of(L'.');
  if (dot == std::wstring::npos) return false;
  std::wstring ext = path.substr(dot);
  for (auto& c : ext) c = wchar_t(std::towlower(c));
  static const wchar_t* kExts[] = {L".mp4", L".mov", L".mkv", L".avi", L".webm", L".m4v", L".wmv"};
  for (auto* e : kExts)
    if (ext == e) return true;
  return false;
}

std::vector<std::wstring> scan_folder(const std::wstring& folder) {
  namespace fs = std::filesystem;
  std::vector<std::wstring> out;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec) && has_video_extension(it->path().wstring())) out.push_back(it->path().wstring());
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace vtc
