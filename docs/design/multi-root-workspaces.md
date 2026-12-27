# Workspaces with several folders

Design and handoff brief. Document path `docs/design/multi-root-workspaces.md`. Profile
`EXECUTOR.md`. Extends `docs/design/nexus.md`, `parallel-offices.md`,
`nexus-live-workspace.md`, `source-control.md` and `screenshot-paste.md`; where they
differ, this one is newer.

A workspace can hold several project folders. Agents work in all of them in one run, the
editor, terminal and source control reach all of them, and the workspace can be saved to a
file and opened again. The file is VS Code's `.code-workspace` file. One workspace is one
office.

Words used here:

| Word | Meaning |
|---|---|
| **plain folder** | what Nexus has today: one folder, no workspace file |
| **saved workspace** | a `.code-workspace` file that the user chose |
| **untitled workspace** | a `.code-workspace` file that Nexus keeps in its own data folder, because the user has not saved the workspace yet |
| **main folder** | the first folder of the workspace that exists; the working directory of agents |
| **several folders** | two or more folders that exist |
| **named path** | `<folder name>/<path in that folder>`, or `<folder name>` alone for all of it |

Order: tests, then the core part (section 5), then the app part (section 6).

## 1. Shape

| Module | Library | Interface (the seam) | What it hides |
|---|---|---|---|
| `workspace` (new) | `nexus_core` | `nexus/workspace.h`: load, create and change a workspace file; names and named paths | JSON with comments, relative paths, unique names, duplicates, nested folders, safe writing |
| `replace_file` (new, private) | `nexus_core` | one function in `src/core/replace_file.h`, taken out of `config.cpp` | temporary file, flush, replace |
| `session` (extended) | `nexus_core` | four functions, one struct | untitled files, recent workspaces, which folders a chat gets, conflicts |
| `engine`, `plan`, `events`, `cli_runner` (extended) | `nexus_core` | one new last field each: `folders` | prompts, checks and provider options for several folders |
| `folder_files` (new) | `nexus_ui` | `app/folder_files.h`: the functions of `WorkspaceFiles`, with named paths | one `WorkspaceFiles` per folder |
| `workspace_model` (new, pure) | `nexus_ui` | `app/workspace_model.h`: texts and which actions are blocked | |
| `workspace_tools`, `chat_view`, `screenshot_paste`, `app_args` (extended) | `nexus_ui` | small additions | |
| `Office`, `Panels`, `CodeEditor`, `SourceControlView`, `win_shell` | `nexus` | no test seam | drawing and input |

Main decisions:

- **Every workspace that is not a plain folder is a file.** An untitled workspace is a file
  in `<data_dir>/workspaces/`, as in VS Code. So `last_workspace` and each recent workspace
  stay one string: a folder or a `.code-workspace` file. A crash loses nothing, and there is
  one code path for loading.
- **The new `folders` fields are empty when there is one folder.** `workspace` stays and is
  the main folder. All prompts, arguments, events and checks for one folder stay as they are,
  byte for byte, so existing tests pass.
- **With several folders, paths start with the folder name**, in plans, task paths and
  `files_changed`. An absolute path would be unambiguous too, but `normalize_path` refuses
  it, it is long, and the plan of a saved run could not be read on its own.
- **Nested folders are allowed**, because workspaces of one repository often list the root
  and some packages. Overlap is therefore decided on absolute paths, never on names.
- **The text of the file is edited, not written new.** Only the value of `folders` is
  replaced. Unknown keys, comments and layout elsewhere stay byte for byte.
- **A change to a saved workspace is written at once**, as in VS Code. There is no unsaved
  state, so closing never asks about the workspace.
- **Codex gets write access only to folders in which the task has paths**, plus the main
  folder, which Codex always makes writable.

## 2. Places that assume one folder

Checked in the code on disk. "Same" means: nothing to change.

| Place | Today | With several folders |
|---|---|---|
| `session.cpp` `canonical_workspace`, `select_workspace`, `remember_workspace`, constructor | one existing folder | also a workspace file, 5.3 |
| `session.cpp` `workspace()`, `target_workspace()` | the folder | the main folder; the rest through `workspace_info()` and `target_folders()` |
| `session.cpp` `submit`, `folder_in_use` | compares two folders | compares every pair, 5.3 |
| `session.cpp` `get_continuation`, `read_run_info`, `live_info` | folder of the run | 5.4 |
| `config.cpp` `last_workspace` | folder | folder or file; new `recent_workspaces` |
| `engine.cpp` `plan_prompt`, `report_rules`, `task_prompt`, `takeover_prompt` | "one workspace folder", "relative to the workspace" | 5.5 |
| `engine.cpp` `relative_to`, `record_files`, `paths_free` | strip one prefix, compare relative paths | `name_path`, `scopes_overlap` |
| `engine.cpp` `start`, `start_turn` | `ref`, `request.workspace`, `request.paths` | also `folders` |
| `plan.cpp` `check_task` | relative paths | the first part must be a folder name |
| `plan.cpp` `normalize_path`, `paths_overlap` | | same; both are used by the new module |
| `events.cpp` `run_started` | `ref` | new key `folders` |
| `cli_runner.cpp` `cli_arguments` | `-C` | `--add-dir`, 5.6 |
| `cli_runner.cpp` `within_scope`, `claude_permission`, `approval_operation` | one root | every folder is a root, 5.6 |
| `cli_runner.cpp` `AppTurn::run` | `writableRoots` is exactly the workspace | 5.6 |
| `cli_runner.cpp` `workspace_listing`, ACP `session/new` and `session/resume` | one root | 5.6 |
| `cli_runner.cpp` `process.cwd`, `cwd` of commands | workspace | same: the main folder |
| `workspace_files.cpp`, `git_service.cpp` | one root each | same: one instance per folder |
| `demo.cpp` | paths of one project | 5.7 |
| `office.cpp`, `panels.cpp` `commit_workspace`, `request_workspace`, `start_frame`, `new_office_item`, `office_tab`, `paste_attachment`, prompt row, overview, history row | the folder | section 6 |
| `office_model.cpp` `office_names` | list of folders | same; it gets another text, 6.1 |
| `code_editor.cpp`, `workspace_tools.cpp`, `terminal_view.cpp` | one `WorkspaceFiles`, one shell | 6.3 |
| `source_control_view.cpp` | one workspace per view | one view per folder, 6.4 |
| `screenshot_paste.cpp` `save_screenshot`, `compose_message` | relative path | main folder, absolute path, 6.5 |
| `chat_view.cpp` `composer_view`, `history_detail` | folder text | 6.5 |
| `win_shell.cpp` `FolderDialog` | picks a folder | also opens and saves workspace files, 6.2 |
| `role_text`, `runs/`, account usage | per user, not per folder | same |

## 3. Behaviour

### 3.1 Actions

| Action | From | Result |
|---|---|---|
| Open a folder (as today) | anything | plain folder |
| Open Workspace from File | anything | that saved workspace |
| Add Folder | no folder | plain folder, as if opened |
| Add Folder | plain folder | a new untitled workspace: the old folder first, then the new one |
| Add Folder | untitled or saved | the folder is added at the end of the file |
| Remove Folder | untitled, one folder left | that plain folder; Nexus deletes its untitled file |
| Remove Folder | untitled or saved, otherwise | the folder leaves the file. A saved workspace may have one folder left |
| Save Workspace As | plain, untitled or saved | the new file is the workspace. An untitled file is deleted; an earlier saved file stays |
| Restart | | the last workspace opens, of any of the three kinds |

- **When.** All of these are refused with `A run is active` while a run of *this* office is
  active, as choosing a folder is today. A run in another office does not matter; only
  starting a run in an overlapping folder is refused (5.3).
- **Unsaved files.** Opening something else asks as today. Removing a folder asks only about
  the unsaved files in that folder. Adding and Save As never ask.
- **Closing with an untitled workspace** asks nothing, unlike VS Code. The workspace is in
  `Open Recent` and is opened again after a restart if it was the last one.
- **A missing folder** stays in the file and in the list, marked as missing. Agents, editor,
  terminal and source control do not use it. It is looked for again when the workspace is
  opened again.
- **Duplicates.** Adding a folder that is there is refused. A file that lists a folder twice
  is accepted, and the first entry counts. "The same" means the same canonical path, ignoring
  letter case.
- **Nested folders** are allowed. A file in the inner folder always has the name of the inner
  one: with `mono` (`C:/w/mono`) and `web` (`C:/w/mono/web`), `mono/web/a.ts` becomes
  `web/a.ts`.
- **The same name twice**: the second folder gets `-2`, 5.2.
- **At most 16 folders.** This bounds prompts and command lines.
- **A file from elsewhere** can name any folder of this computer. The first time a workspace
  file is opened, Nexus shows its folders and asks (6.2). It does not ask for files in
  `recent_workspaces`.
- **Several copies.** A workspace file is open in at most one office. The app switches to the
  office that has it. A plain folder can be open in two offices, as today.

### 3.2 What a user of one folder notices

One new menu `Workspace` in the menu bar of the Floor. Nothing else.

## 4. The workspace file

VS Code's format: UTF-8 JSON with `//` and `/* */` comments and trailing commas.

```jsonc
{
	"folders": [
		{ "path": "app" },                        // relative to the folder of this file
		{ "path": "../server", "name": "API" },   // the name is optional
		{ "path": "C:/Work/docs" }
	],
	"settings": { "editor.tabSize": 2 }           // unknown to Nexus, kept
}
```

**Reading**

