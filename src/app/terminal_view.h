#pragma once

#include <nexus/terminal.h>
#include <utility>

namespace nexus::app {

struct TerminalView {
  Terminal terminal;
  TerminalScreen screen{{80, 24}};
  bool started = false, focus = false, sent_focus = false;
  int last_drawn = -1;
  std::optional<std::pair<int, int>> selection_start, selection_end;
  std::string input_error;

  void draw(const std::filesystem::path& workspace);
};

}
