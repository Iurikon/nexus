#pragma once
#include <string>
#include <string_view>
#include <vector>

#include <nexus/session.h>

// What the prompt area and the history say about a chat. No ImGui.
namespace nexus::app {

struct ComposerView {
  std::string target, note;                // where the prompt goes; why it goes there or cannot
  bool blocked = false, can_send = false, offer_fresh = false, can_start_new = false;
};
ComposerView composer_view(const Continuation&, RunStatus shown, bool busy, bool has_prompt,
                           std::string_view provider_label, std::string_view target_workspace);
// selected_folders: of the selected workspace, if it has more than one.
std::string history_detail(const RunInfo&, std::string_view selected_workspace,
                           const std::vector<WorkspaceFolder>& selected_folders = {});

}  // namespace nexus::app
