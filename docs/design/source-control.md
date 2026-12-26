# Nexus Source Control tab

Design and implementation contract. Document path `docs/design/source-control.md`.
Profile `EXECUTOR.md`. Extends `docs/design/nexus.md`.

A dock window named "Source Control" in the centre node lets the user inspect
changes, stage, discard, commit, browse history, use local branches, and fetch,
pull and push. It drives the installed `git.exe` through `run_process`.

Out of scope: force push, rebase, conflict editing, stash, tags, submodule
management, managing credentials, amending, hunk staging, remote branch checkout.

## 1. Shape and seams

| Module | Library | Interface | What it hides |
|---|---|---|---|
| `process` (extended) | `nexus_core` | one new field, 2.1 | nothing new |
| `git` (pure, plus `find_git`) | `nexus_core` | `src/core/nexus/git.h`, 2.2 | porcelain and diff formats, argument safety, environment, error wording |
| `git_service` | `nexus_core` | `src/core/nexus/git_service.h`, 2.3 | worker thread, ordering, limits, lock retries, rechecks, stale results |
| `source_control_model` (pure) | `nexus_ui` | `src/app/source_control_model.h`, 2.4 | rows, selection, enabled actions, wording, poll and tab start rules |
| `source_control_view` | `nexus` | `src/app/source_control_view.h`, 2.5; no test seam | all ImGui drawing and input |

`git.h`, `git_service.h` and the model include no ImGui, raylib or `windows.h`.
The view holds no git arguments and no parsing. Panels only docks the window and
passes workspace and run state.

Main decisions:

- **One worker thread runs every git command, one at a time.** So there is never
  a second mutation, and no read sees half of one. The cost: a diff asked for
  during a push waits. The push can be cancelled.
- **One immutable snapshot** goes to the UI. There are no callbacks.
- **The whole repository is shown**, also when the workspace is a subfolder,
  because a commit takes the whole index.
- **Pull is `fetch` and then `merge --ff-only`**, so only the network part is
  cancelled, never a checkout in progress.
- **Push always uses an explicit `refs/heads/X:refs/heads/X`.** It cannot force,
  push other branches, or push a feature branch to the `main` it was made from.
- **No git process runs until the tab is first visible**, and none in demo mode.

## 2. Contracts

Everything here is exact. Strings are UTF-8. Paths of files are relative to the
repository root, with `/`.

### 2.1 `src/core/nexus/process.h`: extension needed

`run_process` today, from `process.cpp`:

| Input | What `on_line` does |
|---|---|
| NUL | kept |
| `\n` and one `\r` before it | removed |
| empty line | **never delivered** |
| line over 16 MiB | **dropped without a sign** |
| invalid UTF-8 | replaced by U+FFFD |

That loses blank lines of commit messages, line endings in diffs and possibly a
whole `-z` status, which is one long "line". Add this as the **last** field of
`ProcessSpec`:

```cpp
  // Set: gets every stdout chunk exactly as read, on the calling thread, and
  // on_line is never called. Chunk limits mean nothing.
  std::function<void(std::string_view bytes)> on_bytes;
```

Existing callers do not change. Limits, cancellation and `stderr_tail` (last 8
KiB, made valid UTF-8) work as before. Every git command uses `on_bytes`.

An output cap needs no further extension: the service gives each run its own
`std::stop_source`, linked to the outer one, and requests a stop when its buffer
is full. A run stopped by its own cap is a success with cut output.

### 2.2 `src/core/nexus/git.h`

```cpp
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nexus/process.h>

namespace nexus {

// ---- Status ----

enum class GitChange { none, modified, added, deleted, renamed, copied, type_changed };

struct GitFile {
  std::string path;
  std::string old_path;                  // renamed or copied: the source
  GitChange staged = GitChange::none;    // index against HEAD
  GitChange unstaged = GitChange::none;  // files against index
  bool untracked = false;                // then both changes are none
  bool conflicted = false;               // then both changes are none
  std::string conflict;                  // "UU", "AA", "DU", ... if conflicted
  bool submodule = false;
  bool operator==(const GitFile&) const = default;
};

struct GitStatus {
  std::string oid;                       // empty: no commit yet
  std::string branch;                    // empty: detached HEAD
  std::string upstream;                  // "origin/main"; empty: none
  bool upstream_gone = false;            // set, but its ref is missing
  int ahead = 0, behind = 0;
  std::vector<GitFile> files;            // in git's order
  std::size_t untracked_total = 0;       // also those over kGitMaxUntracked
  bool operator==(const GitStatus&) const = default;
};

inline constexpr std::size_t kGitMaxUntracked = 5000;   // kept in files

// Output of the status command in section 3. False: malformed, `out` is unchanged.
bool parse_git_status(std::string_view bytes, GitStatus& out);

// ---- Branches and history ----

struct GitBranch {
  std::string name, oid, upstream;
  bool current = false;
  std::string worktree;                  // path of the worktree that has it checked out
  bool operator==(const GitBranch&) const = default;
};
bool parse_git_branches(std::string_view bytes, std::vector<GitBranch>& out);

struct GitCommit {
  std::string oid, short_oid;
  std::vector<std::string> parents;
  std::string author, email;
  std::int64_t time_s = 0;               // author date, Unix seconds
  std::string refs;                      // "HEAD -> main, origin/main"
  std::string subject;
  bool operator==(const GitCommit&) const = default;
};
bool parse_git_log(std::string_view bytes, std::vector<GitCommit>& out);

// ---- Diffs ----

enum class DiffLineKind { file, meta, hunk, context, added, removed };

struct DiffLine {
  DiffLineKind kind = DiffLineKind::context;
  std::string text;                      // valid UTF-8, no marker, no line ending
  int old_line = 0, new_line = 0;        // 1-based; 0: not on that side
  bool carriage_return = false;          // the line ended in \r\n
  bool operator==(const DiffLine&) const = default;
};

struct GitDiff {
  std::vector<DiffLine> lines;
  int added = 0, removed = 0;
  bool binary = false;                   // at least one file is binary
  bool truncated = false;                // a limit below was reached
  bool operator==(const GitDiff&) const = default;
};

inline constexpr std::size_t kGitMaxDiffBytes = 2 * 1024 * 1024;
inline constexpr std::size_t kGitMaxDiffLines = 20'000;
inline constexpr std::size_t kGitMaxDiffLineBytes = 4096;

// cut: the bytes end early, so an incomplete last line is dropped.
GitDiff parse_git_diff(std::string_view bytes, bool cut = false);

struct GitCommitDetails {
  GitCommit commit;                      // short_oid and refs are empty
  std::string message;                   // whole, \n endings, no trailing blank lines
  GitDiff diff;                          // against the first parent
};
bool parse_git_show(std::string_view bytes, bool cut, GitCommitDetails& out);

// For display only: invalid UTF-8 becomes U+FFFD, control characters become spaces.
std::string git_display_text(std::string_view);

// ---- Commands ----

enum class GitOp {
  init, stage, stage_all, unstage, unstage_all, discard, commit,
  create_branch, switch_branch, fetch, pull, push
};

struct GitAction {
  GitOp op = GitOp::fetch;
  std::string path, old_path;            // stage, unstage, discard
  bool untracked = false;                // discard: the user confirmed deleting the file
  std::string text;                      // commit: message; create_branch, switch_branch: name
  std::string branch;                    // commit, pull, push: the branch the user saw, "" if detached
  std::string remote;                    // push: "" lets the service choose
  bool set_upstream = false;             // push: filled in by the service
};

// "" or why the action can never run (section 5). Needs no repository.
std::string check_git_action(const GitAction&);
bool valid_git_branch_name(std::string_view);

// Arguments before the command: section 3. Reads also take no optional locks.
std::vector<std::string> git_global_args(bool read);

// The commands of an action in order, each without the global arguments. Empty for
// an untracked discard, which runs no git command. push needs branch and remote.
std::vector<std::vector<std::string>> git_action_args(const GitAction&);

enum class DiffSide { unstaged, staged, untracked };
struct DiffRequest {
  std::string path, old_path;
  DiffSide side = DiffSide::unstaged;
  bool operator==(const DiffRequest&) const = default;
};
std::vector<std::string> git_diff_args(const DiffRequest&);

// ---- Environment ----

// Absolute path of git.exe from PATH in vars, or empty. Never inside workspace.
std::filesystem::path find_git(const std::map<std::string, std::string>& vars,
                               const std::filesystem::path& workspace);
// The complete child environment.
std::map<std::string, std::string> git_environment(const std::map<std::string, std::string>& vars);

// ---- Failures ----

enum class GitErrorKind {
  none, invalid, locked, missing_identity, nothing_staged, conflicts, changed, rejected,
  not_fast_forward, would_overwrite, authentication, timed_out, cancelled, failed
};
struct GitError {
  GitErrorKind kind = GitErrorKind::none;
  std::string text;                      // one or two sentences for the user
  std::string detail;                    // what git said, without passwords; may be empty
};
// For a run that did not succeed. Never returns kind none.
GitError explain_git_failure(GitOp, const ProcessExit&, std::string_view stdout_text);

}  // namespace nexus
```

