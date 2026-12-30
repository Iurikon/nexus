// GitService discard rules, index.lock retries and worktree/subfolder workspaces.
// Spec: docs/design/source-control.md checks 14, 19 and 23.
#include "git_service_test_support.h"

// ---- Discards, lock retries and worktrees --------------------------------------------

TEST_CASE("check 14: tracked, untracked, folder, intent-to-add and deleted discards" *
          doctest::skip(!kGitAvailable)) {
  SUBCASE("tracked discard restores the index version and keeps the staged change") {
    TestEnv env("discard-tracked");
    const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
    write_bytes(repo / "f.txt", "v2\n");
    env.git_ok(repo, {"add", "--", "f.txt"});
    write_bytes(repo / "f.txt", "v3\n");
    GitService service(env.service_options());
    service.set_workspace(repo);
    const Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    const GitFile* before = find_file(snap->status, "f.txt");
    REQUIRE(before != nullptr);
    CHECK(before->staged == GitChange::modified);
    CHECK(before->unstaged == GitChange::modified);

    const ActionResult result = run_action(service, path_action(GitOp::discard, "f.txt"));
    require_ok(result, "discard tracked");
    CHECK(read_bytes(repo / "f.txt") == "v2\n");
    const GitFile* after = find_file(result.snapshot->status, "f.txt");
    REQUIRE(after != nullptr);
    CHECK(after->staged == GitChange::modified);
    CHECK(after->unstaged == GitChange::none);
    CHECK_FALSE(after->untracked);
    CHECK(result.snapshot->status.files.size() == 1);
  }

  SUBCASE("untracked false never deletes; untracked true deletes only that file") {
    TestEnv env("discard-untracked");
    const fs::path repo = env.make_repo("repo");
    write_bytes(repo / "u one.txt", "one\n");
    write_bytes(repo / "u two.txt", "two\n");
    GitService service(env.service_options());
    service.set_workspace(repo);
    REQUIRE(wait_refresh(service)->state == GitRepoState::ready);

    GitAction no_delete = path_action(GitOp::discard, "u one.txt");
    no_delete.untracked = false;
    ActionResult result = run_action(service, no_delete);
    REQUIRE(result.id != 0);
    REQUIRE(result.refused.empty());
    const GitResult* failed = result.last();
    REQUIRE(failed != nullptr);
    CHECK_FALSE(failed->ok);
    CHECK(failed->error.kind == GitErrorKind::changed);
    CHECK(failed->error.text == "The file has changed. Check it and try again.");
    CHECK(fs::exists(repo / "u one.txt"));
    CHECK(read_bytes(repo / "u one.txt") == "one\n");
    CHECK(fs::exists(repo / "u two.txt"));

    GitAction delete_file = path_action(GitOp::discard, "u one.txt");
    delete_file.untracked = true;
    result = run_action(service, delete_file);
    require_ok(result, "discard untracked");
    CHECK_FALSE(fs::exists(repo / "u one.txt"));
    CHECK(fs::exists(repo / "u two.txt"));
    const GitFile* two = find_file(result.snapshot->status, "u two.txt");
    REQUIRE(two != nullptr);
    CHECK(two->untracked);
    CHECK(find_file(result.snapshot->status, "u one.txt") == nullptr);
    CHECK(result.snapshot->status.untracked_total == 1);

    write_bytes(repo / "base.txt", "modified\n");
    GitAction delete_tracked = path_action(GitOp::discard, "base.txt");
    delete_tracked.untracked = true;
    result = run_action(service, delete_tracked);
    REQUIRE(result.id != 0);
    REQUIRE(result.refused.empty());
    failed = result.last();
    REQUIRE(failed != nullptr);
    CHECK_FALSE(failed->ok);
    CHECK(failed->error.kind == GitErrorKind::changed);
    CHECK(failed->error.text == "The file has changed. Check it and try again.");
    CHECK(read_bytes(repo / "base.txt") == "modified\n");
  }

  SUBCASE("a path replaced by a folder is changed and its contents stay intact") {
    TestEnv env("discard-folder");
    const fs::path repo = env.make_repo("repo");
    write_bytes(repo / "replaced", "data\n");
    GitService service(env.service_options());
    service.set_workspace(repo);
    REQUIRE(wait_refresh(service)->state == GitRepoState::ready);
    fs::remove(repo / "replaced");
    fs::create_directories(repo / "replaced");
    write_bytes(repo / "replaced" / "inside.txt", "keep\n");
    GitAction action = path_action(GitOp::discard, "replaced");
    action.untracked = true;
    const ActionResult result = run_action(service, action);
    REQUIRE(result.id != 0);
    REQUIRE(result.refused.empty());
    const GitResult* failed = result.last();
    REQUIRE(failed != nullptr);
    CHECK_FALSE(failed->ok);
    CHECK(failed->error.kind == GitErrorKind::changed);
    CHECK(failed->error.text == "The file has changed. Check it and try again.");
    CHECK(fs::is_directory(repo / "replaced"));
    CHECK(read_bytes(repo / "replaced" / "inside.txt") == "keep\n");
  }

  SUBCASE("intent-to-add cannot be discarded and keeps its contents") {
    TestEnv env("discard-ita");
    const fs::path repo = env.make_repo("repo");
    write_bytes(repo / "ita.txt", "content\n");
    env.git_ok(repo, {"add", "-N", "--", "ita.txt"});
    GitService service(env.service_options());
    service.set_workspace(repo);
    const Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    const GitFile* ita = find_file(snap->status, "ita.txt");
    REQUIRE(ita != nullptr);
    CHECK(ita->staged == GitChange::none);
    CHECK(ita->unstaged == GitChange::added);
    CHECK_FALSE(ita->untracked);

    const ActionResult result = run_action(service, path_action(GitOp::discard, "ita.txt"));
    REQUIRE(result.id != 0);
    REQUIRE(result.refused.empty());
    const GitResult* failed = result.last();
    REQUIRE(failed != nullptr);
    CHECK_FALSE(failed->ok);
    CHECK(failed->error.kind == GitErrorKind::changed);
    CHECK(failed->error.text == "The file has changed. Check it and try again.");
    CHECK(read_bytes(repo / "ita.txt") == "content\n");
  }

  SUBCASE("a deleted file is staged as deleted, unstaged and restored by discard") {
    TestEnv env("discard-deleted");
    const fs::path repo = env.make_repo("repo", "f.txt", "base\n");
    fs::remove(repo / "f.txt");
    GitService service(env.service_options());
    service.set_workspace(repo);
    const Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    const GitFile* deleted = find_file(snap->status, "f.txt");
    REQUIRE(deleted != nullptr);
    CHECK(deleted->unstaged == GitChange::deleted);

    ActionResult result = run_action(service, path_action(GitOp::stage, "f.txt"));
    require_ok(result, "stage deleted");
    const GitFile* staged = find_file(result.snapshot->status, "f.txt");
    REQUIRE(staged != nullptr);
    CHECK(staged->staged == GitChange::deleted);
    CHECK(staged->unstaged == GitChange::none);

    result = run_action(service, path_action(GitOp::unstage, "f.txt"));
    require_ok(result, "unstage deleted");
    const GitFile* unstaged = find_file(result.snapshot->status, "f.txt");
    REQUIRE(unstaged != nullptr);
    CHECK(unstaged->unstaged == GitChange::deleted);
    CHECK(unstaged->staged == GitChange::none);

    result = run_action(service, path_action(GitOp::discard, "f.txt"));
    require_ok(result, "discard deleted");
    CHECK(read_bytes(repo / "f.txt") == "base\n");
    CHECK(result.snapshot->status.files.empty());
  }
}

