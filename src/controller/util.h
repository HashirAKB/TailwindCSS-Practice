#pragma once
#include <string>
#include <vector>

namespace vtc {

std::string wide_to_utf8(const std::wstring& w);
std::wstring utf8_to_wide(const std::string& s);
// %APPDATA%\VirtualTrainingCamera (created if missing).
std::wstring appdata_dir();
std::string iso_utc_now();
std::wstring file_name_of(const std::wstring& path);
bool has_video_extension(const std::wstring& path);
// Recursively lists video files under `folder`, sorted.
std::vector<std::wstring> scan_folder(const std::wstring& folder);

}  // namespace vtc
