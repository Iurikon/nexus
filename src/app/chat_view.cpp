#include <app/chat_view.h>

namespace nexus::app {

ComposerView composer_view(const Continuation& chat, RunStatus shown, bool busy, bool has_prompt,
                           std::string_view provider_label, std::string_view target_workspace) {
  ComposerView view;
  const std::string folder(target_workspace);
  if (chat.mode == ContinueMode::none) {
    // A chat that cannot go on says why. It must never turn into a new chat.
    view.blocked = !busy && !(chat.title.empty() && chat.reason.empty());
    if (view.blocked) view.target = "Cannot continue \"" + chat.title + "\"";
    else view.target = busy ? "Working in " + folder : "New chat in " + folder;
  } else {
    view.target = "Continues \"" + chat.title + "\" with " + std::string(provider_label) + " in " +
                  folder;
  }
  if (!busy) view.note = chat.reason;
  view.can_send = !busy && !view.blocked && has_prompt;
  view.can_start_new = !busy;
  view.offer_fresh = !busy && shown == RunStatus::failed && chat.mode == ContinueMode::resume;
  return view;
}

std::string history_detail(const RunInfo& info, std::string_view selected_workspace) {
  std::string detail(to_string(info.status));
  if (info.runs > 1) detail += "  " + std::to_string(info.runs) + " messages";
  if (info.workspace != selected_workspace) detail += "  " + info.workspace;
  return detail;
}

}  // namespace nexus::app
