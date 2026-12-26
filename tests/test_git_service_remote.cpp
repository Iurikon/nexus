// GitService push, pull, remote tracking protection and rejection errors.
// Spec: docs/design/source-control.md checks 17 and 18.
#include "git_service_test_support.h"

TEST_CASE("check 17: first push sets upstream, a second repository pushes, pull fast-forwards" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("push-pull");
  const fs::path bare = env.make_bare("remote.git");
  const fs::path local = env.make_repo("local", "a.txt", "v1\n");
  env.git_ok(local, {"remote", "add", "origin", utf8(bare)});
  GitService service(env.service_options());
  service.set_workspace(local);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  CHECK(snap->remotes == std::vector<std::string>{"origin"});
  CHECK(snap->status.upstream.empty());

  GitAction push = make_action(GitOp::push);
  push.branch = "main";
  ActionResult first = run_action(service, push);
  require_ok(first, "first push");
  snap = first.snapshot;
  CHECK(snap->status.upstream == "origin/main");
  CHECK_FALSE(snap->status.upstream_gone);
  CHECK(snap->status.ahead == 0);
  CHECK(snap->status.behind == 0);
  const GitBranch* main_branch = find_branch(snap->branches, "main");
  REQUIRE(main_branch != nullptr);
  CHECK(main_branch->current);
  CHECK(main_branch->upstream == "origin/main");
  const std::string local_oid = snap->status.oid;
  CHECK(env.remote_head(bare) == local_oid);

  const fs::path second = env.root / "second";
  env.git_ok(env.root, {"clone", "-q", utf8(bare), utf8(second)});
  write_bytes(second / "b.txt", "second\n");
  env.commit_all(second, "second");
  GitService second_service(env.service_options());
  second_service.set_workspace(second);
  Snap second_snap = wait_refresh(second_service);
  REQUIRE(second_snap->state == GitRepoState::ready);
  CHECK(second_snap->status.branch == "main");
  CHECK(second_snap->status.upstream == "origin/main");
  CHECK(second_snap->status.ahead == 1);
  GitAction second_push = make_action(GitOp::push);
  second_push.branch = "main";
  ActionResult pushed = run_action(second_service, second_push);
  require_ok(pushed, "second push");
  const std::string second_oid = env.remote_head(bare);
  CHECK(second_oid != local_oid);
  CHECK(env.remote_head(bare, "refs/heads/main") == second_oid);

  GitAction pull = make_action(GitOp::pull);
  pull.branch = "main";
  ActionResult pulled = run_action(service, pull);
  require_ok(pulled, "pull fast-forward");
  snap = pulled.snapshot;
  CHECK(snap->status.branch == "main");
  CHECK(snap->status.ahead == 0);
  CHECK(snap->status.behind == 0);
  CHECK(snap->status.files.empty());
  CHECK(read_bytes(local / "b.txt") == "second\n");
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].oid == second_oid);
  CHECK(snap->history[0].subject == "second");
}

TEST_CASE("check 17: rejected push does not force and a diverged pull keeps both sides intact" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("push-diverge");
  const fs::path bare = env.make_bare("remote.git");
  const fs::path local = env.make_repo("local", "a.txt", "base\n");
  env.git_ok(local, {"remote", "add", "origin", utf8(bare)});
  env.git_ok(local, {"push", "-q", "--set-upstream", "origin", "main"});
  const fs::path second = env.root / "second";
  env.git_ok(env.root, {"clone", "-q", utf8(bare), utf8(second)});
  write_bytes(second / "b.txt", "second\n");
  env.commit_all(second, "second");
  env.git_ok(second, {"push", "-q", "origin", "main"});
  write_bytes(local / "c.txt", "local\n");
  env.commit_all(local, "local");
  const std::string remote_before = env.remote_head(bare);

  GitService service(env.service_options());
  service.set_workspace(local);
  Snap snap = wait_refresh(service);
  REQUIRE(snap->state == GitRepoState::ready);
  CHECK(snap->status.branch == "main");
  const std::string local_oid = snap->status.oid;

  GitAction push = make_action(GitOp::push);
  push.branch = "main";
  ActionResult rejected = run_action(service, push);
  REQUIRE(rejected.id != 0);
  REQUIRE(rejected.refused.empty());
  const GitResult* last = rejected.last();
  REQUIRE(last != nullptr);
  CHECK_FALSE(last->ok);
  CHECK(last->error.kind == GitErrorKind::rejected);
  CHECK(last->error.text ==
        "The remote has commits you do not have. Pull first, then push again.");
  CHECK(env.remote_head(bare) == remote_before);
  CHECK(env.remote_head(bare) != local_oid);
  CHECK(fs::exists(local / "c.txt"));

  GitAction pull = make_action(GitOp::pull);
  pull.branch = "main";
  ActionResult diverged = run_action(service, pull);
  REQUIRE(diverged.id != 0);
  REQUIRE(diverged.refused.empty());
  last = diverged.last();
  REQUIRE(last != nullptr);
  CHECK_FALSE(last->ok);
  CHECK(last->error.kind == GitErrorKind::not_fast_forward);
  CHECK(last->error.text ==
        "Your branch and its upstream have both changed. Merge or rebase in the Terminal "
        "tab.");
  snap = diverged.snapshot;
  CHECK(read_bytes(local / "c.txt") == "local\n");
  CHECK_FALSE(fs::exists(local / "b.txt"));
  CHECK(snap->status.branch == "main");
  CHECK(snap->status.ahead == 1);
  CHECK(snap->status.behind == 1);
  const std::string fetched =
      trim_ascii(env.git_ok(local, {"rev-parse", "refs/remotes/origin/main"}));
  CHECK(fetched == remote_before);
}

