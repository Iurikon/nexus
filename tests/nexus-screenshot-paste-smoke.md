# Nexus clipboard screenshot paste: manual desktop smoke checklist

Contract: `docs/design/screenshot-paste.md` (§2.2 Windows clipboard capture, §2.3 UI wiring,
§2.4 session/history/redaction, §5.2 W1–W10 and §5.3 M1–M11). This checklist covers the
Windows-only and end-to-end paths that the offline doctest suite (`tests/test_screenshot_paste.cpp`,
U1–U13) cannot inspect: real clipboard formats and precedence, COM/WIC on real images, ImGui
Ctrl+V interception, chips and focus, demo mode, real read-only ACLs, workspace switching,
steering and agents opening the saved PNG.

Run on Windows 11 with scratch folders and a fake backend only. Never use a real provider
account, real API key or network access.

Terminology and exact expected values:

- `<SMOKE>` is the scratch root, for example `%TEMP%\nexus-screenshot-smoke`.
- `<A>` and `<B>` are workspace folders under `<SMOKE>`; `<shots>` is `<workspace>\.nexus\screenshots`.
- "Workspace folder" means the selected workspace when idle and the run workspace while busy.
- A generated file name matches `shot-YYYYMMDD-HHMMSS-<16 lowercase hex>-<4 digits>.png`; the
  timestamp is UTC. No generated name contains spaces, `..` or backslashes.
- The attachment block in a prompt or steering body is exactly (no trailing newline):
  ```text
  [Nexus screenshot attachments]
  The user attached image files to this message. Read every image file listed below with your file-reading tools before planning or acting; do not modify or delete them. They are saved in the workspace at:
  - .nexus/screenshots/<filename>
  ```
  with one `- <relative_path>` line per attachment, in paste order.
- Exact error strings (check spelling and punctuation):
  - `Could not read the clipboard. Try again.`
  - `Unsupported clipboard image.`
  - `Screenshot is too large: maximum 16 MiB.`
  - `Screenshot is too large: maximum 8192 pixels per side.`
  - `Screenshot is too large: maximum 32 megapixels.`
  - `You can attach up to 8 screenshots to one message.`
  - `Choose a workspace folder`
  - `Could not save the screenshot. Check that the workspace is writable.`
- Controls: Prompt and steering `Ctrl+V`, Start / Send, `Ctrl+Enter`, Stop, workspace selector,
  Terminal tab, Code Editor, Agent panel, `View > Activity`.
- Each check names the spec item it verifies in parentheses.

## Setup

- [ ] Build the app and the offline tests from the repo root:
  ```bat
  cmake --preset msvc
  cmake --build --preset debug
  ctest --preset debug --output-on-failure
  ```
  All tests pass, including `test_screenshot_paste` U1–U13. If the test target is absent or
  `nexus_ui` has no `screenshot_paste`, the implementation has not landed; stop and report.
- [ ] Create isolated scratch folders and point `LOCALAPPDATA` at a scratch folder so real
  settings and history are untouched:
  ```bat
  set SMOKE=%TEMP%\nexus-screenshot-smoke
  mkdir "%SMOKE%\A" "%SMOKE%\B" "%SMOKE%\local" "%SMOKE%\ro"
  icacls "%SMOKE%\ro" /inheritance:r /grant:r "%USERNAME%":(OI)(CI)R
  set LOCALAPPDATA=%SMOKE%\local
  ```
  `ro` denies write to the current user (read/list only); `icacls "%SMOKE%\ro" /grant "%USERNAME%":(OI)(CI)F`
  restores write access afterwards.
- [ ] Copy the built fake provider executable to the configured provider paths (or point
  `config.json` at it), as in `tests/nexus-live-workspace-smoke.md`. Use a synthetic provider
  URL with a non-provider host (for example `https://fake.invalid/anthropic`) so no real
  network call or balance probe happens. The fake CLI must be able to read the workspace
  files the prompt names (for M10).
