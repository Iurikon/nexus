#include <app/editor_tab.h>

namespace nexus::app {

void request_editor_open(EditorTabState& state) {
  state.open = true;
  state.dock_pending = true;
  state.focus_pending = true;
}

void request_editor_layout_reset(EditorTabState& state) {
  if (!state.open) return;
  state.dock_pending = true;
  state.focus_pending = true;
}

EditorTabFrame begin_editor_tab_frame(const EditorTabState& state) {
  if (!state.open) return EditorTabFrame{};
  return EditorTabFrame{true, state.dock_pending, state.focus_pending,
                        state.docked_in_centre || state.dock_pending};
}

void observe_editor_tab(EditorTabState& state, bool open, bool docked_in_centre) {
  if (!open) {
    state = EditorTabState{};
    return;
  }
  state.open = true;
  state.docked_in_centre = docked_in_centre;
  if (docked_in_centre) {
    state.dock_pending = false;
    state.focus_pending = false;
  }
}

}  // namespace nexus::app