All functions are thread-safe and never throw for bad input.

#### Parsing rules

**Status.** Records end in NUL. `1 XY sub mH mI mW hH hI path`; `2 XY sub mH mI
mW hH hI Xscore path` followed by a record with the old path; `u XY sub m1 m2 m3
mW h1 h2 h3 path`; `? path`; `! path` is skipped. A path is the rest of the record
after the fixed fields, so it may contain spaces.

- `X` is staged, `Y` unstaged. `.` none, `M` modified, `T` type_changed, `A`
  added, `D` deleted, `R` renamed, `C` copied. Another letter is malformed.
- `submodule` is true if `sub` does not start with `N`.
- Headers: `branch.oid` (`(initial)` gives an empty `oid`), `branch.head`
  (`(detached)` gives an empty `branch`), `branch.upstream`, `branch.ab +A -B`.
  An upstream without `branch.ab` sets `upstream_gone`, except when `oid` is
  empty. Unknown headers are skipped.
- `untracked_total` counts all `?` records; only the first `kGitMaxUntracked` are
  in `files`. Tracked entries are never cut.
- Paths keep their bytes. Empty input is malformed, as `--branch` always prints.

**Branches.** Five fields that each end in NUL, then `\n`. Empty input is valid.

**Log.** Eight fields per commit, all ended by NUL. Empty input is valid.
`author`, `refs` and `subject` go through `git_display_text`.

**Diff.** Split on `\n`.

- Outside a hunk: `diff --git`, `diff --cc` or `diff --combined` gives `file`
  with the whole line as text; `Binary files ` or `GIT binary patch` gives `meta`
  and sets `binary`; any other non-empty line gives `meta`. Blank lines are skipped.
- `@@ -a,b +c,d @@` gives `hunk` with the whole line. A missing count is 1. The
  counts decide when a hunk ends, so a removed line `-- x` (raw `--- x`) is
  `removed`, not a header.
- In a hunk the first byte is the marker and is removed from `text`. `\ No newline
  at end of file` gives `meta` with that text and counts for nothing.
- A combined hunk (`@@@`, n+1 `@` for n parents) has n marker columns. Any `+`
  means `added`, else any `-` means `removed`, else `context`. All n markers are
  removed. `old_line` is 0 for all; `new_line` counts lines that are not removed.
- One final `\r` is removed and sets `carriage_return`. Invalid UTF-8 becomes
  U+FFFD. Tabs stay. Other control characters become spaces.
- Text over `kGitMaxDiffLineBytes` is cut between characters and ends in `...`,
  dots included in the limit; this does not set `truncated`. Lines after
  `kGitMaxDiffLines` are left out and set `truncated`. `cut` sets it too.
- `added` and `removed` count the lines kept.

**Show.** Six fields that each end in NUL: oid, parents, author, email, time,
message. The rest is the diff. If `cut` and a field is missing, return false.

### 2.3 `src/core/nexus/git_service.h`

