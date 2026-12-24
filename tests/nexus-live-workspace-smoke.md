# Nexus live workspace: manual desktop acceptance checklist

Contract: `docs/design/nexus-live-workspace.md`. This checklist covers the visible desktop
behaviour that the offline doctest suite cannot inspect. Run it with scratch folders and a fake
backend only. Never use a real provider account, real API key or network access.

## Setup

- [ ] Create a scratch workspace root, for example `%TEMP%\nexus-smoke`, with empty folders `A`
      and `B`. Set `LOCALAPPDATA` for the launched Nexus process to a scratch folder under it so
      real settings and history are untouched.
- [ ] Copy the built fake provider executable (`fake_cli.exe`) to the configured provider paths
      (or point `config.json` at it). For the delayed fake session use the test fake runner /
      fake Codex App Server build supplied by the offline suite; no real CLI is called.
- [ ] For a fake DeepSeek provider set a synthetic service URL whose host is not
      `api.deepseek.com` (for example `https://fake.invalid/anthropic`) so the balance probe is
      disabled and no network request is made.
- [ ] Start Nexus at 1280×720, then repeat the layout checks at 1920×1080 with a saved layout.
      Confirm the existing docking layout restores.

## Workspace restore and folder selection

- [ ] Open folder `A` from the workspace selector. Close Nexus without submitting any prompt.
      Relaunch. The workspace is still `A` and history is empty.
- [ ] Type a partial/invalid path in the workspace field: it must not commit until Enter/Open
      and an invalid selection shows `Choose a workspace folder` without changing the selection.
- [ ] While a run is active, the workspace and lead selectors are locked. Attempting to switch
      shows `A run is active` and leaves the run and workspace untouched.
- [ ] Rename/delete the stored folder on disk and relaunch: the selection is empty and the
      workspace error shows `Last workspace is unavailable`; selecting a valid folder succeeds.
- [ ] During a run, trigger exit: the existing close confirmation completes before the run is
      cancelled. Cancel leaves both run and workspace active.

## Live steering, Activity and races

- [ ] Start the delayed fake session with a Codex lead that fans out to Claude and DeepSeek.
      While agents work, type in the Prompt field and press **Ctrl+Enter** (keyboard submission).
      A new steering entry appears in Activity as `Queued`, then `Delivered`, and the lead's exact
      acknowledgment appears when it responds, while another agent is still running.
- [ ] Verify the draft is retained when a racing send is rejected as a steer; the send does not
      start an implicit new run, restart or cancel anything. The Stop button stays available in
      Prompt and is disabled/labelled `Stopping...` while stopping.
- [ ] Switch to the Terminal tab and press Ctrl+Enter. No Prompt submission and no steering entry
      is created; Prompt shortcuts do not fire in Terminal, Code Editor or a modal.
- [ ] Force a send/cancellation race and verify the draft remains in the Prompt field after the
      rejection. Confirm the run ends with a single run end and no duplicate/cancelled turn.
- [ ] Observe a provider status row change to `Working` when its first turn starts and remain
      `Working` across overlapping turns (plan, work, summary, steer); clear only after its last
      active turn completes. Open an old history run: it never shows `Working`.
- [ ] Scroll Activity up or apply a filter, then let another event arrive. The scroll position
      does not jump; follow-tail resumes only when requested. Rows are ordered by run sequence
      and old rows without a sequence keep time/agent/index order.
- [ ] Confirm the Activity labels `Queued`, `Delivered`, `Acknowledged`, `Dropped`,
      `Delivery uncertain`, `Unacknowledged` show the original body, current lead provider on
      delivery, and the acknowledgment or drop/uncertainty reason.
- [ ] Confirm a waiting/fix/review flow caused by a forwarded steering message does not add an
      extra fix or review turn and does not outrank a reviewer blocker.
- [ ] Open the completed run from history and confirm the prompt is visible, steering disposition
      is retained with the original bodies, and reports survive replay.

## Provider panel: tokens, account meters and balance

- [ ] With the delayed fake session, confirm `Run tokens` shows reported plain-decimal values
      such as `22 in, 7 out`, independently of `Account usage` and `Remaining balance`, and never
      estimates from text length. A running turn without a sample / completion-only transport
      shows `Updates on completion`; absent information shows `Unavailable`; an incomplete
      aggregate shows `Partial` with `—` for the unknown dimension.
- [ ] Drive the deterministic demo or fake account data with both Claude short-window and weekly
      samples and a Codex short/weekly sample. Confirm rows use the adapter labels, one decimal
      percent (`25.0% used`) and calculated remaining time such as `Resets in 1h 01m 01s`. At or
      past reset show `Awaiting reset update`; a null reset shows `Reset unavailable`; a missing
      window shows `Short-window usage unavailable` or `Weekly usage unavailable`.
- [ ] Show a stale 25% meter: the row retains `25.0% used` with `Stale` and the observation
      timestamp in local time as `YYYY-MM-DD HH:MM`. `Refresh` starts without blocking the UI.
- [ ] Show a fake DeepSeek balance such as `CNY 0.00` with insufficient balance indicator
      `Balance insufficient for API calls`. Then return 401 on refresh: the value stays visible as
      stale; a fresh instance with 401 shows unavailable. Confirm the key never appears in the UI,
      logs, persisted history or account rows.

## Floor: bubbles, departures and report access

