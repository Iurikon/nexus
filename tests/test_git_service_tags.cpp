// Real-git GitService tests for tags (checks D6-D10).
// Spec: docs/design/releases-ports-scores.md sections 4.1, 4.2 and 4.5.
#include "git_service_test_support.h"

namespace {

GitAction create_tag_act(std::string name, std::string oid) {
  GitAction action;
  action.op = GitOp::create_tag;
  action.text = std::move(name);
  action.oid = std::move(oid);
  return action;
}

GitAction push_tag_act(std::string name, std::string oid, std::string remote) {
  GitAction action;
  action.op = GitOp::push_tag;
  action.text = std::move(name);
  action.oid = std::move(oid);
  action.remote = std::move(remote);
  return action;
}

const GitTag* find_tag(const GitSnapshot& snap, std::string_view name) {
  for (const GitTag& tag : snap.tags)
    if (tag.name == name) return &tag;
  return nullptr;
}

}  // namespace

TEST_CASE("D6 and D7: create_tag adds a lightweight tag without pushing and rejects duplicates" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("tags-create");
  const fs::path remote = env.make_bare("origin.git");
  const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
  env.git_ok(repo, {"remote", "add", "origin", utf8(remote)});

  GitService service(env.service_options());
  service.set_workspace(repo);
  const Snap initial = wait_refresh(service);
  REQUIRE(initial->state == GitRepoState::ready);
  REQUIRE_FALSE(initial->status.oid.empty());
  const std::string head_oid = initial->status.oid;

  const ActionResult created = run_action(service, create_tag_act("0.0.1", head_oid));
  require_ok(created, "create 0.0.1");
  const GitTag* tag = find_tag(*created.snapshot, "0.0.1");
  REQUIRE(tag != nullptr);
  CHECK(tag->oid == head_oid);
  CHECK(tag->commit == head_oid);
  // Creating never pushes.
  CHECK(trim_ascii(env.git_ok(remote, {"tag", "-l"})) == "");

  // D7: creating it again gives exists with the exact text.
  const ActionResult dup = run_action(service, create_tag_act("0.0.1", head_oid));
  REQUIRE(dup.last() != nullptr);
  CHECK_FALSE(dup.last()->ok);
  CHECK(dup.last()->error.kind == GitErrorKind::exists);
  CHECK(dup.last()->error.text == "There is already a tag with this name.");
}

TEST_CASE("D8 and D9: push_tag pushes only the chosen tag and reports up-to-date and diverged" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("tags-push");
  const fs::path remote = env.make_bare("origin.git");
  const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
  env.git_ok(repo, {"remote", "add", "origin", utf8(remote)});
  env.git_ok(repo, {"config", "push.followTags", "true"});
  env.git_ok(repo, {"tag", "-a", "-m", "annotated", "ann"});

  GitService service(env.service_options());
  service.set_workspace(repo);
  const Snap initial = wait_refresh(service);
  REQUIRE(initial->state == GitRepoState::ready);
  const std::string commit1 = initial->status.oid;

  require_ok(run_action(service, create_tag_act("0.0.1", commit1)), "create 0.0.1");
  const ActionResult after_two = run_action(service, create_tag_act("0.0.2", commit1));
  require_ok(after_two, "create 0.0.2");

  const GitTag* tag1 = find_tag(*after_two.snapshot, "0.0.1");
  REQUIRE(tag1 != nullptr);

  // D8: push 0.0.1; remote gets ONLY 0.0.1 (not 0.0.2, not annotated tag ann).
  const ActionResult pushed = run_action(service, push_tag_act("0.0.1", tag1->oid, "origin"));
  require_ok(pushed, "push 0.0.1");
  CHECK(trim_ascii(env.git_ok(remote, {"tag", "-l"})) == "0.0.1");

  // D9 part 1: pushing 0.0.1 again -> exists ("already has this tag").
  const ActionResult up_to_date = run_action(service, push_tag_act("0.0.1", tag1->oid, "origin"));
  REQUIRE(up_to_date.last() != nullptr);
  CHECK_FALSE(up_to_date.last()->ok);
  CHECK(up_to_date.last()->error.kind == GitErrorKind::exists);
  CHECK(up_to_date.last()->error.text ==
        "The remote already has this tag. Nothing was pushed, so no release build starts.");
  CHECK(trim_ascii(env.git_ok(remote, {"rev-parse", "refs/tags/0.0.1"})) == commit1);

  // D9 part 2: local tag 0.0.1 moved to a second commit; remote still has commit1 -> exists.
  write_bytes(repo / "f.txt", "v2\n");
  env.git_ok(repo, {"add", "f.txt"});
  env.git_ok(repo, {"commit", "-q", "-m", "second"});
  const std::string commit2 = trim_ascii(env.git_ok(repo, {"rev-parse", "HEAD"}));
  REQUIRE(commit2 != commit1);
  env.git_ok(repo, {"tag", "-f", "0.0.1", commit2});

  const ActionResult diverged = run_action(service, push_tag_act("0.0.1", commit2, "origin"));
  REQUIRE(diverged.last() != nullptr);
  CHECK_FALSE(diverged.last()->ok);
  CHECK(diverged.last()->error.kind == GitErrorKind::exists);
  CHECK(diverged.last()->error.text ==
        "The remote already has another tag with this name. Choose the next version.");
  CHECK(trim_ascii(env.git_ok(remote, {"rev-parse", "refs/tags/0.0.1"})) == commit1);
}

