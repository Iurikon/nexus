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

struct GitTag {
  std::string name, oid, commit;
  bool operator==(const GitTag&) const = default;
};
inline constexpr std::size_t kGitMaxTags = 1000;
bool parse_git_tags(std::string_view, std::vector<GitTag>& out);
bool valid_git_tag_name(std::string_view);
bool is_version_tag(std::string_view);
std::string suggested_git_tag(const std::vector<GitTag>&);

enum class GitOp {
  init, stage, stage_all, unstage, unstage_all, discard, commit,
  create_branch, switch_branch, fetch, pull, push, create_tag, push_tag
};

struct GitAction {
  GitOp op = GitOp::fetch;
  std::string path, old_path;            // stage, unstage, discard
  bool untracked = false;                // discard: the user confirmed deleting the file
  std::string text;                      // commit: message; create_branch, switch_branch: name
  std::string branch;                    // commit, pull, push: the branch the user saw, "" if detached
  std::string remote;                    // push: "" lets the service choose
  bool set_upstream = false;             // push: filled in by the service
  std::string oid;                       // the confirmed commit or tag object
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
  not_fast_forward, would_overwrite, authentication, timed_out, cancelled, failed, exists
};
struct GitError {
  GitErrorKind kind = GitErrorKind::none;
  std::string text;                      // one or two sentences for the user
  std::string detail;                    // what git said, without passwords; may be empty
};
// For a run that did not succeed. Never returns kind none.
GitError explain_git_failure(GitOp, const ProcessExit&, std::string_view stdout_text);

}  // namespace nexus