- A relative `path` counts from the folder of the file; `/` and `\` both separate parts. No
  variables and no `~`.
- An entry without a text `path`, such as one with `uri` for a remote folder, is not used. It
  stays in the file.
- If `folders` is there twice at the top, the last one counts, as in VS Code.
- A BOM is accepted. The limit is 1 MiB.
- nlohmann/json 3.12.0 (the version in `.deps`) skips comments but refuses trailing commas.
  So a small scanner first makes a copy of the same length in which comments and trailing
  commas are blanks. It must know strings and escapes. The copy is parsed strictly, and the
  positions in it are valid in the original text.

**Writing**

- The text is read again just before a change, so that other keys that VS Code has changed
  meanwhile are kept.
- Only the bytes of the value of the last top-level `folders` are replaced. The new value has
  one entry per line block, tabs, and the line ends of the file (`\r\n` if the text has one).
  It is `ordered_json::dump(1, '\t')` with one more tab after each line end.
- Entries that stay keep their order, `name` and unknown keys. **Comments inside `folders` are
  lost when the folder list changes; all other comments stay.**
- A new entry is `{"path": ...}`. The path has `/`; it is relative to the folder of the file if
  both are on the same drive, `.` if they are equal, else absolute. In an untitled file it is
  always absolute.
- Save As writes the text of the old file to the new place. Each `path` is written anew for
  that place, except in entries that are not used. `settings` are copied as they are.
- A new file has exactly this form, with a line end at the end:

```
{
	"folders": [
		{
			"path": "app"
		},
		{
			"path": "../server"
		}
	]
}
```

- Written like the settings: a temporary file `<file>.<pid>.tmp` made with `CREATE_NEW`,
  flushed, then `MoveFileExW` with `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`. On
  failure the temporary file is removed and the old file is unchanged.
- **A file that cannot be read is never written.**

**Untitled files**: `<data_dir>/workspaces/untitled-<now_ms>.code-workspace`, with `-2`, `-3`
before the extension if the name is taken. Nexus deletes one only after Save As, after it was
reduced to one folder, or when it falls out of the recent workspaces and no session has it
open. It never deletes a workspace file outside that folder.

## 5. Core part

Implementer: owner of `src/core/`. Files: new `workspace.cpp`, `nexus/workspace.h`,
`replace_file.h`, `replace_file.cpp`; changed `config`, `session`, `engine`, `plan`,
`events`, `cli_runner`, `demo` and their headers. No change in `src/app/`. `CMakeLists.txt`
globs `src/core`, so run the configure command again.

### 5.1 Headers

```cpp
// src/core/nexus/workspace.h
#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

inline constexpr std::string_view kWorkspaceExtension = ".code-workspace";
inline constexpr std::size_t kMaxWorkspaceFolders = 16;

struct WorkspaceFolder {
  std::string name;                        // unique in its workspace, one path part
  std::string path;                        // canonical; missing: absolute and normal
  bool missing = false;                    // not an existing folder when it was loaded
  bool operator==(const WorkspaceFolder&) const = default;
};

struct Workspace {
  std::string file;                        // the workspace file; empty: a plain folder or nothing
  bool untitled = false;                   // the file is Nexus's own
  std::vector<WorkspaceFolder> folders;    // in the order of the file, also the missing ones
  bool operator==(const Workspace&) const = default;
};

// ---- The file. `error` is a complete text for the user. ----

bool is_workspace_file(std::string_view path);            // by its extension, ignoring case
// Leaves `untitled` false. Fails if no folder of it exists.
std::optional<Workspace> load_workspace(const std::filesystem::path& file, std::string& error);
// A new file with these folders. Fails if the file exists.
bool create_workspace(const std::filesystem::path& file, const std::vector<std::string>& folders,
                      bool absolute_paths, std::string& error);
struct WorkspaceChange {
  std::string add, remove;                 // absolute folders; empty: none
  std::filesystem::path save_as;           // empty: the same file. An existing one is replaced
  bool absolute_paths = false;
};
bool change_workspace(const std::filesystem::path& file, const WorkspaceChange&, std::string& error);

// ---- Names. No disk access. `folders` are those of a run, none missing. ----

// Gives each folder its unique name, from `name` if it has one, else from its path.
void name_folders(std::vector<WorkspaceFolder>& folders);
// "app/src" -> "C:/Work/app/src". Nullopt: empty, not allowed, or no such folder.
std::optional<std::string> folder_path(const std::vector<WorkspaceFolder>& folders,
                                       std::string_view named);
// What an agent reported -> its named path. Unchanged, but with '/', if it is in no folder.
std::string name_path(const std::vector<WorkspaceFolder>& folders, std::string_view file);
// Like paths_overlap, for named paths. Without folders it is paths_overlap.
bool scopes_overlap(const std::vector<WorkspaceFolder>& folders, const std::vector<std::string>& a,
                    const std::vector<std::string>& b);
// "app", "app + server", "app + 2 more"
std::string folders_title(const std::vector<WorkspaceFolder>& folders);
}
```

```cpp
// src/core/replace_file.h, private to src/core
namespace nexus {
// Writes `text` in one step. `detail`: why not, without a path.
bool replace_file(const std::filesystem::path& file, std::string_view text, std::string& detail);
}
```

New fields, always the last ones of their struct:

```cpp
// config.h
struct Config { /* ... */ std::vector<std::string> recent_workspaces; };   // newest first, up to 10
// engine.h: two or more, or empty. `workspace` is one of them, the main folder.
struct RunRequest { /* ... */ std::vector<WorkspaceFolder> folders;
                    std::string workspace_file; };   // only for the run_started event
// turn.h: the same. With folders, `paths` are named paths.
struct TurnRequest { /* ... */ std::vector<WorkspaceFolder> folders; };
// plan.h
struct PlanRules { /* ... */ std::vector<std::string> folders; };          // names, or empty
// events.h
struct Event { /* ... */ std::vector<WorkspaceFolder> folders; std::string workspace_file; };
struct RunState { /* ... */ std::vector<WorkspaceFolder> folders; std::string workspace_file; };
// session.h
struct SessionOptions { /* ... */ std::vector<WorkspaceFolder> demo_folders; };  // demo only
struct RunInfo { /* ... */ std::vector<WorkspaceFolder> folders; };        // two or more, or empty
struct Continuation { /* ... */ std::vector<WorkspaceFolder> folders; };   // the same
struct RecentWorkspace {
  std::string path, title;                 // path: for select_workspace
};

class Session {
  // ... unchanged, except that `path` may also be a workspace file:
  bool select_workspace(std::string_view path, std::string& error);
  // new
  const Workspace& workspace_info() const;            // of the run while busy, else the selected one
  bool add_folder(std::string_view path, std::string& error);
  bool remove_folder(std::string_view path, std::string& error);      // the path of a WorkspaceFolder
  bool save_workspace_as(std::string_view file, std::string& error);  // adds a missing extension
  const std::vector<WorkspaceFolder>& target_folders() const;         // where the prompt goes; one or more
  std::vector<RecentWorkspace> recent_workspaces() const;             // reads files: when a menu opens
};
```

`SessionOptions::workspace` may also be a workspace file.

### 5.2 Names and named paths

`name_folders`, for each folder in order:

1. Take `name` if it is not blank, else the last part of the path, else (the root of a drive)
   the drive letter.
2. Replace each of `/ \ : * ? < > | "`, the backtick and control characters with `-`. Remove
   blanks at both ends and dots at the end. Cut to 64 bytes at a UTF-8 boundary, then remove
   blanks and dots at the end again. If nothing is left, or it is `..`, use `folder`.
3. If an earlier folder has this name, ignoring ASCII case, append `-2`, or `-3`, and so on:
   the first that no earlier folder has.

Names are given after duplicates are dropped and include missing folders. They are only for
Nexus; the file is not changed by them.

`folder_path`: `normalize_path`, then the first part must be a folder name, ignoring ASCII
case.