- [ ] Prepare image fixtures, each in its own window so orientation and colours are obvious:
  - A Snipping Tool snip of a small region containing a known asymmetric shape (for example a
    red square in the top-left and text "TOP" near the top edge), W1.
  - A full-screen PrintScreen capture, W2.
  - A clipboard with both an image and text (copy a selected picture with surrounding text in a
    browser or Word, or copy text then copy an image in an app that leaves both formats), W3.
  - A text-only selection (`hello screenshot`), W4.
  - Oversized images:
    - a PNG larger than 8192 on one side (for example 9000×100), or a screen capture of a
      region wider than 8192 pixels if available;
    - a 6000×6000 image (> 32 megapixels, e.g. 6000×6000 = 36,000,000);
    - a PNG/encoded clipboard image whose encoded size exceeds 16 MiB (a large noisy
      screenshot or a synthetic PNG copied via a helper that places the `PNG` clipboard format).
    If a fixture cannot be produced through normal apps, use the test helper supplied with the
    implementation or generate it with WIC/PowerShell and place it on the clipboard in the
    accepted format. Record which fixture was used.
  - A clipboard containing only `CF_BITMAP` (for example from a legacy app or a test helper),
    W7.
  - A clipboard with no image format at all (plain text or empty), W7.
- [ ] Start Nexus with `LOCALAPPDATA` set, resize to 1280×720, and select workspace `A` from the
  workspace selector. Keep a second Nexus instance or a directory listing of `<A>\.nexus` and
  `<B>\.nexus` available to inspect files; close or reopen as the checks require.

## A. Clipboard capture (Windows paths)

### W1. Snipping Tool snip → Ctrl+V in Prompt

- [ ] Take the Snipping Tool snip fixture to the clipboard. Click into the Prompt field, confirm
      no text is selected, and press `Ctrl+V`.
- [ ] A chip appears directly below the Prompt field with the image icon and `shot-...png`
      (generated name pattern above). The transient status line shows
      `Screenshot attached: shot-...png` for about 4 seconds.
- [ ] No text is inserted into the Prompt field, and any existing text, selection and caret are
      unchanged.
- [ ] Inspect `<A>\.nexus\screenshots`: exactly one new `shot-...png` exists matching the chip's
      name. No `.tmp` file remains. Open the PNG in an image viewer: it matches the snip, with the
      red square in the top-left, correct orientation, colours and alpha (no transparent or
      black regions where the snip was opaque).
- [ ] Hover the chip: the tooltip shows the relative path `.nexus/screenshots/<filename>`, its
      dimensions `WxH`, and the byte size. The remove button tooltip is `Remove <filename>`.
- [ ] Workspace `B` has no `.nexus\screenshots` created by this step. (W1)

### W2. PrintScreen full screen → Ctrl+V (CF_DIB bottom-up path)

- [ ] Press `PrintScreen` (or `Alt+PrintScreen` for one window) to copy the full screen to the
      clipboard. Press `Ctrl+V` in the Prompt field.
- [ ] A chip appears; a new PNG is written under `<A>\.nexus\screenshots` with no `.tmp` left.
- [ ] Open the PNG: it is upright (not vertically flipped), has the same desktop contents as the
      screen at copy time, is fully opaque, and has no black or transparent stripes or regions.
      Compare a top-left window/icon and the taskbar edge against the live desktop. (W2)

### W3. Clipboard with both image and text → Ctrl+V in a field with typed text

- [ ] Type `hello` in the Prompt field and place the caret before `hello` with a selection of
      part of the text, or place the caret at a known position. Copy a fixture containing both an
      image and text so both formats are on the clipboard.
- [ ] Press `Ctrl+V`.
- [ ] Only an image chip is added; the typed text `hello`, the selection and the caret are
      unchanged, and no clipboard text is pasted. The status line shows the attachment note, not a
      text-paste error. (W3, §2.3 precedence)

### W4. Text-only clipboard → Ctrl+V

- [ ] Copy plain text `hello screenshot`. With the Prompt field focused and empty, press
      `Ctrl+V`.
- [ ] The text is pasted normally (`hello screenshot`) at the caret. No chip appears, no status
      error is shown, and no `.nexus` folder or file is created or modified under `A`. (W4)

### W5. Oversized image caps → Ctrl+V

- [ ] For each oversized fixture in Setup (side > 8192; > 33,554,432 pixels; encoded PNG
      > 16 MiB), put it on the clipboard, note the Prompt field's current text/caret, and press
      `Ctrl+V`.
