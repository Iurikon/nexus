#include <app/office.h>

#include <algorithm>
#include <utility>

#include <app/workspace_model.h>
#include <nexus/config.h>

namespace nexus::app {

Office::Office(int office_id, int office_slot, SessionOptions options, bool demo, Retirer& retirer,
               const std::vector<PreparedWorkspaceRoot>& prepared_roots)
    : id(office_id), slot(office_slot), session(std::make_unique<Session>(std::move(options))),
      tools(std::make_shared<WorkspaceTools>(!demo)), demo_(demo), retirer_(retirer) {
  tools->set_retire([this](std::shared_ptr<void> shell) { retirer_.retire(std::move(shell)); });
  follow_workspace(prepared_roots);
  workspace_draft = field_text(workspace);
}

bool Office::follow_workspace(const std::vector<PreparedWorkspaceRoot>& prepared_roots) {
  const std::vector<WorkspaceFolder> before = existing_folders(workspace.folders);
  workspace = session->workspace_info();
  tools->set_folders(workspace.folders, prepared_roots);
  const std::vector<WorkspaceFolder> now = existing_folders(workspace.folders);
  const auto stays = [&](const std::string& path) {
    return std::ranges::find(now, path, &WorkspaceFolder::path) != now.end();
  };
  std::erase_if(source_controls, [&](auto& entry) {
    if (stays(entry.first)) return false;
    retirer_.retire(std::move(entry.second));
    return true;
  });
  if (!stays(source_control_folder)) source_control_folder.clear();
  return before.empty() != now.empty() ||
         (!now.empty() && !same_path(before.front().path, now.front().path));
}

SourceControlView& Office::source_control(const std::string& folder) {
  std::shared_ptr<SourceControlView>& view = source_controls[folder];
  if (!view) {
    view = std::make_shared<SourceControlView>(demo_);
    view->set_workspace(path_from_utf8(folder));
  }
  return *view;
}

void Office::retire_tools() {
  retirer_.retire(std::move(tools));
  for (auto& [folder, view] : source_controls) retirer_.retire(std::move(view));
  source_controls.clear();
}

}  // namespace nexus::app
