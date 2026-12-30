// GitService states, unborn repository actions, commit messages and identity.
// Spec: docs/design/source-control.md checks 11, 12, 13, 20 and the rename edge case.
#include "git_service_test_support.h"

// ---- Service states and workspaces ---------------------------------------------------

TEST_CASE("check 11: empty path, missing exe, plain folder and initialize" * doctest::skip(!kGitAvailable)) {
  SUBCASE("empty workspace is no_workspace without running git") {
    TestEnv env("state-empty");
    GitService service(env.service_options());
    service.set_workspace({});
    const Snap snap = service.snapshot();
    REQUIRE(snap != nullptr);
    CHECK(snap->state == GitRepoState::no_workspace);
    CHECK(snap->workspace.empty());
    CHECK(snap->status.files.empty());
    CHECK(snap->running == 0);
  }

  SUBCASE("an exe that is not a file is git_missing") {
    TestEnv env("state-missing");
    const fs::path ws = env.workspace("ws");
    GitServiceOptions options = env.service_options();
    options.exe = env.root / "no-such-git.exe";
    GitService service(std::move(options));
    service.set_workspace(ws);
    const Snap snap = wait_refresh(service);
    CHECK(snap->state == GitRepoState::git_missing);
    CHECK(same_path(snap->workspace, ws));
  }

  SUBCASE("a plain folder is not_repository and init makes it ready") {
    TestEnv env("state-plain");
    const fs::path ws = env.workspace("plain");
    GitService service(env.service_options());
    service.set_workspace(ws);
    Snap snap = wait_refresh(service);
    CHECK(snap->state == GitRepoState::not_repository);
    CHECK(snap->detail.empty());
    CHECK(snap->fix_command.empty());

    const ActionResult init = run_action(service, make_action(GitOp::init));
    require_ok(init, "init");
    REQUIRE(init.snapshot != nullptr);
    const GitResult* last = init.last();
    REQUIRE(last != nullptr);
    CHECK(last->action.op == GitOp::init);
    CHECK(last->ok);
    snap = init.snapshot;
    CHECK(snap->state == GitRepoState::ready);
    CHECK(snap->detail.empty());
    CHECK(snap->fix_command.empty());
    CHECK(same_path(snap->workspace, ws));
    CHECK(same_path(snap->root, ws));
    CHECK(snap->status.oid.empty());
    CHECK(snap->status.branch == "main");
    CHECK(snap->status.files.empty());
    CHECK(snap->status.untracked_total == 0);
  }
}

TEST_CASE("check 11: bare repository is unsupported and fake ownership error is untrusted" *
          doctest::skip(!kGitAvailable)) {
  SUBCASE("bare repository") {
    TestEnv env("state-bare");
    const fs::path bare = env.make_bare("bare.git");
    GitService service(env.service_options());
    service.set_workspace(bare);
    const Snap snap = wait_refresh(service);
    CHECK(snap->state == GitRepoState::unsupported);
    CHECK(snap->detail == "This folder is a bare repository or inside a .git folder.");
    CHECK(snap->fix_command.empty());
  }

  SUBCASE("dubious ownership through fake_git") {
    TestEnv env("state-untrusted");
    const fs::path ws = env.workspace("ws");
    env.vars["NEXUS_FAKE_GIT_MODE"] = "dubious";
    const fs::path fake = nexus_test::fake_program("fake_git");
    GitService service(env.service_options(fake));
    service.set_workspace(ws);
    const Snap snap = wait_refresh(service);
    CHECK(snap->state == GitRepoState::untrusted);
    CHECK(snap->detail == "Git does not trust this folder because another user owns it.");
    CHECK(snap->fix_command ==
          "git config --global --add safe.directory C:/nexus-fake/repo");
  }
}

