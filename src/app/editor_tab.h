#pragma once

namespace nexus::app {

inline constexpr const char* kEditorWindowName = "Code Editor";

// Lifecycle state for the Code Editor dock tab, independent of ImGui.
struct EditorTabState {
  bool open = false;              // editor tab is open (possibly hidden behind Floor)
  bool docked_in_centre = false;  // editor window is currently a tab in the centre node
  bool dock_pending = false;      // next frame must dock it into the centre
  bool focus_pending = false;     // next frame must select/focus its tab
};

// What Panels applies for one frame. begin_* is a pure read of state.
struct EditorTabFrame {
  bool open = false;              // call WorkspaceTools::draw_editor this frame
  bool dock_to_centre = false;    // dock "Code Editor" into the centre node
  bool focus = false;             // after drawing, SetWindowFocus("Code Editor")
  bool show_tab_bar = false;      // editor is a centre tab (or docking there)
};

// View > Code Editor.
void request_editor_open(EditorTabState&);

// Called after dock_layout() rebuilt the tree because of Reset panel layout
// or a missing layout. No-op when the editor is closed.
void request_editor_layout_reset(EditorTabState&);

// Pure projection of state for this frame. Never mutates state.
EditorTabFrame begin_editor_tab_frame(const EditorTabState&);

// Call once per frame after draw_editor (and after applying focus).
// open: CodeEditor's open flag after draw.
// docked_in_centre: editor window is a tab in the central dock node.
void observe_editor_tab(EditorTabState&, bool open, bool docked_in_centre);

}  // namespace nexus::app
