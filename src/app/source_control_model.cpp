#include <app/source_control_model.h>

#include <algorithm>
#include <iterator>

#include <nexus/config.h>

namespace nexus::app {
namespace {

const char* const kWait = "Wait for the current git command.";
const char* const kConflict = "Resolve the conflicts first.";

char letter_of(GitChange change) {
  switch (change) {
    case GitChange::added: return 'A';
    case GitChange::deleted: return 'D';
    case GitChange::renamed: return 'R';
    case GitChange::copied: return 'C';
    case GitChange::type_changed: return 'T';
    default: return 'M';
  }
}

bool nested_repository(const GitFile& file) { return file.untracked && file.path.ends_with('/'); }

bool moved(GitChange change) { return change == GitChange::renamed || change == GitChange::copied; }

FileRow make_row(const GitFile& file, FileSection section, GitChange change) {
  FileRow row;
  row.section = section;
  row.path = file.path;
  if (moved(change)) row.old_path = file.old_path;
  // The final '/' of a nested repository belongs to its name.
  const std::size_t from = file.path.ends_with('/') && file.path.size() > 1 ? file.path.size() - 2
                                                                            : std::string::npos;
  const std::size_t slash = file.path.rfind('/', from);
  const std::string_view path = file.path;
  row.name = git_display_text(slash == path.npos ? path : path.substr(slash + 1));
  if (slash != path.npos) row.folder = git_display_text(path.substr(0, slash));
  row.letter = letter_of(change);
  return row;
}

const char* progress_name(GitProgress progress) {
  switch (progress) {
    case GitProgress::merge: return "merge";
    case GitProgress::rebase: return "rebase";
    case GitProgress::cherry_pick: return "cherry-pick";
    case GitProgress::revert: return "revert";
    case GitProgress::none: break;
  }
  return "";
}

bool blank(std::string_view text) { return text.find_first_not_of(" \t\r\n\v\f") == text.npos; }

GitAction file_action(GitOp op, const FileRow& row) {
  GitAction action;
  action.op = op;
  action.path = row.path;
  if (row.letter != 'C') action.old_path = row.old_path;   // the source of a copy did not change
  return action;
}

}  // namespace

EditorTabState source_control_start(bool demo, bool saved_place) {
  EditorTabState state;
  state.open = !demo;
  state.dock_pending = !demo && !saved_place;
  return state;
}

EditorTabState source_control_reset(bool demo, const EditorTabState& state) {
  if (demo && !state.open) return {};
  return {true, state.docked_in_centre, true, false};
}

std::vector<FileRow> source_control_rows(const GitStatus& status) {
  std::vector<FileRow> conflicts, staged, changes, untracked;
  for (const GitFile& file : status.files) {
    if (file.conflicted) {
      FileRow row = make_row(file, FileSection::conflicts, GitChange::none);
      row.letter = '!';
      row.can_stage = true;
      conflicts.push_back(std::move(row));
    } else if (file.untracked) {
      FileRow row = make_row(file, FileSection::untracked, GitChange::none);
      row.letter = '?';
      row.can_stage = row.can_discard = !nested_repository(file);
      untracked.push_back(std::move(row));
    } else {
      if (file.staged != GitChange::none) {
        FileRow row = make_row(file, FileSection::staged, file.staged);
        row.can_unstage = true;
        staged.push_back(std::move(row));
      }
      if (file.unstaged != GitChange::none) {
        FileRow row = make_row(file, FileSection::changes, file.unstaged);
        row.can_stage = true;
        row.can_discard = !file.submodule && (file.unstaged == GitChange::modified ||
                                              file.unstaged == GitChange::deleted ||
                                              file.unstaged == GitChange::type_changed);
        changes.push_back(std::move(row));
      }
    }
  }
  std::vector<FileRow> rows = std::move(conflicts);
  for (std::vector<FileRow>* part : {&staged, &changes, &untracked}) {
    std::ranges::move(*part, std::back_inserter(rows));
  }
  return rows;
}

const char* section_title(FileSection section) {
  switch (section) {
    case FileSection::conflicts: return "CONFLICTS";
    case FileSection::staged: return "STAGED";
    case FileSection::changes: return "CHANGES";
    case FileSection::untracked: return "UNTRACKED";
  }
  return "";
}

std::optional<std::size_t> keep_selection(const std::vector<FileRow>& now, const FileRow& selected,
                                          std::size_t old_index) {
  if (now.empty()) return std::nullopt;
  std::optional<std::size_t> last_of_section, same_path;
  for (std::size_t i = 0; i < now.size(); ++i) {
    const bool section = now[i].section == selected.section, path = now[i].path == selected.path;
    if (section && path) return i;
    if (section) last_of_section = i;
    if (path && !same_path) same_path = i;
  }
  if (old_index < now.size() && now[old_index].section == selected.section) return old_index;
  if (last_of_section) return last_of_section;
  return same_path.value_or(0);
}

std::optional<DiffRequest> diff_request(const FileRow& row) {
  if (row.section == FileSection::untracked && row.path.ends_with('/')) return std::nullopt;
  const DiffSide side = row.section == FileSection::staged      ? DiffSide::staged
                        : row.section == FileSection::untracked ? DiffSide::untracked
                                                                : DiffSide::unstaged;
  return DiffRequest{row.path, row.old_path, side};
}

GitAction stage_action(const FileRow& row) { return file_action(GitOp::stage, row); }
GitAction unstage_action(const FileRow& row) { return file_action(GitOp::unstage, row); }

GitAction discard_action(const FileRow& row) {
  GitAction action;
  action.op = GitOp::discard;
  action.path = row.path;
  action.untracked = row.section == FileSection::untracked;
  return action;
}

DiscardPrompt discard_prompt(const FileRow& row, const GitStatus& status) {
  const std::string path = git_display_text(row.path);
  if (row.section == FileSection::untracked) {
    return {"Delete untracked file?",
            path + " is not in git. Delete it from disk? This cannot be undone.", "Delete file"};
  }
  const bool also_staged = std::ranges::any_of(status.files, [&](const GitFile& file) {
    return file.path == row.path && !file.untracked && file.staged != GitChange::none;
  });
  return {"Discard changes?",
          "Discard the unstaged changes in " + path + "? This cannot be undone." +
              (also_staged ? " The staged changes are kept." : ""),
          "Discard"};
}

GitAction create_tag_action(const GitSnapshot& snapshot, std::string name) {
  GitAction action;
  action.op = GitOp::create_tag;
  action.text = std::move(name);
  action.oid = snapshot.status.oid;
  return action;
}

GitAction push_tag_action(const GitTag& tag, std::string remote) {
  GitAction action;
  action.op = GitOp::push_tag;
  action.text = tag.name;
  action.oid = tag.oid;
  action.remote = std::move(remote);
  return action;
}

DiscardPrompt push_tag_prompt(const GitTag& tag, const std::string& remote) {
  const auto name = git_display_text(tag.name);
  return {"Push tag " + name + "?",
          "This sends " + name + " (commit " + git_display_text(tag.commit.substr(0, 7)) +
              ") to " + git_display_text(remote) + ". " +
              (is_version_tag(tag.name)
                   ? "It can start a release build that publishes files, and a published tag should not be changed."
                   : "A published tag should not be changed."),
          "Push tag"};
}

ActionBlocks action_blocks(const GitSnapshot& snap, bool run_active, std::string_view message) {
  ActionBlocks blocks;
  if (snap.running != 0) {
    for (std::string* text : {&blocks.stage_all, &blocks.unstage_all, &blocks.commit,
                              &blocks.create_branch, &blocks.switch_branch, &blocks.fetch,
                              &blocks.pull, &blocks.push, &blocks.create_tag, &blocks.push_tag}) {
      *text = kWait;
    }
    return blocks;
  }
  const GitStatus& status = snap.status;
  bool conflict = false, staged = false, unstaged = status.untracked_total > 0;
  for (const GitFile& file : status.files) {
    conflict |= file.conflicted;
    staged |= file.staged != GitChange::none;
    unstaged |= file.untracked || file.unstaged != GitChange::none;
  }
  const bool merging = snap.progress == GitProgress::merge;
  const std::string unfinished =
      snap.progress == GitProgress::none ? "" : std::string("Finish the ") + progress_name(snap.progress);

  if (conflict) blocks.stage_all = blocks.unstage_all = blocks.commit = kConflict;
  else {
    if (!unstaged) blocks.stage_all = "Nothing to stage.";
    if (!staged) blocks.unstage_all = "Nothing is staged.";
    if (!unfinished.empty() && !merging) blocks.commit = unfinished + " in the Terminal tab first.";
    else if (!staged && !merging) blocks.commit = "Stage a file first.";
    else if (blank(message)) blocks.commit = "Enter a commit message.";
  }

  if (!unfinished.empty()) blocks.create_branch = unfinished + " first.";
  blocks.switch_branch = run_active ? "A run is active." : blocks.create_branch;

  const char* const no_remote = "This repository has no remote.";
  if (snap.remotes.empty()) blocks.fetch = blocks.push_tag = no_remote;
  if (status.oid.empty()) blocks.create_tag = "There is no commit yet.";

  std::string no_target;
  if (status.branch.empty()) no_target = "Switch to a branch first.";
  else if (status.oid.empty()) no_target = "There is no commit yet.";

  const bool upstream = !status.upstream.empty() && !status.upstream_gone;
  if (run_active) blocks.pull = "A run is active.";
  else if (!no_target.empty()) blocks.pull = no_target;
  else if (!upstream) blocks.pull = "This branch has no upstream.";
  else blocks.pull = blocks.create_branch;

  if (!no_target.empty()) blocks.push = no_target;
  else if (snap.remotes.empty()) blocks.push = no_remote;
  else if (upstream && status.ahead == 0) blocks.push = "Nothing to push.";
  return blocks;
}

std::optional<EmptyState> empty_state(const GitSnapshot& snap, bool demo) {
  if (demo) return EmptyState{"Source Control is unavailable in demo", "", ""};
  switch (snap.state) {
    case GitRepoState::no_workspace:
      return EmptyState{"Choose a workspace folder", "Pick one in the Command panel.", ""};
    case GitRepoState::unknown: return EmptyState{"Reading the repository...", "", ""};
    case GitRepoState::git_missing:
#ifdef _WIN32
      return EmptyState{"Git was not found", "Install Git for Windows, then restart The Nexus.", "Try again"};
#else
      return EmptyState{"Git was not found", "Install git, then restart The Nexus.", "Try again"};
#endif
    case GitRepoState::not_repository:
      return EmptyState{"This folder is not a git repository", path_to_utf8(snap.workspace),
                        "Initialize repository"};
    case GitRepoState::untrusted:
      return EmptyState{"Git does not trust this folder", snap.detail,
                        snap.fix_command.empty() ? "" : "Copy command"};
    case GitRepoState::unsupported:
      return EmptyState{"This repository has no files to show", snap.detail, ""};
    case GitRepoState::error:
      return EmptyState{"Could not read the repository", snap.detail, "Try again"};
    case GitRepoState::ready: break;
  }
  return std::nullopt;
}

std::string branch_label(const GitStatus& status) {
  return status.branch.empty() ? "Detached at " + status.oid.substr(0, 7) : git_display_text(status.branch);
}

std::string sync_label(const GitStatus& status) {
  if (status.branch.empty()) return "";
  if (status.oid.empty()) return "No commits yet";
  if (status.upstream.empty()) return "Not published";
  if (status.upstream_gone) return "Upstream is gone";
  if (status.ahead == 0 && status.behind == 0) return "Up to date";
  std::string text;
  if (status.ahead > 0) text = std::to_string(status.ahead) + " ahead";
  if (status.behind > 0) text += (text.empty() ? "" : ", ") + std::to_string(status.behind) + " behind";
  return text;
}

const char* push_label(const GitStatus& status) {
  return status.upstream.empty() || status.upstream_gone ? "Publish" : "Push";
}

std::string busy_label(const GitAction& action) {
  switch (action.op) {
    case GitOp::init: return "Initializing...";
    case GitOp::stage:
    case GitOp::stage_all: return "Staging...";
    case GitOp::unstage:
    case GitOp::unstage_all: return "Unstaging...";
    case GitOp::discard: return "Discarding...";
    case GitOp::commit: return "Committing...";
    case GitOp::create_branch: return "Creating branch...";
    case GitOp::switch_branch: return "Switching branch...";
    case GitOp::fetch: return "Fetching...";
    case GitOp::pull: return "Pulling...";
    case GitOp::push: return "Pushing...";
    case GitOp::create_tag: return "Creating tag...";
    case GitOp::push_tag: return "Pushing tag...";
  }
  return "";
}

std::string done_label(const GitAction& action) {
  switch (action.op) {
    case GitOp::init: return "Repository created.";
    case GitOp::commit: return "Committed.";
    case GitOp::create_branch: return "Created " + git_display_text(action.text) + ".";
    case GitOp::switch_branch: return "Switched to " + git_display_text(action.text) + ".";
    case GitOp::fetch: return "Fetched.";
    case GitOp::pull: return "Pulled.";
    case GitOp::push: return "Pushed.";
    case GitOp::create_tag: return "Created tag " + git_display_text(action.text) + ". It is not pushed yet.";
    case GitOp::push_tag: return "Pushed tag " + git_display_text(action.text) + " to " +
                                 git_display_text(action.remote) + ".";
    default: return "";
  }
}

std::string progress_notice(GitProgress progress) {
  if (progress == GitProgress::none) return "";
  if (progress == GitProgress::merge) {
    return "A merge is in progress. Resolve the conflicts, stage the files, then commit.";
  }
  return std::string("A ") + progress_name(progress) + " is in progress. Finish it in the Terminal tab.";
}

bool poll_due(const GitSnapshot& snap, bool visible, std::int64_t idle_ms) {
  return visible && !snap.refreshing && snap.running == 0 && snap.state != GitRepoState::no_workspace &&
         idle_ms >= std::max(kPollMs, 10 * snap.refresh_ms);
}

}  // namespace nexus::app
