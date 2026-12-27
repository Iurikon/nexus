#pragma once

#include <future>
#include <map>
#include <app/folder_files.h>

namespace nexus::app {

struct CodeEditor {
  struct Folder {
    std::future<FolderFiles::Listing> loading;   // a worker reads it, since a drive can be slow
    FolderFiles::Listing listing;
  };
  std::map<std::string, Folder> folders;
  std::string selected, select_next, close_tab, reload_tab, error, search;
  int search_offset = -1;
  bool search_open = false, search_focus = false, close_window = false;
  int select_at = -1;

  void draw(FolderFiles&, bool& open, bool enabled, int slot);
};

}