- [ ] Hover/click a bubble with hit testing: the clickable rect matches the projected and clipped
      bubble; the frontmost (last drawn) bubble wins overlap and a bubble beats a desk hit. Pan
      drag and clicking empty floor retain their behaviour.
- [ ] Click a collapsed bubble in a busy run: it expands in place with wrapped scrollable full
      text and returns the bubble intent; clicking again collapses. Wheel input over the scrolled
      bubble scrolls the text and does not zoom the room. Long multiline text stays inside the
      floor viewport. Confirm z-order after pan/zoom and that raw tool JSON or model reasoning is
      never shown in a bubble preview (blank preview is suppressed).
- [ ] Watch a non-lead agent finish while another agent still runs: it plays the done strip after
      any talk pose, then rises and fades over 800 ms + 700 ms and leaves a persistent completed
      desk at 1500 ms. A lead, failed, skipped or cancelled agent keeps its baseline pose.
- [ ] Click the completed (sprite-empty) desk: it returns the desk intent and opens Agent details
      `Reports` with the last validated report selected and all saved versions accessible. A
      departed agent in live view and a historical view can be selected from its completed desk
      and from the Subagents/Tasks list (keyboard alternative).
- [ ] Open a completed desk from an empty desk state / no active selection: the Reports view is
      reachable directly from the desk and the task list without needing a live bubble or a
      previous selection.
- [ ] Trigger a review blocker and fix on an author that already departed: the author
      immediately reappears at its original desk when its status leaves done or a fix turn starts,
      then gets a fresh departure when done again.
- [ ] Switch to history: done agents are already absent, completed desks remain selectable, and
      the report versions match the live run in chronological order.

## Tools: Terminal, Code Editor and dirty guards

- [ ] Open the Command window Terminal tab in workspace `A`. PowerShell starts lazily with
      `-NoLogo -NoProfile`; run `Get-Location` and confirm the exact workspace `A`. Confirm no
      model, prompt or provider message is forwarded into the shell.
- [ ] Type, paste Unicode text, use arrows, Home/End, Delete, Enter, Backspace and Tab. Resize the
      panel/dock and confirm the shell sees the new character-cell dimensions. Press Ctrl+C on
      `Start-Sleep -Seconds 30` and confirm the interrupt without breaking the shell. Scroll back
      through retained output.
- [ ] Close/reopen the Code Editor or change tabs: the same workspace shell stays alive. Switch to
      workspace `B`: the previous shell/tree exits, scrollback clears, and the next Terminal tab
      shows a shell whose `Get-Location` is `B`. Re-select the same canonical folder: the shell is
      retained. Change the workspace in demo mode: no shell is started and the Terminal shows
      `Choose a workspace folder`.
- [ ] Exit the shell (for example `exit 7`): show `Terminal exited (code 7)` and
      `Restart terminal`. Start failure shows `Could not start terminal`.
- [ ] Open View > `Code Editor` and dock it. Open a UTF-8 file from the workspace-relative tree;
      edit and Ctrl+S. Reopen the file and confirm the save. Confirm modified tabs show `*`.
- [ ] Edit a file with BOM and CRLF: save preserves BOM and line endings. Cause an external edit
      (agent write) before saving: Save reports `File changed on disk` and preserves both
      contents until explicit reload/discard. Reject a binary/NUL or invalid UTF-8 file with
      `File is not editable UTF-8 text`; reject > 2 MiB with `File exceeds 2 MiB`; reject escapes,
      alternate streams and junctions outside the workspace with `File is outside the workspace`
      or `Could not open file`. Case aliases resolve to the same single tab.
- [ ] Dirty tab close shows `Save` / `Discard` / `Cancel`; workspace or app exit shows
      `Save All` / `Discard` / `Cancel`. Cancel preserves buffers, terminal and workspace.
      Discard on workspace switch keeps the dirty buffers until the Session switch commits; if
      the switch fails, the original dirty tabs remain. Save All failure aborts navigation,
      leaves the failed tab dirty, keeps earlier successful saves and leaves the terminal and
      workspace unchanged. On a committed switch the old terminal exits and tabs close.
- [ ] Repeat workspace switches several times and confirm no leaked terminal or editor windows,
      no stale saved layout corruption, and that Terminal, editor and Prompt each receive only
      their own keys. Stopping a run remains available from Prompt while focus is elsewhere.

## Exit, screenshots and process cleanup

- [ ] Recheck `--demo --screenshot` with assets present and with the assets folder absent; inspect
      the layout at both 1280×720 and 1920×1080. Demo starts no shell, writes no workspace
      settings and opens no real workspace folder.
- [ ] Close Nexus while a run and terminal are active: the close confirmation resolves dirty
      editor state before committing exit. Confirm in Task Manager that no provider fake,
      PowerShell, ConPTY descendant or terminal grandchild remains alive.
- [ ] Confirm the launched process wrote only to the scratch `LOCALAPPDATA` and scratch workspace
      folders, and no provider key or secret appeared in any persisted file.

## Authorized provider smoke (separate from the offline suite)

Do not run as part of the offline suite; record provider/version, whether account windows were
available, and whether values arrived during or after the turn.

- [ ] On an installed Codex, verify v2 launch, an accepted steer during an in-flight lead,
      read-only sandbox on the resumed thread, no subagent tools, final result schema and actual
      account durations.
- [ ] On an installed Claude, verify the two captured windows when the account emits them and
      prompt delivery on the first safe lead boundary.
- [ ] On DeepSeek, verify a balance response without logging credentials.
