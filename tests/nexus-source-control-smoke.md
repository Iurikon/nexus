# Nexus Source Control and Terminal input: manual desktop smoke checklist

Contract: `docs/design/source-control.md`, sections 7, 8 and acceptance checks 33-40 in
section 10. This file covers the visible desktop behaviour and the keyboard paths that the
offline doctest suite cannot inspect. Automated checks 1-32 live in `test_process`,
`test_git`, `test_git_service*` and `test_source_control_model`.

Run on Windows with scratch folders only. Never point the checks at the Nexus repository
itself, real provider accounts or a real remote unless a step says it is allowed.

## Setup

- [ ] Build and run the automated tests. Every test passes (or `test_git_service` prints
      its skip notice if Git for Windows is not on `PATH`):
      ```bat
      cmake --preset msvc
      cmake --build --preset debug
      ctest --preset debug --output-on-failure
      ```
- [ ] Create scratch folders and a scratch repository:
      ```bat
      set SMOKE=%TEMP%\nexus-source-control-smoke
      mkdir "%SMOKE%\local-old" "%SMOKE%\local-new" "%SMOKE%\work\repo" "%SMOKE%\remote.git"
      set LOCALAPPDATA=%SMOKE%\local-new
      ```
      In `%SMOKE%\work\repo` run `git init`, make one commit with `a.txt`, leave one
      modified tracked file and one untracked file. Create a local bare remote with
      `git init --bare "%SMOKE%\remote.git"` and add it as `origin` when a remote is
      needed. Keep `%LOCALAPPDATA%` pointed at a scratch folder for every launch below.
- [ ] Prepare an old layout for check 33: copy a `layout.ini` written by a build from before
      Source Control existed into `%SMOKE%\local-old\Nexus\layout.ini` (or delete the
      `Source Control` window/dock entry from a saved layout).
- [ ] Keep a backup of any `layout.ini` before changing it.

## Source Control tab checks (acceptance checks 33-40)

### 33. Saved layout and first start from an old layout

- [ ] Start Nexus with `LOCALAPPDATA=%SMOKE%\local-old` and select `%SMOKE%\work\repo`.
- [ ] On the first frame `Floor` is in front and `Source Control` is beside it in the
      centre node; the centre tab bar is visible by default outside demo mode.
- [ ] The `Source Control` tab shows the Changes list, the commit message field and the
      diff pane; the window is docked in the centre, not floating.
- [ ] Move `Source Control` to another dock place (for example another centre tab order or
      floating), close Nexus, and start again with the same `LOCALAPPDATA`.
- [ ] `Source Control` reopens where it was moved; its saved place is respected. Close
      Nexus.

### 34. Close, reopen from View and reset the layout

- [ ] Start with a saved layout, close `Source Control` with its close X. The service stays
      alive if an action was running and the tab disappears.
- [ ] Open `View > Source Control`: the tab reopens, docked in the centre.
- [ ] Close it again, then use `Reset panel layout`. `Source Control` is open again, docked
      in the centre behind `Floor`; `Floor` is in front. An open `Code Editor` still comes
      to the front as before.
- [ ] Close the `Code Editor` while `Floor` and `Source Control` are docked: focus falls
      back to `Floor`, not `Command`, when Source Control was docked without focus.

### 35. Layout sizes and display scales

- [ ] At 1280x720 and at 1920x1080, at 100% and 150% display scale, open Source Control
      through Changes and History.
- [ ] Nothing overlaps, clips or scrolls horizontally except the diff pane. Truncated
      branch names, file names and folders show a tooltip with the full text.
- [ ] With a subfolder selected as the workspace, the branch tooltip says
      `Repository: <root>. The workspace is a subfolder; all changes of the repository are
      shown.`
- [ ] With no rows, the Changes list says `No changes`. With more than 5000 untracked files,
      the last row says `<n> more untracked files are not shown.`

### 36. Keyboard only

- [ ] Focus the Changes list with the keyboard only (`Tab` through top row, list, message,
      Commit, diff). Use `Up`/`Down` to move the selection; the diff or commit loads.
- [ ] Press `S` on a changes row: it stages. Press `U` on a staged row: it unstages.
- [ ] Press `Delete` on a discardable row: the modal prompt opens with `Cancel` focused.
      Press `Escape`: the prompt closes and nothing is discarded.
- [ ] Press `Delete`, then choose `Discard` with the keyboard: the discard runs. For an
      untracked file the prompt is `Delete untracked file?` with button `Delete file`.
- [ ] Write a commit message and press `Ctrl+Enter`: the commit runs. `F5` refreshes.
      `Escape` closes popups.
- [ ] Single letters and `Delete` do nothing while no list has focus or a text field is
      active. A blocked action's tooltip gives its reason; the button is disabled.

### 37. Message field safety

- [ ] Focus the commit message field and type `S`, `U` and `Delete`. Only the text changes;
      no stage, unstage or discard starts, and no prompt opens.
- [ ] While a commit is running the message field is read-only. On a successful commit it
      clears; on a failed commit or `missing_identity` it stays.
- [ ] With a failing identity, the notice strip shows
      `Git does not know your name and email. Set them in the Terminal tab, then commit
      again.` and `Copy commands` copies the two `git config --global` lines.

