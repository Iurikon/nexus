#include <nexus/git_service.h>

#include <nexus/config.h>

#include "delete_file.h"
#include "text_util.h"

#include <algorithm>
#include <ranges>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace nexus {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Reason = ProcessExit::Reason;
using Kind = GitErrorKind;
using State = GitRepoState;
using namespace std::chrono;

constexpr std::size_t kStatusBytes = 32 * 1024 * 1024;
constexpr std::size_t kReadBytes = 8 * 1024 * 1024;
constexpr std::size_t kActionBytes = 64 * 1024;

const std::vector<std::string> kStatusArgs{"status", "--porcelain=v2", "-z", "--branch",
    "--untracked-files=all", "--find-renames", "--ahead-behind", "--ignore-submodules=dirty"};
const std::vector<std::string> kBranchArgs{"for-each-ref", "--sort=refname",
    "--format=%(refname:lstrip=2)%00%(objectname)%00%(HEAD)%00%(upstream:lstrip=2)%00%(worktreepath)%00",
    "refs/heads"};
const std::vector<std::string> kTagArgs{"for-each-ref", "--count=1000", "--sort=-version:refname",
    "--format=%(refname:lstrip=2)%00%(objectname)%00%(*objectname)%00", "refs/tags"};
const std::vector<std::string> kHistoryArgs{"log", "-z", "-n", "100", "--no-show-signature",
    "--no-color", "--encoding=UTF-8", "--format=%H%x00%h%x00%P%x00%an%x00%ae%x00%at%x00%D%x00%s",
    "HEAD", "--"};

struct Run {
  ProcessExit exit;
  std::string bytes;
  bool cut = false;

  bool ok(int alternate = 0) const {
    return cut || (exit.reason == Reason::exited && (exit.code == 0 || exit.code == alternate));
  }
  std::string detail() const {
    return explain_git_failure(GitOp::fetch, exit, {}).detail;
  }
};

struct Repository {
  fs::path exe, git_dir;
  State state = State::unknown;
  std::string detail, fix_command, refresh_error;
  fs::path root;
  GitProgress progress = GitProgress::none;
  GitStatus status;
  std::vector<GitBranch> branches;
  std::vector<std::string> remotes;
  std::vector<GitTag> tags;
  std::vector<GitCommit> history;
};

bool path_exists(const fs::path& path) {
  std::error_code error;
  return fs::exists(path, error);
}

GitProgress progress(const fs::path& dir) {
  if (path_exists(dir / "rebase-merge") || path_exists(dir / "rebase-apply")) return GitProgress::rebase;
  if (path_exists(dir / "MERGE_HEAD")) return GitProgress::merge;
  if (path_exists(dir / "CHERRY_PICK_HEAD")) return GitProgress::cherry_pick;
  if (path_exists(dir / "REVERT_HEAD")) return GitProgress::revert;
  return GitProgress::none;
}

bool same_head(const GitStatus& a, const GitStatus& b) {
  return a.oid == b.oid && a.branch == b.branch && a.upstream == b.upstream &&
         a.upstream_gone == b.upstream_gone && a.ahead == b.ahead && a.behind == b.behind;
}

// After `git rm --cached` a path is listed twice: deleted in the index, and untracked.
const GitFile* find_file(const GitStatus& status, std::string_view path, bool untracked) {
  const auto file = std::ranges::find_if(status.files, [&](const GitFile& entry) {
    return entry.untracked == untracked && entry.path == path;
  });
  return file == status.files.end() ? nullptr : &*file;
}

bool has_side(const GitFile* file, DiffSide side) {
  if (!file) return false;
  switch (side) {
    case DiffSide::unstaged: return file->unstaged != GitChange::none || file->conflicted;
    case DiffSide::staged: return file->staged != GitChange::none;
    case DiffSide::untracked: return file->untracked;
  }
  return false;
}

bool cancellable(GitOp op) {
  return op == GitOp::commit || op == GitOp::fetch || op == GitOp::pull ||
         op == GitOp::push || op == GitOp::push_tag;
}

bool needs_status(GitOp op) {
  return op == GitOp::stage_all || op == GitOp::unstage_all || op == GitOp::commit ||
         op == GitOp::pull || op == GitOp::push || op == GitOp::discard || op == GitOp::create_tag;
}