TEST_CASE("check 12: unborn repository stages and unstages literal, Unicode and Unicode-space paths" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("unborn");
  const fs::path ws = env.workspace("plain");
  write_bytes(ws / "a b.txt", "a\n");
  write_bytes(ws / from_utf8("\xC3\xBC.txt"), "u\n");
  write_bytes(ws / "[x].txt", "x\n");
  write_bytes(ws / "x.txt", "plain x\n");
  GitService service(env.service_options());
  service.set_workspace(ws);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::not_repository);
  const ActionResult init = run_action(service, make_action(GitOp::init));
  require_ok(init, "init");
  snap = init.snapshot;
  CHECK(snap->state == GitRepoState::ready);
  CHECK(snap->status.oid.empty());
  CHECK(snap->status.branch == "main");
  CHECK(snap->status.untracked_total == 4);
  CHECK(snap->status.files.size() == 4);

  ActionResult result = run_action(service, path_action(GitOp::stage, "[x].txt"));
  require_ok(result, "stage [x].txt");
  snap = result.snapshot;
  {
    const GitFile* file = find_file(snap->status, "[x].txt");
    REQUIRE(file != nullptr);
    CHECK(file->staged == GitChange::added);
    CHECK_FALSE(file->untracked);
    const GitFile* beside = find_file(snap->status, "x.txt");
    REQUIRE(beside != nullptr);
    CHECK(beside->untracked);
    CHECK(snap->status.files.size() == 4);
  }

  result = run_action(service, path_action(GitOp::unstage, "[x].txt"));
  require_ok(result, "unstage [x].txt");
  snap = result.snapshot;
  for (const char* path : {"a b.txt", "\xC3\xBC.txt", "[x].txt", "x.txt"}) {
    CAPTURE(path);
    const GitFile* file = find_file(snap->status, path);
    REQUIRE(file != nullptr);
    CHECK(file->untracked);
    CHECK(file->staged == GitChange::none);
  }
  CHECK(snap->status.untracked_total == 4);

  require_ok(run_action(service, path_action(GitOp::stage, "a b.txt")), "stage a b.txt");
  result = run_action(service, path_action(GitOp::stage, "\xC3\xBC.txt"));
  require_ok(result, "stage ü.txt");
  snap = result.snapshot;
  {
    const GitFile* a = find_file(snap->status, "a b.txt");
    REQUIRE(a != nullptr);
    CHECK(a->staged == GitChange::added);
    const GitFile* u = find_file(snap->status, "\xC3\xBC.txt");
    REQUIRE(u != nullptr);
    CHECK(u->staged == GitChange::added);
    CHECK(snap->status.files.size() == 4);
  }

  result = run_action(service, path_action(GitOp::unstage, "a b.txt"));
  require_ok(result, "unstage a b.txt");
  snap = result.snapshot;
  {
    const GitFile* a = find_file(snap->status, "a b.txt");
    REQUIRE(a != nullptr);
    CHECK(a->untracked);
    const GitFile* u = find_file(snap->status, "\xC3\xBC.txt");
    REQUIRE(u != nullptr);
    CHECK(u->staged == GitChange::added);
  }

  result = run_action(service, make_action(GitOp::stage_all));
  require_ok(result, "stage_all");
  snap = result.snapshot;
  CHECK(snap->status.files.size() == 4);
  CHECK(snap->status.untracked_total == 0);
  for (const GitFile& file : snap->status.files) {
    CAPTURE(file.path);
    CHECK(file.staged == GitChange::added);
    CHECK_FALSE(file.untracked);
  }

  result = run_action(service, make_action(GitOp::unstage_all));
  require_ok(result, "unstage_all");
  snap = result.snapshot;
  CHECK(snap->status.files.size() == 4);
  CHECK(snap->status.untracked_total == 4);
  for (const GitFile& file : snap->status.files) {
    CAPTURE(file.path);
    CHECK(file.untracked);
    CHECK(file.staged == GitChange::none);
  }
}

