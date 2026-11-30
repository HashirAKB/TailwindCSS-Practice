// Virtual Training Camera - controller application.
#include <d3d11.h>
#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include "audio_out.h"
#include "convert.h"
#include "decoder.h"
#include "dialogs.h"
#include "frame_sink.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "log.h"
#include "nv12_scale.h"
#include "player.h"
#include "playlist_io.h"
#include "settings.h"
#include "util.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

using namespace vtc;

namespace {

// ---- command line ----------------------------------------------------------------------------------

struct Cli {
  std::wstring playlist;
  bool play = false;
  bool shuffle = false, shuffle_set = false;
  int repeat = -1;                // 0 off 1 one 2 all
  int size = 0;                   // 720 / 1080 / 480
  std::wstring audio_device;      // substring
  std::wstring noise;
  bool minimized = false;
  bool exit_when_done = false;
  std::wstring self_test;         // clip path
  bool no_audio = false;
  bool debug = false;             // normal window (taskbar + Alt+Tab) when true
  std::vector<std::wstring> files;  // bare arguments
};

Cli parse_cli() {
  Cli c;
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; ++i) {
    const std::wstring a = argv[i];
    auto val = [&]() -> std::wstring { return (i + 1 < argc) ? std::wstring(argv[++i]) : std::wstring(); };
    if (a == L"--playlist") c.playlist = val();
    else if (a == L"--play") c.play = true;
    else if (a == L"--shuffle") { c.shuffle = true; c.shuffle_set = true; }
    else if (a == L"--repeat") { auto v = val(); c.repeat = v == L"one" ? 1 : v == L"all" ? 2 : 0; }
    else if (a == L"--size") c.size = _wtoi(val().c_str());
    else if (a == L"--audio-device") c.audio_device = val();
    else if (a == L"--noise") c.noise = val();
    else if (a == L"--minimized") c.minimized = true;
    else if (a == L"--exit-when-done") c.exit_when_done = true;
    else if (a == L"--self-test") c.self_test = val();
    else if (a == L"--no-audio") c.no_audio = true;
    else if (a == L"--debug") c.debug = true;
    else if (!a.empty() && a[0] != L'-') c.files.push_back(a);
  }
  LocalFree(argv);
  return c;
}

void console_print(const char* s) {
  {  // also leave the result in a file: GUI-subsystem exes have no console unless launched from one
    wchar_t tmp[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tmp)) {
      std::ofstream f(std::wstring(tmp) + L"vtc_selftest.txt", std::ios::app);
      f << s;
    }
  }
  static bool attached = AttachConsole(ATTACH_PARENT_PROCESS);
  (void)attached;
  DWORD w;
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, s, DWORD(strlen(s)), &w, nullptr);
  OutputDebugStringA(s);
}

// ---- headless self-test (used by CI) ----------------------------------------------------------------

