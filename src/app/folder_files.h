#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nexus/workspace.h>
#include <nexus/workspace_files.h>

namespace nexus::app {

// The files of all folders of a workspace: one WorkspaceFiles per folder that exists. With one
// folder all paths are relative to it. With several they are named paths, "<folder name>/<path>",
// and a file belongs to the deepest folder that holds it, so that it is never open twice.
class FolderFiles {
 public:
  // Folders that stay keep their files. A new folder in prepared_roots needs no disk access.
  void set_folders(const std::vector<WorkspaceFolder>& folders, bool preserve_dirty = false,
                   const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
  const std::vector<WorkspaceFolder>& folders() const { return folders_; }   // also the missing ones
  bool several() const { return existing_.size() > 1; }      // paths below are named paths
  bool usable() const;                                    // at least one folder can be opened

  // As in WorkspaceFiles:
  ToolResult resolve_dirty(DirtyChoice, std::string& error);
  bool has_dirty() const;
  ToolResult open_file(std::string_view, std::string& error);
  bool edit_file(std::string_view, std::string_view utf8);
  ToolResult save_file(std::string_view, std::string& error);
  ToolResult close_file(std::string_view, std::optional<DirtyChoice>, std::string& error);
  ToolResult reload_file(std::string_view, std::string& error);
  // Folder by folder. Saving, editing and reloading keep references to its elements valid.
  const std::vector<EditorDocument>& documents() const;
  std::optional<std::size_t> find_document(std::string_view) const;
  std::string_view opened_path() const { return opened_path_; }
  std::vector<WorkspaceFiles::Entry> list(std::string_view directory, std::string& error) const;
  struct Listing { std::vector<WorkspaceFiles::Entry> entries; std::string error; };
  // The work of list(). It owns what it needs, so it can run on any thread.
  std::function<Listing()> lister(std::string_view directory) const;

  bool has_dirty_in(std::string_view folder_path) const;
  // Discard closes the unsaved files of the folder.
  ToolResult resolve_dirty_in(std::string_view folder_path, DirtyChoice, std::string& error);

  // Where the folder is on the disk; empty if it cannot be opened.
  std::filesystem::path directory(std::string_view folder_path) const;
  std::string absolute_path(std::size_t document) const;  // stays when the folders change

 private:
  struct Root {
    WorkspaceFolder folder;
    WorkspaceFiles files;
  };
  struct Place { std::size_t root = 0; std::string relative; };
  struct Held { std::size_t root = 0, index = 0; };       // where a document is

  std::optional<Place> owner(std::string_view absolute) const;
  std::string_view owner_path(std::size_t index) const;
  std::optional<Place> place(std::string_view named) const;
  std::optional<Held> held(std::string_view) const;
  const std::string& path_of(const Held&) const;          // relative to its folder
  const Root* root_at(std::string_view folder_path) const;
  void sync();                                            // documents_ from the roots

  std::vector<WorkspaceFolder> folders_, existing_;
  std::vector<Root> roots_;                               // active roots first, then backing stores still holding open files
  std::vector<EditorDocument> documents_;
  std::vector<Held> held_;
  std::string opened_path_;
};

}  // namespace nexus::app
