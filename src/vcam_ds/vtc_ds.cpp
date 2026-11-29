// Virtual Training Camera - DirectShow source filter (x64 and x86).
// Reads NV12 frames from the shared frame buffer and presents them as a capture device.
#include <windows.h>
#include <streams.h>
#include <olectl.h>
#include <dvdmedia.h>

#include <algorithm>
#include <cstdlib>
#include <vector>

#include "convert.h"
#include "guids.h"
#include "guids_win.h"
#include "frame_source.h"
#include "log.h"
#include "nv12_scale.h"
#include "shared_mapping.h"
#include "test_pattern.h"

using namespace vtc;

namespace {

constexpr REFERENCE_TIME kFrameDuration = 333333;  // 30 fps

// Local copies of GUIDs/constants so we do not depend on which SDK header/lib defines them.
constexpr GUID kSubYUY2 = {0x32595559, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubNV12 = {0x3231564e, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubRGB24 = {0xe436eb7d, 0x524f, 0x11ce, {0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
constexpr GUID kPropSetPin = {0x9b00f101, 0x1567, 0x11d1, {0xb3, 0xf1, 0x00, 0xaa, 0x00, 0x37, 0x61, 0xc5}};
constexpr DWORD kPropPinCategory = 0;
constexpr DWORD kSupportGet = 1;

struct Fmt {
  uint32_t w, h;
  const GUID* subtype;
  WORD bpp;
  DWORD compression;
};

std::vector<Fmt> make_formats() {
  std::vector<Fmt> v;
  const uint32_t sizes[][2] = {{1280, 720}, {1920, 1080}, {640, 480}};
  struct Px { const GUID* g; WORD bpp; DWORD comp; };
  const Px px[] = {{&kSubYUY2, 16, MAKEFOURCC('Y', 'U', 'Y', '2')},
                   {&kSubNV12, 12, MAKEFOURCC('N', 'V', '1', '2')},
                   {&kSubRGB24, 24, BI_RGB}};
  for (auto& s : sizes)
    for (auto& p : px) v.push_back({s[0], s[1], p.g, p.bpp, p.comp});
  return v;
}
const std::vector<Fmt>& formats() {
  static const std::vector<Fmt> f = make_formats();
  return f;
}

uint32_t stride_of(const Fmt& f) {
  if (*f.subtype == kSubRGB24) return (f.w * 3 + 3) & ~3u;
  if (*f.subtype == kSubYUY2) return f.w * 2;
  return f.w;  // NV12
}
DWORD image_size(const Fmt& f) {
  if (*f.subtype == kSubNV12) return f.w * f.h * 3 / 2;
  return stride_of(f) * f.h;
}

void fill_media_type(CMediaType& mt, const Fmt& f) {
  auto* vih = reinterpret_cast<VIDEOINFOHEADER*>(mt.AllocFormatBuffer(sizeof(VIDEOINFOHEADER)));
  ZeroMemory(vih, sizeof(VIDEOINFOHEADER));
  vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  vih->bmiHeader.biWidth = LONG(f.w);
  vih->bmiHeader.biHeight = LONG(f.h);  // positive: bottom-up for RGB, top-down for YUV
  vih->bmiHeader.biPlanes = 1;
  vih->bmiHeader.biBitCount = f.bpp;
  vih->bmiHeader.biCompression = f.compression;
  vih->bmiHeader.biSizeImage = image_size(f);
  vih->AvgTimePerFrame = kFrameDuration;
  vih->dwBitRate = DWORD(uint64_t(image_size(f)) * 8 * 30);
  SetRect(&vih->rcSource, 0, 0, int(f.w), int(f.h));
  SetRect(&vih->rcTarget, 0, 0, int(f.w), int(f.h));
  mt.SetType(&MEDIATYPE_Video);
  mt.SetFormatType(&FORMAT_VideoInfo);
  mt.SetTemporalCompression(FALSE);
  mt.SetSubtype(f.subtype);
  mt.SetSampleSize(image_size(f));
}

int find_format(const CMediaType* mt) {
  if (!mt || *mt->Type() != MEDIATYPE_Video || *mt->FormatType() != FORMAT_VideoInfo ||
      mt->Format() == nullptr || mt->FormatLength() < sizeof(VIDEOINFOHEADER))
    return -1;
  const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt->Format());
  const LONG w = vih->bmiHeader.biWidth, h = std::abs(vih->bmiHeader.biHeight);
  const auto& f = formats();
  for (size_t i = 0; i < f.size(); ++i)
    if (*mt->Subtype() == *f[i].subtype && w == LONG(f[i].w) && h == LONG(f[i].h)) return int(i);
  return -1;
}

}  // namespace

class VtcSource;

class VtcPin : public CSourceStream, public IAMStreamConfig, public IKsPropertySet {
 public:
  VtcPin(HRESULT* phr, CSource* parent, LPCWSTR name) : CSourceStream(NAME("VtcPin"), phr, parent, name) {
    m_cur = 0;
    m_frame = 0;
    QueryPerformanceFrequency(&m_freq);
    CMediaType mt;
    fill_media_type(mt, formats()[0]);
    m_mt = mt;
  }

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (riid == IID_IAMStreamConfig) *ppv = static_cast<IAMStreamConfig*>(this);
    else if (riid == IID_IKsPropertySet) *ppv = static_cast<IKsPropertySet*>(this);
    else return CSourceStream::QueryInterface(riid, ppv);
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return GetOwner()->AddRef(); }
  STDMETHODIMP_(ULONG) Release() override { return GetOwner()->Release(); }
  STDMETHODIMP Notify(IBaseFilter*, Quality) override { return E_NOTIMPL; }

  // CSourceStream
  HRESULT GetMediaType(int pos, CMediaType* pmt) override {
    if (pos < 0) return E_INVALIDARG;
    const int n = int(formats().size());
    if (pos >= n) return VFW_S_NO_MORE_ITEMS;
    fill_media_type(*pmt, formats()[(m_cur + pos) % n]);
    return S_OK;
  }
  HRESULT CheckMediaType(const CMediaType* pmt) override { return find_format(pmt) >= 0 ? S_OK : E_FAIL; }
  HRESULT SetMediaType(const CMediaType* pmt) override {
    const int i = find_format(pmt);
    if (i < 0) return VFW_E_INVALIDMEDIATYPE;
    HRESULT hr = CSourceStream::SetMediaType(pmt);
    if (SUCCEEDED(hr)) m_cur = i;
    return hr;
  }
  HRESULT DecideBufferSize(IMemAllocator* alloc, ALLOCATOR_PROPERTIES* props) override {
    CAutoLock lock(m_pFilter->pStateLock());
    const int i = find_format(&m_mt);
    if (i < 0) return VFW_E_INVALIDMEDIATYPE;
    props->cBuffers = 2;
    props->cbBuffer = LONG(image_size(formats()[i]));
    ALLOCATOR_PROPERTIES actual;
    HRESULT hr = alloc->SetProperties(props, &actual);
    if (FAILED(hr)) return hr;
    if (actual.cbBuffer < props->cbBuffer) return E_FAIL;
    return S_OK;
  }
  HRESULT OnThreadCreate() override {
    timeBeginPeriod(1);
    m_frame = 0;
    QueryPerformanceCounter(&m_t0);
    return S_OK;
  }
  HRESULT OnThreadDestroy() override {
    timeEndPeriod(1);
    return S_OK;
  }

  HRESULT FillBuffer(IMediaSample* pms) override {
    BYTE* data = nullptr;
    HRESULT hr = pms->GetPointer(&data);
    if (FAILED(hr) || !data) return E_FAIL;
    const int idx = find_format(&m_mt);
    if (idx < 0) return E_FAIL;
    const Fmt& f = formats()[idx];
    if (pms->GetSize() < LONG(image_size(f))) return E_FAIL;

    pace();
    compose(f, data);

    pms->SetActualDataLength(LONG(image_size(f)));
    REFERENCE_TIME start = 0, end = 0;
    CRefTime st;
    if (m_pFilter->StreamTime(st) == S_OK) {
      start = st.m_time;
    } else {
      start = m_frame * kFrameDuration;
    }
    end = start + kFrameDuration;
    pms->SetTime(&start, &end);
    pms->SetSyncPoint(TRUE);
    pms->SetDiscontinuity(m_frame == 0 ? TRUE : FALSE);
    ++m_frame;
    return S_OK;
  }

  // IAMStreamConfig
  STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt) override {
    if (!pmt) return E_POINTER;
    CMediaType mt(*pmt);
    const int i = find_format(&mt);
    if (i < 0) return VFW_E_INVALIDMEDIATYPE;
    if (IsConnected()) {
      m_cur = i;
      m_mt = mt;
      IFilterGraph* g = m_pFilter->GetFilterGraph();
      if (g) return g->Reconnect(this);
      return S_OK;
    }
    m_cur = i;
    m_mt = mt;
    return S_OK;
  }
  STDMETHODIMP GetFormat(AM_MEDIA_TYPE** ppmt) override {
    if (!ppmt) return E_POINTER;
    *ppmt = CreateMediaType(&m_mt);
    return *ppmt ? S_OK : E_OUTOFMEMORY;
  }
  STDMETHODIMP GetNumberOfCapabilities(int* count, int* size) override {
    if (!count || !size) return E_POINTER;
    *count = int(formats().size());
    *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
    return S_OK;
  }
  STDMETHODIMP GetStreamCaps(int i, AM_MEDIA_TYPE** ppmt, BYTE* scc) override {
    if (i < 0 || i >= int(formats().size())) return S_FALSE;
    if (!ppmt || !scc) return E_POINTER;
    CMediaType mt;
    fill_media_type(mt, formats()[i]);
    *ppmt = CreateMediaType(&mt);
    if (!*ppmt) return E_OUTOFMEMORY;
    auto* c = reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS*>(scc);
    ZeroMemory(c, sizeof(*c));
    const Fmt& f = formats()[i];
    c->guid = FORMAT_VideoInfo;
    c->InputSize = {LONG(f.w), LONG(f.h)};
    c->MinCroppingSize = c->MaxCroppingSize = c->InputSize;
    c->CropGranularityX = c->CropGranularityY = 1;
    c->MinOutputSize = c->MaxOutputSize = c->InputSize;
    c->OutputGranularityX = c->OutputGranularityY = 1;
    c->MinFrameInterval = c->MaxFrameInterval = kFrameDuration;
    c->MinBitsPerSecond = c->MaxBitsPerSecond = LONG(uint64_t(image_size(f)) * 8 * 30);
    return S_OK;
  }

  // IKsPropertySet
  STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD cb, DWORD* returned) override {
    if (set != kPropSetPin) return E_PROP_SET_UNSUPPORTED;
    if (id != kPropPinCategory) return E_PROP_ID_UNSUPPORTED;
    if (!data) return E_POINTER;
    if (returned) *returned = sizeof(GUID);
    if (cb < sizeof(GUID)) return E_UNEXPECTED;
    *reinterpret_cast<GUID*>(data) = PIN_CATEGORY_CAPTURE;
    return S_OK;
  }
  STDMETHODIMP QuerySupported(REFGUID set, DWORD id, DWORD* type) override {
    if (set != kPropSetPin) return E_PROP_SET_UNSUPPORTED;
    if (id != kPropPinCategory) return E_PROP_ID_UNSUPPORTED;
    if (type) *type = kSupportGet;
    return S_OK;
  }