int run_self_test(const std::wstring& clip) {
  SharedFrameSink sink;
  std::string err;
  if (!sink.open(err)) { console_print(("SELFTEST FAIL: " + err + "\n").c_str()); return 3; }
  Player player(&sink, nullptr);
  player.start();
  PlayerConfig cfg;
  cfg.repeat = RepeatMode::All;  // the test clip may be shorter than the observation window
  player.set_config(cfg);
  player.set_playlist({wide_to_utf8(clip)});
  player.play(0);
  const auto t0 = GetTickCount64();
  while (GetTickCount64() - t0 < 5000 && player.status().state != PlayState::Playing) Sleep(50);
  Sleep(3000);
  const PlayerStatus st = player.status();
  SharedMapping map;
  bool ok = true;
  std::string report;
  if (!map.open_reader()) { ok = false; report += "cannot open reader; "; }
  else {
    FrameReader rd(map.base());
    std::vector<uint8_t> frame;
    FrameReader::Info info;
    if (!rd.read(frame, info)) { ok = false; report += "no frame; "; }
    else {
      double sum = 0; size_t n = 0;
      for (size_t i = 0; i < size_t(info.width) * info.height; i += 997) { sum += frame[i]; ++n; }
      const double mean = sum / double(std::max<size_t>(1, n));
      char b[200];
      snprintf(b, sizeof(b), "frame %ux%u mean luma %.1f; ", info.width, info.height, mean);
      report += b;
      if (info.width != 1280 || info.height != 720) { ok = false; report += "wrong size; "; }
      if (mean < 30) { ok = false; report += "frame too dark; "; }
      if (!FrameReader::alive(info.heartbeat, now_100ns())) { ok = false; report += "heartbeat stale; "; }
    }
  }
  char b[200];
  snprintf(b, sizeof(b), "state=%d frames=%lld fps=%.1f; ", int(st.state), (long long)st.frames_published, st.out_fps);
  report += b;
  if (st.state != PlayState::Playing) { ok = false; report += "not playing; "; }
  if (st.frames_published < 60) { ok = false; report += "too few frames; "; }
  player.stop();
  player.shutdown();
  const std::string line = std::string(ok ? "SELFTEST PASS: " : "SELFTEST FAIL: ") + report + "\n";
  console_print(line.c_str());
  return ok ? 0 : 1;
}

// ---- D3D11 -------------------------------------------------------------------------------------------

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;

void create_rtv() {
  ID3D11Texture2D* back = nullptr;
  g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
  g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
  back->Release();
}
void cleanup_rtv() { if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; } }

bool create_device(HWND hwnd) {
  DXGI_SWAP_CHAIN_DESC sd{};
  sd.BufferCount = 2;
  sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.OutputWindow = hwnd;
  sd.SampleDesc.Count = 1;
  sd.Windowed = TRUE;
  sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL got;
  HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                             &g_swap, &g_dev, &got, &g_ctx);
  if (FAILED(hr))  // e.g. remote desktop / VM without GPU
    hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                       &g_dev, &got, &g_ctx);
  if (FAILED(hr)) return false;
  create_rtv();
  return true;
}

// ---- application --------------------------------------------------------------------------------------

constexpr int kPreviewW = 640, kPreviewH = 360;

struct CameraCheck {
  std::mutex mu;
  std::string text = "Checking camera...";
  bool ok = false, done = false;
};

class App {
 public:
  App(HWND hwnd, const Cli& cli) : hwnd_(hwnd), cli_(cli) {}

  void init() {
    log_init("vtc_controller");
    settings_ = load_settings();
    apply_cli_to_settings();
    std::string err;
    if (!sink_.open(err)) frame_error_ = err;
    player_ = std::make_unique<Player>(&sink_, &audio_);
    player_->set_played_callback([this](const std::string& s, const std::string& e, const std::string& p) { write_playback_log(s, e, p); });
    refresh_audio_devices();
    open_audio();
    player_->start();
    push_config();
    if (!settings_.noise_file.empty()) player_->set_noise_file(settings_.noise_file);
    // Playlist: from CLI or restored
    std::vector<std::wstring> initial;
    if (!cli_.playlist.empty()) initial = load_m3u8(cli_.playlist);
    else for (auto& p : settings_.playlist) initial.push_back(utf8_to_wide(p));
    for (auto& f : cli_.files) initial.push_back(f);
    add_paths(initial);
    if (cli_.play && !items_.empty()) player_->play(0);
    create_preview_texture();
    run_camera_check();
  }

  ~App() {
    save_settings(settings_);
    if (player_) player_->shutdown();
    if (check_thread_.joinable()) check_thread_.join();
    if (probe_thread_.joinable()) probe_thread_.join();
    if (preview_srv_) preview_srv_->Release();
    if (preview_tex_) preview_tex_->Release();
  }

  void on_drop(const std::vector<std::wstring>& paths) { add_paths(paths); }

