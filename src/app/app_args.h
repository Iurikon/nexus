#pragma once
#include <string>
#include <vector>

namespace nexus::app {

struct AppArgs {
  bool demo = false;
  std::string screenshot;                  // empty: normal window
  int frames = 1;                          // 1 to 100000
  int width = 1600, height = 900;          // 640x360 to 7680x4320
  std::string select;                      // agent to select, for screenshots
  std::string error;                       // not empty: print it, exit 2
};
AppArgs parse_args(const std::vector<std::string>& args);   // without program name
}