 private:
  void pace() {
    LARGE_INTEGER now;
    const LONGLONG target = m_t0.QuadPart + LONGLONG(m_frame) * m_freq.QuadPart * 333333 / 10000000;
    for (;;) {
      QueryPerformanceCounter(&now);
      const LONGLONG remain = target - now.QuadPart;
      if (remain <= 0) break;
      const LONGLONG ms = remain * 1000 / m_freq.QuadPart;
      if (ms > 2) Sleep(DWORD(ms - 1));
      else YieldProcessor();
    }
    // If we fell far behind (e.g. graph paused), resynchronise instead of bursting.
    if (-(target - now.QuadPart) > m_freq.QuadPart / 2) {
      m_t0 = now;
      m_frame = 0;
    }
  }

  void compose(const Fmt& f, BYTE* dst) {
    m_src.get(f.w, f.h, m_frame, m_nv12);
    const uint8_t* nv12 = m_nv12.data();
    if (*f.subtype == kSubYUY2) nv12_to_yuy2(nv12, f.w, f.h, dst, f.w * 2);
    else if (*f.subtype == kSubNV12) nv12_to_nv12(nv12, f.w, f.h, dst, f.w);
    else nv12_to_bgr24(nv12, f.w, f.h, dst, stride_of(f), true);
  }