`name_path`: all `\` become `/`. An absolute path is made normal (`..` resolved as text). The
deepest folder that is equal to it or above it gives the name; the comparison goes by whole
parts and ignores ASCII case. A relative path goes through `folder_path` first and is then
treated as absolute, which also moves it into the deepest folder. Otherwise it is returned
as it is. The first part of a relative path is **always** a folder name, also if the main
folder has a subfolder of that name.

`scopes_overlap`: an empty list is everything. Both lists go through `folder_path`, then
`paths_overlap` decides on the absolute paths. An entry without a `folder_path` overlaps
everything.

### 5.3 Session

**State.** The session keeps `selected` (a `Workspace`) and `running` (the one of the active
run). `workspace()` is the main folder of `workspace_info()`, as today empty if there is none.

**`select_workspace(path)`**, errors in this order: `Not available in demo mode`,
`A run is active`; for a workspace file `This workspace is open in another office` (another
session of the hub has selected the same canonical file), then the errors of `load_workspace`;
for anything else `Choose a workspace folder`; last `Could not save workspace selection`. On an
error nothing changes. After success `workspace_error()` is empty, or for missing folders
`Folder not found: <path>`, with ` and <n> more` if there are others.

`load_workspace` errors:

| Case | Text |
|---|---|
| no such file | `The workspace file does not exist: <file>` |
| cannot be opened | `The workspace file cannot be read: <file>. It cannot be opened.` |
| over 1 MiB | `The workspace file cannot be read: <file>. It is larger than 1 MiB.` |
| not JSON, or not an object | `The workspace file cannot be read: <file>. It is not valid JSON.` |
| no `folders`, or not a list | `The workspace file cannot be read: <file>. It has no list of folders.` |
| over 16 different folders | `The workspace file cannot be read: <file>. It has more than 16 folders.` |
| no folder exists | `None of the folders of this workspace exist: <file>` |

**`add_folder(path)`**: `Not available in demo mode`, `A run is active`,
`Choose a workspace folder` (not an existing folder), `This folder is already in the
workspace: <name>`, `A workspace can have at most 16 folders`, then an error in writing.
Without a selected folder it is `select_workspace(path)`.

**`remove_folder(path)`**: the first two as above, `This folder is not in the workspace`,
`A workspace needs at least one folder that exists`, then an error in writing. For a plain
folder it is always the fourth.

**`save_workspace_as(file)`**: the first two as above, `Choose a workspace folder` (nothing is
selected), `This workspace is open in another office`, then an error in writing. The current
file as target is a success without a change.

An error in writing is `The workspace could not be saved: <file>. <detail>`. If the file could
not be read again before the change, it is the text of `load_workspace`. After each success
the file is loaded again, so what VS Code has changed meanwhile comes in too. If the file of a
new untitled workspace is written but the settings are not, the file is deleted and the
error is `Could not save workspace selection`.

**Settings.** `last_workspace` is the plain folder or the file. `recent_workspaces` gets the
new one at the front, without a second entry for the same path, up to 10; if the list was
empty, the previous `last_workspace` first. An untitled file that is deleted leaves the list.
The key `recent_workspaces` is written after `theme`, and only if it is not empty. A value of
a wrong type is ignored, and so is every entry that is not a text. `Session::save_config`
keeps the hub's list, as it keeps `last_workspace`. An older Nexus drops the key, and for a
file it says `Last workspace is unavailable`; both do no harm.

**Start.** A `last_workspace` that cannot be opened gives `Last workspace is unavailable`, as
today, also for a file. `SessionOptions::workspace`: a folder that cannot be opened gives
`Choose a workspace folder` as today, a file the text of `load_workspace`. The constructor
saves nothing.

**`recent_workspaces()`**: title is the folder path for a folder, the file path for a saved
workspace, `<folders_title> (Untitled)` for an untitled one. An untitled file that cannot be
read is left out.

**`submit`.** `SubmitRequest::workspace`, if not empty, is that one plain folder, as today.
Otherwise the selected workspace. `RunRequest::folders` gets the existing folders if there are
two or more. The order of errors stays. The check for other offices compares every folder of
this run with every folder of each other active run. The first overlap, by session, then by
own folder, then by the other's folder, gives:

- this run has one folder: `Another office is running agents in <their folder>. Wait until
  that run ends, or choose another folder.` This is today's text.
- several: `Another office is running agents in <their folder>, which overlaps the folder
  <own name> of this workspace. Wait until that run ends, or remove that folder from the
  workspace.`

`folder_in_use(folder)` compares with every folder of every active run.

### 5.4 Runs and chats

`run_started` keeps `ref` = the main folder. Only with several folders it also has
`"folders":[{"name":"app","path":"C:\\Work\\app"},...]`, all that the run can use. If the
workspace is a file, it has `"workspace_file":"..."`, also with one folder. A `folders` that is
not a list of objects with two texts makes the line invalid, as a wrong `models` does. Old
logs have neither key and load as one folder. An older Nexus ignores unknown keys, so it
opens a new log as a chat in the main folder.

**Where a chat goes on.** The first rule that fits:

1. The main folder of the chat is a folder of the selected workspace and exists. The chat gets
   the folders that the selected workspace has **now**. Its working directory stays its own
   main folder, so the provider finds its session. So a folder that was added can be used at
   the next message, and one that was removed cannot.
2. The chat has a `workspace_file`, and it is the selected one. (Its main folder was removed.)
   The chat gets the folders of the workspace and its main folder. The mode is `replay`, with
   the reason `The main folder of this chat is no longer in the workspace. The earlier
   messages are sent as text.`
3. Otherwise the chat goes on where it was, as today: in its recorded folders. If its main
   folder is missing: `The folder of this chat does not exist: <path>`, mode `none`. Other
   missing folders are left out, with the reason `Folder not found, agents cannot use it:
   <path>` in front of any other reason.

`Continuation::workspace` and `folders`, `target_workspace()`, `target_folders()` and `submit`
all use the same function for this. Its result is kept and made again only when the shown
run, the selection or the settings change, because the app asks in each frame. For a chat
with one folder and rule 1 or 3, `target_workspace()` is `run.workspace` as recorded.

When a workspace change is applied in memory via `Session::apply_workspace_change` (section
9.3), rules 1 and 2 resolve immediately from the selected workspace without disk I/O. Under
rule 3, any recorded folder of the chat not verified by the prepared workspace or
`PreparedWorkspaceChange::chat_folders` is never advertised as existing: if the chat's main
folder is unverified, `continuation().mode` is `none` with reason `Checking chat folders...`
and `target_folders()` is empty; any other unverified folder is left out of
`continuation().folders` and `target_folders()` (with no missing-folder reason yet) until a
background lookup finishes and `Session::update()` applies it. Once verified missing, the
rule 3 missing-folder reason applies; once verified existing, the folder is included.

Continuing does not change the selected workspace or the settings, as today.

### 5.5 Plans, prompts and reports

Everything here is only for several folders. For one folder all texts stay.

**Plan.** `PlanRules::folders` are the names. In `check_task`, after `normalize_path`:

- an empty result is still the whole workspace, so `paths` becomes empty;
- the first part must be a folder name, ignoring case. The path is then replaced by
  `name_path`, so it has the right spelling and the deepest folder. This needs the paths of the
  folders, so `on_answer` in the engine does it after `parse_plan`; `parse_plan` corrects only
  the spelling of the name;
- otherwise the error is `task <id>: path "<path>" must start with the name of a workspace
  folder: <names, comma separated>`. The lead gets it like other plan errors.

`paths_free` uses `scopes_overlap`. The schemas of plan and report do not change.

**Prompts.** A section comes directly before `Request of the user` in `plan_prompt` and
`takeover_prompt`, and directly after `Working in the Nexus` in `task_prompt`:

```
## Workspace folders

The workspace has 2 folders. In plans and reports, a path starts with the name of its folder, such as `app/<path>`.

- `app`: C:/Work/app (working directory)
- `server`: C:/Work/server

