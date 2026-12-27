// GitService serialisation, cancellation, diffs, large commits and start refusals.
// Spec: docs/design/source-control.md checks 21, 22, 24, 25 and section 5.
#include "git_service_test_support.h"

TEST_CASE("check 21: a second start is refused and fake_git never sees two processes at once" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("concurrency");
  const fs::path ws = env.workspace("ws");
  const fs::path log = env.root / "fake.log";
  const fs::path fake = nexus_test::fake_program("fake_git");
  env.vars["NEXUS_FAKE_GIT_LOG"] = utf8(log);
  env.vars["NEXUS_FAKE_GIT_SLOW_COMMAND"] = "add";
  env.vars["NEXUS_FAKE_GIT_DELAY_MS"] = "250";
  GitService service(env.service_options(fake));
  service.set_workspace(ws);
  const Snap ready = wait_refresh(service);
  REQUIRE(ready->state == GitRepoState::ready);
  CHECK(ready->status.branch == "main");

  GitAction stage = path_action(GitOp::stage, "a.txt");
  std::string error;
  const std::uint64_t id = service.start(stage, error);
  REQUIRE(id != 0);
  REQUIRE(error.empty());
  const Snap immediate = service.snapshot();
  CHECK(immediate->running == id);
  REQUIRE(immediate->running_action.has_value());
  CHECK(immediate->running_action->op == GitOp::stage);
  CHECK_FALSE(immediate->cancellable);

  std::string second_error;
  std::uint64_t second = service.start(make_action(GitOp::fetch), second_error);
  CHECK(second == 0);
  CHECK(second_error == "Another git command is running.");

  REQUIRE(wait_until(
      [&] { return read_bytes(log).find(" add -A -- a.txt") != std::string::npos; }, 3s));
  second_error.clear();
  second = service.start(make_action(GitOp::fetch), second_error);
  CHECK(second == 0);
  CHECK(second_error == "Another git command is running.");

  REQUIRE(wait_until(
      [&] {
        const Snap now = service.snapshot();
        return now->running == 0 && now->last.has_value() && now->last->id == id &&
               !now->refreshing;
      },
      5s));
  const Snap done = service.snapshot();
  REQUIRE(done->last.has_value());
  CHECK(done->last->ok);

  const std::string text = read_bytes(log);
  std::set<long long> active;
  int calls = 0, dones = 0;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t end = text.find('\n', pos);
    if (end == std::string::npos) break;
    const std::string line = text.substr(pos, end - pos);
    pos = end + 1;
    if (line.rfind("call ", 0) == 0 || line.rfind("done ", 0) == 0) {
      const std::size_t pid_start = 5;
      const std::size_t pid_end = line.find(' ', pid_start);
      REQUIRE(pid_end != std::string::npos);
      const long long pid = std::stoll(line.substr(pid_start, pid_end - pid_start));
      if (line.rfind("call ", 0) == 0) {
        CHECK(active.empty());
        active.insert(pid);
        ++calls;
      } else {
        CHECK(active.erase(pid) == 1);
        ++dones;
      }
    }
  }
  CHECK(calls >= 2);
  CHECK(dones == calls);
  CHECK(active.empty());
}

