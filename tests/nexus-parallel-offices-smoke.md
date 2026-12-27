# Nexus parallel offices manual smoke checklist

Run on Windows against the V1–V8 checks in `docs/design/parallel-offices.md` §5.7.
Use scratch Nexus data and workspace folders. For V6, use fake provider
executables only. Record the build and display size with each result. Close
the Nexus instances you started by process ID.

## Screenshots

Use `nexus.exe --demo --screenshot <png> --frames <f>` with a distinct output
path for each capture. Use the same display size and settings when comparing
builds.

- [ ] **V1**. Capture frame 1500 with the baseline and the new build. Save both
  images and identify the differing area. The images should match outside
  the Floor menu bar.
- [ ] **V2**. Add `--offices 2` and capture all six stages. Check that the other
  panels show the first office in each image.

  | Frames | Second office |
  | --- | --- |
  | 85 | Field and outline complete, no column |
  | 115 | Column visible, room starting to appear |
  | 145 | Room half visible, cyan |
  | 181 | Solid room, still bluish |
  | 194 | Flash visible |
  | 217 | Warp-in complete |

- [ ] **V3**. Add `--offices 4 --frames 600` and capture at
  `--size 1600x900` and `--size 1280x720`. Both files show four distinct
  floors without overlap, readable aurora, harbor, meadow and orchard
  signs, and a gold outline on aurora.

## Live switching and closing

- [ ] **V4**. In live demo mode, open three offices. Use both desks and empty
  floor to select offices. Enter a different unsent draft in each, then
  cycle back through all three. Check that each draft returns, panels
  follow the active office and the terminal does not take keyboard focus.
  Record the results for each office.
- [ ] **V5**. In live demo mode, close a busy office while dragging the
  window. Then close the window with two offices busy. Accept the stop
  confirmation when shown. Observe the animation during both actions and
  verify it continues. Record the Nexus PID and its child process list
  before closing, then verify every recorded child is gone after exit.
- [ ] **V6**. Configure two scratch offices with fake CLIs. Trigger one
  approval or question in the inactive office with Code Editor covering
  Floor. Verify the notice, taskbar and tab indicate the request. Click
  `Show`, then click again immediately at the same spot. Verify the
  office switches and the second click leaves the request pending. Record
  which indicators appeared and the request state after both clicks.
- [ ] **V7**. Make unsaved edits in two offices. Close the window, choose
  `Discard` at the first unsaved-file prompt and `Cancel` at the second.
  Return to each office and verify the corresponding file is still open
  with its unsaved text. Record both results.
- [ ] **V8**. Use three offices, close Nexus and restart with the same
  scratch data. Verify one office opens and the dock layout matches the
  previous layout. Record the size and entries of `layout.ini` after
  closing, repeat the cycle, then record the size and compare entries
  again. The repeated cycle adds no entries.