  int m_cur;
  LONGLONG m_frame;
  LARGE_INTEGER m_freq{}, m_t0{};
  FrameSource m_src;
  std::vector<uint8_t> m_nv12;
};

class VtcSource : public CSource, public IAMFilterMiscFlags {
 public:
  static CUnknown* WINAPI CreateInstance(LPUNKNOWN unk, HRESULT* phr) {
    CUnknown* p = new VtcSource(unk, phr);
    if (!p && phr) *phr = E_OUTOFMEMORY;
    return p;
  }
  DECLARE_IUNKNOWN
  STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override {
    if (riid == IID_IAMFilterMiscFlags) return GetInterface(static_cast<IAMFilterMiscFlags*>(this), ppv);
    return CSource::NonDelegatingQueryInterface(riid, ppv);
  }
  ULONG STDMETHODCALLTYPE GetMiscFlags() override { return AM_FILTER_MISC_FLAGS_IS_SOURCE; }

 private:
  VtcSource(LPUNKNOWN unk, HRESULT* phr) : CSource(NAME("Virtual Training Camera"), unk, kClsidDirectShowSource) {
    CAutoLock lock(&m_cStateLock);
    m_paStreams = reinterpret_cast<CSourceStream**>(new VtcPin*[1]);
    m_paStreams[0] = new VtcPin(phr, this, L"Capture");
  }
};

