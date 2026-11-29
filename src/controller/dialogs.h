#pragma once
#include <windows.h>

#include <string>
#include <utility>
#include <vector>

namespace vtc {

using FileFilter = std::pair<std::wstring, std::wstring>;  // {"Videos", "*.mp4;*.mov"}

std::vector<std::wstring> pick_files(HWND owner, const std::vector<FileFilter>& filters, bool multi);
std::wstring pick_folder(HWND owner);
std::wstring save_file(HWND owner, const std::wstring& default_name, const std::vector<FileFilter>& filters);

}  // namespace vtc