bool retries_lock(GitOp op) {
  return op == GitOp::stage || op == GitOp::stage_all || op == GitOp::unstage ||
         op == GitOp::unstage_all || op == GitOp::discard;
}

bool valid_oid(std::string_view oid) {
  return (oid.size() == 40 || oid.size() == 64) &&
         oid.find_first_not_of("0123456789abcdefABCDEF") == oid.npos;
}

std::string commit_input(std::string_view message) {
  std::string input;
  for (std::size_t i = 0; i < message.size(); ++i)
    if (message[i] != '\r' || i + 1 == message.size() || message[i + 1] != '\n')
      input += message[i];
  while (input.ends_with('\n')) input.pop_back();
  input += '\n';
  return input;
}

std::string read_error(const Run& run, std::string_view malformed) {
  if (run.exit.reason == Reason::total_timeout || run.exit.reason == Reason::idle_timeout)
    return "Reading the repository took too long.";
  const auto detail = run.detail();
  return "Could not read the repository: " +
         (detail.empty() ? std::string(malformed) : std::string(first_line(detail)));
}

void record_read_failure(Repository& repo, std::string error) {
  if (repo.state == State::ready) repo.refresh_error = std::move(error);
  else {
    repo.state = State::error;
    repo.detail = std::move(error);
  }
}

GitError cancelled() { return {Kind::cancelled, "Cancelled.", {}}; }
GitError invalid(std::string text) { return {Kind::invalid, std::move(text), {}}; }
GitError changed_file() { return {Kind::changed, "The file has changed. Check it and try again.", {}}; }

}  // namespace

struct GitService::Impl {
  explicit Impl(GitServiceOptions options)
      : options(std::move(options)), env(git_environment(this->options.vars)) {}

  ~Impl() {
    std::unique_lock lock(mutex);
    closing = true;
    if (phase != Phase::local) current_stop.request_stop();
    wake.notify_all();
    if (phase == Phase::local)
      wake.wait_for(lock, options.limits.exit_grace, [&] { return phase != Phase::local; });
    current_stop.request_stop();
    lock.unlock();
    if (worker.joinable()) worker.join();
  }

  enum class Phase { idle, refresh, diff, commit_view, checks, network, local };
  enum class Work { action, refresh, diff, commit };

  struct Action {
    GitResult result;
    std::stop_source stop;
  };

  struct Task {
    Work work = Work::refresh;
    std::uint64_t generation = 0;
    fs::path workspace;
    std::optional<Action> action;
    GitRefresh refresh = GitRefresh::full;
    std::stop_source stop;
  };

  struct DiffUpdate {
    std::uint64_t ticket;
    GitDiffView view;
  };

  const GitServiceOptions options;
  const std::map<std::string, std::string> env;
  mutable std::mutex mutex;
  std::condition_variable wake;
  std::shared_ptr<const GitSnapshot> published = std::make_shared<GitSnapshot>();
  std::uint64_t generation = 0, next_action = 0, diff_ticket = 0, commit_ticket = 0;
  bool diff_dirty = false, commit_dirty = false, closing = false;
  std::optional<Action> pending_action;
  std::optional<std::stop_source> action_stop;
  std::optional<GitRefresh> pending_refresh;
  Phase phase = Phase::idle;
  std::stop_source current_stop;
  std::optional<std::stop_source> refresh_diff_stop;
  std::jthread worker;

  void publish(GitSnapshot next) {
    next.version = published->version + 1;
    published = std::make_shared<GitSnapshot>(std::move(next));
  }

  void notify_work() {
    if (!worker.joinable()) worker = std::jthread([this] { work_loop(); });
    wake.notify_all();
  }

  bool active(const Task& task) const { return !closing && generation == task.generation; }

  void stop_read() {
    if (phase == Phase::refresh || phase == Phase::diff || phase == Phase::commit_view)
      current_stop.request_stop();
  }