TEST_CASE("check 18: push refuses a branch tracking another ref and a local branch" *
          doctest::skip(!kGitAvailable)) {
  SUBCASE("feature tracking origin/main under another name") {
    TestEnv env("push-track-remote");
    const fs::path bare = env.make_bare("remote.git");
    const fs::path local = env.make_repo("local", "a.txt", "base\n");
    env.git_ok(local, {"remote", "add", "origin", utf8(bare)});
    env.git_ok(local, {"push", "-q", "--set-upstream", "origin", "main"});
    const std::string main_oid = env.remote_head(bare);
    env.git_ok(local, {"branch", "--track", "feature", "origin/main"});
    env.git_ok(local, {"switch", "-q", "feature"});
    GitService service(env.service_options());
    service.set_workspace(local);
    Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    CHECK(snap->status.branch == "feature");
    CHECK(snap->status.upstream == "origin/main");

    GitAction push = make_action(GitOp::push);
    push.branch = "feature";
    ActionResult refused = run_action(service, push);
    REQUIRE(refused.id != 0);
    REQUIRE(refused.refused.empty());
    const GitResult* last = refused.last();
    REQUIRE(last != nullptr);
    CHECK_FALSE(last->ok);
    CHECK(last->error.kind == GitErrorKind::invalid);
    CHECK(last->error.text ==
          "This branch tracks origin/main, which has another name. Push it in the Terminal "
          "tab.");
    CHECK(env.remote_head(bare) == main_oid);
    const ProcessExit feature_ref =
        env.git_run(env.root, {"--git-dir", utf8(bare), "show-ref", "--verify",
                               "refs/heads/feature"});
    CHECK(feature_ref.code != 0);
  }

  SUBCASE("a branch tracking a local branch and a missing remote") {
    TestEnv env("push-track-local");
    const fs::path bare = env.make_bare("remote.git");
    const fs::path local = env.make_repo("local", "a.txt", "base\n");
    env.git_ok(local, {"remote", "add", "origin", utf8(bare)});
    env.git_ok(local, {"push", "-q", "--set-upstream", "origin", "main"});
    env.git_ok(local, {"branch", "localonly"});
    env.git_ok(local, {"branch", "--set-upstream-to=main", "localonly"});
    env.git_ok(local, {"switch", "-q", "localonly"});
    GitService service(env.service_options());
    service.set_workspace(local);
    Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    CHECK(snap->status.branch == "localonly");

    GitAction push = make_action(GitOp::push);
    push.branch = "localonly";
    ActionResult refused = run_action(service, push);
    REQUIRE(refused.id != 0);
    REQUIRE(refused.refused.empty());
    const GitResult* last = refused.last();
    REQUIRE(last != nullptr);
    CHECK_FALSE(last->ok);
    CHECK(last->error.kind == GitErrorKind::invalid);
    CHECK(last->error.text ==
          "This branch tracks a local branch. Push it in the Terminal tab.");

    env.git_ok(local, {"switch", "-q", "main"});
    snap = wait_refresh(service);
    REQUIRE(snap->status.branch == "main");
    GitAction unknown_remote = make_action(GitOp::push);
    unknown_remote.branch = "main";
    unknown_remote.remote = "nowhere";
    ActionResult no_remote = run_action(service, unknown_remote);
    REQUIRE(no_remote.id != 0);
    last = no_remote.last();
    REQUIRE(last != nullptr);
    CHECK_FALSE(last->ok);
    CHECK(last->error.kind == GitErrorKind::invalid);
    CHECK(last->error.text == "Choose a remote.");
  }

  SUBCASE("a repository without any remote refuses push with Choose a remote") {
    TestEnv env("push-no-remote");
    const fs::path local = env.make_repo("local", "a.txt", "base\n");
    GitService service(env.service_options());
    service.set_workspace(local);
    Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    GitAction push = make_action(GitOp::push);
    push.branch = "main";
    ActionResult refused = run_action(service, push);
    REQUIRE(refused.id != 0);
    REQUIRE(refused.refused.empty());
    const GitResult* last = refused.last();
    REQUIRE(last != nullptr);
    CHECK_FALSE(last->ok);
    CHECK(last->error.kind == GitErrorKind::invalid);
    CHECK(last->error.text == "Choose a remote.");
  }
}