  void frame() {
    pump_background();
    update_preview();
    const PlayerStatus st = player_->status();
    status_ = st;
    if (cli_.exit_when_done && st.done && !exit_posted_) { exit_posted_ = true; PostMessageW(hwnd_, WM_CLOSE, 0, 0); }

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    draw_top(st);
    ImGui::Separator();
    draw_transport(st);
    ImGui::Separator();
    draw_audio();
    ImGui::Separator();
    draw_playlist(st);
    ImGui::End();
  }

 private:
  // ---- setup helpers ----
  void apply_cli_to_settings() {
    if (cli_.shuffle_set) settings_.player.shuffle = cli_.shuffle;
    if (cli_.repeat >= 0) settings_.player.repeat = RepeatMode(cli_.repeat);
    if (cli_.size == 1080) settings_.size_choice = 1;
    else if (cli_.size == 480) settings_.size_choice = 2;
    else if (cli_.size == 720) settings_.size_choice = 0;
    apply_size_choice(settings_);
    if (!cli_.noise.empty()) {
      settings_.noise_file = wide_to_utf8(cli_.noise);
      if (settings_.player.audio_source == AudioSource::VideoAudio) settings_.player.audio_source = AudioSource::Both;
    }
  }

  void push_config() { player_->set_config(settings_.player); }

  void refresh_audio_devices() { devices_ = AudioOut::list_devices(); }

  void open_audio() {
    audio_.close();
    audio_error_.clear();
    if (cli_.no_audio) { audio_error_ = "audio disabled (--no-audio)"; return; }
    std::wstring want_id = utf8_to_wide(settings_.audio_device_id);
    if (!cli_.audio_device.empty()) {
      want_id.clear();
      for (auto& d : devices_) if (d.name.find(cli_.audio_device) != std::wstring::npos) { want_id = d.id; break; }
    } else if (want_id.empty() || std::none_of(devices_.begin(), devices_.end(), [&](auto& d) { return d.id == want_id; })) {
      want_id.clear();
      for (auto& d : devices_) if (d.name.find(L"CABLE Input") != std::wstring::npos) { want_id = d.id; break; }
    }
    std::string err;
    if (!audio_.open(want_id, err)) audio_error_ = err;
    has_cable_ = std::any_of(devices_.begin(), devices_.end(), [](auto& d) { return d.name.find(L"CABLE Input") != std::wstring::npos; });
    if (player_ && !settings_.noise_file.empty()) player_->set_noise_file(settings_.noise_file);
  }

  void create_preview_texture() {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = kPreviewW; d.Height = kPreviewH; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (SUCCEEDED(g_dev->CreateTexture2D(&d, nullptr, &preview_tex_)))
      g_dev->CreateShaderResourceView(preview_tex_, nullptr, &preview_srv_);
  }

  void update_preview() {
    if (!preview_tex_) return;
    std::vector<uint8_t> nv12;
    int w = 0, h = 0;
    if (!player_->copy_preview(nv12, w, h, preview_seen_)) return;
    std::vector<uint8_t> thumb(nv12_size(kPreviewW, kPreviewH));
    scale_nv12_letterbox(nv12.data(), uint32_t(w), uint32_t(h), thumb.data(), kPreviewW, kPreviewH);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(preview_tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
      nv12_to_bgra(thumb.data(), kPreviewW, kPreviewH, static_cast<uint8_t*>(m.pData), m.RowPitch);
      g_ctx->Unmap(preview_tex_, 0);
    }
  }