  Run run(const fs::path& exe, const fs::path& cwd, const std::vector<std::string>& command,
          bool read, milliseconds timeout, std::size_t limit, std::stop_token stop,
          std::string input = {}) const {
    std::stop_source child;
    std::stop_callback link(stop, [&] { child.request_stop(); });
    Run result;
    ProcessSpec spec;
    spec.exe = exe;
    spec.cwd = cwd;
    spec.args = git_global_args(read);
    spec.args.insert(spec.args.end(), command.begin(), command.end());
    spec.env = env;
    spec.total_timeout = timeout;
    spec.stdin_text = std::move(input);
    spec.on_bytes = [&](std::string_view bytes) {
      const auto remaining = limit - result.bytes.size();
      result.bytes.append(bytes.substr(0, remaining));
      if (read && bytes.size() > remaining) {
        result.cut = true;
        child.request_stop();
      }
    };
    result.exit = run_process(spec, child.get_token(), {});
    if (stop.stop_requested()) result.cut = false;
    return result;
  }

  Run read(const Repository& repo, const std::vector<std::string>& args, std::stop_token stop,
           std::size_t limit = kReadBytes) const {
    return run(repo.exe, repo.root, args, true, options.limits.read, limit, stop);
  }

  Repository discover(const fs::path& workspace, std::stop_token stop) const {
    Repository repo;
    if (workspace.empty()) {
      repo.state = State::no_workspace;
      return repo;
    }
    repo.exe = options.exe.empty() ? find_git(options.vars, workspace) : options.exe;
    std::error_code error;
    if (!fs::is_regular_file(repo.exe, error)) {
      repo.state = State::git_missing;
      return repo;
    }
    const Run result = run(repo.exe, workspace, {"rev-parse", "--show-toplevel", "--absolute-git-dir"},
                           true, options.limits.read, kReadBytes, stop);
    if (!result.ok() || result.cut) {
      const auto& err = result.exit.stderr_tail;
      if (err.find("not a git repository (or any") != err.npos) {
        repo.state = State::not_repository;
      } else if (err.find("detected dubious ownership") != err.npos) {
        repo.state = State::untrusted;
        repo.detail = "Git does not trust this folder because another user owns it.";
        std::string_view remaining = err;
        while (!remaining.empty()) {
          const auto line = trim(first_line(remaining));
          if (line.find("git config --global --add safe.directory") != line.npos) {
            repo.fix_command = line;
            break;
          }
          const auto end = remaining.find('\n');
          if (end == remaining.npos) break;
          remaining.remove_prefix(end + 1);
        }
      } else if (err.find("must be run in a work tree") != err.npos) {
        repo.state = State::unsupported;
        repo.detail = "This folder is a bare repository or inside a .git folder.";
      } else {
        repo.state = State::error;
        repo.detail = result.detail();
        if (result.exit.reason == Reason::start_failed)
          repo.detail = "Could not start git: " + repo.detail;
        else if (repo.detail.empty())
          repo.detail = read_error(result, "Git did not identify a worktree.");
      }
      return repo;
    }
    // Git separates the two absolute paths with a newline.
    std::string_view paths = result.bytes;
    if (paths.ends_with('\n')) paths.remove_suffix(1);
    const auto separator = paths.find('\n');
    if (separator != paths.npos) {
      auto root = paths.substr(0, separator);
      auto dir = paths.substr(separator + 1);
      if (root.ends_with('\r')) root.remove_suffix(1);
      if (dir.ends_with('\r')) dir.remove_suffix(1);
      repo.root = path_from_utf8(root);
      repo.git_dir = path_from_utf8(dir);
    }
    if (!repo.root.is_absolute() || !repo.git_dir.is_absolute()) {
      repo.state = State::error;
      repo.detail = "Could not read the repository: Git returned an invalid worktree path.";
    } else {
      repo.state = State::ready;
    }
    return repo;
  }

