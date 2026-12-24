# Nexus: Code Editor as a central dock tab — manual GUI smoke checklist

Scope: the change that docks `Code Editor` as a tab in the central dock node beside `Floor`
(t1 design, §1 decisions 1–11 and §2.1 seam; headless lifecycle checks H1–H16 in
`tests/test_editor_tab.cpp`). This checklist covers the visible desktop behaviour that the
offline doctest suite cannot inspect. Run on Windows with scratch folders; no provider account,
API key, network access or real workspace is required.

Terminology and expected values:

- `<data_dir>` is `%LOCALAPPDATA%\Nexus`; `<layout>` is `<data_dir>\layout.ini`.
- “Floating window” means an ImGui window with its own title bar that can be moved
  independently, not a dock tab. Nexus itself is always one OS window.
- “Central node” is the dock node that holds `Floor`.
- `D1`–`D11` refer to t1 design §1 decisions; `H1`–`H16` refer to the headless test names.
- The outer tab name is exactly `Code Editor`; `Floor` stays exactly `Floor`.

## Setup

- [ ] Build and run the headless tests (the feature must include `test_editor_tab`):
  ```bat
  cmake --preset msvc
  cmake --build --preset debug
  ctest --preset debug --output-on-failure
  ```
  All tests pass, including `test_editor_tab` H1–H16. If `test_editor_tab` is absent or not
  built, the implementation has not landed; stop and report rather than running the GUI checks.
- [ ] Create isolated scratch folders and files:
  ```bat
  set SMOKE=%TEMP%\nexus-editor-smoke
  mkdir "%SMOKE%\ws\sub" "%SMOKE%\local-fresh" "%SMOKE%\local-saved"
  ```
  - `ws\hello.txt`: a few lines of UTF-8 text.
  - `ws\dirty.txt`: the single line `original`.
  - `ws\code.cpp`: C++ with a keyword, comment, string literal and number.
  - `ws\sub\sample.py`: Python file; `ws\notes.json`: JSON object.
  - `ws\bom_crlf.txt`: UTF-8 with BOM and CRLF, for example in PowerShell:
    `[IO.File]::WriteAllText("$env:SMOKE\ws\bom_crlf.txt", "one`r`ntwo`r`n", [Text.UTF8Encoding]::new($true))`
  - Optional error fixtures: `ws\nul.bin` with a NUL byte, `ws\big.txt` over 2 MiB.
- [ ] Launch from a shell whose `LOCALAPPDATA` is the scratch folder:
  ```bat
  set LOCALAPPDATA=%SMOKE%\local-fresh
  build\Debug\nexus.exe
  ```
  Use `local-saved` for saved-layout runs. Never rely on the real `%LOCALAPPDATA%`.
- [ ] Select workspace `<SMOKE>\ws` from the Command panel, Prompt tab: enter the path in the
  `Workspace folder` field and click `Open` (or use the folder button). Do not start a run; all
  editor checks below are idle-state checks.
- [ ] Keep a backup copy of `<layout>` whenever a saved layout must be preserved
  (`copy "%LOCALAPPDATA%\Nexus\layout.ini" "%SMOKE%\layout.ini.bak"`).

## A. Launch states and first open

### A1. Fresh layout, closed launch — D1, D2, D3, D9; H1, H15, H16

- [ ] Delete `<layout>` if present, launch with `local-fresh`, and select the scratch workspace.
- [ ] No `Code Editor` tab or floating window exists anywhere in the app; the central node shows
  `Floor` alone and has no tab bar.
- [ ] `View > Code Editor` is present in Floor's menu bar.
- [ ] Record the current panel positions/sizes for later comparisons.

### A2. First open from View > Code Editor — D1, D2, D3, D4, D5; H2, H3, H16

- [ ] Click Floor's menu `View > Code Editor`.
- [ ] The central node now has a tab bar with exactly two tabs, in order `Floor`, then
  `Code Editor`. `Code Editor` is selected and `Floor` is hidden behind it.
- [ ] The outer tab label is exactly `Code Editor` (no prefix, suffix or duplicate).
- [ ] The editor body is the docked tab body: workspace file tree on the left, `Save`/`Reload`
  and the inner `Documents` tab bar on the right. The message `Open a workspace file` appears
  when no file is open.
