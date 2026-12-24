#include <app/workspace_tools.h>
#include <app/code_editor.h>
#include <app/terminal_view.h>

namespace nexus::app {

WorkspaceTools::WorkspaceTools(bool enabled) : enabled_(enabled) {}
WorkspaceTools::~WorkspaceTools() = default;

void WorkspaceTools::set_workspace(std::filesystem::path workspace) {
  if (files_.set_workspace(workspace)) {
    if (terminal_) terminal_->terminal.stop();
    terminal_.reset();
    editor_.reset();
  }
}

ToolResult WorkspaceTools::resolve_dirty(DirtyChoice choice, std::string& error) {
  return files_.resolve_dirty(choice, error);
}

bool WorkspaceTools::has_dirty() const { return files_.has_dirty(); }

ToolResult WorkspaceTools::open_file(std::string_view path, std::string& error) {
  if (!enabled_) {
    error = "Could not open file";
    return ToolResult::error;
  }
  return files_.open_file(path, error);
}

bool WorkspaceTools::edit_file(std::string_view path, std::string_view utf8) {
  return files_.edit_file(path, utf8);
}

ToolResult WorkspaceTools::save_file(std::string_view path, std::string& error) {
  return files_.save_file(path, error);
}

ToolResult WorkspaceTools::close_file(std::string_view path, std::optional<DirtyChoice> choice,
                                      std::string& error) {
  return files_.close_file(path, choice, error);
}

const std::vector<EditorDocument>& WorkspaceTools::documents() const { return files_.documents(); }

}