TEST_CASE("check 19: index.lock gives locked, stays in place, and a removed lock lets stage succeed" *
          doctest::skip(!kGitAvailable)) {
  SUBCASE("a held lock fails after retries and is never deleted") {
    TestEnv env("lock-held");
    const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
    write_bytes(repo / "f.txt", "v2\n");
    const fs::path lock = repo / ".git" / "index.lock";
    write_bytes(lock, "held\n");
    GitService service(env.service_options({}, [](GitLimits& limits) {
      limits.lock_retries = {40ms, 40ms, 40ms};
    }));
    service.set_workspace(repo);
    Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);

    const ActionResult result = run_action(service, path_action(GitOp::stage, "f.txt"));
    REQUIRE(result.id != 0);
    REQUIRE(result.refused.empty());
    const GitResult* last = result.last();
    REQUIRE(last != nullptr);
    CHECK_FALSE(last->ok);
    CHECK(last->error.kind == GitErrorKind::locked);
    CHECK(last->error.text ==
          "Another git process is using this repository. Try again in a moment.");
    CHECK(fs::exists(lock));
    CHECK(read_bytes(lock) == "held\n");
    CHECK(read_bytes(repo / "f.txt") == "v2\n");
    snap = result.snapshot;
    CHECK(snap->state == GitRepoState::ready);
    const GitFile* file = find_file(snap->status, "f.txt");
    REQUIRE(file != nullptr);
    CHECK(file->unstaged == GitChange::modified);
    CHECK(file->staged == GitChange::none);
  }

  SUBCASE("a lock removed during retries lets the stage finish") {
    TestEnv env("lock-retry");
    const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
    write_bytes(repo / "f.txt", "v2\n");
    const fs::path lock = repo / ".git" / "index.lock";
    write_bytes(lock, "held\n");
    const fs::path trace = env.root / "trace2.jsonl";
    std::string trace_path = utf8(trace);
    for (char& c : trace_path)
      if (c == '\\') c = '/';
    std::string escaped_trace;
    for (const char c : trace_path) {
      if (c == '"' || c == '\\') escaped_trace.push_back('\\');
      escaped_trace.push_back(c);
    }
    const std::string existing_config = read_bytes(env.config);
    write_bytes(env.config,
                existing_config + "[trace2]\n\teventTarget = \"" + escaped_trace + "\"\n");
    GitService service(env.service_options({}, [](GitLimits& limits) {
      limits.lock_retries = {500ms, 500ms, 500ms};
    }));
    service.set_workspace(repo);
    REQUIRE(wait_refresh(service)->state == GitRepoState::ready);

    GitAction stage = path_action(GitOp::stage, "f.txt");
    std::string error;
    const std::uint64_t id = service.start(stage, error);
    REQUIRE(id != 0);
    REQUIRE(error.empty());
    bool removed = false;
    const auto trace_sid = [](std::string_view line) -> std::string_view {
      constexpr std::string_view key = "\"sid\":\"";
      const std::size_t start = line.find(key);
      if (start == std::string_view::npos) return {};
      const std::size_t from = start + key.size();
      const std::size_t end = line.find('"', from);
      return end == std::string_view::npos ? std::string_view{} : line.substr(from, end - from);
    };
    const auto failed_add_seen = [&] {
      const std::string text = read_bytes(trace);
      std::set<std::string> add_sids;
      std::size_t pos = 0;
      while (pos < text.size()) {
        const std::size_t end = text.find('\n', pos);
        const std::string_view line = std::string_view(text).substr(
            pos, end == std::string::npos ? std::string::npos : end - pos);
        if (line.find("\"event\":\"cmd_name\"") != std::string_view::npos &&
            line.find("\"name\":\"add\"") != std::string_view::npos) {
          const std::string_view sid = trace_sid(line);
          if (!sid.empty()) add_sids.emplace(sid);
        } else if (line.find("\"event\":\"exit\"") != std::string_view::npos) {
          const std::string_view sid = trace_sid(line);
          if (!sid.empty() && add_sids.count(std::string(sid)) != 0) return true;
        }
        if (end == std::string::npos) break;
        pos = end + 1;
      }
      return false;
    };
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
      const Snap now = service.snapshot();
      if (now->running == 0 && now->last.has_value() && now->last->id == id &&
          !now->refreshing)
        break;
      if (!removed && failed_add_seen() && fs::exists(lock)) {
        std::error_code ignored;
        fs::remove(lock, ignored);
        removed = true;
      }
      std::this_thread::sleep_for(5ms);
    }
    if (!removed) {
      std::error_code ignored;
      fs::remove(lock, ignored);
    }
    CHECK(removed);
    wait_until(
        [&] {
          const Snap now = service.snapshot();
          return now->running == 0 && now->last.has_value() && now->last->id == id &&
                 !now->refreshing;
        },
        5s);
    const Snap snap = service.snapshot();
    REQUIRE(snap->last.has_value());
    CHECK(snap->last->id == id);
    CHECK(snap->last->ok);
    const GitFile* file = find_file(snap->status, "f.txt");
    REQUIRE(file != nullptr);
    CHECK(file->staged == GitChange::modified);
    CHECK(file->unstaged == GitChange::none);
  }
}