```cpp
#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nexus/git.h>

namespace nexus {

enum class GitRepoState {
  unknown,          // not looked at yet
  no_workspace, git_missing, not_repository,
  untrusted,        // git refuses it: dubious ownership
  unsupported,      // bare, or a folder inside .git
  error,            // detail says why
  ready
};

enum class GitProgress { none, merge, rebase, cherry_pick, revert };   // left unfinished

struct GitDiffView {
  DiffRequest request;
  bool loading = false;
  GitDiff diff;
  std::string error;
};

struct GitCommitView {
  std::string oid;
  bool loading = false;
  GitCommitDetails details;
  std::string error;
};

struct GitResult {
  std::uint64_t id = 0;                  // from start()
  GitAction action;
  bool ok = false;
  GitError error;                        // if not ok
};

struct GitSnapshot {
  std::uint64_t version = 0;             // grows with every change, never reset
  std::filesystem::path workspace;
  GitRepoState state = GitRepoState::unknown;
  std::string detail;                    // untrusted, unsupported, error: for the user
  std::string fix_command;               // untrusted: git's own suggestion, or empty
  std::filesystem::path root;            // ready: top folder of this worktree
  GitProgress progress = GitProgress::none;
  GitStatus status;
  std::vector<GitBranch> branches;       // by name
  std::vector<std::string> remotes;
  std::vector<GitCommit> history;        // newest first, at most 100
  std::optional<GitDiffView> diff;
  std::optional<GitCommitView> commit;
  bool refreshing = false;
  std::int64_t refresh_ms = 0;           // how long the last refresh took
  std::string refresh_error;             // state stays ready and the old lists stay
  std::uint64_t running = 0;             // id of the queued or running action, or 0
  std::optional<GitAction> running_action;
  bool cancellable = false;              // cancel() would do something now
  std::optional<GitResult> last;         // the last finished action in this workspace
};

struct GitLimits {
  std::chrono::milliseconds read{30'000}, local{300'000}, commit{600'000}, network{600'000};
  std::chrono::milliseconds exit_grace{3'000};
  std::vector<std::chrono::milliseconds> lock_retries{std::chrono::milliseconds{200},
                                                      std::chrono::milliseconds{400},
                                                      std::chrono::milliseconds{800}};
};

struct GitServiceOptions {
  std::map<std::string, std::string> vars;   // the process environment
  std::filesystem::path exe;                 // tests; empty: find_git
  GitLimits limits;
};

enum class GitRefresh { full, poll };

// All members are called from one thread, the UI thread, and never wait for git.
// Only the destructor may wait, at most limits.exit_grace plus the end of the child.
class GitService {
 public:
  explicit GitService(GitServiceOptions);
  ~GitService();
  GitService(const GitService&) = delete;
  GitService& operator=(const GitService&) = delete;

  // Forgets everything of the old workspace. The same path again does nothing.
  // Runs no git: call refresh() after it.
  void set_workspace(const std::filesystem::path&);
  void refresh(GitRefresh = GitRefresh::full);
  void show_diff(std::optional<DiffRequest>);     // nullopt: no diff wanted
  void show_commit(std::string_view oid);         // "": no commit wanted

  // The id of the action, or 0 and why it was refused.
  std::uint64_t start(const GitAction&, std::string& error);
  void cancel();                                  // the running action, if cancellable

  std::shared_ptr<const GitSnapshot> snapshot() const;   // never null

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus
```

### 2.4 `src/app/source_control_model.h`

```cpp
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <app/editor_tab.h>
#include <nexus/git_service.h>

namespace nexus::app {

inline constexpr const char* kSourceControlWindowName = "Source Control";

// The dock tab uses EditorTabState and its functions, with one state per window.
// At the first frame. saved_place: the layout file knows the window.
EditorTabState source_control_start(bool demo, bool saved_place);
// After dock_layout() because of Reset panel layout.
EditorTabState source_control_reset(bool demo, const EditorTabState&);

// ---- Changes list ----

enum class FileSection { conflicts, staged, changes, untracked };   // in this order

struct FileRow {
  FileSection section = FileSection::changes;
  std::string path, old_path;            // as git knows them
  std::string name, folder;              // for display; folder without final '/'
  char letter = 'M';                     // M A D R C T, ? untracked, ! conflicted
  bool can_stage = false, can_unstage = false, can_discard = false;
  bool operator==(const FileRow&) const = default;
};

std::vector<FileRow> source_control_rows(const GitStatus&);
const char* section_title(FileSection);  // CONFLICTS, STAGED, CHANGES, UNTRACKED

// Index in `now` of the row to select after the list changed, or nullopt if empty.
// old_index is the index of `selected` in the previous list.
std::optional<std::size_t> keep_selection(const std::vector<FileRow>& now, const FileRow& selected,
                                          std::size_t old_index);

std::optional<DiffRequest> diff_request(const FileRow&);   // nullopt: nested repository
GitAction stage_action(const FileRow&);
GitAction unstage_action(const FileRow&);
GitAction discard_action(const FileRow&);

struct DiscardPrompt { std::string title, text, button; };
DiscardPrompt discard_prompt(const FileRow&, const GitStatus&);

// ---- Actions ----

// "" means enabled, otherwise the tooltip that says why not. state must be ready.
struct ActionBlocks {
  std::string stage_all, unstage_all, commit, create_branch, switch_branch, fetch, pull, push;
};
ActionBlocks action_blocks(const GitSnapshot&, bool run_active, std::string_view message);

// ---- Wording ----

struct EmptyState {
  std::string title, detail;
  std::string button;                    // "": no button
};
std::optional<EmptyState> empty_state(const GitSnapshot&, bool demo);   // nullopt: ready

std::string branch_label(const GitStatus&);
std::string sync_label(const GitStatus&);
const char* push_label(const GitStatus&);          // "Push" or "Publish"
std::string busy_label(const GitAction&);
std::string done_label(const GitAction&);          // "" where the list shows it
std::string progress_notice(GitProgress);          // "" for none

// ---- Polling ----

inline constexpr std::int64_t kPollMs = 5000;
// idle_ms: since the last refresh ended.
bool poll_due(const GitSnapshot&, bool visible, std::int64_t idle_ms);

}  // namespace nexus::app
```

### 2.5 `src/app/source_control_view.h`

```cpp
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>

namespace nexus::app {

// Draws the window. Creates its GitService on the first visible frame, not in demo.
class SourceControlView {
 public:
  explicit SourceControlView(bool demo);
  ~SourceControlView();
  void set_workspace(std::filesystem::path);
  void draw(bool& open, bool run_active, std::int64_t now_ms);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app
```

The service gets `HostEnv::system().vars`.

## 3. Exact git commands

Working directory: the workspace for `rev-parse` and `init`, the repository root
for all others. Git 2.30 or later is expected; the version is not checked.

**Global arguments**, `git_global_args(read)`:

```
--no-pager --literal-pathspecs
-c core.fsmonitor=false -c core.quotePath=false -c color.ui=false
-c gc.auto=0 -c maintenance.auto=false -c i18n.commitEncoding=UTF-8
```

and for a read, `--no-optional-locks` after `--literal-pathspecs`.
`core.fsmonitor` and automatic maintenance would start background processes,
which end with our job object. The fsmonitor setting can also name a program.

**Reads:**

| Purpose | Arguments |
|---|---|
| discover | `rev-parse --show-toplevel --absolute-git-dir` |
| status | `status --porcelain=v2 -z --branch --untracked-files=all --find-renames --ahead-behind --ignore-submodules=dirty` |
| branches | `for-each-ref --sort=refname --format=%(refname:lstrip=2)%00%(objectname)%00%(HEAD)%00%(upstream:lstrip=2)%00%(worktreepath)%00 refs/heads` |
| remotes | `remote`, one per line |
| history | `log -z -n 100 --no-show-signature --no-color --encoding=UTF-8 --format=%H%x00%h%x00%P%x00%an%x00%ae%x00%at%x00%D%x00%s HEAD --`; not run without a commit |
| commit | `show --no-color --no-ext-diff --no-textconv --no-show-signature --encoding=UTF-8 --find-renames -m --first-parent --format=%H%x00%P%x00%an%x00%ae%x00%at%x00%B%x00 <oid> --` |
| push target | `for-each-ref --format=%(push:remotename)%00%(upstream:remotename)%00%(upstream:remoteref) refs/heads/<branch>` |

