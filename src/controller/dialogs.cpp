#include "dialogs.h"

#include <shobjidl.h>

namespace vtc {

namespace {
template <class T>
struct ComPtr {
  T* p = nullptr;
  ~ComPtr() { if (p) p->Release(); }
  T** operator&() { return &p; }
  T* operator->() { return p; }
};
std::wstring item_path(IShellItem* it) {
  PWSTR s = nullptr;
  std::wstring out;
  if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &s)) && s) { out = s; CoTaskMemFree(s); }
  return out;
}
void set_filters(IFileDialog* d, const std::vector<FileFilter>& filters) {
  if (filters.empty()) return;
  std::vector<COMDLG_FILTERSPEC> specs;
  for (auto& f : filters) specs.push_back({f.first.c_str(), f.second.c_str()});
  d->SetFileTypes(UINT(specs.size()), specs.data());
}
}  // namespace

std::vector<std::wstring> pick_files(HWND owner, const std::vector<FileFilter>& filters, bool multi) {
  std::vector<std::wstring> out;
  ComPtr<IFileOpenDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) return out;
  DWORD opts = 0;
  dlg->GetOptions(&opts);
  dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | (multi ? FOS_ALLOWMULTISELECT : 0));
  set_filters(dlg.p, filters);
  if (FAILED(dlg->Show(owner))) return out;
  ComPtr<IShellItemArray> arr;
  if (FAILED(dlg->GetResults(&arr))) return out;
  DWORD n = 0;
  arr->GetCount(&n);
  for (DWORD i = 0; i < n; ++i) {
    ComPtr<IShellItem> it;
    if (SUCCEEDED(arr->GetItemAt(i, &it))) {
      auto p = item_path(it.p);
      if (!p.empty()) out.push_back(p);
    }
  }
  return out;
}

std::wstring pick_folder(HWND owner) {
  ComPtr<IFileOpenDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) return {};
  DWORD opts = 0;
  dlg->GetOptions(&opts);
  dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  if (FAILED(dlg->Show(owner))) return {};
  ComPtr<IShellItem> it;
  if (FAILED(dlg->GetResult(&it))) return {};
  return item_path(it.p);
}

std::wstring save_file(HWND owner, const std::wstring& default_name, const std::vector<FileFilter>& filters) {
  ComPtr<IFileSaveDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) return {};
  set_filters(dlg.p, filters);
  dlg->SetFileName(default_name.c_str());
  dlg->SetDefaultExtension(L"m3u8");
  if (FAILED(dlg->Show(owner))) return {};
  ComPtr<IShellItem> it;
  if (FAILED(dlg->GetResult(&it))) return {};
  return item_path(it.p);
}

}  // namespace vtc
