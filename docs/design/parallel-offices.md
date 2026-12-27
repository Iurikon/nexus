# Parallel offices

Design and handoff brief. Document path `docs/design/parallel-offices.md`. Profile
`EXECUTOR.md`. Extends `docs/design/nexus.md`; where the two differ, this one is newer.

Several sessions run at the same time, each in its own **office**, for example one per
project. Opening an office makes its room warp in beside the others on the one floor.

An office is one independent session with its own workspace, chat, run, lead choice, prompt
drafts, selection, editor files, source control and terminal. One window and one process
hold 1 to 4 offices. One of them is **active**: the panels show it.

Order: tests, then the core part (section 4), then the app part (section 5).

## 1. Shape

| Module | Library | Interface | What it hides |
|---|---|---|---|
| `session_hub` (new) | `nexus_core` | one opaque object that sessions share | settings, providers, account usage, saved runs, and who works where |
| `session` (extended) | `nexus_core` | two options, one flag, one question, two refusals | that other sessions exist |
| `office_model` (new, pure) | `nexus_ui` | rooms, fit, hits, warp, names, signs | the geometry and timing of several rooms |
| `retire` (new) | `nexus_ui` | `retire(thing)` | the threads on which slow destructors run |
| `prompt_notice`, `app_args` (extended) | `nexus_ui` | one function, one option | |
| `Office`, `Panels`, `FloorView` | `nexus` | no test seam | all drawing and input |

Main decisions:

- **`Engine` and `TurnRunner` do not change.** Each session keeps its own engine and
  runner, so `max_parallel` and all other limits count per office without new code.
- **What offices share goes through one opaque `SessionHub`.** It has no public methods.
  Tests go through `Session`. Without a hub a session makes a private one and behaves as
  before, so existing tests stay.
- **The hub looks at its sessions instead of being told.** It keeps a list of them. Which
  folder is in use and which chat is open is read from their state when asked, so nothing
  can go out of step.
- **A chat is open in at most one office**, live or not. This is wider than "a live chat
  cannot be continued elsewhere". Otherwise an office could show an old state of a chat,
  another office continue it, and the first then resume the same provider session.
- **Windows are shared, contents are not.** ImGui window names stay. Which windows are
  open and where they are docked is the same for all offices.
- **One office looks and works as today**, except for one new menu entry.

## 2. The seven hazards

| | Finding | Confirmed | Solution |
|---|---|---|---|
| 1 | `SchemaFile::write` makes `<pid>-<turn>.json` with CREATE_NEW; turn ids start again in every runner, so the second one fails with `Could not write the Codex output schema`. It is reached only on the `codex exec` fallback. `write_antigravity_settings` uses `<pid>-<turn>.tmp` with `trunc`: two writers can mix | yes | a process-wide serial in both names, 4.4 |
| 2 | each session writes a whole `config.json` from its own copy, so the last writer undoes the others | yes | the hub has the only copy, 4.2 |
| 3 | each session makes an account runner and probes at once, and each writes the whole `account-usage.json` | yes | one account runner and one set of readings in the hub, 4.2 |
| 4 | the history is cached per session, and a run without `run_finished` reads as `cancelled` | yes | one cache in the hub; live runs come from their sessions, 4.2 |
| 5 | `Panels` holds one session and all state; window names are fixed | yes | an `Office` struct and an id scope inside each window, 5.3 |
| 6 | `FloorView` has one camera, one desk set and the state of one run; limits are fixed to one room | yes | `office_model`, 5.1, and state per room, 5.4 |
| 7 | the destructors of `Session`, `Terminal` and `GitService` wait for children | yes | cancel, go on updating, destroy when idle; the tools are retired on a thread, 5.5 |

Other resources that runners share in one process were checked:

- Already unique: approval handles and pipe names (`process.cpp`), editor save files
  (`workspace_files.cpp`), screenshot files (`screenshot_paste.cpp`), the usage store.
- `config.json.<pid>.tmp` is safe, because only the UI thread saves settings.
- Run folders are made with `create_directory`, which only one caller wins.
- The mutex round process creation is one per process. It covers all offices already.
- `providers/<id>` below the data folder is shared by parallel turns of one run today.
  Antigravity's `settings.json` depends only on read or write access, so two offices want
  the same content.

## 3. Behaviour that changes

With one office:

- The menu bar of the Floor window has a new entry `New office`.
- After "Stop and close" the window stays until the runs have stopped, and says so. Before,
  it froze while waiting.
- The schema file name has one more part.
- Nothing else. Tests that must change: **none**. `C15` in `test_cli_runner.cpp` checks only
  the folder and the prefix `<pid>-`.

With several offices, what a user may not expect:

- Settings, providers and account usage are the same in every office.
- `last_workspace`, with which the program starts, is the folder last chosen in **any**
  office, or last used for a new chat. Opening an office does not change it.
- Runs in the same or in nested folders are refused; opening such offices is not.
- Pull and switching branches in Source Control are blocked while an agent of *any* office
  works in that repository.
- The undo history of a text field ends when another field is used. That is ImGui's rule
  and true today.

## 4. Core part

Implementer: `agent-implementer`. Owns `src/core/`. No raylib, no ImGui.
Files: `src/core/nexus/session_hub.h` (new), `src/core/nexus/session.h`, `session.cpp`,
`cli_runner.cpp`, `demo` only if needed. The implementation of the hub may go into
`src/core/session_hub.cpp` with a private `src/core/session_hub.h`. CMake finds new core
files itself; configure again.