**Diffs**, `git_diff_args`. All start with

```
diff --no-color --no-ext-diff --no-textconv --submodule=short --find-renames
--src-prefix=a/ --dst-prefix=b/ -U3
```

then unstaged: `-- <path>`; staged: `--cached -- <path>`, with `<old_path>` after
it if there is one; untracked: `--no-index -- /dev/null <path>`. For untracked,
exit code 1 is success. Git for Windows accepts `/dev/null` here.

**Actions**, `git_action_args`:

| Op | Commands |
|---|---|
| init | `init -q` |
| stage | `add -A -- <path>` and `<old_path>` if set |
| stage_all | `add -A -- .` |
| unstage | `reset -q -- <path>` and `<old_path>` if set |
| unstage_all | `reset -q -- .` |
| discard, tracked | `restore --worktree -- <path>` |
| discard, untracked | none, see 4.4 |
| commit | `commit -q --cleanup=whitespace -F -`, message on stdin |
| create_branch | `switch --no-track -c <name>` |
| switch_branch | `switch --no-guess -- <name>` |
| fetch | `fetch --no-progress` |
| pull | `fetch --no-progress`, then `merge --ff-only --no-autostash --no-stat @{upstream}` |
| push | `push --porcelain --no-progress`, `--set-upstream` if set, `-- <remote> refs/heads/<branch>:refs/heads/<branch>` |

`reset` is used and not `restore --staged`, which fails without a first commit.
The `-- .` keeps an unfinished merge; a plain `reset` would forget it. The commit
message is converted from `\r\n` to `\n` and ends in one `\n`. Hooks and commit
signing run as the user configured them.

**Protection.**

- Paths always follow `--` and pathspec magic is off, so `[x]*.txt` and `:(top)`
  are plain names.
- `check_git_action` refuses, before anything runs: a path that is empty or
  absolute, contains NUL or has a `..` component; an invalid branch name; a
  remote starting with `-`; a blank message; pull or push without a `branch`.