### 38. Demo mode

- [ ] Start `nexus.exe --demo`. The `Source Control` tab is closed.
- [ ] `View > Source Control` opens it and shows the demo text:
      `Source Control is unavailable in demo`.
- [ ] With Task Manager or Process Explorer watching, no `git.exe` starts while the demo
      runs or while the tab is opened and closed.

### 39. Remote sign-in and cancellation (only with the user's agreement)

- [ ] Fetch from a private https remote whose credentials are not stored. The credential
      window opens, or the strip shows
      `Could not sign in to the remote. Check your credentials in the Terminal tab.` The
      window keeps drawing while it waits. `Cancel` stops the fetch and the strip shows
      `Cancelled.`
- [ ] Fetch over ssh from a host with an unknown host key: it fails promptly with the sign
      in text and does not hang or open a hidden console prompt. `Cancel` works during the
      fetch.
- [ ] With several remotes, Push/Publish opens the remote popup with `origin` first; with
      one remote it runs directly. A branch tracking another ref is refused with the
      exact text from section 4.4 and the remote is unchanged.

### 40. Agent run edits files

- [ ] Start a run that edits or creates a file in the workspace and leave Source Control
      visible. Within about 5 seconds the list follows the new changes; the selection stays
      on the same file where it still exists.
- [ ] While the run is active, Pull and Switch are disabled with tooltip `A run is active.`
      Other actions remain available. The notice strip shows
      `A run is active. Agents may change these files.`
- [ ] Close Source Control while an action runs: it keeps running and the result is shown
      when reopened. Close Nexus during a commit: the commit gets up to 3 seconds to finish
      and no child git process is left behind.

## Terminal tab typing regression

These checks cover keyboard input into the Command window's Terminal tab and that input
does not leak between Terminal, Prompt and Code Editor. Use the scratch workspace; never
point this at the user's real shell profile.

- [ ] Open the workspace and select the `Terminal` tab in `Command`. Click directly in the
      terminal area and, without clicking anything else first, type `abc`. Expected: all
      three characters appear in the shell, including the first one; neither the first key
      nor any repeated key is dropped.
- [ ] Lower case: type `hello world` and a line of lower-case letters. Expected: every
      letter appears once, in order.
- [ ] Upper case: type with Shift (`ABC XYZ`) and with Caps Lock on. Expected: exact upper
      case appears; Caps Lock does not stick or insert extra characters.
- [ ] Symbols: type `!@#$%^&*()_+-=[]{};:'",.<>/?\|` and `` `~ `` from the keyboard.
      Expected: every symbol appears exactly as typed; no key is swallowed as a shortcut.
- [ ] AltGr characters: switch to a layout with AltGr characters (for example German or
      US-International) and type `AltGr+Q` (`@`), `AltGr+E` (`€`), `AltGr+7` (`{`),
      `AltGr+8` (`[`), `AltGr+9` (`]`), `AltGr+0` (`}`), `AltGr+ß` (`\`) and a
      `AltGr`-produced `~` or `|`. Expected: the characters `@`, `€`, `{`, `[`, `]`, `}`,
      `\` and `~`/`|` appear, not plain `q`, `e`, `7`, `8`, `9`, `0` or `ß`.
- [ ] Enter: type a command such as `echo nexus-enter` and press Enter. Expected: the
      command runs once and its output appears; Enter does not submit anything in the
      Prompt field.
- [ ] Backspace: type `abcdef`, press Backspace three times, type `XYZ`. Expected: the line
      reads `abcXYZ`; Backspace removes exactly one character each time.
- [ ] Tab: type a unique prefix of an existing file or folder name in the workspace and
      press Tab. Expected: the shell's completion expands it, and Tab does not move focus
      away from the terminal.
- [ ] Paste: copy multi-line UTF-8 text (including a non-ASCII word and a trailing newline
      or two) and paste with Ctrl+V. Expected: the text arrives in order without duplicate
      paste or dropped characters; if the shell uses bracketed paste it arrives as one
      paste block.
- [ ] Ctrl+C: run `Start-Sleep -Seconds 30` and press Ctrl+C. Expected: the command is
      interrupted, the prompt returns, and the shell remains usable for another command.
- [ ] Switch to the `Prompt` tab immediately after terminal input and type lower case,
      upper case, symbols, an AltGr character, Backspace and Enter. Expected: the prompt
      draft shows exactly what was typed; Enter submits the prompt as usual; nothing from
      the Terminal keys leaks into Prompt.
- [ ] Open `View > Code Editor`, open a workspace text file and type the same mix of lower
      case, upper case, symbols, an AltGr character, Enter and Backspace (use one of the
      files' text area). Expected: only the editor buffer changes; `Ctrl+C`/paste and the
      other terminal keys act as editor keys, and no terminal shortcut leaks.
- [ ] Switch back to the `Terminal` tab and type again without re-clicking: the first
      character still arrives and the shell receives only what is typed in Terminal.

## Cleanup

- [ ] Close every Nexus instance started for this check. Confirm no `git.exe`, shell or
      provider process started by Nexus is left.
- [ ] Delete `%SMOKE%` and remove any scratch `LOCALAPPDATA` environment variable.
- [ ] Restore the display scale.
