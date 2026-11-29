// Virtual Training Camera - Windows 11 Media Foundation virtual camera source.
//
// Loaded by the Windows Camera Frame Server service (not by apps). Registered as an IMFActivate COM
// class; vtc_register.exe creates the system-wide virtual camera pointing at this CLSID.
// Frames come from the shared frame buffer written by the controller.
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <propvarutil.h>
#include <timeapi.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "convert.h"
#include "frame_source.h"
#include "guids.h"
#include "guids_win.h"
#include "log.h"

using namespace vtc;

namespace {

// IKsControl declared locally (ABI-identical to ksproxy.h; pointer params kept opaque).
constexpr GUID kIidKsControl = {0x28f54685, 0x06fd, 0x11d2, {0xb2, 0x7a, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96}};
struct __declspec(novtable) IKsControl : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE KsProperty(void* property, ULONG property_len, LPVOID data, ULONG data_len, ULONG* returned) = 0;
  virtual HRESULT STDMETHODCALLTYPE KsMethod(void* method, ULONG method_len, LPVOID data, ULONG data_len, ULONG* returned) = 0;
  virtual HRESULT STDMETHODCALLTYPE KsEvent(void* event, ULONG event_len, LPVOID data, ULONG data_len, ULONG* returned) = 0;
};

std::atomic<long> g_objects{0};
std::atomic<long> g_locks{0};
HMODULE g_module = nullptr;

constexpr UINT64 kFrameDuration100ns = 333333;
constexpr GUID kPinCaptureCategory = {0xfb6c4281, 0x0353, 0x11d1, {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}};

struct Size { UINT32 w, h; };
constexpr Size kSizes[] = {{1280, 720}, {1920, 1080}, {640, 480}};

HRESULT make_nv12_type(UINT32 w, UINT32 h, IMFMediaType** out) {
  IMFMediaType* t = nullptr;
  HRESULT hr = MFCreateMediaType(&t);
  if (FAILED(hr)) return hr;
  t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
  MFSetAttributeRatio(t, MF_MT_FRAME_RATE, 30, 1);
  MFSetAttributeRatio(t, MF_MT_FRAME_RATE_RANGE_MIN, 30, 1);
  MFSetAttributeRatio(t, MF_MT_FRAME_RATE_RANGE_MAX, 30, 1);
  MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
  t->SetUINT32(MF_MT_DEFAULT_STRIDE, w);
  t->SetUINT32(MF_MT_SAMPLE_SIZE, w * h * 3 / 2);
  t->SetUINT32(MF_MT_AVG_BITRATE, w * h * 12 * 30 / 8 * 8);
  t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
  t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
  *out = t;
  return S_OK;
}

// IMFMediaEventGenerator forwarding to an IMFMediaEventQueue.
#define VTC_EVENT_GENERATOR_METHODS(queue_member)                                                         \
  STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** ev) override {                                       \
    IMFMediaEventQueue* q = queue_member;                                                                 \
    if (!q) return MF_E_SHUTDOWN;                                                                         \
    return q->GetEvent(flags, ev);                                                                        \
  }                                                                                                       \
  STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override {                            \
    IMFMediaEventQueue* q = queue_member;                                                                 \
    if (!q) return MF_E_SHUTDOWN;                                                                         \
    return q->BeginGetEvent(cb, state);                                                                   \
  }                                                                                                       \
  STDMETHODIMP EndGetEvent(IMFAsyncResult* res, IMFMediaEvent** ev) override {                            \
    IMFMediaEventQueue* q = queue_member;                                                                 \
    if (!q) return MF_E_SHUTDOWN;                                                                         \
    return q->EndGetEvent(res, ev);                                                                       \
  }                                                                                                       \
  STDMETHODIMP QueueEvent(MediaEventType t, REFGUID ext, HRESULT hr, const PROPVARIANT* v) override {     \
    IMFMediaEventQueue* q = queue_member;                                                                 \
    if (!q) return MF_E_SHUTDOWN;                                                                         \
    return q->QueueEventParamVar(t, ext, hr, v);                                                          \
  }

class MediaSource;

// ---- Media stream --------------------------------------------------------------------------------