  Repository refreshed(const Task& task, const Repository& old) const {
    const auto stop = task.stop.get_token();
    Repository next = old;
    if (task.refresh == GitRefresh::full || old.state != State::ready) {
      next = discover(task.workspace, stop);
      if (next.state != State::ready) return next;
    }
    const auto fail = [&](std::string error) {
      Repository previous = old;
      if (previous.state != State::ready) {
        previous = next;
        previous.state = State::unknown;
        previous.root.clear();
      }
      record_read_failure(previous, std::move(error));
      return previous;
    };
    GitStatus status;
    const auto status_run = read(next, kStatusArgs, stop, kStatusBytes);
    if (status_run.cut) return fail("Too many changed files to show.");
    if (!status_run.ok() || !parse_git_status(status_run.bytes, status))
      return fail(read_error(status_run, "Git returned invalid status."));
    next.progress = progress(next.git_dir);
    if (task.refresh == GitRefresh::poll && old.state == State::ready) {
      if (!same_head(old.status, status)) {
        Task full = task;
        full.refresh = GitRefresh::full;
        return refreshed(full, old);
      }
    } else {
      const auto branches = read(next, kBranchArgs, stop);
      if (!branches.ok() || branches.cut || !parse_git_branches(branches.bytes, next.branches))
        return fail(read_error(branches, "Git returned invalid branches."));
      const auto tags = read(next, kTagArgs, stop);
      if (!tags.ok() || tags.cut || !parse_git_tags(tags.bytes, next.tags))
        return fail(read_error(tags, "Git returned invalid tags."));
      const auto remotes = read(next, {"remote"}, stop);
      if (!remotes.ok() || remotes.cut) return fail(read_error(remotes, "Git returned invalid remotes."));
      std::string_view names = remotes.bytes;
      while (!names.empty()) {
        const auto end = names.find('\n');
        auto name = names.substr(0, end);
        if (name.ends_with('\r')) name.remove_suffix(1);
        if (!name.empty()) next.remotes.emplace_back(name);
        if (end == names.npos) break;
        names.remove_prefix(end + 1);
      }
      if (!status.oid.empty()) {
        const auto history = read(next, kHistoryArgs, stop);
        if (!history.ok() || history.cut || !parse_git_log(history.bytes, next.history))
          return fail(read_error(history, "Git returned invalid history."));
      }
    }
    next.status = std::move(status);
    next.refresh_error.clear();
    return next;
  }

  GitDiffView load_diff(const Repository& repo, DiffRequest request, std::stop_token stop) const {
    GitDiffView result;
    result.request = std::move(request);
    if (repo.state != State::ready ||
        !has_side(find_file(repo.status, result.request.path,
                            result.request.side == DiffSide::untracked),
                  result.request.side)) return result;
    const auto run = read(repo, git_diff_args(result.request), stop, kGitMaxDiffBytes);
    if (run.ok(result.request.side == DiffSide::untracked ? 1 : 0)) {
      result.diff = parse_git_diff(run.bytes, run.cut);
    } else {
      const auto detail = run.detail();
      result.error = "Could not read the diff: " +
                     (detail.empty() ? explain_git_failure(GitOp::fetch, run.exit, {}).text
                                     : std::string(first_line(detail)));
    }
    return result;
  }

  GitCommitView load_commit(const Repository& repo, std::string oid, std::stop_token stop) const {
    GitCommitView result;
    result.oid = std::move(oid);
    if (!valid_oid(result.oid)) {
      result.error = "That commit id is not valid.";
    } else if (repo.state == State::ready) {
      const auto run = read(repo, {"show", "--no-color", "--no-ext-diff", "--no-textconv",
          "--no-show-signature", "--encoding=UTF-8", "--find-renames", "-m", "--first-parent",
          "--format=%H%x00%P%x00%an%x00%ae%x00%at%x00%B%x00", result.oid, "--"},
          stop, kGitMaxDiffBytes);
      if (!run.ok() || !parse_git_show(run.bytes, run.cut, result.details)) {
        const auto detail = run.detail();
        result.error = "Could not read the commit: " +
                       (detail.empty() ? std::string("Git did not return commit details.")
                                       : std::string(first_line(detail)));
      }
    }
    return result;
  }

