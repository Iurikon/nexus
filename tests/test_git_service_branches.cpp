// GitService merge conflicts and local branch create/switch/detached flows.
// Spec: docs/design/source-control.md checks 15 and 16.
#include "git_service_test_support.h"

TEST_CASE("check 15: conflicts block stage_all, unstage_all and commit; staging then commit ends the merge" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("merge-conflict");
  const fs::path repo = env.root / "repo";
  fs::create_directories(repo);
  env.git_ok(repo, {"init", "-q"});
  write_bytes(repo / "a.txt", "base\n");
  env.git_ok(repo, {"add", "-A"});
  env.git_ok(repo, {"commit", "-q", "-m", "base"});
  env.git_ok(repo, {"switch", "-q", "-c", "side"});
  write_bytes(repo / "a.txt", "side\n");
  env.git_ok(repo, {"commit", "-q", "-am", "side"});
  env.git_ok(repo, {"switch", "-q", "main"});
  write_bytes(repo / "a.txt", "main\n");
  env.git_ok(repo, {"commit", "-q", "-am", "main"});
  const ProcessExit merge = env.git_run(repo, {"merge", "side"});
  REQUIRE(static_cast<int>(merge.reason) ==
          static_cast<int>(ProcessExit::Reason::exited));
  REQUIRE(merge.code != 0);

  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  CHECK(snap->status.branch == "main");
  CHECK(snap->progress == GitProgress::merge);
  const GitFile* conflict = find_file(snap->status, "a.txt");
  REQUIRE(conflict != nullptr);
  CHECK(conflict->conflicted);
  CHECK(conflict->conflict == "UU");
  const std::string conflict_content = read_bytes(repo / "a.txt");
  const std::size_t history_size = snap->history.size();

  auto expect_conflicts = [&](const GitAction& action, const char* what) {
    const ActionResult result = run_action(service, action);
    INFO(what);
    REQUIRE(result.id != 0);
    REQUIRE(result.refused.empty());
    const GitResult* last = result.last();
    REQUIRE(last != nullptr);
    CHECK_FALSE(last->ok);
    CHECK(last->error.kind == GitErrorKind::conflicts);
    CHECK(last->error.text == "Resolve the conflicts first.");
    CHECK(read_bytes(repo / "a.txt") == conflict_content);
    CHECK(result.snapshot->history.size() == history_size);
    CHECK(result.snapshot->progress == GitProgress::merge);
    const GitFile* still = find_file(result.snapshot->status, "a.txt");
    REQUIRE(still != nullptr);
    CHECK(still->conflicted);
  };
  expect_conflicts(make_action(GitOp::stage_all), "stage_all");
  expect_conflicts(make_action(GitOp::unstage_all), "unstage_all");
  expect_conflicts(commit_action("main", "merge it"), "commit");

  ActionResult staged = run_action(service, path_action(GitOp::stage, "a.txt"));
  require_ok(staged, "stage conflict file");
  {
    const GitFile* resolved = find_file(staged.snapshot->status, "a.txt");
    REQUIRE(resolved != nullptr);
    CHECK_FALSE(resolved->conflicted);
    CHECK(resolved->conflict.empty());
    CHECK(resolved->staged == GitChange::modified);
    CHECK(staged.snapshot->progress == GitProgress::merge);
  }

  ActionResult committed = run_action(service, commit_action("main", "merge it"));
  require_ok(committed, "merge commit");
  snap = committed.snapshot;
  CHECK(snap->progress == GitProgress::none);
  CHECK(snap->status.files.empty());
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].subject == "merge it");
  const Snap loaded = load_commit(service, snap->history[0].oid);
  REQUIRE(loaded->commit.has_value());
  CHECK(loaded->commit->details.commit.parents.size() == 2);
}

// ---- Branches, push, pull and push protection ----------------------------------------