- [ ] The status line shows the exact matching error:
      - side over 8192 → `Screenshot is too large: maximum 8192 pixels per side.`
      - over 32 megapixels (e.g. 6000×6000) → `Screenshot is too large: maximum 32 megapixels.`
      - encoded image over 16 MiB → `Screenshot is too large: maximum 16 MiB.`
- [ ] No chip is added, the Prompt text/caret is unchanged, no file and no `.tmp` is written
      under `<A>\.nexus\screenshots`, and the app does not freeze or allocate for the full image
      (the error returns promptly; watch memory briefly if practical). (W5, §2.2 caps)

### W6. Clipboard not modified by Nexus

- [ ] After a successful image paste into Nexus (W1 or W2), switch to Paint, Word or another
      image-accepting app and press `Ctrl+V` there.
- [ ] The same image is still on the clipboard and pastes correctly. Nexus did not empty, replace
      or re-encode the clipboard contents. (W6, §2.2 read-only clipboard)

### W7. CF_BITMAP-only and no-image clipboards

- [ ] Put a clipboard containing only `CF_BITMAP` (no `PNG`, `CF_DIBV5` or `CF_DIB`) on the
      clipboard. Press `Ctrl+V` in the Prompt field.
- [ ] The status line shows exactly `Unsupported clipboard image.`. Ctrl+V is consumed: no chip,
      no text paste, no file. (W7)
- [ ] Put a clipboard with no image format at all on the clipboard and press `Ctrl+V` in an
      empty Prompt field.
- [ ] Behaviour is the same as W4: ordinary text paste if text is present (or nothing if empty),
      no chip and no `.nexus` write. (W7)

### W8. Read-only workspace → image paste fails cleanly

- [ ] Select the read-only workspace `%SMOKE%\ro`. Confirm the workspace selector shows it.
- [ ] Copy an image and press `Ctrl+V` in the Prompt field.
- [ ] The status line shows exactly
      `Could not save the screenshot. Check that the workspace is writable.`
      No chip is added and the Prompt text/caret is unchanged.
- [ ] Inspect `%SMOKE%\ro`: no `.nexus\screenshots` file and no `.tmp` was created (or, if the
      folder already existed read-only, no new file and no `.tmp` remains). (W8, §2.1 saving)

### W9. No workspace selected → image paste

- [ ] Restart or clear the workspace selection so no workspace folder is selected. Copy an image
      and press `Ctrl+V` in the Prompt field.
- [ ] The status line shows exactly `Choose a workspace folder`. No chip, no file, no `.tmp`;
      the field is unchanged. (W9)

### W10. Clipboard held open past and within the retry window

- [ ] With a helper utility or another process that opens the clipboard and holds it open, hold
      it longer than 5×10 ms (about 60+ ms) after pressing `Ctrl+V`.
- [ ] After the bounded retries, the status line shows exactly
      `Could not read the clipboard. Try again.`. No crash, no hang, no chip, no file. (W10)
- [ ] Repeat while the helper releases the clipboard within the retry window (shortly after the
      keypress): the paste succeeds with a chip and file, and no error is shown. No crash in
      either case. Close the helper and restore a normal clipboard afterwards. (W10)

## B. Prompt and steering UI, session and agents

### M1. Chips: paste two images, remove by mouse and by keyboard

- [ ] With the Prompt field empty, paste two distinct images in order (image 1, then image 2).
      Observe two chips below the field in paste order: chip 1 for image 1, chip 2 for image 2;
      status line shows `Screenshot attached: ...` for each paste.
- [ ] Click the remove button on chip 1. Chip 1 disappears, chip 2 remains, and the field keeps
      focus or focus returns to the Prompt field on the next frame when visible. No submit occurs.
- [ ] Paste a third image (or use chip 2 and another), then Tab to a chip's remove button and
      press Enter. The targeted chip is removed; the remaining chip order is unchanged; focus
      returns to the Prompt field. No submit occurs.
- [ ] Inspect `<A>\.nexus\screenshots`: every removed image's file is still on disk; no file is
      deleted by removal. The status note is cleared by removal.