TEST_CASE("check 22: stale status after set_workspace, cancel hanging fetch and bounded destructor" *
          doctest::skip(!kGitAvailable)) {
  const fs::path fake = nexus_test::fake_program("fake_git");

  SUBCASE("set_workspace during a slow status never shows old lists") {
    TestEnv env("stale-status");
    const fs::path old_ws = env.workspace("old");
    const fs::path new_ws = env.workspace("new");
    const fs::path started = env.root / "status.started";
    env.vars["NEXUS_FAKE_GIT_MODE"] = "switch-slow-status";
    env.vars["NEXUS_FAKE_GIT_OLD_DIR"] = utf8(old_ws);
    env.vars["NEXUS_FAKE_GIT_NEW_DIR"] = utf8(new_ws);
    env.vars["NEXUS_FAKE_GIT_STARTED"] = utf8(started);
    GitService service(env.service_options(fake));
    service.set_workspace(old_ws);

    std::vector<Snap> observed;
    auto record = [&] {
      const Snap now = service.snapshot();
      if (observed.empty() || observed.back().get() != now.get()) observed.push_back(now);
    };
    service.refresh();
    const auto start_deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < start_deadline &&
           trim_ascii(read_bytes(started)).empty()) {
      record();
      std::this_thread::sleep_for(5ms);
    }
    record();
    const std::string started_text = trim_ascii(read_bytes(started));
    REQUIRE_FALSE(started_text.empty());
    const DWORD old_pid = static_cast<DWORD>(std::stoul(started_text));

    const std::size_t switch_index = observed.size();
    service.set_workspace(new_ws);
    record();
    auto after_switch = service.snapshot();
    CHECK(same_path(after_switch->workspace, new_ws));
    CHECK(after_switch->status.files.empty());
    service.refresh();
    bool got_new = false;
    const auto new_deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < new_deadline) {
      record();
      const Snap now = service.snapshot();
      if (now->state == GitRepoState::ready && !now->refreshing &&
          find_file(now->status, "new.txt") != nullptr) {
        got_new = true;
        break;
      }
      std::this_thread::sleep_for(5ms);
    }
    record();
    REQUIRE(got_new);
    const Snap final_snap = service.snapshot();
    CHECK(final_snap->state == GitRepoState::ready);
    CHECK(same_path(final_snap->root, new_ws));
    const GitFile* new_file = find_file(final_snap->status, "new.txt");
    REQUIRE(new_file != nullptr);
    CHECK(new_file->untracked);

    for (std::size_t i = 0; i < observed.size(); ++i) {
      CAPTURE(i);
      CHECK(find_file(observed[i]->status, "old.txt") == nullptr);
      if (i >= switch_index) CHECK(same_path(observed[i]->workspace, new_ws));
    }
    CHECK(wait_until([&] { return !process_alive(old_pid); }, 2s));
  }

  SUBCASE("cancel ends a hanging fetch with cancelled") {
    TestEnv env("cancel-fetch");
    const fs::path ws = env.workspace("ws");
    const fs::path started = env.root / "fetch.started";
    env.vars["NEXUS_FAKE_GIT_MODE"] = "hang-fetch";
    env.vars["NEXUS_FAKE_GIT_STARTED"] = utf8(started);
    GitService service(env.service_options(fake));
    service.set_workspace(ws);
    REQUIRE(wait_refresh(service)->state == GitRepoState::ready);

    std::string error;
    const std::uint64_t id = service.start(make_action(GitOp::fetch), error);
    REQUIRE(id != 0);
    REQUIRE(error.empty());
    const Snap immediate = service.snapshot();
    CHECK(immediate->running == id);
    REQUIRE(immediate->running_action.has_value());
    CHECK(immediate->running_action->op == GitOp::fetch);
    CHECK(immediate->cancellable);
    REQUIRE(wait_until([&] { return !trim_ascii(read_bytes(started)).empty(); }, 5s));
    const DWORD pid = static_cast<DWORD>(std::stoul(trim_ascii(read_bytes(started))));
    service.cancel();
    REQUIRE(wait_until(
        [&] {
          const Snap now = service.snapshot();
          return now->running == 0 && now->last.has_value() && now->last->id == id &&
                 !now->refreshing;
        },
        5s));
    const Snap snap = service.snapshot();
    REQUIRE(snap->last.has_value());
    CHECK_FALSE(snap->last->ok);
    CHECK(snap->last->error.kind == GitErrorKind::cancelled);
    CHECK(snap->last->error.text == "Cancelled.");
    CHECK_FALSE(snap->cancellable);
    CHECK(wait_until([&] { return !process_alive(pid); }, 2s));
  }

  SUBCASE("destructor returns within 1 s with a hanging fetch and leaves no child") {
    TestEnv env("dtor-fetch");
    const fs::path ws = env.workspace("ws");
    const fs::path started = env.root / "fetch.started";
    env.vars["NEXUS_FAKE_GIT_MODE"] = "hang-fetch";
    env.vars["NEXUS_FAKE_GIT_STARTED"] = utf8(started);
    auto service = std::make_unique<GitService>(env.service_options(fake));
    service->set_workspace(ws);
    REQUIRE(wait_refresh(*service)->state == GitRepoState::ready);
    std::string error;
    REQUIRE(service->start(make_action(GitOp::fetch), error) != 0);
    REQUIRE(error.empty());
    REQUIRE(wait_until([&] { return !trim_ascii(read_bytes(started)).empty(); }, 5s));
    const DWORD pid = static_cast<DWORD>(std::stoul(trim_ascii(read_bytes(started))));
    const auto began = std::chrono::steady_clock::now();
    service.reset();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - began)
                             .count();
    CHECK(elapsed < 1000);
    CHECK(wait_until([&] { return !process_alive(pid); }, 2s));
  }

  SUBCASE("destructor gives a hanging commit exit_grace and leaves no child") {
    TestEnv env("dtor-commit");
    const fs::path ws = env.workspace("ws");
    const fs::path started = env.root / "commit.started";
    env.vars["NEXUS_FAKE_GIT_MODE"] = "hang-commit";
    env.vars["NEXUS_FAKE_GIT_STARTED"] = utf8(started);
    auto service = std::make_unique<GitService>(env.service_options(
        fake, [](GitLimits& limits) { limits.exit_grace = 500ms; }));
    service->set_workspace(ws);
    REQUIRE(wait_refresh(*service)->state == GitRepoState::ready);
    std::string error;
    REQUIRE(service->start(commit_action("main", "message"), error) != 0);
    REQUIRE(error.empty());
    REQUIRE(wait_until([&] { return !trim_ascii(read_bytes(started)).empty(); }, 5s));
    const DWORD pid = static_cast<DWORD>(std::stoul(trim_ascii(read_bytes(started))));
    const auto began = std::chrono::steady_clock::now();
    service.reset();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - began)
                             .count();
    CHECK(elapsed >= 400);
    CHECK(elapsed < 1500);
    CHECK(wait_until([&] { return !process_alive(pid); }, 2s));
  }
}

