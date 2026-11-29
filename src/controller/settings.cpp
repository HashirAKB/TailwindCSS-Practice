#include "settings.h"

#include <fstream>

#include "../../third_party/json/json.hpp"
#include "util.h"

namespace vtc {

using nlohmann::json;

static std::wstring settings_path() { return appdata_dir() + L"\\settings.json"; }

void apply_size_choice(Settings& s) {
  switch (s.size_choice) {
    case 1: s.player.out_w = 1920; s.player.out_h = 1080; break;
    case 2: s.player.out_w = 640; s.player.out_h = 480; break;
    default: s.player.out_w = 1280; s.player.out_h = 720; break;
  }
}

Settings load_settings() {
  Settings s;
  try {
    std::ifstream f(settings_path());
    if (!f) return s;
    json j = json::parse(f, nullptr, true, true);
    s.size_choice = j.value("size_choice", 0);
    s.player.fit = FitMode(j.value("fit", 0));
    s.player.repeat = RepeatMode(j.value("repeat", 0));
    s.player.shuffle = j.value("shuffle", false);
    s.player.gap_sec = j.value("gap_sec", 0.0);
    s.player.idle_test_pattern = j.value("idle_test_pattern", false);
    s.player.audio_source = AudioSource(j.value("audio_source", 0));
    s.player.video_volume = j.value("video_volume", 1.0f);
    s.player.noise_volume = j.value("noise_volume", 0.5f);
    s.audio_device_id = j.value("audio_device_id", std::string());
    s.noise_file = j.value("noise_file", std::string());
    if (j.contains("playlist")) for (auto& p : j["playlist"]) s.playlist.push_back(p.get<std::string>());
  } catch (...) {
    s = Settings{};
  }
  if (s.size_choice < 0 || s.size_choice > 2) s.size_choice = 0;
  apply_size_choice(s);
  return s;
}

void save_settings(const Settings& s) {
  try {
    json j;
    j["size_choice"] = s.size_choice;
    j["fit"] = int(s.player.fit);
    j["repeat"] = int(s.player.repeat);
    j["shuffle"] = s.player.shuffle;
    j["gap_sec"] = s.player.gap_sec;
    j["idle_test_pattern"] = s.player.idle_test_pattern;
    j["audio_source"] = int(s.player.audio_source);
    j["video_volume"] = s.player.video_volume;
    j["noise_volume"] = s.player.noise_volume;
    j["audio_device_id"] = s.audio_device_id;
    j["noise_file"] = s.noise_file;
    j["playlist"] = s.playlist;
    std::ofstream f(settings_path());
    f << j.dump(2);
  } catch (...) {
  }
}

}  // namespace vtc
