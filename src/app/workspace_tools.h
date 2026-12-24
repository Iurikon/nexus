#pragma once

#include <memory>
#include <nexus/workspace_files.h>

namespace nexus::app {

struct TerminalView;
struct CodeEditor;

class WorkspaceTools {
 public:
  explicit WorkspaceTools(bool enabled = true);
  ~WorkspaceTools();
  ToolResult resolve_dirty(DirtyChoice, std::string& error);
  bool has_dirty() const;
  void set_workspace(std::filesystem::path);
  ToolResult open_file(std::string_view relative, std::string& error);
  bool edit_file(std::string_view relative, std::string_view utf8);
  ToolResult save_file(std::string_view relative, std::string& error);
  ToolResult close_file(std::string_view relative, std::optional<DirtyChoice>, std::string& error);
  const std::vector<EditorDocument>& documents() const;
  void draw_terminal();
  void draw_editor(bool& open);

 private:
  bool enabled_;
  WorkspaceFiles files_;
  std::unique_ptr<TerminalView> terminal_;
  std::unique_ptr<CodeEditor> editor_;
};

}