### 4.1 Interfaces

```cpp
// nexus/session_hub.h
#pragma once
#include <memory>

namespace nexus {

// What the sessions of one process share: settings, providers, account usage, saved runs,
// and which folders and chats are in use. It has nothing to call. One thread, the one of
// its sessions.
class SessionHub {
 public:
  SessionHub();
  ~SessionHub();                           // no child of it is alive when it returns
  SessionHub(const SessionHub&) = delete;
  SessionHub& operator=(const SessionHub&) = delete;
 private:
  friend class Session;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus
```

`nexus/session.h`, additions only. New fields come last in their struct.

```cpp
#include <filesystem>
#include <nexus/session_hub.h>

struct SessionOptions {
  // ... as before, then:
  std::string workspace;                   // folder to start with; empty: the last one
  std::shared_ptr<SessionHub> hub;         // empty: one of its own
};

struct RunInfo {
  // ... as before, then:
  bool open_elsewhere = false;             // another session with this hub shows this chat
};

class Session {
  // ... as before, and:
  // A run of any session with this hub works in this folder, above it or below it.
  bool folder_in_use(const std::filesystem::path& folder) const;
};
```

All sessions with one hub get the same `demo`, `host`, `now_ms` and `make_runner`. This is
not checked. The hub keeps those of the first one.

### 4.2 What the hub owns

| State | Rule |
|---|---|
| settings, their error | loaded (and migrated) once, by the first session. `config()` and `config_error()` of every session give the hub's |
| `save_config` | from any session, for all. A session that is running goes on with its old settings; at its next `submit` it gets a new runner, as today |
| providers | `refresh_providers`, `save_config` and `submit` refresh them for all. The other sessions compute `continuation()` again at their next `update` |
| `last_workspace` | see below |
| account runner and readings | one runner, made by the first session. Every `update` merges its reports and those of the session's own runner |
| `account-usage.json` | written by the hub only, at most once per 5 s; forced by `save_config`, by the end of any session and by the end of the hub |
| saved runs | one cache |
| known keys | for account texts and for the redaction in all sessions. The set only grows, because an older run may still print an older key |

- **A second session costs nothing**: no reading of settings, no search for providers, no
  account runner, no probe.
- **Refresh after turns.** Active turns are counted per session. When a provider has a
  finished turn and its sum over all sessions is 0, it is read again. The rule for stale
  readings stays: at most one request per provider in 5 minutes, now for all sessions
  together.
- **`last_workspace`.** `select_workspace` and a `submit` that starts a new chat set it.
  Writing is skipped only if both the session's workspace and
  `canonical_workspace(config.last_workspace)` already equal the folder. The other
  sessions keep their own `workspace()`. `save_config` keeps the value of the hub,
  whatever the given config says.
- **Start folder.** `SessionOptions::workspace` is resolved like in `select_workspace`, but
  nothing is written. If it does not exist, `workspace()` is empty and
  `workspace_error()` is `Choose a workspace folder`.
- **Demo.** Folders are not checked and nothing is shared or refused. `workspace` names the
  folder of the scripted run; empty gives `C:/Demo/aurora`. `folder_in_use` is false. Time
  zero of the script is still the first `update` of that session.

### 4.3 One folder, one run; one chat, one office

**Folders.** In `submit`, after `Choose a workspace folder` and before the engine starts:
if the folder is the same as, above or below the folder of a run of another session, refuse
with

```
Another office is running agents in <folder>. Wait until that run ends, or choose another folder.
```

where `<folder>` is the canonical folder of the *other* run, exactly as `workspace()` of
that session gives it. With several, the session that was made first.

- A folder is in use from the successful start until `busy()` is false. Then no turn of that
  run has a process left.
