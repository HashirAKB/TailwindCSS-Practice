#include "log.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

#include "guids.h"

namespace vtc {

namespace {
std::mutex g_mu;
std::wstring g_path;
std::string g_module = "vtc";
}  // namespace

std::wstring data_dir() {
  wchar_t buf[MAX_PATH] = {};
  DWORD n = GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH);
  std::wstring base = (n > 0 && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L"C:\\ProgramData");
  return base + L"\\" VTC_DATA_DIR_NAME;
}

void log_init(const char* module_name) {
  std::lock_guard<std::mutex> lk(g_mu);
  g_module = module_name;
  const std::wstring dir = data_dir() + L"\\logs";
  CreateDirectoryW(data_dir().c_str(), nullptr);
  CreateDirectoryW(dir.c_str(), nullptr);
  std::wstring name(g_module.begin(), g_module.end());
  g_path = dir + L"\\" + name + L".log";
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (GetFileAttributesExW(g_path.c_str(), GetFileExInfoStandard, &fad) && fad.nFileSizeLow > 1024 * 1024) {
    MoveFileExW(g_path.c_str(), (g_path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
  }
}

void log_line(const char* fmt, ...) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_path.empty()) return;
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
  va_end(ap);
  SYSTEMTIME st;
  GetSystemTime(&st);
  char line[1200];
  const int n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d.%03d [%lu] %s\r\n",
                            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                            GetCurrentProcessId(), msg);
  HANDLE h = CreateFileW(g_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD w;
  if (n > 0) WriteFile(h, line, DWORD(n), &w, nullptr);
  CloseHandle(h);
}

}  // namespace vtc