  GitError push_target(const Repository& repo, const GitStatus& status, GitAction& action,
                       std::stop_token stop) const {
    const auto result = read(repo, {"for-each-ref",
        "--format=%(push:remotename)%00%(upstream:remotename)%00%(upstream:remoteref)",
        "refs/heads/" + action.branch}, stop);
    if (!result.ok()) return explain_git_failure(action.op, result.exit, result.bytes);
    const std::string_view refs = first_line(result.bytes);
    const auto first = refs.find('\0');
    const auto second = first == refs.npos ? refs.npos : refs.find('\0', first + 1);
    if (result.cut || second == refs.npos) return invalid("Choose a remote.");
    const auto push = refs.substr(0, first);
    const auto upstream_remote = refs.substr(first + 1, second - first - 1);
    const auto upstream_ref = refs.substr(second + 1);
    if (upstream_remote == ".")
      return invalid("This branch tracks a local branch. Push it in the Terminal tab.");
    if (action.remote.empty()) {
      if (!push.empty()) action.remote = push;
      else if (repo.remotes.size() == 1) action.remote = repo.remotes.front();
      else if (std::ranges::find(repo.remotes, "origin") != repo.remotes.end()) action.remote = "origin";
    }
    if (action.remote.empty() || action.remote.starts_with('-') ||
        std::ranges::find(repo.remotes, action.remote) == repo.remotes.end())
      return invalid("Choose a remote.");
    if (action.remote == upstream_remote && upstream_ref != "refs/heads/" + action.branch)
      return invalid("This branch tracks " + git_display_text(status.upstream) +
                     ", which has another name. Push it in the Terminal tab.");
    action.set_upstream = status.upstream.empty();
    return {};
  }

  GitError check(const Repository& repo, GitAction& action, std::stop_token stop) const {
    if (action.op == GitOp::push_tag) {
      const auto remotes = read(repo, {"remote"}, stop);
      if (!remotes.ok()) return explain_git_failure(action.op, remotes.exit, remotes.bytes);
      auto names = std::views::split(remotes.bytes, '\n');
      if (remotes.cut || std::ranges::none_of(names, [&](const auto& name) {
            std::string_view text(name.begin(), name.end());
            if (text.ends_with('\r')) text.remove_suffix(1);
            return text == action.remote;
          })) return invalid("Choose a remote.");
      const auto ref = "refs/tags/" + action.text;
      const auto tag = read(repo, {"for-each-ref", "--format=%(refname)%00%(objectname)%00", ref}, stop);
      if (!tag.ok()) return explain_git_failure(action.op, tag.exit, tag.bytes);
      const auto expected = ref + '\0' + action.oid + '\0' + '\n';
      if (tag.cut || tag.bytes != expected)
        return {Kind::changed, "The tag has changed. Check it and try again.", {}};
    }
    if (!needs_status(action.op)) return {};
    GitStatus status;
    const auto result = read(repo, kStatusArgs, stop, kStatusBytes);
    if (!result.ok()) return explain_git_failure(action.op, result.exit, result.bytes);
    if (result.cut || !parse_git_status(result.bytes, status))
      return {Kind::failed, result.cut ? "Too many changed files to show."
                                       : "Could not read the repository: Git returned invalid status.", {}};

    if (action.op == GitOp::create_tag && action.oid != status.oid)
      return {Kind::changed, "The current commit has changed. Check it and try again.", {}};
    if (action.op == GitOp::stage_all || action.op == GitOp::unstage_all ||
        action.op == GitOp::commit) {
      if (std::ranges::any_of(status.files, &GitFile::conflicted))
        return {Kind::conflicts, "Resolve the conflicts first.", {}};
    }
    if (action.op == GitOp::commit) {
      const bool staged = std::ranges::any_of(status.files, [](const GitFile& file) {
        return file.staged != GitChange::none;
      });
      if (!staged && progress(repo.git_dir) != GitProgress::merge)
        return {Kind::nothing_staged, "Stage a file first.", {}};
    }
    if (action.op == GitOp::commit || action.op == GitOp::pull || action.op == GitOp::push) {
      if (action.branch != status.branch)
        return {Kind::changed, "The branch has changed. Check it and try again.", {}};
    }
    if (action.op == GitOp::discard) {
      const auto* file = find_file(status, action.path, action.untracked);
      if (!file) return changed_file();
      if (action.untracked) {
        if (file->path.ends_with('/')) return changed_file();
      } else if (file->conflicted || file->submodule ||
                 (file->unstaged != GitChange::modified && file->unstaged != GitChange::deleted &&
                  file->unstaged != GitChange::type_changed)) {
        return changed_file();
      }
    }
    if (action.op == GitOp::push) return push_target(repo, status, action, stop);
    return {};
  }

  bool begin_mutation(const Task& task, Phase next_phase, bool can_cancel) {
    const std::lock_guard lock(mutex);
    if (!active(task) || task.stop.stop_requested()) return false;
    phase = next_phase;
    if (published->cancellable != can_cancel) {
      auto next = *published;
      next.cancellable = can_cancel;
      publish(std::move(next));
    }
    return true;
  }