TEST_CASE("check 23: subfolder workspace shows the whole repository; linked and broken worktrees" *
          doctest::skip(!kGitAvailable)) {
  SUBCASE("subfolder root is the top folder and changes outside it are listed") {
    TestEnv env("subfolder");
    const fs::path repo = env.make_repo("repo");
    const fs::path sub = repo / "sub";
    fs::create_directories(sub);
    write_bytes(repo / "outside.txt", "outside\n");
    write_bytes(sub / "inside.txt", "inside\n");
    GitService service(env.service_options());
    service.set_workspace(sub);
    const Snap snap = wait_refresh(service);
    REQUIRE(snap->state == GitRepoState::ready);
    CHECK(same_path(snap->workspace, sub));
    CHECK(same_path(snap->root, repo));
    CHECK(snap->status.branch == "main");
    const GitFile* outside = find_file(snap->status, "outside.txt");
    REQUIRE(outside != nullptr);
    CHECK(outside->untracked);
    const GitFile* inside = find_file(snap->status, "sub/inside.txt");
    REQUIRE(inside != nullptr);
    CHECK(inside->untracked);
  }

  SUBCASE("linked worktree is ready with its own branch") {
    TestEnv env("worktree");
    const fs::path repo = env.make_repo("repo");
    const fs::path wt = env.root / "wt";
    env.git_ok(repo, {"worktree", "add", "-q", "-b", "wtbranch", utf8(wt)});
    GitService service(env.service_options());
    service.set_workspace(wt);
    const Snap snap = wait_refresh(service);
    CHECK(snap->state == GitRepoState::ready);
    CHECK(snap->status.branch == "wtbranch");
    CHECK(same_path(snap->root, wt));
    CHECK(snap->status.files.empty());
  }

  SUBCASE("a broken worktree link is state error without a fix command") {
    TestEnv env("broken-worktree");
    const fs::path repo = env.make_repo("repo");
    const fs::path wt = env.root / "broken";
    env.git_ok(repo, {"worktree", "add", "-q", "-b", "broken", utf8(wt)});
    const std::string broken_gitdir = "gitdir: " + utf8(env.root / "missing-gitdir") + "\n";
    std::error_code rm_err;
    REQUIRE(fs::remove(wt / ".git", rm_err));
    REQUIRE(!rm_err);
    write_bytes(wt / ".git", broken_gitdir);
    REQUIRE(read_bytes(wt / ".git") == broken_gitdir);
    GitService service(env.service_options());
    service.set_workspace(wt);
    const Snap snap = wait_refresh(service);
    CHECK(snap->state == GitRepoState::error);
    CHECK_FALSE(snap->detail.empty());
    CHECK(snap->fix_command.empty());
  }
}

