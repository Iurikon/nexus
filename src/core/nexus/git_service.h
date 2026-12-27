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
  std::vector<GitTag> tags;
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
