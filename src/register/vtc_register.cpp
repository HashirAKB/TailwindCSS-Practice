// vtc_register: installs/removes the Windows 11 system-wide virtual camera and diagnoses visibility.
//
//   vtc_register install     create + start the MF virtual camera (Windows 11, needs admin)
//   vtc_register uninstall   remove it
//   vtc_register check [--mf] [--ds]   list cameras per API; exit 0 if "Virtual Training Camera" is visible
//   vtc_register list        just list cameras
#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mfvirtualcamera.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "guids.h"

namespace {

using PfnCreateVirtualCamera = HRESULT(WINAPI*)(MFVirtualCameraType, MFVirtualCameraLifetime, MFVirtualCameraAccess,
                                                PCWSTR, PCWSTR, const GUID*, ULONG, IMFVirtualCamera**);

constexpr GUID kCategoryVideoCamera = {0xe5323777, 0xf976, 0x4f5b, {0x9b, 0x55, 0xb9, 0x46, 0x99, 0xc4, 0x6e, 0x44}};

bool is_windows_11() {
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  OSVERSIONINFOW v{};
  v.dwOSVersionInfoSize = sizeof(v);
  if (fn && fn(&v) == 0) return v.dwBuildNumber >= 22000;
  return false;
}

HRESULT create_camera(IMFVirtualCamera** out) {
  HMODULE m = LoadLibraryW(L"mfsensorgroup.dll");
  if (!m) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
  auto fn = reinterpret_cast<PfnCreateVirtualCamera>(GetProcAddress(m, "MFCreateVirtualCamera"));
  if (!fn) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
  const GUID cats[] = {kCategoryVideoCamera};
  return fn(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_System, MFVirtualCameraAccess_AllUsers,
            VTC_CAMERA_NAME, L"" VTC_CLSID_MF_STR, cats, 1, out);
}

int cmd_install() {
  if (!is_windows_11()) {
    std::puts("Media Foundation virtual camera needs Windows 11 (build 22000+); skipping (DirectShow camera is used instead).");
    return 0;
  }
  IMFVirtualCamera* cam = nullptr;
  HRESULT hr = create_camera(&cam);
  if (FAILED(hr)) { std::fprintf(stderr, "MFCreateVirtualCamera failed: 0x%08lx\n", hr); return 1; }
  hr = cam->Start(nullptr);
  if (FAILED(hr)) { std::fprintf(stderr, "IMFVirtualCamera::Start failed: 0x%08lx\n", hr); cam->Release(); return 1; }
  std::puts("Virtual camera installed and started.");
  cam->Release();  // lifetime is System: it persists after this process exits
  return 0;
}

int cmd_uninstall() {
  if (!is_windows_11()) return 0;
  IMFVirtualCamera* cam = nullptr;
  HRESULT hr = create_camera(&cam);
  if (FAILED(hr)) { std::fprintf(stderr, "MFCreateVirtualCamera failed: 0x%08lx\n", hr); return 1; }
  hr = cam->Remove();
  cam->Release();
  if (FAILED(hr)) { std::fprintf(stderr, "Remove failed: 0x%08lx\n", hr); return 1; }
  std::puts("Virtual camera removed.");
  return 0;
}

std::vector<std::wstring> list_mf() {
  std::vector<std::wstring> names;
  IMFAttributes* attrs = nullptr;
  if (FAILED(MFCreateAttributes(&attrs, 1))) return names;
  attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
  IMFActivate** devs = nullptr;
  UINT32 n = 0;
  if (SUCCEEDED(MFEnumDeviceSources(attrs, &devs, &n))) {
    for (UINT32 i = 0; i < n; ++i) {
      WCHAR* name = nullptr;
      UINT32 len = 0;
      if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) {
        names.emplace_back(name);
        CoTaskMemFree(name);
      }
      devs[i]->Release();
    }
    CoTaskMemFree(devs);
  }
  attrs->Release();
  return names;
}

