#pragma once
#include <string>
#include <vector>

namespace vtc {
// m3u8 / m3u (UTF-8). Relative entries are resolved against the playlist's folder.
std::vector<std::wstring> load_m3u8(const std::wstring& file);
bool save_m3u8(const std::wstring& file, const std::vector<std::wstring>& paths);
}  // namespace vtc