- [ ] It is not floating: no separate title bar, no independently movable window, only one
  `Code Editor` exists.
- [ ] The central tab bar has no dock-node close-all button or window menu; the `Floor` tab has
  no per-tab close X; `Code Editor` has its own close X. (When clean and selected the X is
  visible; on an unselected or dirty tab it appears on hover.)
- [ ] Switch to `Floor` and back to `Code Editor`: there is still exactly one `Code Editor` tab
  and no floating window.
- [ ] `Command` remains in the bottom dock with its internal `Prompt`/`Terminal` tabs; the
  bottom dock has no new outer tab bar (D3 keeps `NoTabBar` on the bottom node).

### A3. Reopen while already open or background — D4, D5; H4

- [ ] With the editor open and a file open (optionally edited), click the `Floor` tab. The
  editor stays open behind Floor; its dirty state and inner document tabs are retained.
- [ ] Click `View > Code Editor`. The editor tab becomes selected and focused; `Floor` is
  hidden; documents, edits and inner tab selection are intact.
- [ ] Repeat `View > Code Editor`, alternating with the `Floor` tab, several times. It never
  creates a second tab or floating window and never changes the tab order.
- [ ] Note: while `Code Editor` is the selected tab, Floor's menu bar is hidden; this is
  expected. Select `Floor` first to reach `View > Code Editor`.

### A4. Saved layout launch — D8, D9; H1, H2

- [ ] In `local-saved`, with the editor closed, resize panels and/or change a tab selection
  (for example in the left or right dock). Exit cleanly and confirm `<layout>` exists.
- [ ] Relaunch the same data directory: the saved panel sizes and arrangement are restored,
  and no `Code Editor` tab or floating window appears.
- [ ] Open `View > Code Editor`: it docks into the current central node beside `Floor`, is
  selected and focused, and is not floating. Other panels keep their saved sizes and tab order.
- [ ] With the editor open and a document open (docked), resize the Nexus window and the
  editor tree split (see B2), then exit cleanly; relaunch. The editor starts closed again
  (open state is not persisted), and no stale buffers exist. Opening it re-docks it into the
  centre and it reflows at the restored size.
- [ ] Repeat the saved-layout launch at a second window size (for example 1920×1080) and
  after maximize/restore: the layout restores and the editor opens docked beside Floor,
  reflowing correctly at each size.

### A5. Stale or floating saved layout — D9; H2, H5

- [ ] In `local-saved`, open the editor and a file. Drag the outer `Code Editor` tab out to
  tear it off, place the floating window at a distinctive position/size (for example top-left,
  small), and leave it floating. Exit cleanly (no dirty prompt). Confirm `<layout>` exists.
- [ ] Relaunch the same data directory: no floating `Code Editor` window and no editor tab
  appear on launch; the centre shows `Floor` alone; other panels restore as saved.
- [ ] Open `View > Code Editor`: it is re-docked as a centre tab beside `Floor`, selected and
  focused, not at the old floating position, and no floating window remains. Other panel
  layout is unchanged.
- [ ] If dragging the torn-off editor onto another dock node is available: dock it there,
  exit, relaunch. The editor starts closed; the first open docks it into the current central
  node beside Floor, not into the other node. Record if this drag path is unavailable; H5
  covers the retry contract headlessly.

### A6. Remove and restore the saved layout — D9

- [ ] Exit the app. Rename `<layout>` to `layout.ini.bak`.
- [ ] Relaunch: the fresh default layout returns (as in A1), with no editor. Opening the editor
  docks it beside Floor in the order `Floor`, `Code Editor`.
- [ ] Exit and restore `layout.ini.bak` to `layout.ini`. Relaunch: the previous saved layout
  returns, the editor starts closed, and opening it docks beside Floor without disturbing the
  saved layout of other panels.

### A7. Demo mode — D10 (existing behaviour)

- [ ] Launch `build\Debug\nexus.exe --demo` with a scratch `LOCALAPPDATA` that has no
  `<layout>`. Demo starts with no workspace selected.
- [ ] If `View > Code Editor` is present in demo, it opens a docked centre tab beside Floor
  showing `Code Editor is unavailable in demo` (existing text), with no file tree and no
  shell; it never floats. If the menu item is intentionally absent in demo, record that as a
  deviation from D10's "existing demo texts unchanged".