// ---- Diffs, large commits and start refusals -----------------------------------------

TEST_CASE("check 24: untracked, staged, unstaged, empty, 5 MiB and binary diffs; poll keeps lists" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("diffs");
  const fs::path repo = env.root / "repo";
  fs::create_directories(repo);
  env.git_ok(repo, {"init", "-q"});
  write_bytes(repo / "unstaged.txt", "one\ntwo\n");
  write_bytes(repo / "staged.txt", "base\n");
  env.git_ok(repo, {"add", "-A"});
  env.git_ok(repo, {"commit", "-q", "-m", "base"});
  write_bytes(repo / "unstaged.txt", "one\nthree\n");
  write_bytes(repo / "staged.txt", "new\n");
  env.git_ok(repo, {"add", "--", "staged.txt"});
  write_bytes(repo / "u.txt", "hello\n");
  write_bytes(repo / "empty.txt", "");
  write_bytes(repo / "bin.dat", std::string("a\0b\n", 4));
  std::string big;
  big.reserve(5u * 1024u * 1024u);
  while (big.size() < 5u * 1024u * 1024u)
    big += "abcdefghijklmnopqrstuvwxyz0123456789\n";
  write_bytes(repo / "big.txt", big);

  GitService service(env.service_options());
  service.set_workspace(repo);
  REQUIRE(wait_refresh(service)->state == GitRepoState::ready);

  auto check_request = [&](DiffRequest request, std::chrono::milliseconds limit = 10s) {
    const Snap snap = load_diff(service, request, limit);
    REQUIRE(snap->diff.has_value());
    CHECK(snap->diff->request == request);
    CHECK_FALSE(snap->diff->loading);
    CHECK(snap->diff->error.empty());
    return snap->diff->diff;
  };
  auto has_line = [](const GitDiff& diff, DiffLineKind kind, std::string_view text) {
    for (const DiffLine& line : diff.lines)
      if (line.kind == kind && line.text == text) return true;
    return false;
  };

  {
    GitDiff diff = check_request({DiffRequest{"u.txt", "", DiffSide::untracked}});
    CHECK_FALSE(diff.binary);
    CHECK_FALSE(diff.truncated);
    CHECK(diff.added >= 1);
    CHECK(has_line(diff, DiffLineKind::added, "hello"));

    diff = check_request({DiffRequest{"staged.txt", "", DiffSide::staged}});
    CHECK(diff.added == 1);
    CHECK(diff.removed == 1);
    CHECK(has_line(diff, DiffLineKind::added, "new"));
    CHECK(has_line(diff, DiffLineKind::removed, "base"));

    diff = check_request({DiffRequest{"unstaged.txt", "", DiffSide::unstaged}});
    CHECK(diff.added == 1);
    CHECK(diff.removed == 1);
    CHECK(has_line(diff, DiffLineKind::added, "three"));
    CHECK(has_line(diff, DiffLineKind::removed, "two"));
  }
  {
    const GitDiff diff = check_request({DiffRequest{"empty.txt", "", DiffSide::untracked}});
    CHECK_FALSE(diff.binary);
    CHECK_FALSE(diff.truncated);
    CHECK(diff.added == 0);
    CHECK(diff.removed == 0);
    for (const DiffLine& line : diff.lines) {
      CHECK(line.kind != DiffLineKind::added);
      CHECK(line.kind != DiffLineKind::removed);
      CHECK(line.kind != DiffLineKind::context);
    }
  }
  {
    const GitDiff diff =
        check_request({DiffRequest{"big.txt", "", DiffSide::untracked}}, 15s);
    CHECK(diff.truncated);
    CHECK_FALSE(diff.binary);
  }
  {
    const GitDiff diff = check_request({DiffRequest{"bin.dat", "", DiffSide::untracked}});
    CHECK(diff.binary);
    CHECK_FALSE(diff.truncated);
    CHECK(diff.added == 0);
    CHECK(diff.removed == 0);
  }
}