Use absolute paths in your tools. Before you work in a folder, read the `AGENTS.md` or `CLAUDE.md` at its top, if there is one.
```

The example uses the main folder. Folders are in the order of the workspace, paths have `/`.
Replaced texts:

| In | One folder | Several folders |
|---|---|---|
| `plan_prompt`, `takeover_prompt` | `on one workspace folder` | `on one workspace with several folders` |
| rule on paths | `Paths are folders or files relative to the workspace. An empty list means the whole workspace.` | `Paths are folders or files and start with the name of a workspace folder. The name alone means that whole folder. An empty list means all folders.` |
| `report_rules` | `relative to the workspace.` | `starting with the name of its workspace folder.` |
| `task_prompt` without paths | `in the whole workspace.` | `in all folders of the workspace.` |

`report_rules` gets a parameter; it is used in four places (`engine.cpp` 387, 447, 485, 1353).

**Files changed.** `record_files` uses `name_path` in place of `relative_to`. A file without a
`folder_path` is outside. Otherwise `scopes_overlap` decides. The notice text stays: `Changed
<file>, which is outside its paths: <the workspace | list>`.

### 5.6 Providers

What was checked is in section 8. **Nexus's own checks do not depend on the options**: a read
is allowed in every workspace folder, a write only in the paths of the task.

**Permission checks** (`within_scope`, `claude_permission`, `antigravity_permission`,
`approval_operation`), with `folders`:

- Each folder is a root, compared in its canonical form. The deepest root that holds the path
  is its folder.
- A relative path in a tool counts from the main folder, because that is the working
  directory. It is *not* a named path.
- The walk that refuses reparse points starts at the root of the file.
- `paths` of the request are named paths. A write is allowed if one of them, made absolute with
  the canonical root, is equal to the file or above it. An entry without `folder_path` allows
  nothing.
- A read outside all folders asks the user as today; `cwd` in the card is the main folder.
- The working directory of a Codex command may be in any folder.
- For a read-only task, writes and commands are denied as today.

**Options.** *Others* are all folders but the main one. *Writable others* are those in which
the task has a path, by `scopes_overlap` with the name of the folder; all if `paths` is empty.

| Provider | What is added | Where |
|---|---|---|
| Claude, DeepSeek | `--add-dir <others...>`, one option with all values | directly before `--json-schema`, so another option ends the list. New and resumed sessions, both permission channels, read and write |
| Codex `exec` | `--add-dir <path>` for each of the writable others, **only for write tasks** | directly after `-C <workspace>`, so before `resume` |
| Codex app server | `writableRoots` in `sandboxPolicy` of `turn/start`: main folder, then writable others. Only for write tasks, as today | |
| Gemini (`agy acp`) | `"additionalDirectories": [<others...>]` in `session/new` and `session/resume` | only if `result.agentCapabilities.sessionCapabilities.additionalDirectories` in the `initialize` reply is an object |

- Never pass `--add-dir` to Codex for a read-only task: its help says "additional directories
  that should be writable".
- The check of the `thread/start` reply accepts a returned `writableRoots` if every entry is
  the main folder or a writable other. Anything else falls back to `codex exec`, as today.
- Without the Gemini capability the field is left out, and the turn gets the notice `Gemini was
  not told about the other folders of this workspace`. The turn goes on: the prompt names the
  folders, and Nexus allows the reads that `agy` asks for. If a session call with the field fails
  with error -32602, it is sent once more without it, with the same notice.
- The file list for Gemini covers all folders. The text is `These are the files of the
  workspace folders, without build and dependency folders`; a line starts with `<name>/` in
  place of `./`, and `<name>/<path>/` below that. Each folder gets an equal part of the 32 KiB;
  what one does not use goes to the next. All together have 2 seconds.
- `AGENTS.md` and `CLAUDE.md` of the other folders are not loaded by the programs themselves.
  The prompt asks for them.

### 5.7 Demo

With `demo_folders` of two or more, `workspace_info()` has them and the run gets them. The
app passes exactly these three: `aurora` (`C:/Demo/aurora`), `aurora-assets`
(`C:/Demo/aurora-assets`), `forecast-service` (`C:/Demo/forecast-service`). If
`TurnRequest::folders` is not empty, `demo_script` replaces in its texts `assets/icons` by
`aurora-assets/icons`, `src/data` by `forecast-service/src`, `src/ui` by `aurora/src/ui`, and
`tests` as a path or before `/` by `aurora/tests`. Without folders the script is the same.

### 5.8 Seam and tests

`tests/test_workspace.cpp` (new: F, N), `test_plan.cpp` (P1), `test_engine.cpp` (P2 to P5),
`test_permissions.cpp` (R1 to R4), `test_provider_live.cpp` (R5), `test_antigravity.cpp` (R6, R7),
`test_events.cpp` (S1), `test_config.cpp` (S2), `test_session_hub.cpp` (S3 to S12),
`test_chats.cpp` (S13 to S16). `fake_agy` gets two more modes: `folders`, which announces the
capability and writes the parameters of its session calls to its log, and one, `folders-refused`,
which also answers a session call that has the field with error -32602. `<T>` is a temporary
folder with the folders `ws`, `ws/app`, `server`, `docs`.

| # | Check | Expected | How |
|---|---|---|---|
| F1 | load `<T>/ws/a.code-workspace` = the example of section 4 with `app`, `../server` (`API`) and a missing third path | 3 folders; names `app`, `API`, and its last part; the first two canonical; only the third `missing` | automated |
| F2 | strings that hold `//`, `/*`, `,]` and `\"`; a BOM; `\r\n`; trailing commas in list and object | loads with the right paths | automated |
| F3 | each row of the error table in 5.3 | nullopt, exact text; the file is unchanged | automated |
| F4 | `folders` with `app`, `./app/`, `APP`, an entry `{"uri":"vscode-remote://x"}` | one folder `app` | automated |
| F5 | add `<T>/docs` to a file with comments before, after and inside `folders`, and `settings` | text before and after the value of `folders` equal byte for byte; new entry `"path": "../docs"`; the comment inside is gone | automated |
| F6 | remove `server` from F1's file; the entries left had `name`, an unknown key, `uri` | they are kept in order; both entries go if `server` was listed twice | automated |
| F7 | `create_workspace` of `<T>/ws/app`, `<T>/server` in `<T>/ws` | exactly the text at the end of section 4 | automated |
| F8 | the same with `absolute_paths` | absolute paths with `/` | automated |
| F9 | save F1's file as `<T>/docs/b.code-workspace` | paths `../ws/app`, `../server`; `settings`, names and comments outside kept; the old file unchanged | automated |
| F10 | change a file that is held open without sharing | false, `The workspace could not be saved: ...`; content unchanged; no `.tmp` left | automated |
| F11 | change a file that is not valid JSON | false, text of `load_workspace`, bytes unchanged | automated |
| N1 | `name_folders` of `C:/a/api`, `D:/b/API`, name `api-2`, `C:/`, name `x/y: z.`, name ` .. ` | `api`, `API-2`, `api-2-2`, `C`, `x-y- z`, `folder` | automated |
| N2 | folders `mono`=`C:/w/mono`, `web`=`C:/w/mono/web`, `srv`=`D:/srv`: `folder_path` of `srv/a`, `SRV`, ``, `x/a`, `srv/../a` | `D:/srv/a`, `D:/srv`, none, none, none | automated |
| N3 | `name_path` of `C:\w\mono\web\a.ts`, `mono/web/a.ts`, `c:/W/Mono/b`, `D:/srv/../srv/c`, `D:/srv2/c`, `src/a` | `web/a.ts`, `web/a.ts`, `mono/b`, `srv/c`, `D:/srv2/c`, `src/a` | automated |
| N4 | `scopes_overlap`: `{mono}`/`{web/a}`; `{mono/web}`/`{web}`; `{mono/src}`/`{web}`; `{srv/a}`/`{mono/a}`; `{}`/`{srv}`; `{x}`/`{srv}` | true, true, false, false, true, true | automated |
| N5 | `folders_title` of 0, 1, 2, 3 folders | ``, `app`, `app + server`, `app + 2 more` | automated |
| P1 | rules with folders `app`, `server`; paths `APP/src`, `.`, `src` | `app/src`; empty list; `task t1: path "src" must start with the name of a workspace folder: app, server` | automated |
| P2 | prompts of plan, task, takeover for two folders | the section and texts of 5.5, exactly | automated |
| P3 | the same for one folder | equal to the texts of today: the existing tests pass unchanged | automated |
| P4 | two writers with `app/src` and `server/src`; with `mono` and `web` of N2 | at the same time; one after the other | automated |
| P5 | a task with `server/src` reports `<server>\src\a`, `server/b`, `src/c` | files `server/src/a`, `server/b`, `src/c`; notices for the last two | automated |
| R1 | `check_permission`, write task, paths `server/src`, main `app`: Edit `<server>/src/a`, `<server>/b`, `<app>/src/a`; Read in both, and in `<T>/docs` | allow; deny; deny; allow; allow; ask | automated |
| R2 | the same as read task: Edit, Write, Bash | deny `the task is read-only` | automated |
| R3 | a junction in `server` to `<T>/docs`: Edit through it; relative Edit `src/a` with paths `app/src` | deny; allow | automated |
| R4 | `cli_arguments` for Claude read and write, resumed; Codex write with paths `server`, with `app/x`, with none; Codex read | `--add-dir <server>` directly before `--json-schema`; `--add-dir <server>` after `-C`, none, all others; none for read. One folder: arguments of today | automated |
| R5 | fake Codex server, three folders, write task in the second | `writableRoots` = main, second; a reply with the second is accepted; one with the third falls back to `exec`; read task: no `writableRoots` | automated |
| R6 | fake agy with and without the capability, new and resumed; with it, but refusing the field with -32602 | the field with the other folders; no field and one notice; a second call without the field, one notice, and the turn succeeds | automated |
| R7 | file list for `app` and `server`; `app` alone over 32 KiB | lines `app/: ...`, `server/src/: ...`; files of `server` are still listed | automated |
| S1 | `run_started` with two folders to a line and back; without; `"folders":7` | equal; no new key; not an event | automated |
| S2 | settings with 12 recent, with `"recent_workspaces":[1,"C:/a"]`, with none | 10; `C:/a`; the key is not written | automated |
| S3 | select A, add B, new session on the same settings | untitled file with absolute A, B; `workspace()` = A; the new session has both | automated |
| S4 | then remove B | plain folder A; the untitled file is gone; `last_workspace` = A | automated |
| S5 | untitled, save as `x` in `<T>/ws` | `x.code-workspace`; the untitled file is gone and not in the recent list; restart opens it | automated |
| S6 | every error of 5.3 for the four functions, also during a run and in the demo | exact text; selection, file and settings unchanged | automated |
| S7 | open a file with one missing folder; with all missing after a restart | opens, `Folder not found: <path>`; `Last workspace is unavailable` | automated |
| S8 | two sessions on one hub open the same file, the second in other letter case | the second: `This workspace is open in another office` | automated |
| S9 | session 1 runs in `server`; session 2 submits `app` + `server`; `app` alone | the text for several folders with `server`; starts | automated |
| S10 | session 1 runs in `app` + `server`; session 2 submits a subfolder of `server` | today's text with the path of `server` | automated |
| S11 | `folder_in_use` of `server/src` and of `docs` during S10's run | true, false | automated |
| S12 | `recent_workspaces()` after a folder, an untitled and a saved one | newest first; titles as in 5.3 | automated |
| S13 | chat in plain A, add B, continue | rule 1: both folders, `resume`, `cwd` A | automated |
| S14 | chat in saved [A, B], remove B, continue; or remove A, continue | A only, `resume`; B only, `replay`, reason of rule 2 | automated |
| S15 | chat in [A, B] from the history while C is selected; then with B deleted, then with A deleted | A and B; A with the reason for B; none with today's reason | automated |
| S16 | an old log without the new keys | one folder, continues as today | automated |

**Existing tests**: none has to change. If one fails, the change for one folder is wrong, not
the test. The most likely ones: `test_engine` (prompt texts), `test_permissions` PR1 and PR2,
`test_provider_live` (roots), `test_config` S1, `test_session_hub` H3, H4, H6, H7, `test_chats`
R6.

## 6. App part

Implementer: owner of `src/app/` and `CMakeLists.txt`. New files `folder_files.{h,cpp}` and
`workspace_model.{h,cpp}` in the list of `nexus_ui`. Starts when section 5 is built and tested.

### 6.1 Headers