- [ ] Exit: no `<layout>` was created in demo mode. `--demo --screenshot` likewise never
  writes `<layout>`.

## B. Tab switching, focus and shortcuts — D4, D5, D11; H3, H4, H16

- [ ] Open `hello.txt` and `code.cpp` from the tree so two inner `Documents` tabs exist. Edit
  `code.cpp` so its inner tab shows `*`.
- [ ] Click the `Floor` tab, then `Code Editor`: the editor returns with the same inner tabs,
  text, selection/scroll position and `*`; Floor did not close the editor.
- [ ] With the editor open, select `Floor`, then click `View > Code Editor`. Without clicking
  inside the editor body, press Ctrl+S: the current dirty document saves and `*` clears.
  Without clicking inside the editor, press Ctrl+F: `Find in file` opens. This verifies the
  post-draw focus request (D5) actually reaches the editor window.
- [ ] With the editor focused and the Prompt draft empty, press Ctrl+Enter: no Prompt
  submission, no Prompt error and no run starts (D11: Prompt's Ctrl+Enter stays scoped to
  prompt focus).
- [ ] With a dirty buffer, the outer `Code Editor` tab shows ImGui's unsaved marker (a bullet /
  dot) instead of the X when not hovered; hovering the tab shows its X. A clean tab has no
  unsaved marker. The modified inner tab shows `*`.
- [ ] Tab names remain exactly `Floor` and `Code Editor` after switching, tearing off and
  re-docking.

## B2. Resizing, maximizing and restoring — D3, D7, D9 (GUI acceptance)

Run these with a document open (ideally dirty, with at least two inner `Documents` tabs).

### B2a. Docked editor

- [ ] With `Code Editor` selected beside Floor, drag the centre dock split borders (against
  the left, right and bottom docks) and the outer Nexus window borders to several sizes
  (narrow, wide, short, tall, down to the app minimum), then maximize (title-bar maximize or
  Win+Up) and restore. Repeat in the opposite order.
- [ ] At every size the editor stays a tab in the central node beside Floor and never
  floats; the centre tab bar stays visible with `Floor` and `Code Editor`, the selected tab
  stays selected, the node has no close-all button and Floor still has no tab X.
- [ ] The editor body reflows to the available centre rectangle: the workspace file tree,
  `Save`/`Reload`, the inner `Documents` tab bar and the text area resize without overlapping
  or clipping outside the pane. The inner tabs remain reachable when narrow; text remains
  scrollable and editable; buffers, dirty `*`, selection and inner tab selection survive.
- [ ] Drag the internal `Workspace files` / document-pane split handle narrow and wide at
  normal and maximized sizes: the tree and document pane follow within the editor bounds,
  controls remain reachable, and the outer dock state does not change.
- [ ] While dirty, resize/maximize/restore and then click the outer X: `Close Code Editor?`
  remains usable and `Cancel` leaves the resized layout and buffers intact. Clean close still
  returns to Floor-only with no tab bar; reopening docks and reflows.
- [ ] After maximize/restore, Ctrl+S and Ctrl+F still work when the editor is focused.

### B2b. Torn-off editor

- [ ] Tear off the editor with a document open (dirty if desired). Resize the Nexus window
  through narrow/wide and maximize/restore, and resize/move the floating `Code Editor` window
  itself.
- [ ] The floating editor remains open with the same buffers and inner tabs, is not
  auto-docked or duplicated, and remains reachable and usable; the centre stays Floor-only
  with no tab bar.
- [ ] After resize/maximize/restore, click `View > Code Editor`: it re-docks as a centre tab
  beside Floor, the tab bar returns, buffers stay intact and the body reflows to the current
  centre size. Tear off again, resize, then click `Reset panel layout`: it re-docks and
  reflows with no floating window remaining.

### B2c. Saved layout after resizing

- [ ] With the editor docked, change dock splits/window size and maximize/restore, then exit
  cleanly. Relaunch: saved panel sizes restore, the editor starts closed, and opening it
  docks beside Floor and reflows to the restored geometry.
- [ ] With the editor torn off and resized/repositioned, exit cleanly. Relaunch: the editor
  starts closed with no floating window; the first open docks it into the centre and it
  reflows at the restored window size.
