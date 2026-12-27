#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <app/folder_files.h>

namespace nexus::app {

struct TerminalView;
struct CodeEditor;

class WorkspaceTools {
 public:
  explicit WorkspaceTools(bool enabled = true);
  ~WorkspaceTools();
  ToolResult resolve_dirty(DirtyChoice, std::string& error);
  bool has_dirty() const;
  void set_workspace(std::filesystem::path);               // one folder, or none if empty
  // Folders that stay keep files and shell. A new folder in prepared_roots needs no disk access.
  void set_folders(const std::vector<WorkspaceFolder>& folders,
                   const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
  bool has_dirty_in(std::string_view folder_path) const;
  ToolResult resolve_dirty_in(std::string_view folder_path, DirtyChoice, std::string& error);
  // Gets every shell that is no longer needed, because its end may take a moment.
  // Without one they end at once.
  void set_retire(std::function<void(std::shared_ptr<void>)> retire) { retire_ = std::move(retire); }
  ToolResult open_file(std::string_view relative, std::string& error);
  bool edit_file(std::string_view relative, std::string_view utf8);
  ToolResult save_file(std::string_view relative, std::string& error);
  ToolResult close_file(std::string_view relative, std::optional<DirtyChoice>, std::string& error);
  const std::vector<EditorDocument>& documents() const;
  // take_focus: whether a terminal that was not drawn in the frame before takes the keyboard
  void draw_terminal(bool take_focus = true);
  void draw_editor(bool& open, int slot = 0);

 private:
  void update_folders(const std::vector<WorkspaceFolder>&, bool preserve_dirty,
                      const std::vector<PreparedWorkspaceRoot>& prepared_roots);
  bool enabled_;
  FolderFiles files_;
  std::function<void(std::shared_ptr<void>)> retire_;
  std::map<std::string, std::shared_ptr<TerminalView>> terminals_;   // by folder path, once shown
  std::string terminal_folder_;                            // path of the folder whose shell shows
  std::unique_ptr<CodeEditor> editor_;
};

}