  GitError mutate(const Task& task, const Repository& repo, GitAction& action) {
    const auto stop = task.stop.get_token();
    if (stop.stop_requested()) return cancelled();
    if (auto error = check(repo, action, stop); error.kind != Kind::none) return error;
    if (action.op == GitOp::discard && action.untracked) {
      if (!begin_mutation(task, Phase::local, false)) return cancelled();
      const auto deleted = delete_file(repo.root, action.path);
      if (deleted.changed) return changed_file();
      if (!deleted.error.empty()) return {Kind::failed, "Could not delete the file.", deleted.error};
      return {};
    }
    const auto commands = git_action_args(action);
    const auto& cwd = action.op == GitOp::init ? task.workspace : repo.root;
    for (std::size_t i = 0; i < commands.size(); ++i) {
      const bool network = action.op == GitOp::fetch || action.op == GitOp::push ||
                           action.op == GitOp::push_tag || (action.op == GitOp::pull && i == 0);
      if (!begin_mutation(task, network ? Phase::network : Phase::local,
                          network || action.op == GitOp::commit)) return cancelled();
      const auto timeout = network ? options.limits.network :
                           action.op == GitOp::commit ? options.limits.commit : options.limits.local;
      const auto input = action.op == GitOp::commit ? commit_input(action.text) : std::string{};
      for (std::size_t retry = 0;; ++retry) {
        const auto result = run(repo.exe, cwd, commands[i], false, timeout, kActionBytes, stop, input);
        if (result.ok()) {
          if (action.op == GitOp::push_tag && result.bytes.find("[up to date]") != std::string::npos)
            return explain_git_failure(action.op, result.exit, result.bytes);
          break;
        }
        const auto& err = result.exit.stderr_tail;
        if (!retries_lock(action.op) || result.exit.reason != Reason::exited ||
            err.find("index.lock") == err.npos || err.find("File exists") == err.npos ||
            retry >= options.limits.lock_retries.size())
          return explain_git_failure(action.op, result.exit, result.bytes);

        std::mutex delay_mutex;
        std::condition_variable_any delay;
        std::unique_lock lock(delay_mutex);
        delay.wait_for(lock, stop, options.limits.lock_retries[retry], [] { return false; });
        if (stop.stop_requested()) return cancelled();
      }
    }
    return {};
  }

  Task take_task() {
    Task task;
    task.generation = generation;
    task.workspace = published->workspace;
    if (pending_action) {
      task.work = Work::action;
      task.action = std::move(pending_action);
      pending_action.reset();
      task.stop = task.action->stop;
      phase = Phase::checks;
    } else if (pending_refresh && published->state == State::unknown) {
      task.work = Work::refresh;
      phase = Phase::refresh;
    } else if (diff_dirty) {
      task.work = Work::diff;
      phase = Phase::diff;
    } else if (commit_dirty) {
      task.work = Work::commit;
      phase = Phase::commit_view;
    } else {
      task.work = Work::refresh;
      phase = Phase::refresh;
    }
    if (task.work == Work::refresh) {
      task.refresh = *pending_refresh;
      pending_refresh.reset();
    }
    current_stop = task.stop;
    return task;
  }

  void queue_refresh(GitRefresh mode) {
    if (!pending_refresh || mode == GitRefresh::full) pending_refresh = mode;
  }

  std::optional<DiffUpdate> refresh_diff(const Task& task, const Repository& repo) {
    std::unique_lock lock(mutex);
    if (!active(task) || task.stop.stop_requested() || !published->diff ||
        !repo.refresh_error.empty()) return std::nullopt;
    const auto request = published->diff->request;
    const auto ticket = diff_ticket;
    std::stop_source stop;
    refresh_diff_stop = stop;
    std::stop_callback link(task.stop.get_token(), [&] { stop.request_stop(); });
    lock.unlock();
    auto view = load_diff(repo, request, stop.get_token());
    lock.lock();
    refresh_diff_stop.reset();
    if (stop.stop_requested()) return std::nullopt;
    return DiffUpdate{ticket, std::move(view)};
  }