- [ ] Repeat at both a small window and a maximized window: switching `Floor`/`Code Editor`
  tabs reflows content, and exiting/relaunching leaves the saved layout usable with no
  corrupted dock sizes.

## C. Closing and reopening — D4, D5, D6; H8, H9, H10, H14

### C1. Clean close and reopen — H8

- [ ] With no dirty buffer, hover the outer `Code Editor` tab and click its X.
- [ ] The editor closes immediately with no prompt; all buffers close; the centre shows
  `Floor` alone and the central tab bar disappears; no editor tab or floating window remains.
- [ ] Click `View > Code Editor`: it docks as a centre tab beside Floor again, selected and
  focused, with `Open a workspace file` and no old buffers; the tab bar returns.
- [ ] Close and reopen the clean editor five times: it stays a centre tab, with no duplicate
  tabs, leaked floating windows or layout drift.

### C2. Dirty close modal — D6; H10

- [ ] Open `dirty.txt` and `code.cpp` and edit both so both inner tabs show `*` and the outer
  tab shows the unsaved marker.
- [ ] Hover the outer tab and click its X. The modal `Close Code Editor?` appears with text
  `Save changes before closing the editor?` and buttons `Save All`, `Discard`, `Cancel`.
- [ ] While the modal is open, the docked `Code Editor` tab is still present and marked
  unsaved (it is not removed before the choice is made). No new error strings appear.
- [ ] Click `Cancel` (and repeat with Esc): the modal closes; the editor stays open and docked;
  both buffers, their text, dirty `*` marks and inner tabs are unchanged; the centre still
  shows `Floor` and `Code Editor`.
- [ ] Repeat and click `Discard`: the editor closes, both files on disk are unchanged, and the
  centre returns to Floor-only with no tab bar. Reopening shows no buffers.
- [ ] Repeat and click `Save All`: both edited files are written to disk, the editor closes,
  and the centre returns to Floor-only with no tab bar. Reopening and opening both files shows
  the saved text.
- [ ] Mixed state: one dirty document and one clean document. `Cancel` keeps only the dirty
  document marked; `Save All` saves it and closes both; `Discard` closes both without saving.
- [ ] On a torn-off floating editor, the floating title-bar X (or its tab X if docked in
  another node) uses the same `Close Code Editor?` modal: `Cancel` keeps the floating editor
  open with buffers; `Discard` or `Save All` closes it and the centre stays Floor-only.
  Reopening from `View > Code Editor` docks it into the centre.

### C3. Close while opening/docking is pending — D5; H9

- [ ] From the closed state, click `View > Code Editor` and immediately click the new editor
  tab's X (in the same or next frame; a rapid double-click on X is acceptable).
- [ ] No crash or stuck popup occurs; the editor ends closed, no dangling tab/focus remains,
  and the next frame shows Floor alone with no tab bar. Reopening works normally.
- [ ] Repeat from a torn-off editor: `View > Code Editor` followed immediately by X ends
  closed with no floating ghost; reopening docks into the centre.

### C4. Reopen after close — H14

- [ ] After closing a clean or dirty-saved editor, reopen from `View > Code Editor` across
  several cycles; the tab is freshly armed and docks into the centre every time, with no
  floating window and no duplicate.

## D. Tear-off and re-dock — D7, D8; H6, H7, H13

### D1. Tear-off — H6

- [ ] With a file open (and optionally dirty), drag the outer `Code Editor` tab out of the
  central tab bar.
- [ ] The editor becomes a floating window with its own title bar; its file tree, inner
  `Documents` tabs, text, selection and dirty state remain intact and usable.
- [ ] The centre now shows `Floor` alone and hides its tab bar (no empty tab bar). Other
  panels are untouched.
- [ ] If the torn-off editor is dragged onto another dock node and docked there, it stays
  open with buffers there and the centre remains Floor-only without a tab bar; no second
  editor appears.

### D2. Re-dock via View > Code Editor — D5, D7; H7

- [ ] While the editor is torn off (or docked in a non-central node), click `View > Code
  Editor` in Floor's menu bar.
- [ ] The editor returns to the central node as a tab beside Floor, selected and focused; the
  floating window disappears; the central tab bar returns; buffers, inner tabs and dirty
  state are intact; no duplicate editor exists.