```cpp
// src/app/workspace_model.h — pure
namespace nexus::app {
// For office_names, which stays as it is: the folder; the file without its extension;
// for an untitled workspace or a run elsewhere the folders_title.
std::string office_place(const Workspace&);
// For the prompt area: the path of one folder as today, else the folders_title.
std::string target_text(const std::vector<WorkspaceFolder>&);
// Why an entry of the menu is disabled. Empty: it is not.
struct WorkspaceBlocks { std::string open, add, remove, save_as; };
WorkspaceBlocks workspace_blocks(const Workspace&, bool busy, bool demo);
// The question before a workspace file is opened for the first time.
bool must_confirm(const std::vector<std::string>& recent, std::string_view file);
std::string save_name(const Workspace&);                 // for the save dialog, with extension
}

// src/app/folder_files.h — one WorkspaceFiles per folder
class FolderFiles {
 public:
  void set_folders(const std::vector<WorkspaceFolder>&);  // folders that stay keep their files
  const std::vector<WorkspaceFolder>& folders() const;    // also the missing ones
  bool several() const;                                   // paths below are named paths
  // As in WorkspaceFiles:
  ToolResult resolve_dirty(DirtyChoice, std::string& error);
  bool has_dirty() const;
  ToolResult open_file(std::string_view, std::string& error);
  bool edit_file(std::string_view, std::string_view utf8);
  ToolResult save_file(std::string_view, std::string& error);
  ToolResult close_file(std::string_view, std::optional<DirtyChoice>, std::string& error);
  ToolResult reload_file(std::string_view, std::string& error);
  const std::vector<EditorDocument>& documents() const;   // folder by folder
  std::optional<std::size_t> find_document(std::string_view) const;
  std::string_view opened_path() const;
  std::vector<WorkspaceFiles::Entry> list(std::string_view directory, std::string& error) const;
  // New:
  bool has_dirty_in(std::string_view folder_path) const;
  ToolResult resolve_dirty_in(std::string_view folder_path, DirtyChoice, std::string& error);
};

// src/app/workspace_tools.h, added
  void set_folders(const std::vector<WorkspaceFolder>&);  // set_workspace(p) is one folder
  bool has_dirty_in(std::string_view folder_path) const;
  ToolResult resolve_dirty_in(std::string_view folder_path, DirtyChoice, std::string& error);

// src/app/chat_view.h, one more last parameter
std::string history_detail(const RunInfo&, std::string_view selected_workspace,
                           const std::vector<WorkspaceFolder>& selected_folders = {});

// src/app/screenshot_paste.h
struct Attachment { /* ... */ std::string absolute_path; };   // set with several folders only

// src/app/app_args.h
struct AppArgs { /* ... */ bool multi_root = false; };

// src/app/win_shell.h
enum class DialogKind { folder, add_folder, open_workspace, save_workspace };
void FolderDialog::open(void* owner, const std::string& start, DialogKind = DialogKind::folder,
                        const std::string& file_name = {});

// src/app/source_control_view.h
struct FolderChoice { std::vector<std::string> names; int chosen = 0; };
void draw(bool& open, bool run_active, std::int64_t now_ms, int slot = 0,
          FolderChoice* choice = nullptr);
```

`workspace_blocks`: demo gives `Not available in demo mode` for all; busy gives `A run is
active` for all; without a folder `remove` and `save_as` are `Choose a workspace folder`; with
at most one existing folder `remove` is `A workspace needs at least one folder that exists`.

`history_detail`: a run with `folders` shows `folders_title` in place of the path, and nothing
if its folders are those of `selected_folders` (same paths in any order).

### 6.2 Menu, prompt row and questions

**Menu `Workspace`** in the menu bar of the Floor, between `View` and `New office`. It counts
in `fixed_width`, so the narrow forms of the bar work as today.

| Entry | Does |
|---|---|
| `Open Workspace from File...` | dialog, then opens in this office |
| `Open Workspace in New Office...` | dialog, then a new office; disabled with four offices, tooltip as for `New office` |
| `Open Recent` | submenu with the titles of `recent_workspaces()`, read when it opens; `No recent workspaces` if empty |
| separator | |
| `Add Folder to Workspace...` | dialog |
| `Remove Folder from Workspace` | submenu: `<name>` with the path as tooltip, ` (not found)` after a missing one |
| `Save Workspace As...` | dialog |

A disabled entry shows its reason from `workspace_blocks` as tooltip. `Open Workspace in New
Office...` depends only on demo and the number of offices. The menu is disabled while
`command_modal_active()`.

**Dialogs**: titles `Choose a workspace folder` (as today), `Add a folder to the workspace`,
`Open a workspace file`, `Save the workspace as`. File type `Code workspace
(*.code-workspace)`. The note of today is shown for `add_folder` too; for `open_workspace` it
is `Agents read and change files in all folders of the workspace. Open only workspaces you
trust.` The save dialog asks before it replaces a file and starts with `save_name`: the title
of the workspace, for a plain folder its name.

**Prompt row.** The folder button and `Open` stay. The field also takes the path of a
workspace file. It shows the folder, or the path of a saved file; for an untitled workspace it
is empty with the hint `<folders_title> (Untitled)`. Its tooltip has one line per folder:
`<name>  <path>`, with `  (not found)`.

**Opening a file**, by any way:

1. If another office has it, the app switches to that office and nothing else happens.
2. If `must_confirm`, the popup `Open this workspace?`: `Agents can read and change files in
   these folders:`, one path per line, buttons `Open workspace` and `Cancel` (which has the
   keyboard). A file that cannot be loaded shows its error in the prompt area and no popup.
3. Unsaved files are asked about as today.

A new office is made only after the answer in 2.

**Removing a folder with unsaved files**: popup `Unsaved files` with `Save changes in <name>
before removing it from the workspace?` and the three buttons. The files are settled only
after `Save All` or `Discard`; if `remove_folder` then fails, the error is shown and discarded
text is gone, as when opening another workspace fails today.

**After every change** one function compares `workspace_info()` before and after, and gives it
to tools and source control. Attached screenshots are cleared only if the main folder is
another one. `Office` calls the same function when it is made.

**Office**: name from `office_names` with `office_place`: `aurora` for `aurora.code-workspace`,
`app + server` for an untitled one, today's name for a folder. The tooltip of the tab has the
name, one line per folder, and the status.

### 6.3 Editor and terminal

- **Tree.** With several folders each is a root node, open at first, with its name and the path
  as tooltip. A missing folder is a disabled line `<name> (not found)`. With one folder the
  tree is as today, without a root node.
- **Paths.** With several folders a tab is labelled with its named path, so `app/README.md` and
  `server/README.md` are two tabs. A file opened through an outer folder belongs to the inner
  one, so it is never open twice.
- **When folders change**, open files stay in the folders that stay. `WorkspaceTools` keeps the
  selected file by its absolute path, since its label can change from `src/a` to `app/src/a`.
  It clears the cached tree. An edit history of the text field may be lost.
- **Terminal.** With several folders a list `Folder` above the terminal, main folder first
  chosen. Each folder has its own shell, started when it is first shown, and going on when
  another is shown. Removing a folder ends its shell. With one folder there is no list.

### 6.4 Source control

`Office` holds one `SourceControlView` per existing folder, made when it is first shown, and the
chosen one. With several folders the window has the list `Folder` at the top, also when the
folder has no repository. Each view keeps its own message, selection and running command, and
draws in an id scope of its folder. The list is disabled while a popup is open. Two folders in
one repository both show the whole repository, as the rule of today says.

`run_active` is `busy() || folder_in_use(root or folder)` for the chosen view, so git changes
are locked in every repository in which any office works. Views of removed folders and all
views of a closed office go to the `Retirer`.

### 6.5 Prompt, screenshots, history

- `composer_view` gets `target_text(target_folders())`: `New chat in app + server`.
- Screenshots are saved in `target_workspace()`, the main folder. With several folders the
  absolute path with `/` is set, and `compose_message` lists it in place of the relative one.
  The rest of the text stays.
- The overview lists one line per folder of the run. The tooltip of a history row does too.

### 6.6 Screenshot mode

`nexus --demo --screenshot <png> --multi-root --frames <f>`. The first office gets the three
folders of 5.7. The option takes no value. Without `--demo` and `--screenshot`:
`--multi-root needs --demo and --screenshot`, checked after `--switch-from`. Works together
with `--offices`.