TEST_CASE("check 13: commit keeps a blank-line message, history subject and nothing_staged" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("commit");
  const fs::path repo = env.make_repo("repo", "f.txt", "base\n");
  write_bytes(repo / "f.txt", "changed\n");
  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);

  require_ok(run_action(service, path_action(GitOp::stage, "f.txt")), "stage f.txt");
  ActionResult commit = run_action(service, commit_action("main", "# h\xC3\xA9" "ad\n\nbody"));
  require_ok(commit, "commit");
  snap = commit.snapshot;
  const GitResult* last = commit.last();
  REQUIRE(last != nullptr);
  CHECK(last->ok);
  CHECK(last->action.op == GitOp::commit);
  CHECK(snap->status.files.empty());
  CHECK(snap->status.untracked_total == 0);
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].subject == "# h\xC3\xA9" "ad");
  const std::string oid = snap->history[0].oid;
  CHECK(snap->status.oid == oid);
  const std::size_t history_size = snap->history.size();

  const Snap loaded = load_commit(service, oid);
  REQUIRE(loaded->commit.has_value());
  CHECK(loaded->commit->error.empty());
  CHECK(loaded->commit->details.message == "# h\xC3\xA9" "ad\n\nbody");
  CHECK(loaded->commit->details.commit.oid == oid);
  CHECK(loaded->commit->details.commit.short_oid.empty());
  CHECK(loaded->commit->details.commit.refs.empty());
  CHECK(loaded->commit->details.commit.author == "Nexus Test");
  CHECK(loaded->commit->details.commit.email == "nexus@example.invalid");
  CHECK(loaded->commit->details.commit.parents.size() == 1);
  CHECK(loaded->commit->details.diff.added == 1);
  CHECK(loaded->commit->details.diff.removed == 1);

  ActionResult again = run_action(service, commit_action("main", "again"));
  REQUIRE(again.id != 0);
  REQUIRE(again.refused.empty());
  const GitResult* failed = again.last();
  REQUIRE(failed != nullptr);
  CHECK_FALSE(failed->ok);
  CHECK(failed->error.kind == GitErrorKind::nothing_staged);
  CHECK(failed->error.text == "Stage a file first.");
  CHECK(again.snapshot->history.size() == history_size);
  CHECK(again.snapshot->history[0].oid == oid);
  CHECK(again.snapshot->status.files.empty());
}

TEST_CASE("check 20: a commit without name or email fails as missing_identity" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("no-identity");
  const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
  const fs::path empty_config = env.root / "empty.gitconfig";
  write_bytes(empty_config,
              "[init]\n"
              "\tdefaultBranch = main\n"
              "[core]\n"
              "\tautocrlf = false\n"
              "[user]\n"
              "\tuseConfigOnly = true\n");
  const fs::path empty_home = env.root / "empty-home";
  fs::create_directories(empty_home);
  env.vars["GIT_CONFIG_GLOBAL"] = utf8(empty_config);
  env.vars["HOME"] = utf8(empty_home);
  env.vars["USERPROFILE"] = utf8(empty_home);
  write_bytes(repo / "f.txt", "v2\n");
  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  const std::string base_oid = snap->status.oid;
  const std::size_t history_size = snap->history.size();
  require_ok(run_action(service, path_action(GitOp::stage, "f.txt")), "stage");

  const ActionResult commit = run_action(service, commit_action("main", "message"));
  REQUIRE(commit.id != 0);
  REQUIRE(commit.refused.empty());
  const GitResult* last = commit.last();
  REQUIRE(last != nullptr);
  CHECK_FALSE(last->ok);
  CHECK(last->error.kind == GitErrorKind::missing_identity);
  CHECK(last->error.text ==
        "Git does not know your name and email. Set them in the Terminal tab, then commit "
        "again.");
  snap = commit.snapshot;
  CHECK(snap->status.oid == base_oid);
  CHECK(snap->history.size() == history_size);
  const GitFile* file = find_file(snap->status, "f.txt");
  REQUIRE(file != nullptr);
  CHECK(file->staged == GitChange::modified);
  CHECK(read_bytes(repo / "f.txt") == "v2\n");
}

// ---- Edge: rename row and unstage passing both paths --------------------------------

TEST_CASE("edge case: a rename is one staged row and unstage passes both paths" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("rename");
  const fs::path repo = env.make_repo("repo", "old name.txt", "content enough\n");
  env.git_ok(repo, {"mv", "old name.txt", "new name.txt"});
  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  REQUIRE(snap->status.files.size() == 1);
  {
    const GitFile& file = snap->status.files[0];
    CHECK(file.path == "new name.txt");
    CHECK(file.old_path == "old name.txt");
    CHECK(file.staged == GitChange::renamed);
    CHECK(file.unstaged == GitChange::none);
    CHECK_FALSE(file.untracked);
    CHECK_FALSE(file.conflicted);
  }

  GitAction unstage = path_action(GitOp::unstage, "new name.txt");
  unstage.old_path = "old name.txt";
  const ActionResult result = run_action(service, unstage);
  require_ok(result, "unstage rename");
  snap = result.snapshot;
  const GitFile* old_file = find_file(snap->status, "old name.txt");
  REQUIRE(old_file != nullptr);
  CHECK(old_file->staged == GitChange::none);
  CHECK(old_file->unstaged == GitChange::deleted);
  const GitFile* new_file = find_file(snap->status, "new name.txt");
  REQUIRE(new_file != nullptr);
  CHECK(new_file->untracked);
  CHECK(new_file->staged == GitChange::none);
}
