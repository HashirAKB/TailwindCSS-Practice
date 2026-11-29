#include "audio_out.h"

#include <windows.h>

#include <mmdeviceapi.h>
#include <propidl.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <audioclient.h>
#include <avrt.h>

#include <algorithm>
#include <cstring>

namespace vtc {

struct AudioOut::Impl {
  IMMDevice* device = nullptr;
  IAudioClient* client = nullptr;
  IAudioRenderClient* render = nullptr;
  HANDLE event = nullptr;
  UINT32 buffer_frames = 0;
};

AudioOut::AudioOut() = default;
AudioOut::~AudioOut() { close(); }

std::vector<AudioDeviceInfo> AudioOut::list_devices() {
  std::vector<AudioDeviceInfo> out;
  const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  IMMDeviceEnumerator* en = nullptr;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
    IMMDeviceCollection* col = nullptr;
    if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
      UINT n = 0;
      col->GetCount(&n);
      for (UINT i = 0; i < n; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev))) continue;
        LPWSTR id = nullptr;
        IPropertyStore* props = nullptr;
        AudioDeviceInfo info;
        if (SUCCEEDED(dev->GetId(&id))) {
          info.id = id;
          CoTaskMemFree(id);
        }
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
          PROPVARIANT v;
          PropVariantInit(&v);
          if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) info.name = v.pwszVal;
          PropVariantClear(&v);
          props->Release();
        }
        if (!info.id.empty()) out.push_back(info);
        dev->Release();
      }
      col->Release();
    }
    en->Release();
  }
  if (SUCCEEDED(co)) CoUninitialize();
  return out;
}

bool AudioOut::open(const std::wstring& id, std::string& error) {
  close();
  impl_ = std::make_unique<Impl>();
  Impl& m = *impl_;
  const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  (void)co;
  IMMDeviceEnumerator* en = nullptr;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
  if (FAILED(hr)) { error = "MMDeviceEnumerator failed"; impl_.reset(); return false; }
  if (id.empty()) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &m.device);
  else hr = en->GetDevice(id.c_str(), &m.device);
  en->Release();
  if (FAILED(hr)) { error = "audio device not found"; impl_.reset(); return false; }

  IPropertyStore* props = nullptr;
  if (SUCCEEDED(m.device->OpenPropertyStore(STGM_READ, &props))) {
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name_ = v.pwszVal;
    PropVariantClear(&v);
    props->Release();
  }

  hr = m.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&m.client));
  if (FAILED(hr)) { error = "IAudioClient activate failed"; close(); return false; }
  WAVEFORMATEX* mix = nullptr;
  hr = m.client->GetMixFormat(&mix);
  if (FAILED(hr) || !mix) { error = "GetMixFormat failed"; close(); return false; }
  rate_ = int(mix->nSamplesPerSec);
  CoTaskMemFree(mix);

  WAVEFORMATEX fmt{};
  fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
  fmt.nChannels = 2;
  fmt.nSamplesPerSec = DWORD(rate_);
  fmt.wBitsPerSample = 32;
  fmt.nBlockAlign = 8;
  fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
  hr = m.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            200000 /*20 ms*/, 0, &fmt, nullptr);
  if (FAILED(hr)) { error = "IAudioClient::Initialize failed"; close(); return false; }
  m.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  m.client->SetEventHandle(m.event);
  m.client->GetBufferSize(&m.buffer_frames);
  hr = m.client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&m.render));
  if (FAILED(hr)) { error = "GetService(IAudioRenderClient) failed"; close(); return false; }

  stop_ = false;
  open_ = true;
  noise_pos_ = 0;
  thread_ = std::thread([this] { run(); });
  return true;
}

void AudioOut::close() {
  stop_ = true;
  if (impl_ && impl_->event) SetEvent(impl_->event);
  if (thread_.joinable()) thread_.join();
  open_ = false;
  if (impl_) {
    if (impl_->client) impl_->client->Stop();
    if (impl_->render) impl_->render->Release();
    if (impl_->client) impl_->client->Release();
    if (impl_->device) impl_->device->Release();
    if (impl_->event) CloseHandle(impl_->event);
    impl_.reset();
  }
}

void AudioOut::set_feed(std::shared_ptr<AudioRing> feed) {
  std::lock_guard<std::mutex> lk(mu_);
  feed_ = std::move(feed);
}
void AudioOut::set_noise(std::shared_ptr<const NoiseTrack> noise) {
  std::lock_guard<std::mutex> lk(mu_);
  noise_ = std::move(noise);
  noise_pos_ = 0;
}
void AudioOut::set_mix(bool use_video, bool use_noise, float vv, float nv) {
  use_video_ = use_video;
  use_noise_ = use_noise;
  video_vol_ = vv;
  noise_vol_ = nv;
}

void AudioOut::run() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  DWORD task = 0;
  HANDLE mm = AvSetMmThreadCharacteristicsW(L"Audio", &task);
  Impl& m = *impl_;
  std::vector<float> tmp;
  // prime with silence
  {
    BYTE* data = nullptr;
    if (SUCCEEDED(m.render->GetBuffer(m.buffer_frames, &data))) m.render->ReleaseBuffer(m.buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
  }
  m.client->Start();
  while (!stop_) {
    WaitForSingleObject(m.event, 200);
    if (stop_) break;
    UINT32 padding = 0;
    if (FAILED(m.client->GetCurrentPadding(&padding))) continue;
    const UINT32 frames = m.buffer_frames - padding;
    if (frames == 0) continue;
    BYTE* data = nullptr;
    if (FAILED(m.render->GetBuffer(frames, &data))) continue;
    float* out = reinterpret_cast<float*>(data);
    std::fill(out, out + size_t(frames) * 2, 0.0f);

    std::shared_ptr<AudioRing> feed;
    std::shared_ptr<const NoiseTrack> noise;
    {
      std::lock_guard<std::mutex> lk(mu_);
      feed = feed_;
      noise = noise_;
    }
    if (feed && feed_active_.load()) {
      tmp.resize(size_t(frames) * 2);
      const size_t got = feed->read(tmp.data(), frames);  // always consume so the clock advances
      if (use_video_.load()) {
        const float vol = video_vol_.load();
        for (size_t i = 0; i < got * 2; ++i) out[i] += tmp[i] * vol;
      }
    }
    if (use_noise_.load() && noise && noise->frames() > 0) {
      const float vol = noise_vol_.load();
      size_t pos = noise_pos_;
      const size_t nf = noise->frames();
      for (UINT32 i = 0; i < frames; ++i) {
        out[i * 2] += noise->samples[pos * 2] * vol;
        out[i * 2 + 1] += noise->samples[pos * 2 + 1] * vol;
        if (++pos >= nf) pos = 0;
      }
      noise_pos_ = pos;
    }
    for (size_t i = 0; i < size_t(frames) * 2; ++i) out[i] = std::clamp(out[i], -1.0f, 1.0f);
    m.render->ReleaseBuffer(frames, 0);
  }
  if (mm) AvRevertMmThreadCharacteristics(mm);
  CoUninitialize();
}

}  // namespace vtc