std::vector<std::wstring> list_ds() {
  std::vector<std::wstring> names;
  ICreateDevEnum* dev = nullptr;
  if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum,
                              reinterpret_cast<void**>(&dev))))
    return names;
  IEnumMoniker* en = nullptr;
  if (dev->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &en, 0) == S_OK) {
    IMoniker* mon = nullptr;
    while (en->Next(1, &mon, nullptr) == S_OK) {
      IPropertyBag* bag = nullptr;
      if (SUCCEEDED(mon->BindToStorage(nullptr, nullptr, IID_IPropertyBag, reinterpret_cast<void**>(&bag)))) {
        VARIANT v;
        VariantInit(&v);
        if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR) names.emplace_back(v.bstrVal);
        VariantClear(&v);
        bag->Release();
      }
      mon->Release();
    }
    en->Release();
  }
  dev->Release();
  return names;
}

bool has_ours(const std::vector<std::wstring>& v) {
  for (auto& s : v)
    if (s.find(VTC_CAMERA_NAME) == 0) return true;
  return false;
}

void print_list(const wchar_t* title, const std::vector<std::wstring>& v) {
  std::wprintf(L"%s (%zu):\n", title, v.size());
  for (auto& s : v) std::wprintf(L"  - %s\n", s.c_str());
}

int cmd_check(bool want_mf, bool want_ds, bool quiet_list) {
  int rc = 0;
  if (want_mf) {
    auto v = list_mf();
    if (!quiet_list) print_list(L"Media Foundation cameras", v);
    const bool ok = has_ours(v);
    std::wprintf(L"MF: %s\n", ok ? L"Virtual Training Camera VISIBLE" : L"Virtual Training Camera NOT visible");
    if (!ok) rc = 1;
  }
  if (want_ds) {
    auto v = list_ds();
    if (!quiet_list) print_list(L"DirectShow cameras", v);
    const bool ok = has_ours(v);
    std::wprintf(L"DS: %s\n", ok ? L"Virtual Training Camera VISIBLE" : L"Virtual Training Camera NOT visible");
    if (!ok) rc = 1;
  }
  return rc;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  MFStartup(MF_VERSION);
  const std::wstring cmd = argc > 1 ? argv[1] : L"";
  int rc = 0;
  if (cmd == L"install") rc = cmd_install();
  else if (cmd == L"uninstall") rc = cmd_uninstall();
  else if (cmd == L"regdll" || cmd == L"unregdll") {
    // Diagnostic: load a camera DLL and call DllRegisterServer / DllUnregisterServer directly.
    if (argc < 3) { std::puts("usage: vtc_register regdll <dll> [suffix]"); rc = 2; }
    else {
      HMODULE m = LoadLibraryW(argv[2]);
      if (!m) { std::fprintf(stderr, "LoadLibrary failed: %lu\n", GetLastError()); rc = 1; }
      else {
        using Fn = HRESULT(STDAPICALLTYPE*)();
        using InstallFn = HRESULT(STDAPICALLTYPE*)(BOOL, PCWSTR);
        auto fn = reinterpret_cast<Fn>(GetProcAddress(m, cmd == L"regdll" ? "DllRegisterServer" : "DllUnregisterServer"));
        const HRESULT hr = fn ? fn() : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
        std::printf("%s -> 0x%08lx\n", cmd == L"regdll" ? "DllRegisterServer" : "DllUnregisterServer", hr);
        rc = FAILED(hr) ? 1 : 0;
        if (rc == 0 && cmd == L"regdll" && argc >= 4) {
          auto inst = reinterpret_cast<InstallFn>(GetProcAddress(m, "DllInstall"));
          const HRESULT h2 = inst ? inst(TRUE, argv[3]) : E_NOTIMPL;
          std::printf("DllInstall(%ls) -> 0x%08lx\n", argv[3], h2);
          rc = FAILED(h2) ? 1 : 0;
        }
        FreeLibrary(m);
      }
    }
  }
  else if (cmd == L"list") { cmd_check(true, true, false); rc = 0; }
  else if (cmd == L"check") {
    bool mf = false, ds = false;
    for (int i = 2; i < argc; ++i) {
      if (!wcscmp(argv[i], L"--mf")) mf = true;
      if (!wcscmp(argv[i], L"--ds")) ds = true;
    }
    if (!mf && !ds) { mf = is_windows_11(); ds = true; }
    rc = cmd_check(mf, ds, false);
  } else {
    std::puts("usage: vtc_register install | uninstall | list | check [--mf] [--ds] | regdll <dll> [suffix] | unregdll <dll>");
    rc = 2;
  }
  MFShutdown();
  CoUninitialize();
  return rc;
}
