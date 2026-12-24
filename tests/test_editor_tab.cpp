// Code Editor docked-tab lifecycle seam. Spec: t1 design, sections 2.1 and 7.1 (H1-H16).
#include <doctest/doctest.h>

#include <string>

#include <app/editor_tab.h>

using namespace nexus::app;

namespace {

void check_state(const EditorTabState& s, bool open, bool docked_in_centre,
                 bool dock_pending, bool focus_pending) {
  CHECK(s.open == open);
  CHECK(s.docked_in_centre == docked_in_centre);
  CHECK(s.dock_pending == dock_pending);
  CHECK(s.focus_pending == focus_pending);
}

void check_frame(const EditorTabFrame& f, bool open, bool dock_to_centre, bool focus,
                 bool show_tab_bar) {
  CHECK(f.open == open);
  CHECK(f.dock_to_centre == dock_to_centre);
  CHECK(f.focus == focus);
  CHECK(f.show_tab_bar == show_tab_bar);
}

// State (T,T,F,F): open and docked in the centre with no pending work.
EditorTabState settled_open() {
  return EditorTabState{true, true, false, false};
}

}  // namespace

TEST_CASE("H1: closed editor projects an all-false frame and leaves state unchanged") {
  EditorTabState s{};
  check_frame(begin_editor_tab_frame(s), false, false, false, false);
  check_state(s, false, false, false, false);
}

TEST_CASE("H2: request_editor_open arms dock and focus, begin is a pure read") {
  EditorTabState s{};
  request_editor_open(s);
  check_state(s, true, false, true, true);

  check_frame(begin_editor_tab_frame(s), true, true, true, true);
  check_state(s, true, false, true, true);

  check_frame(begin_editor_tab_frame(s), true, true, true, true);
  check_state(s, true, false, true, true);
}

TEST_CASE("H3: settling once docked clears pending flags and keeps the tab shown") {
  EditorTabState s{};
  request_editor_open(s);
  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
  check_frame(begin_editor_tab_frame(s), true, false, false, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
}

TEST_CASE("H4: opening an already docked editor re-arms dock and focus") {
  EditorTabState s = settled_open();
  request_editor_open(s);
  check_state(s, true, true, true, true);

  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
}

TEST_CASE("H5: a delayed dock keeps retrying until the editor is in the centre") {
  EditorTabState s{};
  request_editor_open(s);
  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, false);
  check_state(s, true, false, true, true);

  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
}

TEST_CASE("H6: tearing off an open editor hides the centre tab bar but stays open") {
  EditorTabState s = settled_open();
  observe_editor_tab(s, true, false);
  check_state(s, true, false, false, false);
  check_frame(begin_editor_tab_frame(s), true, false, false, false);
}

TEST_CASE("H7: reopening after tear-off re-docks and focuses the editor") {
  EditorTabState s = settled_open();
  observe_editor_tab(s, true, false);
  observe_editor_tab(s, true, false);

  request_editor_open(s);
  check_state(s, true, false, true, true);
  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
  check_frame(begin_editor_tab_frame(s), true, false, false, true);
}

TEST_CASE("H8: closing clean resets state and projects no frame") {
  EditorTabState s = settled_open();
  observe_editor_tab(s, false, false);
  check_state(s, false, false, false, false);
  check_frame(begin_editor_tab_frame(s), false, false, false, false);
}

TEST_CASE("H9: closing while dock and focus are pending drops the pending work") {
  EditorTabState s{};
  request_editor_open(s);
  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, false, false);
  check_state(s, false, false, false, false);
  check_frame(begin_editor_tab_frame(s), false, false, false, false);
}

TEST_CASE("H10: a cancelled dirty close leaves the open docked tab settled") {
  EditorTabState s = settled_open();
  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
  check_frame(begin_editor_tab_frame(s), true, false, false, true);
}

TEST_CASE("H11: layout reset while closed is a no-op") {
  EditorTabState s{};
  request_editor_layout_reset(s);
  check_state(s, false, false, false, false);
  check_frame(begin_editor_tab_frame(s), false, false, false, false);
}

TEST_CASE("H12: layout reset while open and docked re-docks and focuses") {
  EditorTabState s = settled_open();
  request_editor_layout_reset(s);
  check_state(s, true, true, true, true);

  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
  check_frame(begin_editor_tab_frame(s), true, false, false, true);
}

TEST_CASE("H13: layout reset while torn off re-docks and focuses") {
  EditorTabState s{true, false, false, false};
  request_editor_layout_reset(s);
  check_state(s, true, false, true, true);

  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
}

TEST_CASE("H14: closing and reopening goes through a fresh open request") {
  EditorTabState s = settled_open();
  observe_editor_tab(s, false, false);
  check_state(s, false, false, false, false);

  request_editor_open(s);
  check_state(s, true, false, true, true);
  check_frame(begin_editor_tab_frame(s), true, true, true, true);

  observe_editor_tab(s, true, true);
  check_state(s, true, true, false, false);
}

TEST_CASE("H15: a closed state ignores stale pending flags") {
  EditorTabState s{false, false, true, true};
  check_frame(begin_editor_tab_frame(s), false, false, false, false);
  check_state(s, false, false, true, true);

  request_editor_layout_reset(s);
  check_state(s, false, false, true, true);
  check_frame(begin_editor_tab_frame(s), false, false, false, false);
}

TEST_CASE("H16: the dock tab window name is exactly Code Editor") {
  CHECK(std::string(kEditorWindowName) == "Code Editor");
}