- `valid_git_branch_name`: 1 to 200 bytes; not `HEAD` or `@`; no first `-`; no
  first, last or double `/`; no component that starts with `.` or ends in `.lock`;
  no final `.`; no `..` or `@{`; no space, control character or any of `~^:?*[\`.
  `check-ref-format --branch` is not used, as it expands `@{-1}`.
- `show` gets only an id of 40 or 64 hexadecimal digits. Another id sets
  `GitCommitView::error` to `That commit id is not valid.`

## 4. Service behaviour

### 4.1 git.exe and environment

`find_git` goes through `PATH` (name compared without case), split at `;`, trimmed,
one pair of quotes removed. It skips entries that are empty, not absolute, or equal
to or inside the workspace (compared as weakly canonical paths, ignoring case). The
first `<entry>/git.exe` that is a regular file wins. No other place is searched.
An empty result is `git_missing`; so is `options.exe` if it is not a file.
The search is repeated in each full refresh.

`git_environment` copies `vars`, with names compared ignoring case:

- Removes every `GIT_*` variable except `GIT_CONFIG_GLOBAL`, `GIT_CONFIG_SYSTEM`,
  `GIT_CONFIG_NOSYSTEM`, `GIT_CEILING_DIRECTORIES`, `GIT_ALLOW_PROTOCOL`,
  `GIT_ASKPASS`, `GIT_SSH`, `GIT_SSH_COMMAND`, `GIT_SSH_VARIANT`,
  `GIT_AUTHOR_NAME`, `GIT_AUTHOR_EMAIL`, `GIT_COMMITTER_NAME`,
  `GIT_COMMITTER_EMAIL`, and names starting with `GIT_SSL_` or `GIT_PROXY_SSL_`.
  An inherited `GIT_DIR` or `GIT_INDEX_FILE` would act on another repository.
- Sets, replacing any spelling of the name: `GIT_TERMINAL_PROMPT=0`,
  `GIT_PAGER=cat`, `PAGER=cat`, `GIT_EDITOR=:`, `SSH_ASKPASS_REQUIRE=force`,
  `LC_ALL=en_US.UTF-8`, `LANGUAGE=en`, `NoDefaultCurrentDirectoryInExePath=1`.

Everything else stays, so Git Credential Manager can open its own window and find
its store. `SSH_ASKPASS_REQUIRE=force` stops ssh from asking in the hidden console,
where nobody could answer; a key in an agent still works. English output is needed
by `explain_git_failure` only.

### 4.2 Order, limits and stale results

- One `std::jthread`, started by the first `refresh`, `show_*` or `start`. The mutex
  guards the requests and the snapshot pointer and is never held while git runs.
- Work waits in slots, not in a queue: one action, one wanted diff, one wanted
  commit, one refresh (`full` replaces `poll`). A newer diff or commit request
  replaces the older one and stops its running read.
- Order: action; a refresh while `state` is `unknown`; diff; commit; other refresh.
- `start` publishes `running`, `running_action` and `cancellable` before it returns,
  then stops a running read. That read is repeated later.
- After every action, also a failed one, a full refresh follows. `running` becomes 0
  and `last` is set **in the same snapshot** as the new lists. So nobody can act
  on lists from before the action.
- `set_workspace` starts a new generation and publishes an empty snapshot with state
  `unknown`, or `no_workspace` for an empty path. It stops reads and network
  commands. A local mutation or commit of the old workspace runs to its end
  first. Nothing of an older generation is ever published.
- `cancel()` works for `fetch`, `push`, `commit` and the fetch half of `pull`, also
  while they are still waiting to run.
  `cancellable` turns false when `merge` starts.
- Destructor: stops reads and network commands at once, gives a local mutation or
  commit `exit_grace` to end, then stops it. `run_process` ends all descendants.
  An action still waiting is dropped.
- Limits: `read` per read, `local` for init, stage, unstage, discard, branch
  commands and merge, `commit` for commit (hooks and signing), `network` for fetch
  and push. All are `total_timeout`; there is no idle limit, as git is silent.

### 4.3 Refresh

A **full** refresh runs discover, status, branches, remotes, history, then the
wanted diff. A **poll** runs status and the wanted diff, and becomes full if state is
not `ready` or if `oid`, `branch`, `upstream`, `upstream_gone`, `ahead` or `behind`
changed. A new version is published only if something other than `refresh_ms`
changed; `refreshing` counts as a change.

Discover results:

| Result | State | `detail` |
|---|---|---|
| success | `ready` | |
| stderr has `not a git repository (or any` | `not_repository` | |
| stderr has `detected dubious ownership` | `untrusted` | `Git does not trust this folder because another user owns it.` |
| stderr has `must be run in a work tree` | `unsupported` | `This folder is a bare repository or inside a .git folder.` |
| start failed | `error` | `Could not start git: <reason>` |
| anything else | `error` | stderr without passwords |

`fix_command` is the trimmed stderr line that contains
`git config --global --add safe.directory`. The Nexus never changes that setting.

A failed or timed out status, branches, remotes or history read keeps the old lists
and sets `refresh_error`: `Could not read the repository: <first stderr line>`, or
`Reading the repository took too long.`, or, if status is over 32 MiB,
`Too many changed files to show.` The next success clears it. If there are no older
lists, the same text goes into `detail` with state `error`.

`progress` comes from the git dir of discover, first match: `rebase-merge` or
`rebase-apply` exists: rebase; `MERGE_HEAD`: merge; `CHERRY_PICK_HEAD`: cherry_pick;
`REVERT_HEAD`: revert. It is read in polls too. In a linked worktree that folder
belongs to the worktree, so it needs no special case.

A diff that fails sets `GitDiffView::error` to `Could not read the diff: <first
stderr line>`. While a diff is reloaded for the same request, the old one stays and
`loading` stays false. If the file no longer has that change, the diff is empty.

### 4.4 Checks before an action

A fresh status is read first for these ops. A failed check ends the action without
a mutation:

| Op | Check | Error kind |
|---|---|---|
| stage_all, unstage_all | no conflicted file; `add -A` would mark it resolved | conflicts |
| commit | no conflicted file | conflicts |
| commit | something staged, or `progress` is merge | nothing_staged |
| commit, pull, push | `status.branch` equals `action.branch` | changed |
| discard, tracked | the file's unstaged change is modified, deleted or type_changed, it has no conflict and is no submodule | changed |
| discard, untracked | the file is still listed as untracked and does not end in `/` | changed |

**Discard rules.** `untracked == false` never deletes an untracked file.
`untracked == true` deletes exactly one file with `DeleteFileW` on the `\\?\` form
of `root / path`. `git clean` is not used: given a name that has just become a
folder, it would delete files the user was never shown. A file that git reports as
`.A` (intent to add) cannot be discarded: `git restore` **empties** it.

**Push target.** Uses the read in section 3.

1. The upstream remote is `.`: refuse with
   `This branch tracks a local branch. Push it in the Terminal tab.`
2. The remote is `action.remote` if set, else the push remote, else the only
   remote, else `origin` if it exists. If none, refuse with `Choose a remote.` A
   remote that is not in `remotes` is refused with the same text.
3. The upstream is on that remote but its ref is not `refs/heads/<branch>`: refuse
   with `This branch tracks <upstream>, which has another name. Push it in the
   Terminal tab.`
4. No upstream: `set_upstream = true`.

These refusals have kind `invalid`.

### 4.5 index.lock

If a stage, unstage or tracked discard fails with stderr that contains `index.lock`
and `File exists`, it is repeated after each delay of `limits.lock_retries`. Other
ops are not repeated, as hooks may have run. The Nexus never deletes the lock.
Reads cannot take it.

## 5. Error strings

`start` refuses, first match:

| When | Text |
|---|---|
| an action is waiting or running | `Another git command is running.` |
| no workspace | `Choose a workspace folder.` |
| init, and state is not `not_repository` | `This folder cannot be initialized.` |
| other op, and state is not `ready` | `There is no git repository here.` |
| bad path | `That file is not in the repository.` |
| bad branch name | `That is not a valid branch name.` |
| blank commit message | `Enter a commit message.` |
| bad remote | `Choose a remote.` |
| pull or push, and `branch` is empty | `Switch to a branch first.` |

The last five come from `check_git_action`.

`explain_git_failure`, first match in stderr and stdout together:

| Match | Kind | Text |
|---|---|---|
| reason `cancelled` | cancelled | `Cancelled.` |
| reason `total_timeout` or `idle_timeout` | timed_out | `Git took too long and was stopped.` |
| reason `start_failed` | failed | `Could not start git.`; detail is the reason |
| `index.lock` and `File exists` | locked | `Another git process is using this repository. Try again in a moment.` |
| `Please tell me who you are`, `empty ident name`, `unable to auto-detect email address` | missing_identity | `Git does not know your name and email. Set them in the Terminal tab, then commit again.` |
| push, and `[rejected]` | rejected | `The remote has commits you do not have. Pull first, then push again.` |
| push, and `[remote rejected]` | rejected | `The remote refused the push.` |
| `Not possible to fast-forward` | not_fast_forward | `Your branch and its upstream have both changed. Merge or rebase in the Terminal tab.` |
| `would be overwritten by` | would_overwrite | `Your local changes would be overwritten. Commit or discard them first.` |
| `Authentication failed`, `could not read Username`, `could not read Password`, `terminal prompts disabled`, `Permission denied (`, `Host key verification failed` | authentication | `Could not sign in to the remote. Check your credentials in the Terminal tab.` |
| `unmerged files`, `unresolved conflict`, `while merging` | conflicts | `Finish the merge first.` |
| anything else | failed | `Git could not <verb>.` |

Verbs by op, in enum order: `initialize the repository`, `stage the file`, `stage the
files`, `unstage the file`, `unstage the files`, `discard the changes`, `commit`,
`create the branch`, `switch branches`, `fetch`, `pull`, `push`.

`detail` is stderr, or stdout if stderr is blank, trimmed. For `[remote rejected]`
both are joined, stdout first. In all texts from git the user part of a URL is
removed: `https://name:token@host/x` becomes `https://host/x`.

Errors of the checks in 4.4:

| Kind | Text |
|---|---|
| conflicts | `Resolve the conflicts first.` |
| nothing_staged | `Stage a file first.` |
| changed, branch | `The branch has changed. Check it and try again.` |
| changed, file | `The file has changed. Check it and try again.` |
| failed, delete | `Could not delete the file.`; detail is the Windows error |

## 6. Model rules

**Rows.** By section, then in git's order. A file with a staged and an unstaged
change has a row in both. `letter` is that of the row's side.

| Section | Stage | Unstage | Discard |
|---|---|---|---|
| conflicts | yes | no | no |
| staged | no | yes | no |
| changes | yes | no | only modified, deleted, type_changed, and no submodule |
| untracked | yes | no | yes |

An untracked path that ends in `/` is a nested repository: nothing is allowed, and
`diff_request` is nullopt. Its `name` keeps the `/`. `old_path` is set on a row only
if its own side is renamed or copied. For a copy, stage and unstage actions leave
`old_path` empty. `name` and `folder` go through `git_display_text`.

`diff_request`: staged rows use `staged`, untracked `untracked`, others `unstaged`.

`keep_selection`: the same section and path; else the row at `old_index` if it is in
the same section; else the last row of that section; else the same path in another
section; else row 0. So staging a file moves on to the next one.

**Discard prompts.** `<path>` is display text.

| Row | Title | Text | Button |
|---|---|---|---|
| tracked | `Discard changes?` | `Discard the unstaged changes in <path>? This cannot be undone.` | `Discard` |
| tracked, also staged | same | the same, then ` The staged changes are kept.` | `Discard` |
| untracked | `Delete untracked file?` | `<path> is not in git. Delete it from disk? This cannot be undone.` | `Delete file` |

**Blocks.** For every action, `running != 0` gives `Wait for the current git command.`
Then the first match:

- stage_all: a conflict: `Resolve the conflicts first.`; nothing unstaged or
  untracked: `Nothing to stage.`
- unstage_all: a conflict: as above; nothing staged: `Nothing is staged.`
- commit: a conflict; progress is rebase, cherry_pick or revert:
  `Finish the <rebase|cherry-pick|revert> in the Terminal tab first.`; nothing
  staged and no merge: `Stage a file first.`; blank message: `Enter a commit message.`
- create_branch: progress is not none: `Finish the <merge|...> first.`
- switch_branch: `run_active`: `A run is active.`; progress as for create_branch.
- fetch: no remote: `This repository has no remote.`
- pull: `run_active`; no branch: `Switch to a branch first.`; no oid: `There is no
  commit yet.`; no upstream or gone: `This branch has no upstream.`; progress as
  for create_branch.
- push: no branch, no oid, no remote, with the same texts as above; upstream present, not gone and `ahead == 0`:
  `Nothing to push.`

Switch and pull rewrite files under working agents, so they wait for the run, as the
workspace picker does. The other actions stay available during a run.

**Empty states**, first match:

| State | Title | Detail | Button |
|---|---|---|---|
| demo | `Source Control is unavailable in demo` | | |
| no_workspace | `Choose a workspace folder` | `Pick one in the Command panel.` | |
| unknown | `Reading the repository...` | | |
| git_missing | `Git was not found` | `Install Git for Windows, then restart The Nexus.` | `Try again` |
| not_repository | `This folder is not a git repository` | the workspace path | `Initialize repository` |
| untrusted | `Git does not trust this folder` | `detail` | `Copy command`, or none without `fix_command` |
| unsupported | `This repository has no files to show` | `detail` | |
| error | `Could not read the repository` | `detail` | `Try again` |

**Labels.**

- `branch_label`: the branch; detached: `Detached at <first 7 of oid>`.
- `sync_label`, first match: detached: ``; no oid: `No commits yet`; no upstream: `Not
  published`; gone: `Upstream is gone`; `Up to date`; else `2 ahead`, `1 behind` or
  `2 ahead, 1 behind`.
- `push_label`: `Publish` without upstream or if it is gone, else `Push`.
- `busy_label` by op: `Initializing...`, `Staging...`, `Staging...`, `Unstaging...`,
  `Unstaging...`, `Discarding...`, `Committing...`, `Creating branch...`,
  `Switching branch...`, `Fetching...`, `Pulling...`, `Pushing...`
- `done_label`: init `Repository created.`; commit `Committed.`; create_branch
  `Created <name>.`; switch_branch `Switched to <name>.`; fetch `Fetched.`; pull
  `Pulled.`; push `Pushed.`; others empty.
- `progress_notice`: merge `A merge is in progress. Resolve the conflicts, stage the
  files, then commit.`; others `A <rebase|cherry-pick|revert> is in progress. Finish
  it in the Terminal tab.`

**Poll.** Due if visible, not refreshing, `running == 0`, state not `no_workspace`, and
`idle_ms >= max(kPollMs, 10 * refresh_ms)`. A slow repository is so polled less.

**Tab state**, as {open, docked_in_centre, dock_pending, focus_pending}:

| Call | Result |
|---|---|
| start, demo | all false |
| start, saved_place | {true, false, false, false} |
| start, no saved place | {true, false, true, false} |
| reset, demo and closed | all false |
| reset, otherwise | {true, unchanged, true, false} |

## 7. The window

### 7.1 Centre node and saved layouts

- Panels keeps `EditorTabState source_control_state_` beside `editor_state_` and
  runs the same begin, dock, draw, focus, observe sequence for it.
- `saved_place` is `ImGui::FindWindowSettingsByID(ImHashStr("Source Control"))`
  being non-null in the first `draw`. So a place the user chose in an earlier session
  is kept, and an older `layout.ini` gets the new tab in the centre.
- `dock_layout` also docks "Source Control" in the centre, after "Code Editor".
- Reset panel layout opens the tab again behind Floor, also if it was closed. An open
  Code Editor still comes to the front, as today.
- When the tab was docked without focus, by start or reset, and the Code Editor is
  closed, the block that ends with `SetWindowFocus("Command")` first calls
  `SetWindowFocus("Floor")`. Begin the window with
  `ImGuiWindowFlags_NoFocusOnAppearing` unless `focus` is set.
- The tab bar shows if either frame has `show_tab_bar`. `centre_has_other_window`
  ignores this window too. With both tools closed the bar hides, as today.
- View menu: `Code Editor`, then `Source Control`, which calls
  `request_editor_open(source_control_state_)`. In demo it opens the window with its
  demo text.
- Open or closed is not saved. Each start opens it.
- The close button closes at once. The service, message and a running action stay.
- `commit_workspace` calls `set_workspace` next to `tools_.set_workspace`; so does the
  constructor. A new workspace clears the message, selection and open prompts.

### 7.2 Layout

Sizes are at 100% and go through `px()`. The centre is about 710 x 490 inside at
1280x720 and about 1250 x 810 at 1920x1080.

```
[main v]  2 ahead, 1 behind                    [Fetch] [Pull] [Push] [Refresh]
 notice strip, only if there is something to say                [Details] [x]
+- Changes | History -----+--------------------------------------------------+
| [Stage all][Unstage all]| src/app/panels.cpp   +12 -3   [Stage] [Discard]  |
| STAGED 1                | @@ -10,6 +10,8 @@                                 |
|  M theme.h  src/app  [-]|  10  10   context                                |
| CHANGES 2               |      11  +added                                  |
|  M panels.cpp src/app[+]|  11      -removed                                |
| UNTRACKED 1             |                                                  |
|  ? notes.txt         [+]|                                                  |
|-------------------------|                                                  |
| message                 |                                                  |
| [Commit]                |                                                  |
+-------------------------+--------------------------------------------------+
```

- **Top row.** Branch button up to 180 wide, cut with `fit_text`. Under 640 inner
  width the sync text moves to its tooltip. If the workspace is a subfolder, the
  branch tooltip says `Repository: <root>. The workspace is a subfolder; all changes
  of the repository are shown.`
- **Left column.** `clamp(0.38 * width, 250, 380)`. The message field is 3 lines at
  1280x720 and 5 when the inner height is 700 or more. The list takes the rest and
  scrolls. Empty sections are hidden. With no rows: `No changes`.
- **File row.** Letter, name, then folder in `ivory_shade` cut to fit. Hover shows the
  full path, and `old -> new` for a rename. One small button at the right: `+` with
  tooltip `Stage` (`Mark resolved` for a conflict), or `-` with `Unstage`.
- **Colours.** Letters: added and untracked `success`, modified, renamed, copied and
  type `gold`, deleted and conflicted `error`. Diff: added `success`, removed `error`,
  with a fill at 10% alpha; hunk `cyan`; file and meta `ivory_shade`. The marker `+`
  or `-` is always drawn, so colour is not the only sign.
- **Diff pane.** Mono font, two line number columns, horizontal scrolling,
  `ImGuiListClipper`. The clipper and the caps keep a frame cheap. `Copy diff` is
  in the context menu. A changed line that ended in `\r\n` shows a dim `CR` only if the
  diff also has a changed line without one.
  Texts: nothing selected `Select a file to see its changes`; loading `Reading the
  diff...`; binary `Binary file. Its contents are not shown.`; no lines `No text
  changes`; truncated, as last line `The diff is too large. Only the first part is
  shown.`; nested repository `This folder is another git repository.`
- **History.** The left column lists commits: subject, then short id, author and date.
  The right pane shows the message, author, email, date and full id with `Copy id`,
  then the diff against the first parent in the same diff view. No commits: `No
  commits yet`. The commit box belongs to Changes only.
- **Branch popup.** A `New branch` field with `Create`, then the local branches with
  the current one marked. A branch checked out in another worktree is disabled with
  `Checked out in <path>`. A blocked action is disabled with its reason. `Create`
  shows `That is not a valid branch name.` below the field while the text is not empty
  and not valid. The branch starts at HEAD and keeps the local changes.
- **Publish.** With several remotes, the button opens a popup that lists them, `origin`
  first. The chosen one goes into `remote`. With one it runs directly.
- **Untracked over the limit.** Last row: `<n> more untracked files are not shown.`

Labels from git are drawn as text with a separate `PushID`, never used as an ImGui
label, because names may contain `##`.

### 7.3 Notice strip

One line, first match: action error in `error`, with `Details` that unfolds `detail` in
a scrolling mono box of at most 120 high; `busy_label` with a `Cancel` button if
`cancellable`; `refresh_error`; `progress_notice`; `done_label` in `success` for 4 s;
`A run is active. Agents may change these files.` in `ivory_shade`. `x` dismisses an
error; the next `start` clears it too. While busy the lists stay readable.

For `missing_identity` the strip also has `Copy commands`, which copies:

```
git config --global user.name "Your Name"
git config --global user.email "you@example.com"
```

### 7.4 Commit field

Multi-line, hint `Commit message`. The field is read-only while a commit runs. The view
keeps the id from `start`; when `last.id` equals it and `ok`, the text is cleared. On
any failure it stays. The button is `Commit`; its tooltip is the block or
`Ctrl+Enter`.

### 7.5 Keyboard

| Key | Does |
|---|---|
| Up, Down in a list | moves and selects, which loads the diff or commit |
| S, U | stages, unstages the selected row |
| Delete | opens the discard prompt |
| Ctrl+Enter in the message field | commits |
| F5 | refreshes |
| Escape | closes a popup; in a prompt it means Cancel |
| Tab | top row, list, message, Commit, diff |

Single letters and Delete work only while the file list has the focus and no text field
is active. The discard prompt is modal and starts on `Cancel`. It keeps the row it was
opened for, whatever a refresh does.

### 7.6 When the view asks for a refresh

Full: the window becomes visible (first frame, tab shown again), a workspace change
while visible, F5 and `Refresh`, `Try again`. The service does it after each action. Poll:
when `poll_due`. Hidden or minimized: nothing. `show_diff` and `show_commit` are called
only when the selection changes. A hidden History tab wants no commit.

Open Code Editor buffers are not reloaded by a switch, pull or discard. Its existing
check, `File changed on disk`, prevents a save over the new contents.

## 8. Edge cases

| Case | Behaviour |
|---|---|
| Unborn branch | `No commits yet`; stage, unstage and commit work; no history; Push and Pull blocked |
| Detached HEAD | `Detached at abc1234`; commit allowed; Pull and Push blocked; New branch keeps the commits |
| Rename | one staged row `R`; unstage passes both paths |
| Deleted file | stage records it, discard brings it back |
| Unicode, spaces, brackets, first `-` | plain names everywhere |
| Binary or huge file | text instead of a diff; git is stopped after 2 MiB |
| No name or email | commit fails, message stays, commands can be copied |
| Rejected push | says to pull first; nothing is forced |
| Diverged pull | fetched commits stay, no file changes, says to merge or rebase |
| Linked worktree | works as a repository; its own merge state |
| Broken worktree link | state `error`, no Initialize button |
| Merge in progress | conflicts can be marked resolved; commit allowed with nothing staged |
| Agent holds index.lock | three retries, then `locked`; the user can try again |
| Stale index.lock | same; `Details` shows the path and git's advice |
| Closed during a commit | up to 3 s to finish |

## 9. Work

**Core, `t4`.** Owns `src/core/nexus/git.h`, `git_service.h`, `src/core/git.cpp`,
`git_service.cpp`, and the one field in `process.h` with its use in `process.cpp`.
Sections 2.1 to 2.3, 3, 4, 5. CMake finds the files itself.

**App, `t5`.** Owns `src/app/source_control_model.h/.cpp`,
`source_control_view.h/.cpp`, changes in `panels.h/.cpp`, and `CMakeLists.txt`: the
model pair in `nexus_ui`, the view pair in `nexus`. Sections 2.4, 2.5, 6, 7.

**Tests, `t3`.** `tests/test_git.cpp` (pure), `tests/test_git_service.cpp`,
`tests/test_source_control_model.cpp`, one case in `tests/test_process.cpp`,
`tests/fakes/fake_git.cpp`, and `tests/nexus-source-control-smoke.md` for the manual
checks. Service tests use the installed git with temporary repositories and bare
repositories on disk as remotes, never the network. They set `GIT_CONFIG_GLOBAL`,
`GIT_CONFIG_NOSYSTEM=1` and `GIT_CEILING_DIRECTORIES` in `vars`, so the user's
settings have no part. `fake_git` is passed as `exe` for hangs and call logs; its
own variables must not start with `GIT_`, as those are removed. Each test
executable has 60 s.

**Order.** All three can start at once from the headers in section 2. The app links
once core exists. Behaviour that changes: the centre tab bar is now visible by default
outside demo mode, and Reset panel layout opens Source Control. Nothing else.

## 10. Acceptance checks

**Automated core**

1. `on_bytes` gets `a\r\n\n\0b` from a child unchanged; `on_line` is not called. Without
   `on_bytes` the existing process tests pass.
2. Status `# branch.oid (initial)␀# branch.head main␀? ü b.txt␀`: empty oid, branch
   `main`, one untracked `ü b.txt`, `upstream_gone` false.
3. Status `2 RM N... 100644 100644 100644 <h> <h> R100 t 2.txt␀t.txt␀` after its headers:
   path `t 2.txt`, old_path `t.txt`, staged renamed, unstaged modified.
4. Status `u UU`, `(detached)`, an upstream without `branch.ab`, and 5,001 untracked
   files (5,000 kept, total 5,001) parse as in 2.2. Empty or cut input returns false.
5. Diff with a removed line `-- x` gives `removed` with text `-- x`; a `+a\r` line gives
   `a` and `carriage_return`; `@@ -1 +1,2 @@` numbers lines from 1; `\ No newline` is
   meta; `Binary files` sets `binary`; a `@@@ -1,2 -1,2 +1,6 @@@` hunk reads as in 2.2.
6. 20,001 changed lines give 20,000 and `truncated`; a 10,000 byte line gives at most
   4,096 bytes ending in `...`.
7. Arguments of every row of section 3 are exact, `git_global_args` included.
8. `valid_git_branch_name`: true for `main`, `feat/ü-1`; false for ``, `-x`, `HEAD`, `@`,
   `a b`, `a..b`, `a/`, `/a`, `a//b`, `.a`, `a/.b`, `a.lock`, `a.`, `@{-1}`, `a~1`.
9. `find_git` skips relative, quoted-and-missing and workspace entries and accepts
   `Path` as name. `git_environment` drops `GIT_DIR` and `git_index_file`, keeps
   `GIT_SSH_COMMAND` and `USERPROFILE`, and sets the eight values.
10. Every row of the failure table; `https://u:t@h/x` in stderr gives `https://h/x`.
11. States: empty path `no_workspace`; missing exe `git_missing`; plain folder
    `not_repository`, then init gives `ready`; bare repository `unsupported`; with
    `fake_git` printing git's ownership error, `untrusted` and the exact `fix_command`.
12. Unborn repository: stage, unstage and stage_all of `a b.txt`, `ü.txt`, `[x].txt` with
    `x.txt` beside it; staging `[x].txt` stages only that file.
13. Commit with message `# héad\n\nbody`: history has subject `# héad`, details have the
    whole message, `last.ok`, status empty. Nothing staged: `nothing_staged`.
14. Tracked discard restores the index version and keeps staged changes. Discard with
    `untracked == false` on an untracked file: `changed`, file still there. With true:
    only that file is gone. Path replaced by a folder: `changed`, contents intact.
    Intent-to-add file: `changed`, contents intact.
15. With a conflict: stage_all, unstage_all and commit give `conflicts` and change
    nothing; stage of the file resolves it; commit then ends the merge.
16. Create, switch and detached state. Switch over local changes: `would_overwrite`, file
    intact.
17. First push sets the upstream; a second repository pushes; push gives `rejected`; pull
    fast-forwards; with commits on both sides pull gives `not_fast_forward`, files intact.
18. A branch that tracks `origin/main` under another name is refused by push and the
    remote is unchanged.
19. `index.lock` present: stage gives `locked`, and the lock is still there. Lock removed
    during the retries: stage succeeds.
20. No identity: `missing_identity`.
21. A second `start` while one runs is refused with `Another git command is running.` The
    fake's log never shows two processes at once.
22. `set_workspace` during a slow status: no snapshot ever has lists of the old
    repository. `cancel()` ends a hanging fetch with `cancelled`. The destructor returns
    within 1 s with a hanging fetch and after `exit_grace` with a hanging commit; no
    child is left.
23. Workspace in a subfolder: `root` is the top folder and changes outside the subfolder
    are listed. Linked worktree: `ready` with its own branch.
24. Untracked, staged, unstaged and empty-file diffs; a 5 MiB text file is `truncated`; a
    binary file is `binary`. A poll with no change after it publishes the same lists.
25. A 40 KiB commit message succeeds.

**Automated model**

26. Rows, sections, letters and permissions for each table row of section 6, a file in
    two sections, a nested repository and `.A`.
27. `keep_selection`: staging the first of two changed files selects the second; staging
    the last one selects the one before; an empty list gives nullopt.
28. Discard prompts have the exact texts; the untracked one names the path.
29. Each reason in Blocks, in its order; everything else gives "".
30. Empty states, labels, `Publish` and `Push` as in the tables.
31. `poll_due`: false at 4,999 ms, true at 5,000; with `refresh_ms` 2,000 false at
    19,999; false while hidden, refreshing or running.
32. Tab states of section 6; the existing editor tab tests pass unchanged.

**Manual desktop** (evidence: screenshots or a note in the smoke file)

33. First start with an old `layout.ini`: Floor in front, Source Control beside it. Move
    the tab elsewhere and restart: it stays there.
34. Close it, reopen it from View, reset the layout: it is behind Floor.
35. 1280x720 and 1920x1080, at 100% and 150%: nothing overlaps or is cut without a
    tooltip.
36. Keyboard only: select, stage, write, commit, discard with the prompt on Cancel.
37. Typing S, U or Delete in the message field only edits text.
38. Demo mode: tab closed; opened from View it shows the demo text; no `git.exe` starts.
39. Fetch from a private https remote opens the credential window, or fails with the
    sign-in text; the window keeps drawing. Cancel works. The same for ssh with an
    unknown host: it fails and does not hang.
40. While an agent run edits files the list follows within about 5 s, the selection
    stays, and Pull and Switch say `A run is active.`

## 11. Evidence and limits

Run with git 2.43 on Windows while designing: all status, branch, log, show, diff,
stage, reset, commit, switch, fetch, merge and push forms above. The
full global argument list was used for the local forms except switch, merge and log;
the others ran with a shorter list. Also seen: intent-to-add emptied by `restore`; error texts for a rejected
push, diverged merge, overwritten files, missing identity, dubious ownership, bare
repository and unmerged commit.

Not run: https or ssh sign-in, `SSH_ASKPASS_REQUIRE` with ssh, and any
application code. Checks 7, 38 and 39 cover them.

No open questions for the user.
