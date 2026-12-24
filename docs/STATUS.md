# Milestone 1 build status

Updated 2026-12-24 after resuming Claude's handoff.

Design: `docs/design/nexus.md` (software), `docs/design/art.md` (art).
Profile, tools and commands: `EXECUTOR.md`. Nothing has been committed.

| Area | Status |
|---|---|
| Provider launcher | Implemented provider discovery, key lookup and redaction, CLI launches, stream parsing and cancellation. The app detects Claude, Codex and DeepSeek on this machine. |
| Planning, events and settings | Completed the first fix round. Windows path aliases are refused, validation reports the first 20 errors, and settings are backed up and flushed before replacement. |
| Engine and sessions | Regression tests cover the registry-only key that made the unfinished launcher erase nonempty prompts. The live smoke test used Codex to plan and answer a question, DeepSeek to resume and write a scratch file, and Claude to review it. The saved run contained no DeepSeek key. |
| App window | Clears validation on edits, keeps command controls and floor status icons readable in smaller windows, and renders single-frame screenshots. |
| Floor art | Validated 39 shipped strips with zero problems and rebuilt the three Blender scene files. |

Use `build/Release/nexus.exe` for the desktop app. Debug and Release each passed all
10 CTest suites.
The launcher passed its separate one-minute timeout check, and the Debug process suite
passed 20 consecutive runs. The Windows process-start stall noted in the original
handoff can still occur under concurrent starts. The folder picker reached its native
dialog call in the UI harness. Choosing a folder in that dialog still needs a visible
desktop check.

## Original Claude handoff

These notes describe the starting state before the fixes above.

### Where each handoff stood

| Handoff | Files | State |
|---|---|---|
| Floor art | `art/`, `assets/floor/` | Built and staged. Review 1 done. Fix round 1 done (7 items, unstaged; validator reports 0 problems). Next: review 2 of the unstaged diff. The git-ignored `.blend` files are stale until `python art/build.py --blend` runs |
| Planning, events, settings | `src/core/{plan,events,config,text_util}` | Built and staged. 99 of 100 tests at review 1; the last needed `discover_providers`. Review 1 found one blocker; ruled on, fixes not started (`docs/core-fix-round-1.md`) |
| Engine, sessions, demo | `src/core/{turn,engine,session,demo}` | Handed off. Engine 48 of 48 tests, session 4 of 11: the other 7 stop at `submit` until `discover_providers` exists, so saving, resuming and key redaction through `Session` are unproven. Not reviewed |
| Launcher | `src/core/{process,cli_runner}` | `process.cpp` done: 20 of 20 tests in one Debug run. **`cli_runner.cpp` is still a stub, so no real provider can run.** 38 tests are waiting for it. Not reviewed |
| App window | `src/app/`, CMake files | Handed off early. App tests 25 of 25. Builds in `build/`, and `nexus.exe --demo --screenshot` ran the real engine correctly. Left: labels covering status icons when zoomed out (`FloorView::draw_labels`), checks A13-A17, clicking empty floor, `F`, Tab. Not reviewed |
| Launcher tests | `tests/test_process.cpp`, `tests/test_cli_runner.cpp` | Complete, including R9a, C9c and the 160-byte label limit. The `cli_runner` cases have never passed against a real implementation, so if one looks wrong, check the test as well as the code. `C9a slow` (60 s) is run by hand |

### Original blocker

Two writers can run on the same files, because `normalize_path` in
`src/core/plan.cpp` accepts several Windows spellings of one path (`src` and
`src.`). The designer has ruled; the full fix lists for the test-writer and the
agent-implementer are in `docs/core-fix-round-1.md`. Not started.

### Launcher implementation notes

From the builder of `process.cpp`; the spec is still `nexus.md`.

- Use one function to resolve a provider for discovery and at each turn's
  start, so C9b and C9c give the same reasons in both places.
- Redact longer secrets first; redact the raw line, then the parsed event,
  including the JSON-escaped form of the key. When the 8 KiB stderr tail is
  full, drop its first bytes up to the length of the longest key.
- A session id, model or effort starting with `-` ends the turn as `failed`,
  with nothing started.
- Append the shell sentence after the prompt. Delete the schema file before
  pushing `finished`.
- `process.cpp` starts only `.exe` files, which blocks argument injection
  through `.cmd` and `.bat`.

Needs a designer ruling first:

1. `CLAUDE_CONFIG_DIR` is `<data_dir>/providers/<id>`. An id such as `..\..` or
   an absolute path could reach the user's own Claude login. Suggested: refuse
   or replace path characters, `.` and `..`.
2. An `exe` setting that is not an `.exe`: discovery should report
   `Only .exe files can be started`.

Still to run for `process.cpp`: 20 repeats, a Release build, and separate
checks for a cancel during the start wait and for a refused `.cmd`. The 5 s
Windows start stall is reduced, not gone: 3 of 6 runs with 8 parallel starts
still had it. Its cause is unknown.

### Original next steps

1. Fix the open blocker and write `cli_runner.cpp`. Then finish the other open
   handoffs above and review each one.
2. Configure, build and run every test in one tree.
3. The user was shown `build/Release/nexus.exe --demo` on 2026-12-24; collect
   their feedback on the window.
4. One small real run with all three providers in a throwaway folder. It must
   cover DeepSeek structured output and a resumed turn, both still unproven.

### Decisions

- Claude leads by default (the user's choice).
- Defaults the user was told about and has not objected to: shell commands off
  for Claude and DeepSeek agents, DeepSeek model `deepseek-flash`, smooth 3D
  sprites in one size.
- `DEEPSEEK_API_KEY` is set and worked in a test with `deepseek-flash`.
- Code editing and voice input come after milestone 1.

### Handover to Codex and DeepSeek (2026-12-24)

The user is handing the work to Codex and DeepSeek while Claude's limit resets.
No Claude agent is running, so every file is free to edit.

- One writer per file. Suggested split, which can run in parallel:
  - **A:** `docs/core-fix-round-1.md` (`plan`, `config`, `session` and their
    tests; `src/core/nexus/config.h` is the only header that changes)
  - **B:** `src/core/cli_runner.cpp`, against `tests/test_cli_runner.cpp`. Then
    rerun `test_config` and `test_session`
- Settle the two rulings under "Notes for writing `cli_runner.cpp`" first and
  record them in `docs/design/nexus.md`.
- Re-run the configure step after adding or removing a source, test or fake.
- Keep using `nexus.exe --demo` until A and B are both done and reviewed.
- Tests must not call a real provider or read the real `DEEPSEEK_API_KEY`.
- The staged files are the reviewed versions; unstaged changes to them are fix
  rounds. Stage or commit only as the user says.
- Update the table at the top when a handoff closes.