TEST_CASE("check 24: a poll with no change publishes the same lists" * doctest::skip(!kGitAvailable)) {
  TestEnv env("poll");
  const fs::path repo = env.make_repo("repo", "f.txt", "base\n");
  write_bytes(repo / "f.txt", "changed\n");
  GitService service(env.service_options());
  service.set_workspace(repo);
  Snap before = wait_refresh(service);
  REQUIRE(before->state == GitRepoState::ready);
  const Snap with_diff = load_diff(service, DiffRequest{"f.txt", "", DiffSide::unstaged});
  REQUIRE(with_diff->diff.has_value());
  before = with_diff;

  service.refresh(GitRefresh::poll);
  const std::uint64_t before_version = before->version;
  bool saw_refreshing = false;
  const bool finished = wait_until(
      [&] {
        const Snap now = service.snapshot();
        if (now->refreshing) saw_refreshing = true;
        return !now->refreshing && now->version > before_version;
      },
      5s);
  REQUIRE(finished);
  const Snap after = service.snapshot();
  CHECK_FALSE(after->refreshing);
  CHECK(after->state == GitRepoState::ready);
  CHECK(after->status == before->status);
  CHECK(after->branches == before->branches);
  CHECK(after->remotes == before->remotes);
  CHECK(after->history == before->history);
  REQUIRE(after->diff.has_value());
  REQUIRE(before->diff.has_value());
  CHECK(after->diff->request == before->diff->request);
  CHECK(after->diff->diff == before->diff->diff);
  (void)saw_refreshing;
}