- [ ] Type `describe` and send. The sent body (in history, or the lead's received prompt) contains
      `describe` followed by the block with only the remaining attachment paths, in chip order;
      no removed path appears. (M1, §2.3 chips)

### M2. Attachment-only send and history

- [ ] With an empty Prompt field and no attachments, confirm Start / Send is disabled and
      `Ctrl+Enter` sends nothing. Paste one image; confirm Start / Send becomes enabled and the
      placeholder rule is satisfied with no typed text.
- [ ] Press Start (or `Ctrl+Enter`) with only the screenshot attached.
- [ ] The run starts; the lead receives the prompt beginning with the exact
      `[Nexus screenshot attachments]` block (no leading blank line) containing the one
      workspace-relative path. In Activity/history, the run's prompt/first line is
      `[Nexus screenshot attachments]` (subject to the existing history cut/redaction rules).
- [ ] On success the Prompt field clears, chips clear, and the note/errors clear. The PNG file
      remains under `<A>\.nexus\screenshots`. (M2, §2.1 block, §2.4)

### M3. Submit failure keeps text, chip and file; retry reuses the path

- [ ] Type `check this` and paste an image. Force `No provider is available` (for example
      remove/rename the fake provider or point the config at a missing binary) and press Start.
- [ ] The submit error is shown in the status line. The typed text, the chip and the PNG file are
      kept; the attachment note is cleared; the file is not deleted or rewritten.
- [ ] Fix the provider configuration and press Start again without re-pasting.
- [ ] The retry sends the same relative path in the block. On success, the Prompt field and chips
      clear, and the file remains on disk. (M3, §2.3 send rules)

### M4. Workspace switch clears pending attachments; files remain; same-folder reselect keeps

- [ ] Select workspace `A`. Type `draft text` in Prompt and paste an image. Note the chip and
      filename under `<A>\.nexus\screenshots`.
- [ ] Switch the workspace selector to `B`. The successful switch clears the chips, the
      attachment error and the note. The typed text `draft text` remains (existing behaviour).
- [ ] Confirm `<A>\.nexus\screenshots\<filename>` still exists, and no `.nexus` screenshot file
      was created under `B` by the switch.
- [ ] Re-select workspace `A` (same canonical folder): pasting an image then re-selecting `A`
      keeps that chip (re-selecting the same folder does not clear attachments).
- [ ] Switch to `B` again with a pending chip: chips clear. (M4, §2.3 workspace change)

### M5. Steering while busy: accepted and rejected

- [ ] Start a delayed fake-provider run in workspace `A` (the run workspace). While the run is
      active, paste an image into the steering field. Confirm the chip uses the run workspace
      (`A\.nexus\screenshots`).
- [ ] Type `look at this` in steering and send to the lead. The steering body reaches the lead
      with `look at this` + separator + the exact attachment block. On acceptance, a steering
      receipt appears (and Activity opens); the steering field text and chips clear; the file
      remains on disk.
- [ ] Start another run and paste an image into steering. Now force a rejection: either let the
      run stop (`Run is stopping`), or type enough text to push the composed body past the
      16,384-byte core limit (`Steering message exceeds 16384 bytes`), or queue past the
      steering limit (`Too many steering messages queued`).
- [ ] The core error is shown, and the steering text, all chips and their files are retained for
      retry. The composed block counts toward the 16,384-byte limit. (M5, §2.3, §2.4)

### M6. Ninth attachment and workspace switch with a dirty-editor guard

- [ ] In workspace `A`, paste images until 8 chips are present. Paste a ninth image.
- [ ] The status line shows exactly
      `You can attach up to 8 screenshots to one message.` and the chip list stays at 8; no ninth
      file is written under `<A>\.nexus\screenshots`; the field is unchanged. (M6)
- [ ] While idle with a pending chip (and Prompt text), open the Code Editor, make a dirty
      modification to a file, then trigger a workspace switch to `B`.
- [ ] The dirty-editor guard appears. Choose `Cancel`: the switch is cancelled and the chips
      remain. Trigger the switch again and choose `Discard` (or `Save` and let it succeed): the
      switch commits and the chips clear, the typed text follows the existing rules, and the old
      files remain in `A`. (M6, §2.3 workspace change)

### M7. Demo mode does not read clipboard images or write files

- [ ] Launch with `--demo` and a scratch `LOCALAPPDATA`. Confirm demo workspace is
      `C:/Demo/aurora` (or the documented demo path) and that `C:/Demo/aurora/.nexus/screenshots`
      does not exist or is unchanged before the check.
- [ ] Copy an image to the clipboard and press `Ctrl+V` in the Prompt field, then in the
      steering field.
- [ ] No image clipboard read occurs, no chip appears, no error from attachment handling appears,
      no file or folder is created under `C:/Demo/aurora/.nexus` (including `screenshots`), and
      text-only paste behaves as before. (M7, §2.3 demo)

### M8. Other fields are untouched

- [ ] With image content on the clipboard (and again with text+image), press `Ctrl+V` in each of:
      the Terminal tab, an open Code Editor buffer, the workspace field, and an Agent panel text
      field.
- [ ] None creates an attachment, chip or file under `<A>\.nexus\screenshots`. None adds a
      steering entry. Each field's existing paste behaviour is unchanged (Terminal and Code
      Editor text paste as before; workspace/settings/agent fields do not intercept clipboard
      images). (M8, §2.3 scope)