- Both paths come from `canonical_workspace`. Compare whole components, ignoring ASCII case:
  `C:\p\work` and `C:\p\work2` are separate, `C:\p` holds both, `C:\` holds everything on
  the drive.
- A refused `submit` changes nothing: not the shown run, the chat, the settings, the saved
  runs or the runner.
- `folder_in_use` takes any path, resolves it like `canonical_workspace`, and gives false
  for an empty or missing folder. It returns before touching the disk if no session is busy.
  It counts the session's own run too.

Order of `submit` errors: `A run is already active`, `The prompt is empty`, `This
conversation cannot be continued[: <reason>]`, `Choose a workspace folder`, the text above,
`No provider is available`.

**Chats.** The runs a session shows are `run().id` and the ids of `earlier_runs()`. A saved
chat is *open elsewhere* if it contains one of those ids of another session.

- `history()` sets `open_elsewhere` for it. The flag is false for the session's own chat.
- A run that is live in any session is listed with its present status and texts, never as
  `cancelled`. When runs are read from disk, live ids are left out and added from their
  sessions, also after `open_run` has thrown the cache away.
- `open_run` of such a chat fails with `This chat is open in another office` and changes
  nothing. The order is `A run is active`, `Run not found`, then this one.
- `new_chat`, opening another chat, or the end of the session frees a chat.
- `submit` needs no check of its own: only the session that shows a chat can continue it.

**End of a session.** `~Session` leaves the list of the hub last, after its runner is gone.
Its turns have no child alive when it returns. A probe of the shared account runner may
still run; it ends with the hub. With a private hub both end together, as today.

**A session that is not busy ends at once.** After `cancel()` and `update()` until `!busy()`,
the destructor waits for no process. The app relies on this.

### 4.4 File names of a turn

One `static std::atomic<std::uint64_t>` in `cli_runner.cpp`, increased for every file:

- schema: `<data_dir>/tmp/<process id>-<turn id>-<serial>.json`
- Antigravity: `<settings.json>.<process id>-<turn id>-<serial>.tmp`

### 4.5 Seam and tests

Tests in `tests/test_session_hub.cpp` (new) use `Session` with a shared hub, a temporary
data folder, and either a `make_runner` with a manual runner (as `test_chats.cpp` and
`test_live_workspace.cpp` do) or the fake CLI. H16 goes into `tests/test_cli_runner.cpp`.
`A` and `B` are two sessions with one hub; `work`, `work2` and `work/sub` are folders.

| # | Check | Expected | How |
|---|---|---|---|
| H1 | A saves `max_parallel` 7 | `B.config().limits.max_parallel` is 7 without an `update` of B; B's next `submit` gives `make_runner` a config with 7 | automated |
| H2 | B is busy, A saves settings | B's run goes on and ends as `done`; no new runner for B before its next `submit` | automated |
| H3 | A selects `work`, then B selects `work2`; then A saves settings | the file has `work2`; A still has `work`. A new chat of A then makes it `work` | automated |
| H4 | B made with `workspace` = `work2` while the settings say `work` | `B.workspace()` is `work2`; `config.json` is unchanged byte for byte. With a missing folder: empty, `Choose a workspace folder` | automated |
| H5 | A runs in `work`, B in `work2` | both busy together, both end as `done`, two run folders, each `events.jsonl` ends with its own `run_finished` | automated |
| H6 | A runs in `work`; B submits in `work` | false, `Another office is running agents in <A.workspace()>. Wait until that run ends, or choose another folder.` After A has ended, the same `submit` works | automated |
| H7 | the same with B in `work/sub`; and A in `work/sub`, B in `work`; and B in `WORK` or `work/sub/..` | refused each time | automated |
| H8 | after a refusal | B's `run().id`, `earlier_runs()`, `continuation().mode`, `config.json`, the number of run folders and of `make_runner` calls are as before | automated |
| H9 | A is running | `B.history()` lists that run once, as `planning` or `running`, with `open_elsewhere`; `A.history()` without it. The same after `B.open_run("20000101-000000-0000")` failed with `Run not found` | automated |
| H10 | A shows an ended chat of two runs; B opens the newer or the older one | false, `This chat is open in another office`, B unchanged. After `A.new_chat` it opens | automated |
| H11 | `make_runner` calls, codex enabled | 1 after A, still 1 after B; one refresh of `codex` in total | automated |
| H12 | A and B each have an active codex turn; A's ends, then B's | no refresh after A's, one after B's | automated |
| H13 | A's runner reports claude 25%, B's codex 40% | both sessions show both, and after both have ended the file has both | automated |
| H14 | B is destroyed while A runs, and the other way round | the other run goes on and ends as `done`; the folder of the destroyed one is free | automated |
| H15 | demo, B with `C:/Demo/harbor` | after the first `update` of each: `run().workspace` is `C:/Demo/aurora` for A, `C:/Demo/harbor` for B. Both busy | automated |
| H16 | two `CliTurnRunner` with one data folder, each `start(1, codex "#fake hang")` | both fakes get a schema file; the names differ, both start with `<pid>-1-`, and none is left after the runners are gone | automated |
| H17 | a run whose fake hangs is cancelled and updated until not busy, with a shared hub that lives on | `~Session` takes less than 500 ms; no fake is alive | automated |
| H18 | A runs in `work` | `B.folder_in_use` is true for `work`, `work/sub` and the parent of `work`; false for `work2`, `""` and a missing folder. `A.folder_in_use(work)` is true, and false after the run | automated |
| H19 | two sessions without a hub | the second has not the first one's saved settings until it is made again, and both may run in `work`: as today | automated |
| H20 | all existing tests | pass unchanged | automated |

## 5. App part

Implementer: `frontend-implementer`. Owns `src/app/` and `CMakeLists.txt`. Starts when the
core part is done.

New files: `src/app/office_model.h/.cpp`, `src/app/retire.h/.cpp` in `nexus_ui`;
`src/app/office.h/.cpp` in `nexus`. All must be listed in `CMakeLists.txt`.

### 5.1 `app/office_model.h`

Pure: no raylib, no ImGui, no clock, no disk.

```cpp
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <app/floor_model.h>
#include <nexus/events.h>