class MediaStream final : public IMFMediaStream2 {
 public:
  MediaStream(IMFMediaSource* source, IMFStreamDescriptor* sd) : source_(source), sd_(sd) {
    ++g_objects;
    source_->AddRef();
    sd_->AddRef();
    MFCreateEventQueue(&queue_);
  }
  ~MediaStream() {
    stop_thread();
    if (queue_) queue_->Release();
    sd_->Release();
    source_->Release();
    --g_objects;
  }

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator || riid == IID_IMFMediaStream ||
        riid == IID_IMFMediaStream2)
      *ppv = static_cast<IMFMediaStream2*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++refs_); }
  STDMETHODIMP_(ULONG) Release() override {
    const long r = --refs_;
    if (r == 0) delete this;
    return ULONG(r);
  }

  VTC_EVENT_GENERATOR_METHODS(queue_)

  // IMFMediaStream
  STDMETHODIMP GetMediaSource(IMFMediaSource** out) override {
    if (!out) return E_POINTER;
    *out = source_;
    source_->AddRef();
    return S_OK;
  }
  STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** out) override {
    if (!out) return E_POINTER;
    *out = sd_;
    sd_->AddRef();
    return S_OK;
  }
  STDMETHODIMP RequestSample(IUnknown* token) override {
    std::lock_guard<std::mutex> lk(mu_);
    if (!running_) return MF_E_INVALIDREQUEST;
    if (token) token->AddRef();
    tokens_.push_back(token);
    cv_.notify_all();
    return S_OK;
  }

  // IMFMediaStream2
  STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override {
    std::lock_guard<std::mutex> lk(mu_);
    state_ = state;
    return S_OK;
  }
  STDMETHODIMP GetStreamState(MF_STREAM_STATE* state) override {
    if (!state) return E_POINTER;
    std::lock_guard<std::mutex> lk(mu_);
    *state = state_;
    return S_OK;
  }

  // Source-side control
  void start() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (running_) { queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr); return; }
      running_ = true;
      state_ = MF_STREAM_STATE_RUNNING;
    }
    queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
    thread_ = std::thread([this] { run(); });
  }
  void stop() {
    stop_thread();
    queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
  }
  void shutdown() {
    stop_thread();
    if (queue_) {
      queue_->Shutdown();
      queue_->Release();
      queue_ = nullptr;
    }
  }

 private:
  void stop_thread() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      running_ = false;
      state_ = MF_STREAM_STATE_STOPPED;
      cv_.notify_all();
    }
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
    std::lock_guard<std::mutex> lk(mu_);
    for (IUnknown* t : tokens_) if (t) t->Release();
    tokens_.clear();
  }

  void current_size(UINT32& w, UINT32& h) {
    w = 1280;
    h = 720;
    IMFMediaTypeHandler* mth = nullptr;
    if (SUCCEEDED(sd_->GetMediaTypeHandler(&mth))) {
      IMFMediaType* mt = nullptr;
      if (SUCCEEDED(mth->GetCurrentMediaType(&mt))) {
        UINT32 cw = 0, ch = 0;
        if (SUCCEEDED(MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &cw, &ch)) && cw && ch && !(cw & 1) && !(ch & 1)) {
          w = cw;
          h = ch;
        }
        mt->Release();
      }
      mth->Release();
    }
  }

  void run() {
    LARGE_INTEGER freq, t0, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    timeBeginPeriod(1);
    int64_t n = 0;
    UINT32 w = 1280, h = 720;
    while (true) {
      // wait for a request
      IUnknown* token = nullptr;
      {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [&] { return !running_ || !tokens_.empty(); });
        if (!running_) break;
      }
      // pace to 30 fps
      const LONGLONG target = t0.QuadPart + n * freq.QuadPart * 333333 / 10000000;
      for (;;) {
        QueryPerformanceCounter(&now);
        const LONGLONG remain = target - now.QuadPart;
        if (remain <= 0) break;
        const LONGLONG ms = remain * 1000 / freq.QuadPart;
        if (ms > 2) Sleep(DWORD(ms - 1)); else YieldProcessor();
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) goto done;
      }
      if (now.QuadPart - target > freq.QuadPart / 2) { t0 = now; n = 0; }  // fell behind: resync
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) break;
        if (tokens_.empty()) continue;
        token = tokens_.front();
        tokens_.pop_front();
      }
      if (n % 30 == 0) current_size(w, h);
      deliver(token, w, h, n);
      if (token) token->Release();
      ++n;
    }
  done:
    timeEndPeriod(1);
  }

  void deliver(IUnknown* token, UINT32 w, UINT32 h, int64_t n) {
    frames_.get(w, h, n, nv12_);
    IMFMediaBuffer* buf = nullptr;
    IMFSample* sample = nullptr;
    const DWORD size = w * h * 3 / 2;
    if (FAILED(MFCreateMemoryBuffer(size, &buf))) return;
    BYTE* p = nullptr;
    if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) {
      nv12_to_nv12(nv12_.data(), w, h, p, w);
      buf->Unlock();
      buf->SetCurrentLength(size);
    }
    if (SUCCEEDED(MFCreateSample(&sample))) {
      sample->AddBuffer(buf);
      sample->SetSampleTime(MFGetSystemTime());
      sample->SetSampleDuration(kFrameDuration100ns);
      sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
      if (token) sample->SetUnknown(MFSampleExtension_Token, token);
      if (queue_) queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample);
      sample->Release();
    }
    buf->Release();
  }

  std::atomic<long> refs_{1};
  IMFMediaSource* source_;
  IMFStreamDescriptor* sd_;
  IMFMediaEventQueue* queue_ = nullptr;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<IUnknown*> tokens_;
  bool running_ = false;
  MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
  std::thread thread_;
  FrameSource frames_;
  std::vector<uint8_t> nv12_;
};

