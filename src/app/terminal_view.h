#pragma once

#include <nexus/terminal.h>
#include <utility>

namespace nexus::app {

struct TerminalView {
  TerminalView();
  const int folder_id;
  Terminal terminal;
  TerminalScreen screen{{80, 24}};
  bool started = false, focus = false, sent_focus = false;
  int last_drawn = -1;
  unsigned window = 0;                     // id of its child window in the last frame
  std::optional<std::pair<int, int>> selection_start, selection_end;
  std::string input_error;

  void draw(const std::filesystem::path& workspace, bool take_focus);
};

}