TEST_CASE("D10: changed HEAD, changed tag, and unknown remote are rejected" *
          doctest::skip(!kGitAvailable)) {
  TestEnv env("tags-changed");
  const fs::path remote = env.make_bare("origin.git");
  const fs::path repo = env.make_repo("repo", "f.txt", "v1\n");
  env.git_ok(repo, {"remote", "add", "origin", utf8(remote)});

  GitService service(env.service_options());
  service.set_workspace(repo);
  const Snap initial = wait_refresh(service);
  REQUIRE(initial->state == GitRepoState::ready);
  const std::string old_oid = initial->status.oid;

  // Move HEAD externally after the user looked.
  write_bytes(repo / "f.txt", "v2\n");
  env.git_ok(repo, {"add", "f.txt"});
  env.git_ok(repo, {"commit", "-q", "-m", "moved"});

  const ActionResult moved = run_action(service, create_tag_act("0.0.1", old_oid));
  REQUIRE(moved.last() != nullptr);
  CHECK_FALSE(moved.last()->ok);
  CHECK(moved.last()->error.kind == GitErrorKind::changed);
  CHECK(moved.last()->error.text == "The current commit has changed. Check it and try again.");
  CHECK(trim_ascii(env.git_ok(repo, {"tag", "-l"})) == "");

  // Push a tag that no longer exists or points elsewhere -> changed.
  const std::string new_oid = trim_ascii(env.git_ok(repo, {"rev-parse", "HEAD"}));
  require_ok(run_action(service, create_tag_act("0.0.1", new_oid)), "create 0.0.1 on new HEAD");
  env.git_ok(repo, {"tag", "-d", "0.0.1"});
  const ActionResult gone = run_action(service, push_tag_act("0.0.1", new_oid, "origin"));
  REQUIRE(gone.last() != nullptr);
  CHECK_FALSE(gone.last()->ok);
  CHECK(gone.last()->error.kind == GitErrorKind::changed);
  CHECK(gone.last()->error.text == "The tag has changed. Check it and try again.");

  // Unknown remote -> invalid.
  require_ok(run_action(service, create_tag_act("0.0.2", new_oid)), "create 0.0.2");
  const ActionResult bad_remote = run_action(service, push_tag_act("0.0.2", new_oid, "nope"));
  REQUIRE(bad_remote.last() != nullptr);
  CHECK_FALSE(bad_remote.last()->ok);
  CHECK(bad_remote.last()->error.kind == GitErrorKind::invalid);
  CHECK(bad_remote.last()->error.text == "Choose a remote.");
}