  void finish_refresh(const Task& task, Repository& repo, std::optional<GitResult> result = {}) {
    const auto then = Clock::now();
    auto data = refreshed(task, repo);
    auto diff = refresh_diff(task, data);
    const std::lock_guard lock(mutex);
    if (!active(task)) return;
    if (task.stop.stop_requested()) {
      queue_refresh(task.refresh);
      return;
    }
    repo = std::move(data);
    auto next = *published;
    next.state = repo.state;
    next.detail = repo.detail;
    next.fix_command = repo.fix_command;
    next.root = repo.root;
    next.progress = repo.progress;
    next.status = repo.status;
    next.branches = repo.branches;
    next.remotes = repo.remotes;
    next.tags = repo.tags;
    next.history = repo.history;
    next.refresh_error = repo.refresh_error;
    next.refreshing = pending_refresh.has_value();
    next.refresh_ms = duration_cast<milliseconds>(Clock::now() - then).count();
    bool diff_changed = false;
    if (diff && diff->ticket == diff_ticket) {
      diff_dirty = false;
      diff_changed = next.diff->loading || next.diff->diff != diff->view.diff ||
                     next.diff->error != diff->view.error;
      next.diff = std::move(diff->view);
    }
    if (result) {
      next.last = std::move(result);
      next.running = 0;
      next.running_action.reset();
      next.cancellable = false;
      action_stop.reset();
    }
    if (result || diff_changed || next.state != published->state || next.detail != published->detail ||
        next.fix_command != published->fix_command || next.root != published->root ||
        next.progress != published->progress || next.status != published->status ||
        next.branches != published->branches || next.remotes != published->remotes ||
        next.tags != published->tags || next.history != published->history || next.refresh_error != published->refresh_error ||
        next.refreshing != published->refreshing) {
      publish(std::move(next));
    } else if (next.refresh_ms != published->refresh_ms) {
      published = std::make_shared<GitSnapshot>(std::move(next));
    }
  }

  void run_action(Task task, Repository& repo) {
    auto result = std::move(task.action->result);
    auto effective = result.action;
    result.error = mutate(task, repo, effective);
    result.ok = result.error.kind == Kind::none;
    {
      const std::lock_guard lock(mutex);
      phase = Phase::idle;
      wake.notify_all();
      if (!active(task)) return;
      phase = Phase::refresh;
      task.refresh = GitRefresh::full;
      task.stop = std::stop_source{};
      current_stop = task.stop;
      pending_refresh.reset();
      auto next = *published;
      if (next.cancellable || !next.refreshing) {
        next.cancellable = false;
        next.refreshing = true;
        publish(std::move(next));
      }
    }
    finish_refresh(task, repo, std::move(result));
  }

  void work_loop() {
    Repository repo;
    std::uint64_t repo_generation = 0;
    std::unique_lock lock(mutex);
    while (true) {
      phase = Phase::idle;
      wake.notify_all();
      wake.wait(lock, [&] {
        return closing || pending_action || pending_refresh || diff_dirty || commit_dirty;
      });
      if (closing) return;
      auto task = take_task();
      if (repo_generation != task.generation) {
        repo = {};
        repo_generation = task.generation;
      }
      const auto stop = task.stop.get_token();
      if (task.work == Work::diff) {
        const auto ticket = diff_ticket;
        const auto request = published->diff->request;
        lock.unlock();
        auto diff = load_diff(repo, request, stop);
        lock.lock();
        if (active(task) && ticket == diff_ticket && !stop.stop_requested()) {
          diff_dirty = false;
          auto next = *published;
          next.diff = std::move(diff);
          publish(std::move(next));
        }
      } else if (task.work == Work::commit) {
        const auto ticket = commit_ticket;
        const auto oid = published->commit->oid;
        lock.unlock();
        auto commit = load_commit(repo, oid, stop);
        lock.lock();
        if (active(task) && ticket == commit_ticket && !stop.stop_requested()) {
          commit_dirty = false;
          auto next = *published;
          next.commit = std::move(commit);
          publish(std::move(next));
        }
      } else {
        lock.unlock();
        if (task.work == Work::action) run_action(std::move(task), repo);
        else finish_refresh(task, repo);
        lock.lock();
      }
    }
  }
};