// ---- DLL plumbing -------------------------------------------------------------------------------

CFactoryTemplate g_Templates[] = {
    {L"Virtual Training Camera", &kClsidDirectShowSource, VtcSource::CreateInstance, nullptr, nullptr}};
int g_cTemplates = sizeof(g_Templates) / sizeof(g_Templates[0]);

extern "C" BOOL WINAPI DllEntryPoint(HINSTANCE, ULONG, LPVOID);

BOOL APIENTRY DllMain(HANDLE h, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) log_init("vtc_ds");
  return DllEntryPoint(reinterpret_cast<HINSTANCE>(h), reason, reserved);
}

namespace {

HRESULT register_filter(const wchar_t* name) {
  IFilterMapper2* fm = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2,
                                reinterpret_cast<void**>(&fm));
  if (FAILED(hr)) return hr;
  REGPINTYPES pt = {&MEDIATYPE_Video, &MEDIASUBTYPE_NULL};
  REGFILTERPINS pin = {const_cast<LPWSTR>(L"Capture"), FALSE, TRUE, FALSE, FALSE, nullptr, nullptr, 1, &pt};
  REGFILTER2 rf2{};
  rf2.dwVersion = 1;
  rf2.dwMerit = MERIT_DO_NOT_USE;
  rf2.cPins = 1;
  rf2.rgPins = &pin;
  IMoniker* mon = nullptr;
  hr = fm->RegisterFilter(kClsidDirectShowSource, name, &mon, &CLSID_VideoInputDeviceCategory, name, &rf2);
  if (mon) mon->Release();
  fm->Release();
  return hr;
}

void unregister_filter(const wchar_t* name) {
  IFilterMapper2* fm = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2,
                                 reinterpret_cast<void**>(&fm)))) {
    fm->UnregisterFilter(&CLSID_VideoInputDeviceCategory, name, kClsidDirectShowSource);
    fm->Release();
  }
}

struct ComScope {
  HRESULT hr;
  ComScope() : hr(CoInitialize(nullptr)) {}
  ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

}  // namespace

STDAPI DllRegisterServer() {
  HRESULT hr = AMovieDllRegisterServer2(TRUE);
  if (FAILED(hr)) { log_line("AMovieDllRegisterServer2 failed 0x%08lx", hr); return hr; }
  ComScope com;
  hr = register_filter(VTC_CAMERA_NAME);
  log_line("DllRegisterServer: register_filter -> 0x%08lx", hr);
  return hr;
}

STDAPI DllUnregisterServer() {
  ComScope com;
  unregister_filter(VTC_CAMERA_NAME);
  unregister_filter(VTC_CAMERA_NAME_DS_SUFFIXED);
  AMovieDllRegisterServer2(FALSE);
  log_line("DllUnregisterServer done");
  return S_OK;
}

// regsvr32 /i:suffix  -> register under "Virtual Training Camera (DirectShow)" instead of the plain name.
STDAPI DllInstall(BOOL install, PCWSTR cmd) {
  if (!install || !cmd || lstrcmpiW(cmd, L"suffix") != 0) return S_OK;
  ComScope com;
  unregister_filter(VTC_CAMERA_NAME);
  HRESULT hr = register_filter(VTC_CAMERA_NAME_DS_SUFFIXED);
  log_line("DllInstall(suffix): -> 0x%08lx", hr);
  return hr;
}