// ---- Media source --------------------------------------------------------------------------------

class MediaSource final : public IMFMediaSourceEx, public IMFGetService, public IKsControl {
 public:
  MediaSource() { ++g_objects; }
  ~MediaSource() {
    shutdown_internal();
    --g_objects;
  }

  HRESULT init() {
    HRESULT hr = MFCreateEventQueue(&queue_);
    if (FAILED(hr)) return hr;
    hr = MFCreateAttributes(&attrs_, 2);
    if (FAILED(hr)) return hr;
    attrs_->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);

    IMFMediaType* types[ARRAYSIZE(kSizes)] = {};
    for (size_t i = 0; i < ARRAYSIZE(kSizes); ++i) {
      hr = make_nv12_type(kSizes[i].w, kSizes[i].h, &types[i]);
      if (FAILED(hr)) return hr;
    }
    hr = MFCreateStreamDescriptor(0, ARRAYSIZE(kSizes), types, &sd_);
    if (SUCCEEDED(hr)) {
      sd_->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
      sd_->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, kPinCaptureCategory);
      sd_->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
      sd_->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
      IMFMediaTypeHandler* mth = nullptr;
      if (SUCCEEDED(sd_->GetMediaTypeHandler(&mth))) {
        mth->SetCurrentMediaType(types[0]);
        mth->Release();
      }
    }
    for (auto* t : types) if (t) t->Release();
    return hr;
  }

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator || riid == IID_IMFMediaSource ||
        riid == IID_IMFMediaSourceEx)
      *ppv = static_cast<IMFMediaSourceEx*>(this);
    else if (riid == IID_IMFGetService) *ppv = static_cast<IMFGetService*>(this);
    else if (riid == kIidKsControl) *ppv = static_cast<IKsControl*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++refs_); }
  STDMETHODIMP_(ULONG) Release() override {
    const long r = --refs_;
    if (r == 0) delete this;
    return ULONG(r);
  }

  VTC_EVENT_GENERATOR_METHODS(queue_)

  // IMFMediaSource
  STDMETHODIMP GetCharacteristics(DWORD* c) override {
    if (!c) return E_POINTER;
    *c = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
  }
  STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** out) override {
    if (!out) return E_POINTER;
    std::lock_guard<std::mutex> lk(mu_);
    if (!sd_) return MF_E_SHUTDOWN;
    IMFPresentationDescriptor* pd = nullptr;
    HRESULT hr = MFCreatePresentationDescriptor(1, &sd_, &pd);
    if (FAILED(hr)) return hr;
    pd->SelectStream(0);
    *out = pd;
    return S_OK;
  }
  STDMETHODIMP Start(IMFPresentationDescriptor* pd, const GUID* timeFormat, const PROPVARIANT* startPos) override {
    if (!pd || !startPos) return E_INVALIDARG;
    if (timeFormat && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
    std::lock_guard<std::mutex> lk(mu_);
    if (!queue_ || !sd_) return MF_E_SHUTDOWN;
    const bool first = (stream_ == nullptr);
    if (first) {
      stream_ = new (std::nothrow) MediaStream(this, sd_);
      if (!stream_) return E_OUTOFMEMORY;
    }
    queue_->QueueEventParamUnk(first ? MENewStream : MEUpdatedStream, GUID_NULL, S_OK, stream_);
    queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, startPos);
    stream_->start();
    log_line("MediaSource::Start");
    return S_OK;
  }
  STDMETHODIMP Stop() override {
    std::lock_guard<std::mutex> lk(mu_);
    if (!queue_) return MF_E_SHUTDOWN;
    if (stream_) stream_->stop();
    queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    log_line("MediaSource::Stop");
    return S_OK;
  }
  STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
  STDMETHODIMP Shutdown() override {
    shutdown_internal();
    return S_OK;
  }

  // IMFMediaSourceEx
  STDMETHODIMP GetSourceAttributes(IMFAttributes** out) override {
    if (!out) return E_POINTER;
    std::lock_guard<std::mutex> lk(mu_);
    if (!attrs_) return MF_E_SHUTDOWN;
    *out = attrs_;
    attrs_->AddRef();
    return S_OK;
  }
  STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes** out) override {
    if (!out) return E_POINTER;
    std::lock_guard<std::mutex> lk(mu_);
    if (!sd_) return MF_E_SHUTDOWN;
    if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
    return sd_->QueryInterface(IID_PPV_ARGS(out));
  }
  STDMETHODIMP SetD3DManager(IUnknown*) override { return S_OK; }

  // IMFGetService
  STDMETHODIMP GetService(REFGUID, REFIID, LPVOID*) override { return MF_E_UNSUPPORTED_SERVICE; }

  // IKsControl: no camera-control properties.
  STDMETHODIMP KsProperty(void*, ULONG, LPVOID, ULONG, ULONG*) override {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP KsMethod(void*, ULONG, LPVOID, ULONG, ULONG*) override {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP KsEvent(void*, ULONG, LPVOID, ULONG, ULONG*) override {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }

 private:
  void shutdown_internal() {
    MediaStream* s = nullptr;
    IMFMediaEventQueue* q = nullptr;
    {
      std::lock_guard<std::mutex> lk(mu_);
      s = stream_;
      stream_ = nullptr;
      q = queue_;
      queue_ = nullptr;
      if (sd_) { sd_->Release(); sd_ = nullptr; }
      if (attrs_) { attrs_->Release(); attrs_ = nullptr; }
    }
    if (s) { s->shutdown(); s->Release(); }
    if (q) { q->Shutdown(); q->Release(); }
  }

  std::atomic<long> refs_{1};
  std::mutex mu_;
  IMFMediaEventQueue* queue_ = nullptr;
  IMFAttributes* attrs_ = nullptr;
  IMFStreamDescriptor* sd_ = nullptr;
  MediaStream* stream_ = nullptr;
};

// ---- Activate object (the registered CLSID) -----------------------------------------------------

class Activator final : public IMFActivate {
 public:
  Activator() { ++g_objects; MFCreateAttributes(&attrs_, 0); }
  ~Activator() { if (attrs_) attrs_->Release(); --g_objects; }

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IMFAttributes || riid == IID_IMFActivate)
      *ppv = static_cast<IMFActivate*>(this);
    else { *ppv = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++refs_); }
  STDMETHODIMP_(ULONG) Release() override {
    const long r = --refs_;
    if (r == 0) delete this;
    return ULONG(r);
  }

  // IMFActivate
  STDMETHODIMP ActivateObject(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    MediaSource* src = new (std::nothrow) MediaSource();
    if (!src) return E_OUTOFMEMORY;
    HRESULT hr = src->init();
    if (SUCCEEDED(hr)) hr = src->QueryInterface(riid, ppv);
    src->Release();
    log_line("ActivateObject -> 0x%08lx", hr);
    return hr;
  }
  STDMETHODIMP ShutdownObject() override { return S_OK; }
  STDMETHODIMP DetachObject() override { return S_OK; }

  // IMFAttributes: forward to the backing store.
  STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return attrs_->GetItem(k, v); }
  STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { return attrs_->GetItemType(k, t); }
  STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { return attrs_->CompareItem(k, v, r); }
  STDMETHODIMP Compare(IMFAttributes* o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL* r) override { return attrs_->Compare(o, t, r); }
  STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return attrs_->GetUINT32(k, v); }
  STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return attrs_->GetUINT64(k, v); }
  STDMETHODIMP GetDouble(REFGUID k, double* v) override { return attrs_->GetDouble(k, v); }
  STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { return attrs_->GetGUID(k, v); }
  STDMETHODIMP GetStringLength(REFGUID k, UINT32* l) override { return attrs_->GetStringLength(k, l); }
  STDMETHODIMP GetString(REFGUID k, LPWSTR s, UINT32 n, UINT32* l) override { return attrs_->GetString(k, s, n, l); }
  STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* s, UINT32* l) override { return attrs_->GetAllocatedString(k, s, l); }
  STDMETHODIMP GetBlobSize(REFGUID k, UINT32* s) override { return attrs_->GetBlobSize(k, s); }
  STDMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 n, UINT32* s) override { return attrs_->GetBlob(k, b, n, s); }
  STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* s) override { return attrs_->GetAllocatedBlob(k, b, s); }
  STDMETHODIMP GetUnknown(REFGUID k, REFIID r, LPVOID* o) override { return attrs_->GetUnknown(k, r, o); }
  STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return attrs_->SetItem(k, v); }
  STDMETHODIMP DeleteItem(REFGUID k) override { return attrs_->DeleteItem(k); }
  STDMETHODIMP DeleteAllItems() override { return attrs_->DeleteAllItems(); }
  STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return attrs_->SetUINT32(k, v); }
  STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return attrs_->SetUINT64(k, v); }
  STDMETHODIMP SetDouble(REFGUID k, double v) override { return attrs_->SetDouble(k, v); }
  STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return attrs_->SetGUID(k, v); }
  STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return attrs_->SetString(k, v); }
  STDMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 n) override { return attrs_->SetBlob(k, b, n); }
  STDMETHODIMP SetUnknown(REFGUID k, IUnknown* u) override { return attrs_->SetUnknown(k, u); }
  STDMETHODIMP LockStore() override { return attrs_->LockStore(); }
  STDMETHODIMP UnlockStore() override { return attrs_->UnlockStore(); }
  STDMETHODIMP GetCount(UINT32* c) override { return attrs_->GetCount(c); }
  STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { return attrs_->GetItemByIndex(i, k, v); }
  STDMETHODIMP CopyAllItems(IMFAttributes* d) override { return attrs_->CopyAllItems(d); }

 private:
  std::atomic<long> refs_{1};
  IMFAttributes* attrs_ = nullptr;
};