- [ ] Repeat tear-off and re-dock three times: it always returns to the centre.

### D3. Re-dock via Reset panel layout — D7, D8; H13

- [ ] Tear off the editor with at least one buffer, then click `Reset panel layout`
  (Settings tab in the right dock, `WINDOW` section).
- [ ] The editor re-docks into the centre beside Floor as the selected tab; the floating
  window is gone; buffers are intact; the central tab bar is visible; other panels reset.
- [ ] Existing reset focus still moves keyboard focus to Command/Prompt (D8): without
  clicking, type a character and confirm it appears in the Prompt field, not in the editor
  buffer. The centre still displays the selected `Code Editor` tab. Clear the prompt draft.

## E. Reset panel layout — D3, D8; H11, H12, H13, H15

### E1. While the editor is closed — H11, H15

- [ ] Close the editor so the centre is Floor-only with no tab bar. Click `Reset panel
  layout`.
- [ ] Other panels reset to the default layout; `Code Editor` does not open; the centre stays
  Floor-only with no tab bar; no floating editor appears.
- [ ] Restart the app: the editor is still closed on launch.

### E2. While the editor is open and docked — H12, H3

- [ ] Open the editor with a dirty buffer and at least two inner document tabs. Change a
  panel size, the Nexus window size, and the editor tree split (see B2) so the layout differs
  from default.
- [ ] Click `Reset panel layout`.
- [ ] The editor stays open and docked in the centre, becomes the selected central tab, keeps
  its buffers, inner tabs and dirty `*`, and is not floating. `Floor` and `Code Editor` are
  the centre tabs; other panels reset. The existing reset focus moves keyboard focus to
  Command/Prompt as in D3 (typing goes to the Prompt field; centre still shows the selected
  `Code Editor` tab).
- [ ] Clicking into the editor afterwards restores normal editing and shortcuts (for example
  Ctrl+S saves the dirty file).
- [ ] With the editor open and clean, reset again: same result, no prompts or errors, no
  duplicate tab or floating window.

### E3. While the editor is torn off — H13

- [ ] Tear off the editor with a buffer, then click `Reset panel layout`.
- [ ] The editor re-docks to the centre as the selected tab beside Floor; buffers stay intact;
  no floating window remains; other panels reset; reset focus moves to Command/Prompt as
  above.
- [ ] Close the editor after reset: the centre returns to Floor-only with no tab bar.
  Reopening docks it into the centre again.

## F. Saved-layout details and layout.ini — D9

- [ ] With the editor open and docked, resize the Nexus window and the editor tree split
  (see B2), and/or resize another panel or change a tab selection; close the editor; exit.
  Relaunch: saved panel sizes/tab order are restored, the editor is closed, and opening it
  docks into the centre and reflows without disturbing the other panels.
- [ ] With the editor open and docked, resize/maximize/restore (see B2), then exit directly.
  Relaunch: the editor is closed and no floating window appears; the saved layout is intact;
  opening the editor docks it into the centre and it reflows at the restored size.
- [ ] With the editor torn off, exit directly (A5): relaunch starts closed and the first open
  re-docks into the centre, not the saved floating position.
- [ ] Delete `<layout>` and relaunch: fresh default layout; restore the backup and relaunch:
  saved layout returns. Other files in `<data_dir>` are unaffected.
- [ ] Confirm `layout.ini` persists panel sizes and the docking tree. If you hand-edit
  `<layout>` to simulate a stale `Code Editor` location, back it up and restore it afterwards;
  expected behaviour is the same as A5 (no floating editor on launch; first open docks into
  the centre).

## G. Existing Code Editor features — D6, D10, D11

- [ ] Inner document tabs: open `hello.txt`, `code.cpp`, `sub\sample.py`, `notes.json`. Each
  file opens once; clicking switches documents; closing an inner tab works; reopening or
  opening via a case alias does not create a duplicate tab. The `Documents` tab bar stays
  inside the editor body when the outer editor is a centre tab or torn off.
- [ ] Edit and save: modified inner tab shows `*`; `Save` and Ctrl+S save only the current
  tab; the `*` clears; disk content matches. Clean tabs have no `*`.