TEST_CASE("check 25: a 40 KiB commit message succeeds and CRLF becomes LF" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("big-commit");
  const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
  write_bytes(repo / "f.txt", "v2\n");
  GitService service(env.service_options());
  service.set_workspace(repo);
  REQUIRE(wait_refresh(service)->state == GitRepoState::ready);
  require_ok(run_action(service, path_action(GitOp::stage, "f.txt")), "stage");

  const std::string message = "Big message\n\n" + std::string(40000, 'x');
  ActionResult committed = run_action(service, commit_action("main", message), 15s);
  require_ok(committed, "40 KiB commit");
  Snap snap = committed.snapshot;
  CHECK(snap->status.files.empty());
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].subject == "Big message");
  Snap loaded = load_commit(service, snap->history[0].oid, 15s);
  REQUIRE(loaded->commit.has_value());
  CHECK(loaded->commit->error.empty());
  CHECK(loaded->commit->details.message == message);
  CHECK(loaded->commit->details.message.size() == message.size());

  write_bytes(repo / "f.txt", "v3\n");
  require_ok(run_action(service, path_action(GitOp::stage, "f.txt")), "stage again");
  committed = run_action(service, commit_action("main", "line1\r\nline2"));
  require_ok(committed, "CRLF commit");
  snap = committed.snapshot;
  REQUIRE(!snap->history.empty());
  CHECK(snap->history[0].subject == "line1 line2");
  loaded = load_commit(service, snap->history[0].oid);
  REQUIRE(loaded->commit.has_value());
  CHECK(loaded->commit->details.message == "line1\nline2");
}

TEST_CASE("section 5: start refuses with the exact first-match strings and show rejects bad ids" *
          doctest::skip(!kGitAvailable)) {
  SUBCASE("no workspace and not a repository") {
    TestEnv env("start-refuse-state");
    GitService empty(env.service_options());
    empty.set_workspace({});
    std::string error = "keep";
    CHECK(empty.start(make_action(GitOp::fetch), error) == 0);
    CHECK(error == "Choose a workspace folder.");
    error = "keep";
    CHECK(empty.start(make_action(GitOp::init), error) == 0);
    CHECK(error == "Choose a workspace folder.");

    const fs::path plain = env.workspace("plain");
    GitService service(env.service_options());
    service.set_workspace(plain);
    REQUIRE(wait_refresh(service)->state == GitRepoState::not_repository);
    error = "keep";
    CHECK(service.start(make_action(GitOp::fetch), error) == 0);
    CHECK(error == "There is no git repository here.");
    error = "keep";
    CHECK(service.start(path_action(GitOp::stage, "f.txt"), error) == 0);
    CHECK(error == "There is no git repository here.");
    CHECK(service.snapshot()->running == 0);
  }

  SUBCASE("ready repository refusals and an invalid show id") {
    TestEnv env("start-refuse-ready");
    const fs::path repo = env.make_repo("repo", "f.txt", "base\n");
    GitService service(env.service_options());
    service.set_workspace(repo);
    REQUIRE(wait_refresh(service)->state == GitRepoState::ready);

    auto refuse = [&](const GitAction& action, std::string_view expected) {
      std::string error = "keep";
      const std::uint64_t id = service.start(action, error);
      CHECK(id == 0);
      CHECK(error == expected);
      CHECK(service.snapshot()->running == 0);
    };
    refuse(make_action(GitOp::init), "This folder cannot be initialized.");
    refuse(path_action(GitOp::stage, "../escape.txt"),
           "That file is not in the repository.");
    refuse(text_action(GitOp::create_branch, "bad name"),
           "That is not a valid branch name.");
    refuse(commit_action("main", "  \n\t"), "Enter a commit message.");
    {
      GitAction action = make_action(GitOp::push);
      action.branch = "main";
      action.remote = "-bad";
      refuse(action, "Choose a remote.");
    }
    {
      GitAction action = make_action(GitOp::push);
      action.branch = "";
      action.remote = "origin";
      refuse(action, "Switch to a branch first.");
    }
    {
      GitAction action = make_action(GitOp::pull);
      action.branch = "";
      refuse(action, "Switch to a branch first.");
    }

    service.show_commit("not-a-hash");
    const bool got_error = wait_until(
        [&] {
          const Snap now = service.snapshot();
          return now->commit.has_value() &&
                 now->commit->error == "That commit id is not valid.";
        },
        3s);
    REQUIRE(got_error);
    CHECK(service.snapshot()->commit->error == "That commit id is not valid.");
  }
}

