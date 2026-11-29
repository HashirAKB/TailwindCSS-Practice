#pragma once
#include <cstdint>
#include <string>

namespace vtc {

enum class FitMode { Letterbox, Crop, Stretch };
enum class RepeatMode { Off, One, All };
enum class AudioSource { VideoAudio, NoiseFile, Both, None };
enum class PlayState { Stopped, Playing, Paused, Gap };

struct PlaylistItem {
  std::wstring path;
  double duration = 0;
  int width = 0, height = 0;
  bool has_audio = false;
  bool probed = false;
  std::string error;
};

}  // namespace vtc
