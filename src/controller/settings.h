#pragma once
#include <string>
#include <vector>

#include "player.h"

namespace vtc {

struct Settings {
  PlayerConfig player;
  int size_choice = 0;            // 0=720p 1=1080p 2=480p
  std::string audio_device_id;    // utf8 endpoint id ("" = auto: prefer CABLE Input)
  std::string noise_file;         // utf8
  std::vector<std::string> playlist;  // utf8 paths
};

Settings load_settings();
void save_settings(const Settings& s);
void apply_size_choice(Settings& s);

}  // namespace vtc
