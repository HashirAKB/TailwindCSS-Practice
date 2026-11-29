// Smoke test for the DirectShow camera: finds it by name in the video input category, builds
// camera -> counting renderer, runs for a couple of seconds and checks delivered samples.
// Exit code 0 = pass.
#include <windows.h>
#include <streams.h>
#include <dshow.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "guids.h"
#include "shared_mapping.h"
#include "nv12_scale.h"

using namespace vtc;

static std::atomic<int> g_samples{0};
static std::atomic<int> g_firstByte{-1};
static std::atomic<int> g_lastLen{0};

class CountingRenderer : public CBaseRenderer {
 public:
  CountingRenderer(HRESULT* phr)
      : CBaseRenderer(GUID{0x1d2a3b4c, 0x5e6f, 0x4a1b, {0x9c, 0x8d, 0x7e, 0x6f, 0x5a, 0x4b, 0x3c, 0x2d}},
                      NAME("CountingRenderer"), nullptr, phr) {}
  HRESULT CheckMediaType(const CMediaType* mt) override {
    return *mt->Type() == MEDIATYPE_Video ? S_OK : VFW_E_TYPE_NOT_ACCEPTED;
  }
  HRESULT DoRenderSample(IMediaSample* s) override {
    BYTE* p = nullptr;
    if (SUCCEEDED(s->GetPointer(&p)) && p) g_firstByte = p[0];
    g_lastLen = s->GetActualDataLength();
    ++g_samples;
    return S_OK;
  }
};

static bool find_camera(IBaseFilter** out, std::wstring* nameOut) {
  ICreateDevEnum* dev = nullptr;
  if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum,
                              reinterpret_cast<void**>(&dev))))
    return false;
  IEnumMoniker* en = nullptr;
  bool found = false;
  if (dev->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &en, 0) == S_OK) {
    IMoniker* mon = nullptr;
    while (!found && en->Next(1, &mon, nullptr) == S_OK) {
      IPropertyBag* bag = nullptr;
      if (SUCCEEDED(mon->BindToStorage(nullptr, nullptr, IID_IPropertyBag, reinterpret_cast<void**>(&bag)))) {
        VARIANT v;
        VariantInit(&v);
        if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR &&
            std::wstring(v.bstrVal).find(L"Virtual Training Camera") == 0) {
          if (SUCCEEDED(mon->BindToObject(nullptr, nullptr, IID_IBaseFilter, reinterpret_cast<void**>(out)))) {
            found = true;
            if (nameOut) *nameOut = v.bstrVal;
          }
        }
        VariantClear(&v);
        bag->Release();
      }
      mon->Release();
    }
    en->Release();
  }
  dev->Release();
  return found;
}

static int run_graph(int seconds, int expect_min_samples, bool expect_signal_byte, int expected_byte) {
  g_samples = 0;
  g_firstByte = -1;
  IBaseFilter* cam = nullptr;
  std::wstring name;
  if (!find_camera(&cam, &name)) {
    std::fprintf(stderr, "FAIL: camera not found in DirectShow video input category\n");
    return 2;
  }
  std::wprintf(L"found camera: %s\n", name.c_str());
  IGraphBuilder* graph = nullptr;
  CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder, reinterpret_cast<void**>(&graph));
  HRESULT hr = S_OK;
  CountingRenderer* rend = new CountingRenderer(&hr);
  rend->AddRef();
  graph->AddFilter(cam, L"cam");
  graph->AddFilter(rend, L"rend");
  ICaptureGraphBuilder2* cgb = nullptr;
  CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_ICaptureGraphBuilder2,
                   reinterpret_cast<void**>(&cgb));
  cgb->SetFiltergraph(graph);
  hr = cgb->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam, nullptr, rend);
  if (FAILED(hr)) { std::fprintf(stderr, "FAIL: RenderStream 0x%08lx\n", hr); return 3; }
  IMediaFilter* mf = nullptr;
  graph->QueryInterface(IID_IMediaFilter, reinterpret_cast<void**>(&mf));
  mf->SetSyncSource(nullptr);  // render immediately
  mf->Release();
  IMediaControl* ctl = nullptr;
  graph->QueryInterface(IID_IMediaControl, reinterpret_cast<void**>(&ctl));
  hr = ctl->Run();
  if (FAILED(hr)) { std::fprintf(stderr, "FAIL: Run 0x%08lx\n", hr); return 4; }
  Sleep(DWORD(seconds * 1000));
  ctl->Stop();
  const int n = g_samples.load();
  std::printf("delivered %d samples in %d s (len %d, first byte %d)\n", n, seconds, g_lastLen.load(), g_firstByte.load());
  ctl->Release();
  cgb->Release();
  rend->Release();
  graph->Release();
  cam->Release();
  if (n < expect_min_samples) { std::fprintf(stderr, "FAIL: too few samples\n"); return 5; }
  if (expect_signal_byte && g_firstByte.load() != expected_byte) {
    std::fprintf(stderr, "FAIL: expected first byte %d got %d\n", expected_byte, g_firstByte.load());
    return 6;
  }
  return 0;
}

int main() {
  CoInitialize(nullptr);
  // Phase 1: no writer (or stale writer) -> "no signal" card must still flow at ~30 fps.
  int rc = run_graph(2, 30, false, 0);
  if (rc) return rc;
  // Phase 2: act as the controller, publish a white frame continuously; camera must show it (YUY2 byte0 = Y).
  SharedMapping map;
  if (!map.open_writer()) { std::fprintf(stderr, "FAIL: cannot open writer mapping\n"); return 7; }
  FrameWriter w(map.base());
  w.init(GetCurrentProcessId(), 30, 1, now_100ns());
  std::vector<uint8_t> frame(nv12_size(1280, 720));
  std::memset(frame.data(), 235, size_t(1280) * 720);
  std::memset(frame.data() + size_t(1280) * 720, 128, size_t(1280) * 720 / 2);
  std::atomic<bool> stop{false};
  HANDLE th = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
    auto* ctx = static_cast<std::pair<FrameWriter*, std::vector<uint8_t>*>*>(p);
    while (true) {
      ctx->first->publish(ctx->second->data(), 1280, 720, now_100ns());
      Sleep(16);
      if (g_samples.load() < 0) break;
    }
    return 0;
  }, new std::pair<FrameWriter*, std::vector<uint8_t>*>(&w, &frame), 0, nullptr);
  rc = run_graph(2, 30, true, 235);
  (void)th;
  std::puts(rc == 0 ? "DS SMOKE PASS" : "DS SMOKE FAIL");
  TerminateThread(th, 0);
  return rc;
}
