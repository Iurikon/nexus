#include <app/workspace_tools.h>
#include <app/code_editor.h>
#include <app/terminal_view.h>
#include <app/workspace_model.h>
#include <nexus/config.h>

#include <algorithm>
#include <utility>

namespace nexus::app {

WorkspaceTools::WorkspaceTools(bool enabled) : enabled_(enabled) {}
WorkspaceTools::~WorkspaceTools() = default;

void WorkspaceTools::set_workspace(std::filesystem::path workspace) {
  std::vector<WorkspaceFolder> folders;
  if (!workspace.empty()) folders.push_back({{}, path_to_utf8(workspace)});
  name_folders(folders);
  update_folders(folders, false, {});
}

void WorkspaceTools::set_folders(const std::vector<WorkspaceFolder>& folders,
                                 const std::vector<PreparedWorkspaceRoot>& prepared_roots) {
  update_folders(folders, true, prepared_roots);
}

void WorkspaceTools::update_folders(const std::vector<WorkspaceFolder>& folders, bool preserve_dirty,
                                    const std::vector<PreparedWorkspaceRoot>& prepared_roots) {
  if (folders == files_.folders()) return;
  const auto stays = [&](std::string_view path) {
    return std::ranges::any_of(folders, [&](const WorkspaceFolder& folder) {
      return !folder.missing && same_path(folder.path, path);
    });
  };
  const bool same_editor = std::ranges::any_of(
      files_.folders(), [&](const WorkspaceFolder& folder) { return stays(folder.path); });
  std::string selected;
  if (editor_) {
    const auto& documents = files_.documents();   // compares texts, as this is on the draw thread
    const auto shown = std::ranges::find(documents, editor_->selected, &EditorDocument::path);
    if (shown != documents.end()) selected = files_.absolute_path(shown - documents.begin());
  }
  files_.set_folders(folders, preserve_dirty, prepared_roots);

  if (!same_editor && files_.documents().empty()) {
    editor_.reset();
  } else if (editor_) {   // the labels of its files may be others now
    editor_->folders.clear();
    editor_->selected.clear();
    for (std::size_t i = 0; !selected.empty() && i < files_.documents().size(); ++i) {
      if (same_path(files_.absolute_path(i), selected)) {
        editor_->selected = editor_->select_next = files_.documents()[i].path;
      }
    }
  }
  std::erase_if(terminals_, [&](auto& entry) {
    if (stays(entry.first)) return false;
    if (retire_) retire_(std::move(entry.second));
    return true;
  });
  if (!stays(terminal_folder_)) terminal_folder_.clear();
}

ToolResult WorkspaceTools::resolve_dirty(DirtyChoice choice, std::string& error) {
  return files_.resolve_dirty(choice, error);
}

bool WorkspaceTools::has_dirty() const { return files_.has_dirty(); }

bool WorkspaceTools::has_dirty_in(std::string_view folder_path) const {
  return files_.has_dirty_in(folder_path);
}

ToolResult WorkspaceTools::resolve_dirty_in(std::string_view folder_path, DirtyChoice choice,
                                            std::string& error) {
  return files_.resolve_dirty_in(folder_path, choice, error);
}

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

}  // namespace nexus::app