// ---- Class factory + DLL exports ----------------------------------------------------------------

class Factory final : public IClassFactory {
 public:
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IClassFactory) { *ppv = static_cast<IClassFactory*>(this); AddRef(); return S_OK; }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++refs_); }
  STDMETHODIMP_(ULONG) Release() override {
    const long r = --refs_;
    if (r == 0) delete this;
    return ULONG(r);
  }
  STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    Activator* a = new (std::nothrow) Activator();
    if (!a) return E_OUTOFMEMORY;
    HRESULT hr = a->QueryInterface(riid, ppv);
    a->Release();
    return hr;
  }
  STDMETHODIMP LockServer(BOOL lock) override { if (lock) ++g_locks; else --g_locks; return S_OK; }

 private:
  std::atomic<long> refs_{1};
};

LSTATUS set_value(HKEY root, const wchar_t* path, const wchar_t* name, const wchar_t* value) {
  HKEY k;
  LSTATUS s = RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr);
  if (s != ERROR_SUCCESS) return s;
  s = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), DWORD((lstrlenW(value) + 1) * sizeof(wchar_t)));
  RegCloseKey(k);
  return s;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_module = h;
    DisableThreadLibraryCalls(h);
  }
  return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (clsid != kClsidMediaSource) return CLASS_E_CLASSNOTAVAILABLE;
  static std::once_flag once;
  std::call_once(once, [] { log_init("vtc_mf"); });
  Factory* f = new (std::nothrow) Factory();
  if (!f) return E_OUTOFMEMORY;
  HRESULT hr = f->QueryInterface(riid, ppv);
  f->Release();
  return hr;
}

STDAPI DllCanUnloadNow() { return (g_objects.load() == 0 && g_locks.load() == 0) ? S_OK : S_FALSE; }

STDAPI DllRegisterServer() {
  wchar_t path[MAX_PATH];
  if (!GetModuleFileNameW(g_module, path, MAX_PATH)) return HRESULT_FROM_WIN32(GetLastError());
  const wchar_t* base = L"SOFTWARE\\Classes\\CLSID\\" L"" VTC_CLSID_MF_STR;
  std::wstring key = base;
  LSTATUS s = set_value(HKEY_LOCAL_MACHINE, key.c_str(), nullptr, L"Virtual Training Camera Source");
  if (s == ERROR_SUCCESS) s = set_value(HKEY_LOCAL_MACHINE, (key + L"\\InprocServer32").c_str(), nullptr, path);
  if (s == ERROR_SUCCESS) s = set_value(HKEY_LOCAL_MACHINE, (key + L"\\InprocServer32").c_str(), L"ThreadingModel", L"Both");
  return HRESULT_FROM_WIN32(s);
}

STDAPI DllUnregisterServer() {
  const std::wstring key = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + L"" VTC_CLSID_MF_STR;
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, key.c_str());
  return S_OK;
}
