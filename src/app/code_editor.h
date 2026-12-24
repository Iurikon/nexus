#pragma once

#include <map>
#include <nexus/workspace_files.h>

namespace nexus::app {

struct CodeEditor {
  struct Folder { std::vector<WorkspaceFiles::Entry> entries; std::string error; };
  std::map<std::string, Folder> folders;
  std::string selected, select_next, close_tab, reload_tab, error, search;
  int search_offset = -1;
  bool search_open = false, search_focus = false, close_window = false;
  int select_at = -1;

  void draw(WorkspaceFiles&, bool& open, bool enabled);
};

}