namespace nexus::app {

inline constexpr int kMaxOffices = 4;

// ---- Rooms. A slot is the place of a room, 0 to 3. ----

Vec2 room_offset(int slot);                // world, from room 0; {0, 0} for other slots
std::optional<int> free_slot(const std::vector<int>& taken);   // the lowest, if any
std::vector<int> back_to_front(std::vector<int> slots);

struct FloorBox { Vec2 min, max; };
FloorBox floor_box(const std::vector<int>& slots);   // what a fit shows; empty: room 0
FloorCamera fit_box(const FloorBox&, Vec2 view);
Vec2 keep_in(const FloorBox&, Vec2 target);          // limit of panning
bool box_visible(const FloorBox&, const FloorCamera&, Vec2 view);   // completely

inline constexpr std::int64_t kGlideMs = 700;
FloorCamera glide(const FloorCamera& from, const FloorCamera& to, std::int64_t elapsed_ms);

// ---- Hits ----

struct RoomDesks {
  int office = 0;
  int slot = 0;
  std::vector<Desk> desks;                 // from layout_desks, without the room's offset
};
struct FloorHit {
  int office = 0;
  std::string agent;                       // empty: the room, but no desk
  bool operator==(const FloorHit&) const = default;
};
std::optional<FloorHit> floor_hit(const std::vector<RoomDesks>&, Vec2 world);

bool show_labels(std::size_t rooms, float zoom);

// ---- Warp ----

inline constexpr std::int64_t kWarpInMs = 2600, kWarpOutMs = 900;
struct WarpPose {
  float field = 0;                         // energy field and outline on the ground
  float column = 0;                        // column of light
  float room = 0;                          // opacity of the room
  float tint = 0;                          // 1: all cyan, 0: its own colours
  float flash = 0;
  bool done = false;
};
WarpPose warp_in(std::int64_t elapsed_ms);
WarpPose warp_out(std::int64_t elapsed_ms);

// ---- Words ----

std::vector<std::string> office_names(const std::vector<std::string>& folders);

enum class SignTone { quiet, working, waiting, done, failed };
struct OfficeSign {
  std::string status;
  SignTone tone = SignTone::quiet;
  int requests = 0;                        // that wait for the user
};
OfficeSign office_sign(const RunState&, bool busy, std::int64_t now_ms);

// ---- Demo ----

std::string demo_folder(const std::vector<std::string>& used);
std::int64_t demo_open_ms(int index);      // of --offices; index 0 is the first office

}  // namespace nexus::app
```

**Rooms.** Slots stand on a 2 by 2 grid, 20 columns and 16 rows apart, so 3 tiles are free
between rooms. That is enough for the walls, which hide 2 tiles behind them.

| Slot | First tile | `room_offset` | `floor_box({slot})` |
|---|---|---|---|
| 0 | (0, 0) | (0, 0) | (-896, -200) to (1152, 928) |
| 1 | (20, 0) | (1280, 640) | (384, 440) to (2432, 1568) |
| 2 | (0, 16) | (-1024, 512) | (-1920, 312) to (128, 1440) |
| 3 | (20, 16) | (256, 1152) | (-640, 952) to (1408, 2080) |

- `back_to_front` sorts by column plus row of the first tile, ties by column: 0, 2, 1, 3.
- `floor_box` is the union of the boxes. With two or more slots its top is 160 higher, for
  the signs. `{0,1}` gives (-896, -360) to (2432, 1568); all four (-1920, -360) to
  (2432, 2080).
- `fit_box`: target at the centre, zoom the smallest of 1, view width / box width and view
  height / box height, but at least 0.01. `fit_box(floor_box({0}), view)` equals
  `fit_room(view)` exactly. `fit_room` stays as it is.
- `keep_in` clamps x and y to the box. `box_visible`: both corners are inside the view, the
  edge included, with a tolerance of 0.5 pixels.
- `glide`: `t = clamp(elapsed / 700, 0, 1)`, `s = t * t * (3 - 2t)`; target and zoom go
  linearly with `s`. At `t` 0 and 1 the result is `from` and `to` exactly.
- A room never moves while it exists. A new one takes `free_slot`.

**`floor_hit`.** The order of the vector does not matter.

1. Desks: for each room, front to back, `desk_at(desks, world - room_offset(slot))`. The
   first hit wins.
2. Rooms, front to back: with `(c, r) = world_to_tile(world - room_offset(slot))`, the room
   is hit if some `t` in [0, 2] gives `-0.5 <= c + t < 16.5` and `-0.5 <= r + t < 12.5`. This
   is the floor and the walls above its back edges.
3. Otherwise nothing.

**`show_labels`** is true for fewer than two rooms, or from zoom 0.45 on.

**Warp.** Values go linearly between these points and are constant outside them. Negative
time counts as 0.

| `warp_in` | (ms, value) |
|---|---|
| `field` | (0, 0) (400, 1) (2200, 1) (2600, 0) |
| `column` | (400, 0) (800, 1) (1800, 1) (2400, 0) |
| `room` | (800, 0) (2000, 1) |
| `tint` | (1600, 1) (2300, 0) |
| `flash` | (2100, 0) (2250, 1) (2600, 0) |
| `done` | from 2600 |

| `warp_out` | (ms, value) |
|---|---|
| `field` | (0, 0) (150, 1) (600, 1) (900, 0) |
| `column` | (0, 0) (250, 1) (500, 1) (900, 0) |
| `room` | (150, 1) (700, 0) |
| `tint` | (0, 0) (300, 1) |
| `flash` | (0, 0) (100, 1) (300, 0) |
| `done` | from 900 |

**`office_names`** gives one name per folder, in the same order. `\` and `/` are the same,
separators at the end are ignored, folders and names are compared ignoring ASCII case.

1. The name is the last component; `C:/` gives `C:`; an empty folder gives `No project`.
2. If *different* folders have the same name, each gets ` (<parent>)`, the component before
   the last. Without one, nothing is added.
3. If names are still the same, the second gets ` 2`, the third ` 3`, and so on.

**`office_sign`**, first rule that fits:

| When | `status` | `tone` |
|---|---|---|
| busy, 1 actionable request (`prompt_actionable`) | `Waiting for you` | `waiting` |
| busy, n > 1 of them | `<n> requests wait for you` | `waiting` |
| busy, `planning` or `idle` | `Planning` | `working` |
| busy, `summarizing` | `Summarizing` | `working` |
| busy, with n tasks (agents after the first), k of them `done` | `Running, <k> of <n> done` | `working` |
| busy | `Running` | `working` |
| `done`; `failed`; `cancelled` | `Done`; `Failed`; `Cancelled` | `done`; `failed`; `quiet` |
| anything else | `Ready` | `quiet` |

`requests` is the number of actionable requests while busy, else 0.

**Demo.** `demo_folder` gives the first of `C:/Demo/aurora`, `C:/Demo/harbor`,
`C:/Demo/meadow`, `C:/Demo/orchard` that is not in `used`; if all are, the last one.
`demo_open_ms`: 0 for index 0 and below, else `1000 + (index - 1) * 3000`, so 1000, 4000,
7000.

### 5.2 Small additions

```cpp
// app/retire.h        includes <cstddef>, <memory>
// Ends things whose destructor may wait for child processes, away from the UI thread.
class Retirer {
 public:
  Retirer();
  ~Retirer();                              // waits until all of them have ended
  Retirer(const Retirer&) = delete;
  Retirer& operator=(const Retirer&) = delete;
  void retire(std::shared_ptr<void> last_reference);   // returns at once; null: nothing
  std::size_t pending() const;             // not ended yet
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// app/prompt_notice.h
// After a switch to this office: a click meant for something else must not answer.
void rearm_notice(PromptNoticeState&, std::int64_t now_ms);   // stays minimized if it was

// app/app_args.h: last field of AppArgs
int offices = 1;                           // 1 to 4, for screenshots
```

- `Retirer`: one `std::jthread` per thing, so that a slow one does not hold up the others.
  Called from one thread. If no thread can be started, the thing ends at once on the caller.
- `rearm_notice` sets `armed_at_ms = now_ms + kPromptArmMs` and nothing else.
- `--offices <n>`: a value that is not a whole number from 1 to 4 gives `Invalid value for
  --offices: <value>`; no value gives `Missing value for --offices`. If the option was used,
  also with 1, without both `--demo` and `--screenshot`, the error is `--offices needs
  --demo and --screenshot`. That one is found after all arguments were read, so any other
  error comes first. The order of the options does not matter.

### 5.3 Offices and panels

`office.h` holds a plain struct `Office` in a `std::unique_ptr`, and `Panels` a vector of
them in the order of opening. `Panels` makes the hub and all sessions:

```cpp
Panels(SessionOptions, FloorView&, void* window, std::string selected, bool demo);
void update();                             // instead of Session::update, for all offices
// Screenshots. opened_ms: on the clock of draw(). The active office stays.
void open_demo_office(std::int64_t opened_ms);
bool working() const;                      // a run is active or still stopping
```

`draw`, `call_for_attention`, `ask_to_close` and `may_close` stay.

| Per office | Shared |
|---|---|
| id (1, 2, ... never used again), slot, `Session`, `opened_ms`, `closing_ms` | hub, `Retirer`, the active office |
| `WorkspaceTools` (editor files, terminal), `SourceControlView` | `editor_state_`, `source_control_state_`: whether and where these windows are |
| `AgentWindows` (filter, scrolling) | whether its two windows are open: copied on a switch |
| selection, prompt, steering, lead, workspace draft, attachments and their notes, error texts | Settings: draft, errors, note |
| prompt answers, `PromptNoticeState`, `announced_`, `stopping_` | the notice of 5.4 about other offices |
| transcript and report state, history list and its error | dock layout, scale, focus of a new layout |
| `pending_workspace_`, its folder dialog | the folder dialog of `New office`, the closing state |

- **A switch takes effect at the start of the next `draw`**, before any window. No frame
  mixes two offices. On a switch:
  - `ImGui::ClearActiveID()` and `clear_markdown_cache()`, always, because two idle offices
    both have an empty run id;
  - `rearm_notice`, and the card counts its frames on the screen from 0;
  - the history list is read again;
  - windows keep their focus. The terminal takes focus when it was not drawn in the frame
    before, so `draw_terminal` gets `bool take_focus = true` and is given false in the first
    frame after a switch. Otherwise keys meant for the floor would go to a shell.
- **Ids.** Window names stay. Inside each window, right after `Begin`, every office with a
  slot above 0 pushes the string id `office<slot>` and pops it before `End`. This covers
  scrolling, open tree nodes, tabs, children and popups. Slot 0 pushes nothing, so that all
  ids and what `layout.ini` has saved for them stay as today. Never use an address or the
  office id: the resizable file tree saves its width by id, and the file would grow with
  every start. A small guard type does push and pop. `AgentWindows::draw`,
  `SourceControlView::draw` and `WorkspaceTools::draw_editor` call `Begin` themselves and
  get the slot as a last parameter with default 0. The floating prompt notice does the same.
- **History** of every office is marked for reading again when any office starts or ends a
  run, opens a chat, starts a new one, or is closed. A chat with `open_elsewhere` has the
  words `open in <office name>` in its second line. Its row is never disabled, and a click
  switches to that office.
- **Settings** are drawn from the shared draft and saved through the active session.
- **Source Control** gets `run_active` = `busy()` or `folder_in_use(f)`, where `f` is the
  top folder of the repository if there is one, else the workspace. `SourceControlView` gets
  `std::filesystem::path root() const` for this, empty unless the state is `ready`.
- Prompts, steering, attachments, folder choice and "Continue" work on the active office
  exactly as before.

**Controls**

| Control | Behaviour |
|---|---|
| `New office` in the Floor menu bar, after `View` | opens the folder dialog, starting at the folder of the active office. A folder opens an office there and makes it active; the prompt gets the keyboard. Cancel does nothing. In demo there is no dialog: `demo_folder` is used. Disabled without a free slot, tooltip `At most 4 offices can be open.` |
| office tabs in the menu bar after it, only with two or more offices, in slot order | status mark, name and a small `x`. The active one is marked. At most 150 px each at 100%; all shrink alike to 60, the text is cut with `...`, the full name, folder and status are in the tooltip. Click switches |
| `x`, tooltip `Close this office` | see 5.5. Only there with two or more offices, so the last one cannot be closed |
| click on a desk | makes that office active, selects the agent and shows the Agent window |
| click on a bubble | the same office rule, then as today |
| click on a room elsewhere | another office: makes it active and keeps its selection. The active one: deselects, as today |
| click on a sign | as a click on that room; the selection of the active one stays |
| click on nothing | deselects in the active office |
| `F` | fits all rooms |
| `Shift+F` | fits the room of the active office |
| drag, wheel | as today; panning ends at `floor_box` of all rooms |

- While `command_modal_active()` is true, which now includes the dialog of `New office`,
  switching, opening and closing offices are disabled.
- With two or more offices the hint is `Drag to pan    Wheel to zoom    F fits all offices
  Shift+F fits this one`, else the old text.
- Opening an office glides to a fit of all rooms, also if the user had moved the camera. The
  glide starts at `opened_ms`. After closing, it glides only if the camera was fitted, else
  the target is kept in the new box. Pan, wheel, `F` and `Shift+F` end a glide.
- Switching by tab, notice or history glides to a fit of all rooms if the room is not
  `box_visible`. Switching by a click on the floor never moves the camera.

### 5.4 Floor

`FloorView::draw` gets a list of rooms (office id, slot, run, selected agent, name, sign,
active, warp direction and its elapsed time) and returns what was clicked. It no longer
changes the selection; `Panels` does. `FloorAction` gets `int office` and the kinds `room`
and `nothing`. Per room it keeps the desks and what belongs to one run: the expanded bubble,
`run_started_ms_`, `viewing_history_`. Hover, tooltip and expanded bubble name office and
agent. Everything positioned by `tile_to_world` gets `room_offset(slot)` added.

Order of drawing:

1. the light in the void, for each room with its `room` opacity;
2. rooms in `back_to_front` order, each complete as today: front edges, ground, walls, sorted
   items, beams. The ground texture is made once and drawn for each room. A room that warps
   is drawn here in the steps below;
3. with two or more offices, the outline of the active room: a gold line round its floor, 2
   px at 100% and at least 1 px;
4. above all rooms, for each in that order and the active one last: labels, bubbles, sign.

**A warping room**, from its `WarpPose`:

1. `field`: a cyan glow and a grid of thin lines on the floor of the room, and its outline,
   which is drawn round the floor from the back corner as `field` rises;
2. the room, drawn into one extra render texture of the size of the view, then put on the
   scene with opacity `room`, its colour multiplied by white mixed with `cyan` by `tint`;
3. `column`: an additive upright light over the core at tile (8, 6), from the floor to the top
   of the view, widest at the bottom;
4. `flash`: an additive glow over the whole floor.

Only `glow_`, `line_`, the palette and simple shapes are used. No new art files, no names,
logos or sounds of any game. Notes: one extra texture is enough, since rooms are drawn one
after another; raylib's texture modes do not nest, so end the scene, draw the room, and
begin the scene again without clearing; the extra texture is cleared to transparent and must
hold premultiplied colour (separate blend factors for alpha), then be drawn with
`BLEND_ALPHA_PREMULTIPLY`, or edges get dark. Without a warp the extra texture is not used,
and it may be freed.

Labels, bubbles and sign of a room appear with its `room` value as opacity. A room warping
in can be clicked at once; one warping out cannot, and its office is no longer offered
anywhere.

**Labels.** If `show_labels` is false, labels are drawn only for desks that are hovered,
selected in the active office, or waiting for the user, and bubbles only for the expanded
one. At a zoom of about 0.24, which four rooms need, they would cover each other.

**Signs**, only with two or more offices: a cut rectangle centred over the back corner of the
room, `room_offset + (0, -200)`, with its lower edge there. First line the name in the strong
font, second a status mark and `OfficeSign::status`. Text size does not depend on the zoom;
at most 220 px wide at 100%, cut with `...`. Border gold for the active office, else
`gold_deep`. Tone is a colour from the palette *and* the text: `quiet` ivory_shade, `working`
cyan, `waiting` gold, `done` success, `failed` error. With `waiting` the border pulses in
gold once a second.

**A request in another office** is shown in four ways:

- the taskbar button flashes once per new request of any office, also while minimised;
- the sign and the tab have the `waiting` tone, and the tab a bell;
- a floating window `Office notice`, at the bottom centre of the central dock node, 12 px
  above its edge, above every tab there: one row per waiting office other than the active,
  with bell, `<name>: <status>` and the button `Show`. It never takes the keyboard. Disabled
  while a modal is open;
- `Show` switches to the office. Its own prompt notice is then restored if minimised, and its
  buttons work 500 ms after the card is on the screen.

### 5.5 Closing

**An office.** `x` first makes the office active, then asks what applies, in this order:

1. If it is busy, popup `Stop the run?`: `Agents are still working in <name>. Closing this
   office stops them.` and `What they have changed so far stays in the workspace.`, buttons
   `Stop and close` and `Keep running`. If the run ends meanwhile, it goes on to 2.
2. With unsaved files, popup `Unsaved files`: `Save changes before closing this office?`,
   buttons `Save All`, `Discard`, `Cancel`. An error in saving stays in the popup, as today.

`Keep running`, `Cancel` and Escape end the closing, and nothing has been stopped. Unsent
prompts and a terminal are not asked about; closing ends them. After the last answer:

- `cancel()`. The office with the lowest slot of the others becomes active. The room warps
  out; `closing_ms` is the time of this frame.
- `WorkspaceTools` and `SourceControlView` go to the `Retirer` at once. They hold no ImGui
  or OpenGL objects; the implementer confirms this by reading their destructors.
- The session moves to a list `leaving`. `update` goes on updating it and destroys it when it
  is not busy. It does not go to the `Retirer`, because it belongs to the UI thread.
- The slot is free when the warp-out is done. The folder is free when the run has ended. If
  the user starts a run there sooner, they get the text of 4.3.

**The window.** `ask_to_close` starts one sequence for all offices:

1. If any is busy, popup `Stop the run?`. With one office the text is today's. With more:
   `Agents are still working in: <names, comma separated>. Closing the window stops them.`
   and the second line as above. Same buttons. It goes on if all runs end meanwhile.
2. For each office with unsaved files, in slot order: it is made active and asked. With one
   office the text is today's, else `Save changes in <name> before closing the Nexus?`
   `Save All` saves at once. `Discard` is only noted, so that a later `Cancel` loses nothing.
3. `Cancel`, `Keep running` or Escape at any point ends the whole sequence.
4. All runs are cancelled. While `working()`, the window goes on drawing with a modal popup
   `Stopping the agents...` without buttons. Then `may_close()` is true.
5. `main` hides the window, and only then the panels are destroyed. `~Retirer` waits for
   terminals and git, so no child is left.

An office that is being closed when the window closes counts in 4, not in 1 and 2.

**Minimised**: `Panels::update` and `call_for_attention` run for all offices. The loop in
`main` uses `working()` where it used `session.busy()`.

### 5.6 Screenshot mode

`nexus --demo --screenshot <png> --offices <n> --frames <f>`. Before `update` in each frame,
`main` opens every office `i` from 1 to `n - 1` with `demo_open_ms(i) <= clock` that is not
open yet, by `open_demo_office(demo_open_ms(i))`. The two settling draws open none. The
first office stays active, and `--select` is about it. Frame count `f` shows the clock
`(f - 1) * 1000 / 60`, so for the second office:

| `--frames` | Clock | Warp-in at |
|---|---|---|
| 85 | 1400 | 400: field and outline complete, no column |
| 115 | 1900 | 900: column, room begins |
| 145 | 2400 | 1400: room half there, cyan |
| 181 | 3000 | 2000: room solid, still bluish |
| 194 | 3216 | 2216: flash |
| 217 | 3600 | 2600: finished |

With `--offices 4 --frames 600` all four rooms are finished.

### 5.7 Seam and tests

Tests in `tests/test_office_model.cpp` (new, O and G), `tests/test_retire.cpp` (new, T),
`tests/test_app_args.cpp` (A20), `tests/test_prompt_notice.cpp` (PN9). Numbers with a
tolerance of 0.001, world points 0.01.

| # | Check | Expected | How |
|---|---|---|---|
| O1 | `room_offset` 0 to 3, -1, 4 | (0,0) (1280,640) (-1024,512) (256,1152) (0,0) (0,0) | automated |
| O2 | `free_slot` of `{}`, `{0,2}`, `{1}`, `{3,1,0,2}` | 0, 1, 0, none | automated |
| O3 | `back_to_front({3,1,0,2})` | `{0,2,1,3}` | automated |
| O4 | `floor_box` of `{}`, `{0}`, `{1}`, `{0,1}`, `{0,1,2,3}` | as in 5.1 | automated |
| O5 | `fit_box(floor_box({0}), v)` for v 1000x700, 3840x2160, 300x200, 0x0 | equal to `fit_room(v)`, field by field | automated |
| O6 | `fit_box(floor_box({0,1}), {1664, 964})` | target (768, 604), zoom 0.5; `box_visible` is true, and false at zoom 0.51 | automated |
| O7 | `keep_in(floor_box({0}), (-2000, 5000))` | (-896, 928) | automated |
| O8 | `glide({(0,0),1}, {(100,40),0.5}, t)` for t -5, 350, 700, 9999 | `from`; (50,20) and 0.75; `to`; `to` | automated |
| G1 | rooms (office 7, slot 0) and (9, slot 1), both with a lead `lead`; the lead desk centre plus each offset | `{7,"lead"}`, `{9,"lead"}`, in either order of the vector | automated |
| G2 | both rooms there: `tile_to_world(20, 0)`; `tile_to_world(17, 5)`; `tile_to_world(-3, -3)` | `{9,""}`; nothing; nothing | automated |
| G3 | the gap: with only office 7 there, `tile_to_world(18, 5)`; with both, the same point | nothing; `{9,""}`, because the wall of room 9 stands before it | automated |
| G4 | one room in slot 0, points on a grid of 32 over its box | the agent of `floor_hit` equals `desk_at` at every point | automated |
| G5 | `show_labels` (1, 0.1), (2, 0.44), (2, 0.45) | true, false, true | automated |
| O9 | `warp_in` at -50 and 0 | field, column, room, flash 0; tint 1; not done | automated |
| O10 | `warp_in` at 200, 600, 1400, 1950, 2175, 2400, 2600 | field 0.5; column 0.5; room 0.5 and tint 1; tint 0.5 and column 0.75; flash 0.5; field 0.5 and column 0; room 1, the rest 0, done | automated |
| O11 | `warp_out` at 0, 75, 425, 900 | room 1, the rest 0; field 0.5; room 0.5 and tint 1; room, field, column, flash 0, done | automated |
| O12 | `office_names` of `C:/p/app`, `D:\q\App\`, `C:/p/web` | `app (p)`, `App (q)`, `web` | automated |
| O13 | of `C:/p/app`, `c:\P\app`; of `C:/`, ``, `` | `app`, `app 2`; `C:`, `No project`, `No project 2` | automated |
| O14 | `office_sign` for each row of the table, one expired request among them | the texts and tones; the expired one does not count | automated |
| O15 | `demo_folder` of `{}`, of aurora and meadow, of all four; `demo_open_ms` 0 to 3 | aurora, harbor, orchard; 0, 1000, 4000, 7000 | automated |
| T1 | `retire` of a thing whose destructor sleeps 300 ms | returns in less than 100 ms; `pending()` is 1 | automated |
| T2 | two of them, then `~Retirer` | both have ended; less than 550 ms in all | automated |
| T3 | `retire(nullptr)` | `pending()` 0 | automated |
| PN9 | `rearm_notice(state, 1000)` on a shown and on a minimised card | not armed at 1499, armed at 1500; the minimised one stays a strip | automated |
| A20 | `--demo --screenshot a.png --offices 3`; `--offices 0`, `5`, `x`, `2.0`; `--offices` last; `--offices 1`; `--demo --offices 2`; `--offices 2 --bogus` | 3; `Invalid value for --offices: <v>`; `Missing value for --offices`; `--offices needs --demo and --screenshot` twice; `Unknown option: --bogus` | automated |
| V1 | one office unchanged: `--demo --screenshot --frames 1500` before and after | the same picture except for the menu bar of the Floor | inspect: both files and the differing area |
| V2 | the six frames of 5.6 with `--offices 2` | the stages described there; other panels unchanged | inspect: the six files |
| V3 | `--offices 4 --frames 600`, at 1600x900 and 1280x720 | four rooms, none covering another's floor, four readable signs `aurora`, `harbor`, `meadow`, `orchard`, gold outline on aurora | inspect: two files |
| V4 | live demo: open three offices, click desks and rooms, type a prompt in each, switch | drafts stay, panels follow, the terminal does not take the keyboard | inspect: notes |
| V5 | live demo: close a busy office during a drag of the window; close the window with two busy ones | no pause in the animation; every `nexus` child process gone after exit | inspect: notes, process list |
| V6 | two offices with fake CLIs, a request in the inactive one, Floor behind the Code Editor tab | notice, taskbar and tab show it; `Show` leads there; an immediate second click answers nothing | inspect: notes |
| V7 | unsaved files in two offices, close the window, `Discard`, then `Cancel` | both files are still open and unsaved | inspect: notes |
| V8 | restart after the use of three offices | one office; the layout as it was; the `layout.ini` gets no new entries when this is repeated | inspect: file size twice |

## 6. Order and ownership

1. **Test-writer** (`tests/`): first `test_session_hub.cpp` and H16 for the core, then the
   tests of 5.7. Write against the headers above.
2. **Core**, section 4. The tests of 5.7 do not compile yet, so build and run single targets:
   `--target nexus test_session_hub test_session test_chats test_live_workspace
   test_cli_runner test_provider_live test_antigravity`.
3. **Review of the core**, with a look at: the end of a session while others run, live ids
   when the history is read again, and that a refused `submit` changes nothing.
4. **App**, section 5: `office_model`, `retire`, `app_args` and `prompt_notice` first, until
   their tests pass; then `Office` and `Panels` with one office and no visible change (V1);
   then several rooms; then the warp; then closing.
5. **Review of the app**, with a look at: ids in slot 0, switching in the middle of a frame,
   the order of the closing questions, and blending of the warping room.

Build in `build/t1-core`. Never stop a `nexus.exe` you did not start.

## 7. Limits and open points

**Out of scope**: opening the same offices after a restart, moving agents between offices,
messages between offices, more than 4 offices, separate settings per office, two running
copies of the program (their folders are not compared).

**Known limits**

- A terminal that is not visible is not read, as today with a hidden tab. A program that
  writes more than about 1 MiB waits until its office is shown again. Nothing is lost.
- `max_parallel` counts per office, so 4 offices with 8 can start 32 agents.
- Names with a number can change when another office is closed.

**Assumptions, not checked by a build or a run**

- `fs::canonical` gives one spelling for a folder reached through a junction or another
  letter case. H7 covers case and `..`, not junctions or network drives.
- Destroying a `Terminal` on another thread than the one that used it is safe, as long as
  nobody else holds it. Its destructor only signals and joins its own threads.
- Four rooms draw within a frame at 60 per second. V4 shows it.

**Questions for the user.** Work goes on with the recommendation.

1. May two offices show the same chat if none of them is running it? Recommended: no; the
   history leads to the office that has it.
2. Should there be a limit of agents over all offices? Recommended: not now, since the
   decision is that limits count per office.
