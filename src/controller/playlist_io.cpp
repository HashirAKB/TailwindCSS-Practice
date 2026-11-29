#include "playlist_io.h"

#include <filesystem>
#include <fstream>

#include "util.h"

namespace vtc {

std::vector<std::wstring> load_m3u8(const std::wstring& file) {
  std::vector<std::wstring> out;
  const std::filesystem::path file_path(file);
  std::ifstream f(file_path);
  std::string line;
  const std::filesystem::path base = file_path.parent_path();
  bool first = true;
  while (std::getline(f, line)) {
    if (first && line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) line.erase(0, 3);
    first = false;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    std::filesystem::path p(utf8_to_wide(line));
    if (p.is_relative()) p = base / p;
    out.push_back(p.wstring());
  }
  return out;
}

bool save_m3u8(const std::wstring& file, const std::vector<std::wstring>& paths) {
  std::ofstream f(std::filesystem::path(file), std::ios::binary);
  if (!f) return false;
  f << "#EXTM3U\n";
  for (auto& p : paths) f << wide_to_utf8(p) << "\n";
  return bool(f);
}

}  // namespace vtc
