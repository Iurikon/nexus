#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app {

struct Sprite {
  std::string file;
  int frame_w = 0, frame_h = 0, frames = 1;
  double fps = 1;
  bool loop = true;
  double anchor_x = 0, anchor_y = 0;
};
struct Manifest { std::map<std::string, Sprite> sprites; std::vector<std::string> warnings; };
Manifest parse_manifest(std::string_view json);
int frame_at(const Sprite&, std::int64_t elapsed_ms);
}