### M9. Unsent steering draft after the run ends

- [ ] Start a run, paste an image and type `steer note` in the steering field without sending.
      Let the run finish normally while the steering text and chip are still pending.
- [ ] The `Unsent steering draft` tree appears because steering text or attachments are nonempty;
      it shows the text and the same chips with their remove buttons.
- [ ] Click `Copy draft`: the clipboard contains the composed body, including the exact
      `[Nexus screenshot attachments]` block and path. Click `Discard draft`: both the steering
      text and chips clear. The PNG files created by the paste remain on disk. (M9, §2.3 idle
      unsent steering)

### M10. History, redaction and an agent opening the PNG

- [ ] Send a prompt with an attached image and typed text containing a configured provider key
      value (use a synthetic scratch key in the fake config, never a real key).
- [ ] Reopen the run from history. The key appears as `[redacted]`, while the attachment block
      and path remain intact. History shows the composed prompt (subject to the 65,536-byte
      event cut).
- [ ] Have the fake provider/agent read the path from the prompt's block and open the PNG by the
      relative path from the workspace root (for example `.nexus/screenshots/<filename>`). It
      reports the image's content/dimensions correctly. The file is not modified or deleted by
      the agent or by Nexus. (M10, §2.4)

### M11. Retention prunes beyond the newest 100 generated files

- [ ] In `<A>\.nexus\screenshots`, create 101 generated files matching
      `shot-<8 digits>-<6 digits>-<16 lower hex>-<4 digits>.png` (for example by copying an
      existing paste with sequential timestamps/ordinals), plus a non-generated file such as
      `notes.txt` and a subdirectory.
- [ ] Paste one more image so the folder exceeds the retention window.
- [ ] The oldest generated `shot-...png` file is removed; the newly pasted file and the other
      generated files up to the newest 100 are kept; `notes.txt` and the subdirectory are
      untouched; no `.tmp` remains. The new chip and any prompt block still reference the kept
      current file, and it exists on disk. (M11, §2.1 retention)

## C. Workspace folder inspection

After the checks above, inspect the workspace folders directly:

- [ ] Only generated file names matching `shot-YYYYMMDD-HHMMSS-<16 lower hex>-<4 digits>.png`
      are created by pasting. Non-generated files already in `.nexus/screenshots` (for example
      `notes.txt`) are never pruned.
- [ ] Every chip's filename exists at `<workspace>\.nexus\screenshots\<filename>` with the same
      bytes shown by the chip tooltip size; no `.tmp` remains after a paste.
- [ ] Files survive chip removal, failed submit, failed steering, successful send, and workspace
      switch. Only retention deletes generated files.
- [ ] A PNG opened manually has the correct dimensions, orientation, colours and alpha, and it
      is the image that was on the clipboard at paste time.
- [ ] After workspace `A` → `B` switches, no accidental paste files appear in the workspace that
      did not own the paste, and `A`'s existing files remain.
- [ ] Read-only `%SMOKE%\ro` has no partial final file and no `.tmp` after the failed save.
- [ ] Demo mode (`C:/Demo/aurora`) has no screenshot folder or files created.

## D. Results record

Record for each check: pass/fail, Windows build/commit, fixture used for W5/W7/W10, and any
deviation with the exact on-screen text and the file listing of `.nexus/screenshots`. Note
whether any error text differed from the exact strings above, any `.tmp` left behind, any
clipboard modification, or any file removed by something other than retention.