GitService::GitService(GitServiceOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
GitService::~GitService() = default;

void GitService::set_workspace(const fs::path& path) {
  const std::lock_guard lock(impl_->mutex);
  // A new service has an empty path too, but nobody has chosen it yet.
  if (impl_->published->workspace == path &&
      (!path.empty() || impl_->published->state == State::no_workspace)) return;
  ++impl_->generation;
  if (impl_->phase != Impl::Phase::local) impl_->current_stop.request_stop();
  impl_->pending_action.reset();
  impl_->action_stop.reset();
  impl_->pending_refresh.reset();
  impl_->diff_dirty = impl_->commit_dirty = false;
  GitSnapshot next;
  next.workspace = path;
  next.state = path.empty() ? State::no_workspace : State::unknown;
  impl_->publish(std::move(next));
}

void GitService::refresh(GitRefresh mode) {
  const std::lock_guard lock(impl_->mutex);
  impl_->queue_refresh(mode);
  if (!impl_->published->refreshing) {
    auto next = *impl_->published;
    next.refreshing = true;
    impl_->publish(std::move(next));
  }
  impl_->notify_work();
}

void GitService::show_diff(std::optional<DiffRequest> request) {
  const std::lock_guard lock(impl_->mutex);
  const auto& current = impl_->published->diff;
  if ((!current && !request) || (current && request && current->request == *request)) return;
  ++impl_->diff_ticket;
  if (impl_->phase == Impl::Phase::diff) impl_->current_stop.request_stop();
  if (impl_->refresh_diff_stop) impl_->refresh_diff_stop->request_stop();
  auto next = *impl_->published;
  next.diff.reset();
  impl_->diff_dirty = false;
  if (request) {
    next.diff.emplace();
    next.diff->request = std::move(*request);
    GitAction path_check;
    path_check.op = GitOp::stage;
    path_check.path = next.diff->request.path;
    path_check.old_path = next.diff->request.old_path;
    next.diff->error = check_git_action(path_check);
    next.diff->loading = impl_->diff_dirty = next.diff->error.empty();
  }
  impl_->publish(std::move(next));
  impl_->notify_work();
}

void GitService::show_commit(std::string_view oid) {
  const std::lock_guard lock(impl_->mutex);
  const auto& current = impl_->published->commit;
  if ((!current && oid.empty()) || (current && current->oid == oid)) return;
  ++impl_->commit_ticket;
  if (impl_->phase == Impl::Phase::commit_view) impl_->current_stop.request_stop();
  auto next = *impl_->published;
  next.commit.reset();
  impl_->commit_dirty = false;
  if (!oid.empty()) {
    next.commit.emplace();
    next.commit->oid = oid;
    if (valid_oid(oid)) next.commit->loading = impl_->commit_dirty = true;
    else next.commit->error = "That commit id is not valid.";
  }
  impl_->publish(std::move(next));
  impl_->notify_work();
}

std::uint64_t GitService::start(const GitAction& action, std::string& error) {
  const std::lock_guard lock(impl_->mutex);
  const auto& snap = *impl_->published;
  if (snap.running) error = "Another git command is running.";
  else if (snap.workspace.empty()) error = "Choose a workspace folder.";
  else if (action.op == GitOp::init && snap.state != State::not_repository)
    error = "This folder cannot be initialized.";
  else if (action.op != GitOp::init && snap.state != State::ready)
    error = "There is no git repository here.";
  else error = check_git_action(action);
  if (!error.empty()) return 0;
  const auto id = ++impl_->next_action;
  impl_->pending_action.emplace();
  impl_->pending_action->result.id = id;
  impl_->pending_action->result.action = action;
  impl_->action_stop = impl_->pending_action->stop;
  auto next = snap;
  next.running = id;
  next.running_action = action;
  next.cancellable = cancellable(action.op);
  impl_->publish(std::move(next));
  impl_->stop_read();
  impl_->notify_work();
  return id;
}

void GitService::cancel() {
  const std::lock_guard lock(impl_->mutex);
  if (impl_->published->cancellable && impl_->action_stop) impl_->action_stop->request_stop();
}

std::shared_ptr<const GitSnapshot> GitService::snapshot() const {
  const std::lock_guard lock(impl_->mutex);
  return impl_->published;
}

}  // namespace nexus