TEST_CASE("check 16: create branch keeps changes, switch over local changes is would_overwrite" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("branch-switch");
  const fs::path repo = env.make_repo("repo", "f.txt", "base\n");
  env.git_ok(repo, {"switch", "-q", "-c", "other"});
  write_bytes(repo / "f.txt", "other\n");
  env.git_ok(repo, {"commit", "-q", "-am", "other"});
  env.git_ok(repo, {"switch", "-q", "main"});
  write_bytes(repo / "f.txt", "local\n");

  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  CHECK(snap->status.branch == "main");
  const std::string base_oid = snap->status.oid;

  ActionResult created = run_action(service, text_action(GitOp::create_branch, "feat/\xC3\xBC-1"));
  require_ok(created, "create branch");
  snap = created.snapshot;
  CHECK(snap->status.branch == "feat/\xC3\xBC-1");
  CHECK(snap->status.oid == base_oid);
  CHECK(read_bytes(repo / "f.txt") == "local\n");
  {
    const GitFile* file = find_file(snap->status, "f.txt");
    REQUIRE(file != nullptr);
    CHECK(file->unstaged == GitChange::modified);
    CHECK(file->staged == GitChange::none);
    const GitBranch* branch = find_branch(snap->branches, "feat/\xC3\xBC-1");
    REQUIRE(branch != nullptr);
    CHECK(branch->current);
    CHECK(branch->oid == base_oid);
    CHECK(branch->upstream.empty());
  }

  ActionResult blocked = run_action(service, text_action(GitOp::switch_branch, "other"));
  REQUIRE(blocked.id != 0);
  REQUIRE(blocked.refused.empty());
  const GitResult* failed = blocked.last();
  REQUIRE(failed != nullptr);
  CHECK_FALSE(failed->ok);
  CHECK(failed->error.kind == GitErrorKind::would_overwrite);
  CHECK(failed->error.text ==
        "Your local changes would be overwritten. Commit or discard them first.");
  CHECK(blocked.snapshot->status.branch == "feat/\xC3\xBC-1");
  CHECK(read_bytes(repo / "f.txt") == "local\n");

  require_ok(run_action(service, path_action(GitOp::discard, "f.txt")), "discard local");
  CHECK(read_bytes(repo / "f.txt") == "base\n");
  ActionResult switched = run_action(service, text_action(GitOp::switch_branch, "other"));
  require_ok(switched, "switch other");
  snap = switched.snapshot;
  CHECK(snap->status.branch == "other");
  CHECK(read_bytes(repo / "f.txt") == "other\n");
  CHECK(snap->status.files.empty());
}

TEST_CASE("check 16: detached HEAD can commit and a new branch keeps the detached commits" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("detached");
  const fs::path repo = env.make_repo("repo", "f.txt", "base\n");
  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  const std::string base_oid = snap->status.oid;

  env.git_ok(repo, {"switch", "-q", "--detach", "HEAD"});
  snap = wait_refresh(service);
  CHECK(snap->state == GitRepoState::ready);
  CHECK(snap->status.branch.empty());
  CHECK(snap->status.oid == base_oid);

  write_bytes(repo / "d.txt", "detached\n");
  require_ok(run_action(service, path_action(GitOp::stage, "d.txt")), "stage detached file");
  ActionResult committed = run_action(service, commit_action("", "Detached commit"));
  require_ok(committed, "detached commit");
  snap = committed.snapshot;
  CHECK(snap->status.branch.empty());
  CHECK(snap->status.oid != base_oid);
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].subject == "Detached commit");
  const std::string detached_oid = snap->status.oid;
  CHECK(snap->history[0].oid == detached_oid);

  ActionResult created = run_action(service, text_action(GitOp::create_branch, "saved"));
  require_ok(created, "create from detached");
  snap = created.snapshot;
  CHECK(snap->status.branch == "saved");
  CHECK(snap->status.oid == detached_oid);
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].oid == detached_oid);
  const GitBranch* saved = find_branch(snap->branches, "saved");
  REQUIRE(saved != nullptr);
  CHECK(saved->current);
  CHECK(saved->oid == detached_oid);

  ActionResult switched = run_action(service, text_action(GitOp::switch_branch, "main"));
  require_ok(switched, "switch back to main");
  CHECK(switched.snapshot->status.branch == "main");
  CHECK(switched.snapshot->status.oid == base_oid);
  CHECK(switched.snapshot->status.files.empty());
  CHECK_FALSE(fs::exists(repo / "d.txt"));
}

