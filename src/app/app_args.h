#pragma once
#include <app/theme_model.h>

#include <optional>
#include <string>
#include <vector>

namespace nexus::app {

struct AppArgs {
  bool demo = false;
  bool setup = false;
  bool update = false;                    // with --demo, show a simulated update
  std::string screenshot;                  // empty: normal window
  int frames = 1;                          // 1 to 100000
  int width = 1600, height = 900;          // 640x360 to 7680x4320
  std::string select;                      // agent to select, for screenshots
  std::string error;                       // not empty: print it, exit 2
  int offices = 1;                         // 1 to 4, for screenshots
  std::optional<ThemeId> theme;
  std::optional<ThemeId> switch_from;
  bool version = false;                    // print it, exit 0
  bool multi_root = false;                 // the first office has three folders, for screenshots
};
AppArgs parse_args(const std::vector<std::string>& args);   // without program name
}