  // ---- camera check ----
  void run_camera_check() {
    if (check_thread_.joinable()) check_thread_.join();
    { std::lock_guard<std::mutex> lk(check_.mu); check_.text = "Checking camera..."; check_.done = false; }
    check_thread_ = std::thread([this] {
      wchar_t exe[MAX_PATH];
      GetModuleFileNameW(nullptr, exe, MAX_PATH);
      std::filesystem::path reg = std::filesystem::path(exe).parent_path() / L"vtc_register.exe";
      std::string text; bool ok = false;
      if (!std::filesystem::exists(reg)) text = "vtc_register.exe not found next to the controller";
      else {
        std::wstring cmd = L"\"" + reg.wstring() + L"\" check";
        STARTUPINFOW si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
          WaitForSingleObject(pi.hProcess, 15000);
          DWORD code = 1;
          GetExitCodeProcess(pi.hProcess, &code);
          CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
          ok = code == 0;
          text = ok ? "Camera 'Virtual Training Camera' is registered and visible" : "Camera NOT visible to Windows - run the installer / see README (vtc_register check)";
        } else text = "could not run vtc_register.exe";
      }
      std::lock_guard<std::mutex> lk(check_.mu);
      check_.text = text; check_.ok = ok; check_.done = true;
    });
  }

  // ---- playlist ----
  void add_paths(const std::vector<std::wstring>& paths) {
    std::vector<std::wstring> flat;
    for (auto& p : paths) {
      std::error_code ec;
      if (std::filesystem::is_directory(p, ec)) { for (auto& f : scan_folder(p)) flat.push_back(f); }
      else if (p.size() > 4 && (_wcsicmp(p.c_str() + p.size() - 5, L".m3u8") == 0 || _wcsicmp(p.c_str() + p.size() - 4, L".m3u") == 0)) { for (auto& f : load_m3u8(p)) flat.push_back(f); }
      else flat.push_back(p);
    }
    std::vector<std::wstring> to_probe;
    for (auto& f : flat) {
      PlaylistItem it;
      it.path = f;
      items_.push_back(it);
      to_probe.push_back(f);
    }
    sync_playlist();
    start_probe(to_probe);
  }

  void start_probe(std::vector<std::wstring> paths) {
    if (paths.empty()) return;
    if (probe_thread_.joinable()) probe_thread_.join();
    probe_thread_ = std::thread([this, paths] {
      for (auto& p : paths) {
        MediaInfo mi; std::string err;
        const bool ok = probe_media(wide_to_utf8(p), mi, err);
        std::lock_guard<std::mutex> lk(probe_mu_);
        probe_results_.push_back({p, ok, mi, err});
      }
    });
  }

  void pump_background() {
    {
      std::lock_guard<std::mutex> lk(probe_mu_);
      for (auto& r : probe_results_)
        for (auto& it : items_)
          if (it.path == r.path) {
            it.probed = true; it.duration = r.info.duration; it.width = r.info.width; it.height = r.info.height;
            it.has_audio = r.info.has_audio; it.error = r.ok ? std::string() : r.error;
          }
      probe_results_.clear();
    }
    for (auto& e : player_->drain_errors()) {
      if (e.first >= 0 && e.first < int(items_.size())) items_[size_t(e.first)].error = e.second;
      last_error_ = e.second;
    }
  }

  void sync_playlist() {
    std::vector<std::string> paths;
    settings_.playlist.clear();
    for (auto& it : items_) { paths.push_back(wide_to_utf8(it.path)); settings_.playlist.push_back(paths.back()); }
    player_->set_playlist(paths);
  }

  void write_playback_log(const std::string& s, const std::string& e, const std::string& p) {
    std::lock_guard<std::mutex> lk(log_mu_);
    const std::wstring path = appdata_dir() + L"\\playback-log.csv";
    const bool exists = std::filesystem::exists(path);
    std::ofstream f(path, std::ios::app);
    if (!exists) f << "start_utc,end_utc,file\n";
    std::string q;
    for (char c : p) { if (c == '"') q += '"'; q += c; }
    f << s << "," << e << ",\"" << q << "\"\n";
  }

  // ---- UI sections ----
  static std::string fmt_time(double s) {
    if (s < 0) s = 0;
    const int t = int(s);
    char b[32];
    snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
    return b;
  }

  void draw_top(const PlayerStatus& st) {
    ImGui::TextUnformatted("Virtual Training Camera - controller");
    {
      std::lock_guard<std::mutex> lk(check_.mu);
      ImGui::TextColored(check_.ok ? ImVec4(0.4f, 0.9f, 0.4f, 1) : ImVec4(1.0f, 0.7f, 0.3f, 1), "%s", check_.text.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Re-check")) run_camera_check();

    if (preview_srv_) ImGui::Image((ImTextureID)(intptr_t)preview_srv_, ImVec2(320, 180));
    ImGui::SameLine();
    ImGui::BeginGroup();
    const char* states[] = {"Stopped", "Playing", "Paused", "Gap (between videos)"};
    ImGui::Text("State: %s", states[int(st.state)]);
    ImGui::Text("Camera feed: %s, %.1f fps, frame #%lld", st.publish_ok ? "writing" : "NOT WRITING", st.out_fps, (long long)st.frames_published);
    if (!frame_error_.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", frame_error_.c_str());
    if (!st.message.empty()) ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "%s", st.message.c_str());
    if (!last_error_.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "Last error: %s", last_error_.c_str());
    bool changed = false;
    const char* sizes[] = {"1280 x 720 (default)", "1920 x 1080", "640 x 480"};
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("Output size", &settings_.size_choice, sizes, 3)) { apply_size_choice(settings_); changed = true; }
    const char* fits[] = {"Letterbox (keep aspect)", "Crop to fill", "Stretch"};
    int fit = int(settings_.player.fit);
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("Fit", &fit, fits, 3)) { settings_.player.fit = FitMode(fit); changed = true; }
    if (ImGui::Checkbox("Show test pattern when idle (otherwise black)", &settings_.player.idle_test_pattern)) changed = true;
    if (changed) push_config();
    ImGui::EndGroup();
  }

  void draw_transport(const PlayerStatus& st) {
    const bool playing = st.state == PlayState::Playing;
    if (ImGui::Button(playing ? "Pause" : "Play", ImVec2(80, 0))) {
      if (playing) player_->pause();
      else if (st.state == PlayState::Paused) player_->play(-1);
      else player_->play(selected_ >= 0 ? selected_ : -1);
    }
    ImGui::SameLine(); if (ImGui::Button("Stop", ImVec2(60, 0))) player_->stop();
    ImGui::SameLine(); if (ImGui::Button("Prev", ImVec2(60, 0))) player_->prev();
    ImGui::SameLine(); if (ImGui::Button("Next", ImVec2(60, 0))) player_->next();
    ImGui::SameLine();
    const char* reps[] = {"Repeat: off", "Repeat: one", "Repeat: all"};
    int rep = int(settings_.player.repeat);
    ImGui::SetNextItemWidth(130);
    bool changed = false;
    if (ImGui::Combo("##rep", &rep, reps, 3)) { settings_.player.repeat = RepeatMode(rep); changed = true; }
    ImGui::SameLine();
    if (ImGui::Checkbox("Shuffle", &settings_.player.shuffle)) changed = true;
    ImGui::SameLine();
    float gap = float(settings_.player.gap_sec);
    ImGui::SetNextItemWidth(120);
    if (ImGui::SliderFloat("Gap (s)", &gap, 0.0f, 10.0f, "%.1f")) { settings_.player.gap_sec = gap; changed = true; }
    if (changed) push_config();

    float pos = float(st.pos), dur = float(std::max(0.1, st.dur));
    if (seeking_) pos = seek_value_;
    ImGui::SetNextItemWidth(-130);
    if (ImGui::SliderFloat("##seek", &pos, 0.0f, dur, "")) { seeking_ = true; seek_value_ = pos; }
    if (ImGui::IsItemDeactivatedAfterEdit()) { player_->seek(double(seek_value_)); seeking_ = false; }
    ImGui::SameLine();
    ImGui::Text("%s / %s", fmt_time(double(pos)).c_str(), fmt_time(st.dur).c_str());
  }

  void draw_audio() {
    ImGui::TextUnformatted("Microphone feed (route into the target app via VB-Audio Virtual Cable -> choose 'CABLE Output' as its microphone)");
    std::string cur = "(default device)";
    for (auto& d : devices_) if (utf8_to_wide(settings_.audio_device_id) == d.id) cur = wide_to_utf8(d.name);
    if (settings_.audio_device_id.empty() && audio_.is_open()) cur = wide_to_utf8(audio_.device_name()) + " (auto)";
    ImGui::SetNextItemWidth(380);
    if (ImGui::BeginCombo("Audio output device", cur.c_str())) {
      if (ImGui::Selectable("Auto (prefer CABLE Input)", settings_.audio_device_id.empty())) { settings_.audio_device_id.clear(); open_audio(); push_config(); }
      for (auto& d : devices_) {
        const bool sel = utf8_to_wide(settings_.audio_device_id) == d.id;
        if (ImGui::Selectable(wide_to_utf8(d.name).c_str(), sel)) { settings_.audio_device_id = wide_to_utf8(d.id); open_audio(); push_config(); }
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh devices")) { refresh_audio_devices(); open_audio(); push_config(); }
    if (!audio_.is_open()) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "Audio output not open: %s", audio_error_.c_str());
    else if (!has_cable_) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "VB-Audio Virtual Cable ('CABLE Input') not found - install it from https://vb-audio.com/Cable/ so apps can use this audio as a microphone. Currently playing to: %s", wide_to_utf8(audio_.device_name()).c_str());
    else ImGui::Text("Playing to: %s", wide_to_utf8(audio_.device_name()).c_str());

    const char* srcs[] = {"Video audio", "Background noise file", "Both mixed", "None (silence)"};
    int src = int(settings_.player.audio_source);
    ImGui::SetNextItemWidth(220);
    bool changed = false;
    if (ImGui::Combo("Audio source", &src, srcs, 4)) { settings_.player.audio_source = AudioSource(src); changed = true; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    if (ImGui::SliderFloat("Video vol", &settings_.player.video_volume, 0.0f, 1.5f, "%.2f")) changed = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    if (ImGui::SliderFloat("Noise vol", &settings_.player.noise_volume, 0.0f, 1.5f, "%.2f")) changed = true;
    if (changed) push_config();

    ImGui::Text("Noise file: %s", settings_.noise_file.empty() ? "(none)" : settings_.noise_file.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Browse...")) {
      auto f = pick_files(hwnd_, {{L"Audio", L"*.wav;*.mp3;*.flac;*.m4a;*.ogg;*.aac;*.mp4"}, {L"All files", L"*.*"}}, false);
      if (!f.empty()) {
        settings_.noise_file = wide_to_utf8(f[0]);
        player_->set_noise_file(settings_.noise_file);
        if (settings_.player.audio_source == AudioSource::VideoAudio) { settings_.player.audio_source = AudioSource::Both; push_config(); }
      }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) { settings_.noise_file.clear(); player_->set_noise_file(""); }
  }

  void draw_playlist(const PlayerStatus& st) {
    if (ImGui::Button("Add files...")) {
      auto f = pick_files(hwnd_, {{L"Video files", L"*.mp4;*.mov;*.mkv;*.avi;*.webm;*.m4v;*.wmv"}, {L"All files", L"*.*"}}, true);
      add_paths(f);
    }
    ImGui::SameLine();
    if (ImGui::Button("Add folder...")) { auto d = pick_folder(hwnd_); if (!d.empty()) add_paths({d}); }
    ImGui::SameLine();
    if (ImGui::Button("Remove") && selected_ >= 0 && selected_ < int(items_.size())) { items_.erase(items_.begin() + selected_); selected_ = -1; sync_playlist(); }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { items_.clear(); selected_ = -1; sync_playlist(); }
    ImGui::SameLine();
    if (ImGui::Button("Up") && selected_ > 0) { std::swap(items_[size_t(selected_)], items_[size_t(selected_ - 1)]); --selected_; sync_playlist(); }
    ImGui::SameLine();
    if (ImGui::Button("Down") && selected_ >= 0 && selected_ + 1 < int(items_.size())) { std::swap(items_[size_t(selected_)], items_[size_t(selected_ + 1)]); ++selected_; sync_playlist(); }
    ImGui::SameLine();
    if (ImGui::Button("Load playlist...")) {
      auto f = pick_files(hwnd_, {{L"Playlist", L"*.m3u8;*.m3u"}}, false);
      if (!f.empty()) { items_.clear(); selected_ = -1; add_paths({f[0]}); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save playlist...")) {
      auto f = save_file(hwnd_, L"playlist.m3u8", {{L"Playlist", L"*.m3u8"}});
      if (!f.empty()) { std::vector<std::wstring> ps; for (auto& it : items_) ps.push_back(it.path); save_m3u8(f, ps); }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(drag & drop files or folders onto the window)");

    if (ImGui::BeginTable("playlist", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable, ImVec2(0, -1))) {
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 36);
      ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 60);
      ImGui::TableSetupColumn("Resolution", ImGuiTableColumnFlags_WidthFixed, 90);
      ImGui::TableSetupColumn("Audio", ImGuiTableColumnFlags_WidthFixed, 50);
      ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableHeadersRow();
      for (int i = 0; i < int(items_.size()); ++i) {
        const auto& it = items_[size_t(i)];
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        const bool is_cur = st.state != PlayState::Stopped && st.index == i;
        char lbl[32]; snprintf(lbl, sizeof(lbl), "%s%d##row%d", is_cur ? ">" : "", i + 1, i);
        if (ImGui::Selectable(lbl, selected_ == i, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
          selected_ = i;
          if (ImGui::IsMouseDoubleClicked(0)) player_->play(i);
        }
        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(wide_to_utf8(file_name_of(it.path)).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", wide_to_utf8(it.path).c_str());
        ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(it.probed && it.error.empty() ? fmt_time(it.duration).c_str() : "-");
        ImGui::TableSetColumnIndex(3); if (it.probed && it.error.empty()) ImGui::Text("%dx%d", it.width, it.height); else ImGui::TextUnformatted("-");
        ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(it.probed && it.error.empty() ? (it.has_audio ? "yes" : "no") : "-");
        ImGui::TableSetColumnIndex(5);
        if (!it.error.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", it.error.c_str());
        else if (is_cur) ImGui::TextUnformatted(st.state == PlayState::Playing ? "playing" : st.state == PlayState::Paused ? "paused" : "next");
        else if (!it.probed) ImGui::TextDisabled("probing...");
      }
      ImGui::EndTable();
    }
  }

  struct ProbeResult { std::wstring path; bool ok; MediaInfo info; std::string error; };

  HWND hwnd_;
  Cli cli_;
  Settings settings_;
  SharedFrameSink sink_;
  AudioOut audio_;
  std::unique_ptr<Player> player_;
  std::vector<AudioDeviceInfo> devices_;
  std::string audio_error_, frame_error_, last_error_;
  bool has_cable_ = false;
  std::vector<PlaylistItem> items_;
  int selected_ = -1;
  PlayerStatus status_;
  bool seeking_ = false;
  float seek_value_ = 0;
  bool exit_posted_ = false;
  ID3D11Texture2D* preview_tex_ = nullptr;
  ID3D11ShaderResourceView* preview_srv_ = nullptr;
  int64_t preview_seen_ = 0;
  CameraCheck check_;
  std::thread check_thread_, probe_thread_;
  std::mutex probe_mu_, log_mu_;
  std::vector<ProbeResult> probe_results_;
};

App* g_app = nullptr;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return TRUE;
  switch (msg) {
    case WM_SIZE:
      if (g_dev && wp != SIZE_MINIMIZED) {
        cleanup_rtv();
        g_swap->ResizeBuffers(0, UINT(LOWORD(lp)), UINT(HIWORD(lp)), DXGI_FORMAT_UNKNOWN, 0);
        create_rtv();
      }
      return 0;
    case WM_DROPFILES: {
      HDROP h = reinterpret_cast<HDROP>(wp);
      const UINT n = DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0);
      std::vector<std::wstring> paths;
      for (UINT i = 0; i < n; ++i) {
        wchar_t buf[MAX_PATH * 2];
        if (DragQueryFileW(h, i, buf, UINT(std::size(buf)))) paths.push_back(buf);
      }
      DragFinish(h);
      if (g_app) g_app->on_drop(paths);
      return 0;
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
  const Cli cli = parse_cli();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  log_init("vtc_controller");
  if (!cli.self_test.empty()) return run_self_test(cli.self_test);

  // One controller at a time: two writers would fight over the shared frame buffer.
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\VirtualTrainingCameraController");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    MessageBoxW(nullptr, L"The Virtual Training Camera controller is already running.", L"Virtual Training Camera", MB_OK | MB_ICONINFORMATION);
    return 1;
  }

  ImGui_ImplWin32_EnableDpiAwareness();
  WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, WndProc, 0, 0, hInst, LoadIconW(nullptr, IDI_APPLICATION), LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"VtcController", nullptr};
  RegisterClassExW(&wc);

  // Overlay-style window (no taskbar button) unless --debug is passed.
  // WS_EX_TOOLWINDOW keeps the window out of the taskbar and most Alt+Tab lists.
  DWORD exStyle = cli.debug ? 0 : WS_EX_TOOLWINDOW;
  HWND hwnd = CreateWindowExW(exStyle, wc.lpszClassName, L"Virtual Training Camera - Controller",
                              WS_OVERLAPPEDWINDOW, 100, 60, 1180, 860, nullptr, nullptr, hInst, nullptr);
  if (!create_device(hwnd)) {
    MessageBoxW(nullptr, L"Could not create a Direct3D 11 device.", L"Virtual Training Camera", MB_OK | MB_ICONERROR);
    return 2;
  }
  DragAcceptFiles(hwnd, TRUE);

  if (!cli.debug) {
    // Keep the window above other windows.
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);

    // Exclude window contents from most screen-capture / recording APIs (Win10 2004+).
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
    SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
  }

  ShowWindow(hwnd, cli.minimized ? SW_SHOWMINNOACTIVE : SW_SHOWDEFAULT);
  UpdateWindow(hwnd);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  const float dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
  ImGui::StyleColorsDark();
  ImGui::GetStyle().ScaleAllSizes(dpi);
  io.FontGlobalScale = dpi;
  ImGui_ImplWin32_Init(hwnd);
  ImGui_ImplDX11_Init(g_dev, g_ctx);

  {
    App app(hwnd, cli);
    g_app = &app;
    app.init();
    bool done = false;
    while (!done) {
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (msg.message == WM_QUIT) done = true;
      }
      if (done) break;
      if (IsIconic(hwnd)) { Sleep(30); }
      ImGui_ImplDX11_NewFrame();
      ImGui_ImplWin32_NewFrame();
      ImGui::NewFrame();
      app.frame();
      ImGui::Render();
      const float clear[4] = {0.08f, 0.08f, 0.09f, 1.0f};
      g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
      g_ctx->ClearRenderTargetView(g_rtv, clear);
      ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
      g_swap->Present(1, 0);
    }
    g_app = nullptr;
  }

  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  cleanup_rtv();
  if (g_swap) g_swap->Release();
  if (g_ctx) g_ctx->Release();
  if (g_dev) g_dev->Release();
  DestroyWindow(hwnd);
  UnregisterClassW(wc.lpszClassName, hInst);
  if (mutex) CloseHandle(mutex);
  return 0;
}