**A real one to inspect** (Git Bash, with its own settings, so the user's are not touched):

```
T=$(mktemp -d); mkdir -p "$T/data" "$T/ws/app/src" "$T/server/src" "$T/other/app"
for d in "$T/ws/app" "$T/server"; do git -C "$d" init -q; echo hello > "$d/README.md"; done
printf '{\n\t// my workspace\n\t"folders": [\n\t\t{"path": "app"},\n\t\t{"path": "../server"},\n\t\t{"path": "../other/app"},\n\t\t{"path": "../gone"},\n\t],\n\t"settings": {"editor.tabSize": 2}\n}\n' > "$T/ws/aurora.code-workspace"
LOCALAPPDATA=$(cygpath -w "$T/data") build/t1-core/Release/nexus.exe &
```

Then `Workspace > Open Workspace from File...`. Expected: the question with four paths, office
`aurora`, folders `app`, `server`, `app-2`, and `gone (not found)`. Close this instance by its
own process id.

### 6.7 Seam and tests

`tests/test_workspace_model.cpp` and `tests/test_folder_files.cpp` (new), and the existing test
files of the changed modules.

| # | Check | Expected | How |
|---|---|---|---|
| M1 | `office_names` of `office_place` for `C:/p/aurora.code-workspace`, the folder `C:/q/aurora`, two untitled `app` + `server` | `aurora (p)`, `aurora (q)`, `app + server`, `app + server 2` | automated |
| M2 | `target_text` of one folder, of three | its path; `app + 2 more` | automated |
| M3 | `workspace_blocks` for demo, busy, nothing, plain, two folders, two with one missing | texts of 6.1; for two existing folders all empty | automated |
| M4 | `must_confirm` with the file in the list in other case and with `\`; not in it | false; true | automated |
| M5 | `save_name` for a plain `C:/w/app`, untitled `app` + `server`, saved `x` | `app.code-workspace`, `app + server.code-workspace`, `x.code-workspace` | automated |
| D1 | `FolderFiles` with one folder: the cases of `test_workspace_tools.cpp` | as today, relative paths | automated |
| D2 | two folders, both with `README.md`: open, edit one, save | documents `app/README.md`, `server/README.md`; only one file on disk changes | automated |
| D3 | an edited file in `app`; add `server`; remove `server` | the text is kept and unsaved; path `README.md`, `app/README.md`, `README.md` | automated |
| D4 | unsaved files in both, `resolve_dirty_in(server, discard)`, then `save_all` for `server` with a changed file on disk | only `server` is clean; error, and `app` still unsaved | automated |
| D5 | `mono` and `web` of N2: open `mono/web/a.ts` and `web/a.ts` | one document `web/a.ts` | automated |
| D6 | `list("")` with several folders; `list("server")`; a missing folder; `open_file("x/a")` | the existing folders; its files with named paths; not in the list; `Could not open file` | automated |
| C1 | `history_detail` with folders equal in another order; different; one folder | no place; `app + server`; as today | automated |
| C2 | `compose_message` with and without `absolute_path` | lists it; the text of today | automated |
| A21 | `--demo --screenshot a.png --multi-root`; without `--demo`; `--multi-root 3` | set; `--multi-root needs --demo and --screenshot`; `Unknown option: 3` | automated |
| I1 | `--demo --screenshot` without the option, `--frames 1500`, before and after | equal except for the menu bar of the Floor; a 19 px difference on the left edge of one letter `C` in the Providers panel is accepted if the new build draws it identically to the other `C` glyphs of the same font there | inspect: both files at 1600x900 and 1280x720, pixel diff outside the Floor menu bar limited to those 19 px, and a crop confirming the `C` matches the other `C` glyphs in Providers |
| I2 | `--multi-root --frames 1500` at 1600x900 and 1280x720 | overview with three folders, tasks with paths such as `aurora/src/ui`, nothing cut badly | inspect: two files |
| I3 | the real one of 6.6: tree, two `README.md`, a terminal in each folder, both repositories | as in 6.3 and 6.4; a commit message stays when the folder is switched | inspect: notes |
| I4 | add, remove with unsaved files, save as, restart, open the file in a second office | as in 3.1; the second leads to the first | inspect: notes |
| I5 | open the saved file in VS Code; change its settings there; add a folder in Nexus | VS Code shows the same folders; its settings and comments stay | inspect: notes, file |
| I6 | one real run per provider in I3's workspace: read a file in `server`, then write one there | no question for the read; the file is written only by the write task | inspect: transcript. Costs real tokens, so only with the user's consent |
| S17 | `prepare_workspace_open` (`lock_file = true`) + `Session::apply_workspace_change` for a `.code-workspace` file and a plain folder | applies exact `Workspace` (canonical `file`, `untitled`, `folders`, `missing_error`), persists recents; writing the file fails while `file_guard` is held and succeeds once `PreparedWorkspaceChange` is destroyed | automated |
| S18 | `prepare_workspace_open` then apply via `Session::apply_workspace_change` and `SessionOptions::prepared_workspace` after the file/folder on disk is removed (unlocked) | applies the prepared snapshot in memory without re-reading the file or re-resolving folders | automated |
| S19 | `prepare_workspace_add`, `prepare_workspace_remove`, `prepare_workspace_save_as` + `Session::apply_workspace_change` | plain->untitled add, saved add, untitled 2->1 remove (deletes untitled file on apply only), saved remove, save-as (no-op on same file, refuses file open elsewhere before writing, deletes old untitled on apply only) | automated |
| S20 | `Session::apply_workspace_change` on demo mode, active run, file open elsewhere, stale `expected_workspace`, and locked settings | exact error texts of 9.3; `Session` state unchanged; any `created_untitled` file is deleted | automated |
| S21 | direct `Session::apply_workspace_change` with an open chat in `[A, B]` switching to unrelated `C` after `B` is deleted on disk: (a) without `look_up_chat_folders`, (b) with `A` verified in `chat_folders` and `B` unverified, (c) with `look_up_chat_folders` called before apply | (a) immediately after apply, neither `A` nor `B` is advertised (`continuation().mode == ContinueMode::none`, reason `Checking chat folders...`, `target_folders()` empty); after the lookup finishes and `Session::update()` runs, `continuation()` resumes in `A` with `B` left out and `Folder not found, agents cannot use it: <B>` in `reason`; (b) immediately after apply, `target_folders()` has `A` only (`B` not advertised, no missing-folder reason yet), and after `update()` `B` stays left out with its missing-folder reason; (c) immediately after apply, `A` only with `B` left out and its missing-folder reason, with no background lookup started | automated |
| S22 | stale async chat-folder lookup invalidation: open a chat whose main folder `A` is deleted on disk; apply `prepare_workspace_open(C)` without `look_up_chat_folders`; let the background lookup finish without calling `Session::update()`; recreate `A` and apply `prepare_workspace_open(A)`; then call `Session::update()`. Also test `open_run` and `new_chat` before `update()` | second apply immediately resumes in `A` under rule 1 and starts no lookup; subsequent `Session::update()` discards the stale missing-`A` result so `continuation().mode` remains `ContinueMode::resume` in `A` and `target_folders()` contains `A`. Pending lookups invalidated by `open_run` or `new_chat` are likewise discarded on `update()` | automated |
| D7 | `prepare_workspace_root` + `WorkspaceFiles::set_workspace(PreparedWorkspaceRoot)` and `FolderFiles::set_folders(..., prepared_roots)` | matches `set_workspace(path)` for valid and invalid/missing folders without disk I/O during `set_folders`; staying folders keep open documents | automated |
| I7 | first-open confirmation mismatch: edit the `.code-workspace` file on disk while `Open this workspace?` is open, then click `Open workspace` | detects the change and re-shows `Open this workspace?` with the updated folder list; never opens an unconfirmed list | manual |
| I8 | open, add, remove, save-as in this office and in a new office | UI stays responsive during worker prepare; no synchronous workspace disk I/O or editor root probing on the draw thread | manual |

Checks S1–S16 and D1–D6 stay valid unchanged. I4 now exercises the async prepare/apply path of section 9.

## 7. Order and ownership

1. **Test-writer** (`tests/`, with `fakes/`): 5.8, then 6.7, against the headers above.
2. **Core**, section 5: `replace_file`, `workspace`, then `plan`, `events`, `config`, then
   `engine`, `cli_runner`, `demo`, then `session`. The tests of 6.7 do not compile yet, so build
   single targets: `--target nexus test_workspace test_plan test_engine test_permissions
   test_provider_live test_antigravity test_cli_runner test_events test_config test_session
   test_session_hub test_chats test_live_workspace`. `nexus` must still build: all additions
   have defaults.
3. **Review of the core**: access beyond the folders (`within_scope`, junctions, nested
   folders, Codex roots); that nothing changes for one folder; that no file outside
   `<data_dir>/workspaces` is deleted and no unreadable one is written.
4. **App**, section 6: `workspace_model`, `folder_files`, `app_args`, `chat_view`,
   `screenshot_paste` until their tests pass; then `Office` and `Panels` with I1; then the menu
   and dialogs; then editor, terminal and source control.
5. **Review of the app**: ids with several folders, order of the questions, threads of retired
   views and shells, I1 to I5.

Build in `build/t1-core`. Never stop a `nexus.exe` you did not start.

## 8. Limits and open points

**Out of scope**: settings per workspace or folder, extensions, tasks and launch entries of the
file, remote folders, changing the order or the names of folders in Nexus, drag and drop of
folders, several workspaces open again after a restart, a working directory per task.

**Known limits**

- Nexus does not watch the workspace file. What VS Code changes comes in when the workspace is
  opened again, or with the next change in Nexus. Until then Nexus keeps the old folders.
- The first-time question is about the file, not its later content. A file that gets more
  folders afterwards is opened without a question.
- Codex can always write in the main folder, also if the task has paths only in others. As
  today, Nexus reports it afterwards. Shell commands are not limited to the task's paths, as
  the prompt card says.
- A chat that began in an untitled workspace which was then saved has the old file recorded. If
  its main folder is then removed, rule 3 applies and it goes on in its recorded folders. The
  prompt area names them.
- Relative paths inside `settings` are not changed by Save As.
- Names with a number can change when a folder is removed. Old reports keep the old names.

**Provider facts checked** with the installed programs, without a model turn:

| Program | Checked |
|---|---|
| Claude Code 2.1.358 | `--help` has `--add-dir <directories...>` |
| Codex 0.180.0-alpha.5.1 | `exec --help` has `--add-dir <DIR>`, "writable alongside the primary workspace"; it is accepted twice before `resume`. The schema of the app server has `writableRoots` as a list for `workspaceWrite`, no roots for `readOnly`, and no field for more folders in `thread/start` |
| agy 1.6.4 | `initialize` announces `sessionCapabilities.additionalDirectories`; `agy acp --help` has `--add-dir` |

**Assumptions, not checked.** I6 checks the first four.

| Assumption | If it is false |
|---|---|
| With `--add-dir`, Claude reads the other folders in both permission channels, also with `--resume` | In the host channel nothing is lost: it asks, and Nexus allows. In the other channel such reads are refused, and the report says so |
| Codex uses several `writableRoots` on Windows as it uses one | Writes there ask or fail; use `exec` with `--add-dir` for several folders |
| `additionalDirectories` of agy is a list of absolute paths, in `session/new` and `session/resume`, as in the Agent Client Protocol | An error with code -32602 to a call with this field: the call is sent once more without it, 5.6 and R6 |
| A read-only Codex task can read outside its working directory | It can read the main folder only; the lead has to give such tasks to another provider |
| Claude finds a session again if the working directory is the same and the other folders differ | The session counts as lost, and the existing retry sends the earlier messages as text |

**Questions for the user.** Work goes on with the recommendation.

1. Should closing an untitled workspace ask to save it, as VS Code does? Recommended: no,
   because it is kept in `Open Recent`.
2. Should a chat get folders that were added after it began? Recommended: yes, at the next
   message.
3. Should Nexus ask before it opens a workspace file for the first time? Recommended: yes,
   because the file decides where agents may write.

## 9. Addendum: Prepared workspace changes

Closes the remaining synchronous-apply and confirmed-snapshot gap without changing existing
single-folder behaviour, existing `Session` entry points, or existing tests.

### 9.1 Core declarations

In `src/core/nexus/session.h` (which already includes `config.h` and `workspace.h`):

```cpp
enum class WorkspaceChangeKind { open, add, remove, save_as };

struct PreparedWorkspaceChange {
  WorkspaceChangeKind kind = WorkspaceChangeKind::open;
  Workspace workspace;                             // exact snapshot to apply (canonical file & folders)
  std::string missing_error;                       // "" or "Folder not found: <path>[ and <n> more]"
  std::string persist_entry;                       // non-empty: update last_workspace & recent_workspaces
  std::string created_untitled;                    // non-empty: newly created untitled file (deleted on failure)
  std::string remove_untitled;                     // non-empty: old untitled file to drop & delete after persist
  std::optional<Workspace> expected_workspace;     // if set, Session::selected must still equal this
  bool no_op = false;                              // e.g. save_as to the already-open file
  std::shared_ptr<void> file_guard;                // holds FILE_SHARE_READ lock on workspace.file until released
  // Folders of the open chat: (path, canonical path or empty if missing), from look_up_chat_folders.
  std::vector<std::pair<std::string, std::string>> chat_folders;
};

// Worker-safe preparation. All workspace disk reads, canonicalization, validation,
// file locking and workspace-file writes happen here. `error` uses the texts of 5.3.
std::optional<PreparedWorkspaceChange> prepare_workspace_open(
    const HostEnv& host, std::string_view path, std::string& error,
    bool lock_file = true);

std::optional<PreparedWorkspaceChange> prepare_workspace_add(
    const HostEnv& host, const Workspace& current, std::string_view folder_path,
    std::int64_t now_ms, std::string& error);

std::optional<PreparedWorkspaceChange> prepare_workspace_remove(
    const HostEnv& host, const Workspace& current, std::string_view folder_path,
    std::string& error);

std::optional<PreparedWorkspaceChange> prepare_workspace_save_as(
    const HostEnv& host, const Workspace& current, std::string_view file,
    const std::vector<std::string>& open_elsewhere_files, std::string& error);

// Worker-safe: probes `paths` (from Session::chat_folder_paths()) so apply_workspace_change
// knows immediately which recorded chat folders exist. Skips work when the chat's main folder
// (paths.front()) is already an existing folder of prepared.workspace.
void look_up_chat_folders(PreparedWorkspaceChange&, const std::vector<std::string>& paths);
```

Added to `SessionOptions` (last field, default `std::nullopt`) and `Session` in
`src/core/nexus/session.h`:

```cpp
struct SessionOptions {
  // ... existing fields unchanged ...
  std::optional<PreparedWorkspaceChange> prepared_workspace;  // applied in memory without disk reads
};

class Session {
 public:
  // ... existing methods unchanged ...
  // In-memory apply: does not re-read the workspace file or probe workspace drives.
  // On error, Session state is unchanged and any `created_untitled` file is deleted.
  bool apply_workspace_change(const PreparedWorkspaceChange& prepared, std::string& error);
  std::vector<std::string> chat_folder_paths() const;  // recorded in the open chat, main folder first
};
```

In `src/core/nexus/workspace_files.h` (for non-blocking editor root setup):

```cpp
struct PreparedWorkspaceRoot {
  std::filesystem::path requested;   // input folder path, matched by same_path
  std::filesystem::path root;        // normalized final path from directory handle; empty if invalid
  std::string identity;              // Win32 FileIdInfo bytes; empty if invalid
  bool operator==(const PreparedWorkspaceRoot&) const = default;
};

// Worker-safe: opens the directory handle and reads final path and FileIdInfo.
PreparedWorkspaceRoot prepare_workspace_root(const std::filesystem::path& path);

class WorkspaceFiles {
 public:
  // ... existing methods unchanged ...
  // Pure in-memory root switch: no filesystem calls.
  bool set_workspace(const PreparedWorkspaceRoot& prepared);
};
```

`WorkspaceFiles::set_workspace(const std::filesystem::path&)` calls
`set_workspace(prepare_workspace_root(path))`.

In `src/app/folder_files.h`, `src/app/workspace_tools.h`, and `src/app/office.h`:

```cpp
// FolderFiles
void set_folders(const std::vector<WorkspaceFolder>& folders, bool preserve_dirty = false,
                 const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
// WorkspaceTools
void set_folders(const std::vector<WorkspaceFolder>& folders,
                 const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
// Office
bool follow_workspace(const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
```

When `prepared_roots` contains an entry matching a newly added folder's `path` (by `same_path`),
`FolderFiles::set_folders` calls `WorkspaceFiles::set_workspace(entry)` with zero disk I/O;
otherwise it falls back to `set_workspace(path_from_utf8(folder.path))` for existing callers.

### 9.2 Operations covered

All workspace-change operations are covered; existing `Session::select_workspace`, `add_folder`,
`remove_folder`, `save_workspace_as` and `Session(SessionOptions)` keep their signatures and
behaviour unchanged (and may delegate internally to `prepare_workspace_*` +
`apply_workspace_change`).

- **Open/select (`prepare_workspace_open`)**:
  - `.code-workspace` file: checks existence (`The workspace file does not exist: <file>`),
    canonicalizes the file path, acquires `file_guard` (`CreateFileW` with `GENERIC_READ`,
    `FILE_SHARE_READ`, no write/delete sharing) **before** calling `load_workspace` when
    `lock_file` is true, sets `untitled = is_untitled_file(host, loaded->file)`,
    `missing_error`, and `persist_entry = loaded->file`.
  - Plain folder: canonicalizes via `canonical_workspace` (`Choose a workspace folder` on
    failure), builds a one-folder `Workspace`, sets `persist_entry = resolved`.
- **Add folder (`prepare_workspace_add`)**:
  - Empty `current.folders`: validates plain folder and produces a one-folder `Workspace` with
    `persist_entry = resolved`.
  - Plain folder -> untitled: validates folder, checks duplicate and 16-folder limit, resolves
    both folders once, writes `<data_dir>/workspaces/untitled-<now_ms>.code-workspace` with
    absolute paths, and builds the `Workspace` snapshot from that same resolution without
    re-reading the file; sets `created_untitled = persist_entry = workspace.file`.
  - Untitled or saved: validates folder, reads the file once, writes the updated file, and
    returns the `Workspace` snapshot from that same read without reloading the file afterwards
    (closing any unsaved-file approval race); keeps `untitled = current.untitled`, leaves
    `persist_entry` empty.
  - Always sets `expected_workspace = current`.
- **Remove folder (`prepare_workspace_remove`)**:
  - Validates membership and that at least one existing folder remains.
  - Untitled with 2 folders reducing to 1 existing folder: does **not** delete the untitled file
    on the worker; produces the remaining plain folder with `persist_entry = remaining.path`
    and `remove_untitled = current.file` (deleted only after apply persists settings).
  - Otherwise: reads the file once, writes the updated file, and returns the `Workspace`
    snapshot from that same read without reloading the file afterwards; keeps
    `untitled = current.untitled`.
  - Always sets `expected_workspace = current`.
- **Save Workspace As (`prepare_workspace_save_as`)**:
  - Fails with `Choose a workspace folder` if `current.folders.empty()`.
  - Appends `.code-workspace` if missing and canonicalizes target path.
  - Same canonical file as `current.file`: returns `no_op = true`, `workspace = current`.
  - Target matches any entry in `open_elsewhere_files`: fails **before writing** with
    `This workspace is open in another office`.
  - Writes (resolving the folder once for a plain folder, or reading the source file once and
    writing `save_as` for a workspace file) and returns the `Workspace` snapshot from that same
    read/resolution without reloading the written file afterwards; sets `untitled`,
    `persist_entry = workspace.file`, and `remove_untitled = current.untitled ? current.file : ""`.
  - Always sets `expected_workspace = current`.
- **New office (`SessionOptions::prepared_workspace`)**:
  - When set (and not demo), `Session(SessionOptions)` skips `options.workspace` and
    `last_workspace` disk loading, checks in-memory whether `prepared.workspace.file` is open
    in another session of the hub (setting `workspace_error = "This workspace is open in
    another office"` and leaving `selected` empty if so), otherwise sets `selected =
    prepared.workspace` and `workspace_error = prepared.missing_error`. Saves nothing.

### 9.3 Errors, locking and thread boundaries

**`Session::apply_workspace_change` checks in order** (on any failure, `Session` state is
unchanged and any `created_untitled` file in `<data_dir>/workspaces/` is deleted):

1. Demo mode -> `Not available in demo mode`
2. Active run (`busy()`) -> `A run is active`
3. `expected_workspace` set and `selected != *expected_workspace` ->
   `The workspace changed before this action could be applied`
4. `no_op` -> returns `true` without changing state
5. `workspace.folders.empty()` -> `Choose a workspace folder`
6. `!workspace.file.empty()` and another hub session has the same canonical file (in-memory
   path comparison, no `canonical_file_path`) -> `This workspace is open in another office`
7. `!persist_entry.empty()` and saving `<data_dir>/settings.json` fails ->
   `Could not save workspace selection`

On success: deletes `remove_untitled` if owned in `<data_dir>/workspaces/`, assigns
`selected = prepared.workspace`, updates `workspace()`, sets `workspace_error =
prepared.missing_error`, invalidates any earlier pending chat-folder lookup, and refreshes
continuation under the chat-folder lookup contract below.

**Chat-folder lookup contract**:
- **No workspace-drive disk I/O**: `Session::apply_workspace_change` never probes workspace
  drives on the calling thread. (The legacy synchronous entry points `select_workspace`,
  `add_folder`, `remove_folder`, `save_workspace_as` may still look up chat folders
  synchronously as before.)
- **Optional pre-lookup (`look_up_chat_folders`)**: callers are not required to populate
  `prepared.chat_folders`, but callers that want immediate, verified Rule 3 continuation on
  return (such as the app's worker threads) call `look_up_chat_folders(prepared,
  session.chat_folder_paths())` on a worker thread before calling `apply_workspace_change`.
- **Immediate return semantics**:
  - **Rule 1 and Rule 2** resolve purely from `existing_folders(selected)` in memory and start
    no background lookup.
  - **Rule 3**: every folder in `existing_folders(prepared.workspace)` is known to exist; every
    entry `(path, canonical)` in `prepared.chat_folders` is verified (existing if `!canonical.empty()`,
    missing if `canonical.empty()`). Any other recorded folder of the open chat is **unverified**
    and is **never advertised as existing**:
    - If the chat's main folder is unverified: `continuation().mode` is `ContinueMode::none`,
      `continuation().reason` is `Checking chat folders...`, `continuation().folders` and
      `target_folders()` are empty, and `target_workspace()` is `run.workspace`.
    - If the chat's main folder is verified existing and another recorded folder is unverified:
      the unverified folder is omitted from `continuation().folders` and `target_folders()`,
      with no missing-folder reason emitted yet.
    - `apply_workspace_change` launches a detached background lookup for the unverified paths.
- **Versioning and invalidation**:
  - `Session` keeps a monotonic lookup generation counter (`chat_lookup_generation`).
  - Every state transition that refreshes continuation — any non-`no_op` workspace change
    (`apply_workspace_change`, `select_workspace`, `add_folder`, `remove_folder`,
    `save_workspace_as`), chat change (`open_run`, `new_chat`), run start or completion
    (`submit`, `pull()` finishing a run), or config/provider refresh (`save_config`,
    `refresh_providers`, provider generation change in `update()`) — increments
    `chat_lookup_generation` and drops any pending lookup handle.
  - Each background lookup is tagged with the `chat_lookup_generation` current when it starts.
- **`Session::update()` rules**:
  - `Session::update()` checks lookup readiness without blocking (zero-timeout wait).
  - Only when a pending lookup is ready, `!busy()`, and its tagged generation equals the
    current `chat_lookup_generation` may `update()` consume its results: it merges the verified
    `(path, canonical_or_empty)` entries into the session's known chat folders and refreshes
    continuation (now including confirmed-existing folders and emitting 5.4 missing-folder
    reasons for confirmed-missing folders).
  - Any completed lookup whose generation does not match the current `chat_lookup_generation`
    (or that was already dropped by a newer transition) is discarded and must never alter
    `continuation()` or `target_folders()`.
  - `Session::~Session()` never blocks waiting for a detached chat-folder lookup worker.

**Lock guard lifetime**:
- For opening a `.code-workspace` file, `prepare_workspace_open(..., /*lock_file=*/true)`
  acquires `file_guard` before reading the file. If acquiring the lock fails, it returns
  `The workspace file cannot be read: <file>. It cannot be opened.` (or `does not exist`).
- `file_guard` stays alive in `PreparedWorkspaceChange` across any `Unsaved files` popup and
  across `apply_workspace_change` (or `Session(SessionOptions)`), preventing external
  modification or replacement of the file between load and apply.
- Once `apply_workspace_change` / `Session` construction returns, or if the user cancels,
  `PreparedWorkspaceChange` is destroyed and releases `file_guard` immediately so later edits
  by VS Code or Nexus succeed.
- `win_shell.h`'s `lock_workspace_file` is superseded by the core guard and may be removed.

**Detected changes between prepare and apply**:
- First-open confirmation probes with `lock_file = false` and shows `prepared.workspace.folders`.
- After the user clicks `Open workspace`, a worker re-runs `prepare_workspace_open` with
  `lock_file = true` and compares canonical file path (`same_path`) and exact `folders` vector
  (`confirmed.folders == prepared.workspace.folders`, covering names, paths and `missing`).
- If anything differs, `file_guard` is dropped and `Open this workspace?` is shown again with
  the new snapshot. Nexus never applies a folder list the user did not confirm.

**Thread boundaries**:

| Must run on a worker thread | May run on the UI thread |
|---|---|
| Reading/parsing `.code-workspace` files (`load_workspace`) | In-memory `Session::apply_workspace_change` and `Session(SessionOptions)` with `prepared_workspace` |
| Canonicalizing or probing workspace files and folders | In-memory `file_open_elsewhere` / `office_with` checks and snapshot equality checks |
| Acquiring `file_guard` on `.code-workspace` files | Error display, popups (`Open this workspace?`, `Unsaved files`) |
| Writing `.code-workspace` files (`create_workspace`, `change_workspace`, `save_as`) | Persisting `<data_dir>/settings.json` and deleting owned untitled files in `<data_dir>/workspaces/` (never probing workspace drives; `is_untitled_file` compares normalized parent paths without hitting unrelated drives) |
| Probing editor root handles (`prepare_workspace_root`) and chat folders (`look_up_chat_folders` / background lookup) | In-memory `Office::follow_workspace(prepared_roots)` -> `WorkspaceTools::set_folders` -> `FolderFiles::set_folders` -> `WorkspaceFiles::set_workspace(PreparedWorkspaceRoot)` and non-blocking `Session::update()` lookup consumption |
| Reading untitled `Open Recent` titles | Retiring removed `TerminalView` / `SourceControlView` instances via `Retirer` |

### 9.4 App flow (`Panels` and `Office`)

- **Open in this office** (prompt row, `Open Workspace from File...`, `Folder` button,
  `Open Recent`):
  1. Worker runs `prepare_workspace_open(host, path, error, /*lock_file=*/!ask)` (where `ask =
     is_workspace_file(path) && must_confirm(recent, path)`). When `!ask`, worker also runs
     `prepare_workspace_root` for each non-missing folder in `prepared.workspace.folders` and
     `look_up_chat_folders(*prepared, chat_folder_paths)`.
  2. UI checks `office_with(prepared.workspace.file)`: if another office owns it, switch to and
     reveal that office, restore `workspace_draft`, drop `prepared`.
  3. If `ask` (and not already open in this office): show `Open this workspace?` with
     `prepared.workspace.folders`. On `Open workspace`, worker runs `prepare_workspace_open(...,
     /*lock_file=*/true)`, verifies `same_path(confirmed.file, prepared.workspace.file) &&
     confirmed.folders == prepared.workspace.folders` (re-showing confirmation on mismatch),
     computes `prepared_roots`, and runs `look_up_chat_folders(*prepared, chat_folder_paths)`.
  4. UI checks dirty files in folders of `office_->workspace` not present (existing) in
     `prepared.workspace.folders`. If none, apply immediately; otherwise keep `prepared` (with
     `file_guard`) and `prepared_roots` in `Office::PendingChange` and show `Unsaved files`.
  5. On commit (no dirty files, `Save All` succeeded, or `Discard`): call
     `session().apply_workspace_change(prepared, error)`. Only if it returns `true`: discard
     leaving dirty files (if `Discard`), call `office_->follow_workspace(prepared_roots)`,
     clear attachments if main folder changed, set `workspace_draft = field_text(workspace)`.
     Then drop `prepared` (releasing `file_guard`).
- **Open in a new office** (`Open Workspace in New Office...`, `New office`):
  - Uses the same worker `prepare_workspace_open`, `office_with` switch-if-open check,
    first-open confirmation + locked re-verification, and `prepared_roots` computation.
  - In `start_frame()`, passes `std::move(prepared)` in `SessionOptions::prepared_workspace`
    and `prepared_roots` to `Office` (which passes them to `follow_workspace(prepared_roots)`),
    then releases `file_guard`.
- **Add folder / Remove folder / Save Workspace As**:
  - If `office_->tools->has_dirty()` and a folder could leave (for `remove`, or when
    `!office_->workspace.file.empty()` and an external edit may have dropped a folder), a
    read-only worker probe checks which dirty folders would leave and shows `Unsaved files`
    **before** any file is written.
  - Once dirty files are settled (or none are leaving), a worker runs `prepare_workspace_add`,
    `prepare_workspace_remove`, or `prepare_workspace_save_as` (passing canonical file paths of
    other open offices), computes `prepared_roots` for the resulting folders, and runs
    `look_up_chat_folders(*prepared, chat_folder_paths)`.
  - On worker completion, UI calls `session().apply_workspace_change(prepared, error)` and on
    success discards leaving dirty files (if `Discard`) and calls
    `office_->follow_workspace(prepared_roots)`. If the app is closing before apply runs, any
    `created_untitled` file is deleted.
- **When UI state updates**: `Office::workspace`, `WorkspaceTools` (editor roots, tabs, cached
  tree, terminals) and `SourceControlView` retirement all update atomically inside
  `Office::follow_workspace(prepared_roots)` only after `apply_workspace_change` succeeds (or
  in `Office`'s constructor for a new office). New `SourceControlView` instances are created
  lazily on first draw and run git asynchronously. Nothing changes while a worker runs, while
  a popup is open, or on error.