- [ ] Per-file close prompt: close a dirty inner tab with its X. `Save unsaved file?` with
  `Save changes to <path>?` and `Save` / `Discard` / `Cancel` appears. `Cancel` keeps the tab
  dirty; `Discard` closes without saving; `Save` writes and closes. The outer editor tab stays
  open and docked throughout.
- [ ] Reload: `Reload` on a clean file reloads from disk. On a dirty file, `Reload file?` with
  `Discard unsaved changes and reload <path>?`, `Discard and reload`, `Cancel` appears;
  `Cancel` keeps the dirty buffer and text.
- [ ] Search: Ctrl+F opens `Find in file`; matches are highlighted; Enter/Next, Previous, F3
  and Shift+F3 move between matches; an absent search shows `No matches`; Close hides the
  search bar. These shortcuts work only when the editor has focus.
- [ ] Syntax and gutter: line numbers and syntax colors for `.cpp`, `.py`, `.json`; plain text
  for `.txt`.
- [ ] Encoding and errors unchanged: saving `bom_crlf.txt` preserves BOM and CRLF; an
  external edit before saving reports `File changed on disk` and preserves both contents until
  explicit reload/discard; a NUL/invalid UTF-8 file reports `File is not editable UTF-8
  text`; an over-2 MiB file reports `File exceeds 2 MiB`; a path escaping the workspace reports
  `File is outside the workspace` or `Could not open file`.
- [ ] Empty workspace: with a fresh `LOCALAPPDATA` and no workspace selected, opening the
  editor shows a docked centre tab with `Choose a workspace folder`; selecting the workspace
  fills the file tree and the editor stays docked.
- [ ] Workspace switch guard: with a dirty editor, enter another workspace path and click
  `Open`. The `Unsaved files` modal `Save changes before opening another workspace?` with
  `Save All` / `Discard` / `Cancel` appears. `Cancel` keeps the editor docked and buffers
  intact. On a committed switch, old buffers and inner tabs close and the tree shows the new
  workspace; if the editor stays open it remains a centre dock tab, never floating. A failed
  switch or `Save All` failure follows the existing guard behaviour (failed tab stays dirty,
  navigation is aborted, the original dirty tabs remain).
- [ ] Exit guard: with a dirty editor, close Nexus. The `Unsaved files` modal `Save changes
  before closing the Nexus?` with `Save All` / `Discard` / `Cancel` appears. `Cancel` leaves
  the app, editor tab and buffers intact; `Save All` saves then exits; `Discard` exits without
  saving. If a run is active, the existing `Stop the run?` dialog comes first and `Keep
  running` leaves the editor/dock state intact.

## H. Negative check and evidence

- [ ] In every case except a deliberate tear-off (A5, C2 floating, D1, D3, E3), no floating
  `Code Editor` window ever exists: fresh launch, saved-layout launch, stale floating layout,
  first open, reopen from background, reopen after close, View re-dock, and layout reset all
  produce a `Code Editor` tab in the central node beside `Floor`. Only dragging the outer tab
  out may float it, and opening/re-docking must return it to the centre.
- [ ] Record: build/commit state, scratch data directory, `<layout>` before/after, any failed
  item, and a screenshot of A2 (two tabs), A5 (no floating editor after saved-layout launch),
  D1 (torn-off with Floor tab bar hidden) and E2 (reset with editor open). Report the
  implementation state if t4/t5 have not landed when this checklist is run.

## Coverage map to headless checks

| Headless check | Manual sections |
|---|---|
| H1 closed frame | A1, E1 |
| H2 request open arms dock/focus | A2, A4 |
| H3 settling clears pending | A2, E2 |
| H4 open while already docked | A3, E2 |
| H5 delayed dock retries | A5, C3 |
| H6 tear-off hides tab bar | D1 |
| H7 reopen after tear-off | D2 |
| H8 clean close resets | C1, C4 |
| H9 close drops pending | C3, C4 |
| H10 cancelled dirty close | C2 |
| H11 reset while closed | E1 |
| H12 reset while open | E2 |
| H13 reset while torn off | D3, E3 |
| H14 close then reopen fresh | C1, C4 |
| H15 closed ignores stale pending | A1, E1 |
| H16 exact tab name | A2, B |
