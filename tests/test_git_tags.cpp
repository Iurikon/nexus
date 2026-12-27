// Pure git tag contract tests (checks D1-D5 and section 4.1-4.2).
// Spec: docs/design/releases-ports-scores.md section 4.
#include <doctest/doctest.h>

#include <string>
#include <string_view>
#include <vector>

#include <nexus/git.h>
#include <nexus/process.h>

using namespace nexus;

namespace {

const std::string kOid = "0123456789abcdef0123456789abcdef01234567";

ProcessExit failed_exit(std::string stderr_text) {
  ProcessExit exit;
  exit.reason = ProcessExit::Reason::exited;
  exit.code = 1;
  exit.stderr_tail = std::move(stderr_text);
  return exit;
}

}  // namespace

TEST_CASE("D1: parse_git_tags parses lightweight and annotated tags") {
  CHECK(kGitMaxTags == 1000);

  using namespace std::string_view_literals;
  const std::string_view bytes = "0.0.1\0<a>\0\0\nann\0<b>\0<a>\0\n"sv;
  std::vector<GitTag> out = {GitTag{"stale", "x", "x"}};
  REQUIRE(parse_git_tags(bytes, out));
  REQUIRE(out.size() == 2);
  CHECK(out[0] == GitTag{"0.0.1", "<a>", "<a>"});
  CHECK(out[1] == GitTag{"ann", "<b>", "<a>"});

  std::vector<GitTag> empty = {GitTag{"stale", "x", "x"}};
  CHECK(parse_git_tags("", empty));
  CHECK(empty.empty());
}

TEST_CASE("D2: parse_git_tags rejects malformed input and leaves out unchanged") {
  using namespace std::string_view_literals;
  const std::vector<GitTag> initial = {GitTag{"keep", "1", "1"}};

  std::vector<GitTag> out = initial;
  const std::string_view missing_last_nul = "0.0.1\0<a>\0\0\nann\0<b>\0<a>\n"sv;
  CHECK_FALSE(parse_git_tags(missing_last_nul, out));
  CHECK(out == initial);

  out = initial;
  const std::string_view truncated = "0.0.1\0<a>"sv;
  CHECK_FALSE(parse_git_tags(truncated, out));
  CHECK(out == initial);
}

TEST_CASE("D3: suggested_git_tag and is_version_tag") {
  CHECK(is_version_tag("0.0.1"));
  CHECK(is_version_tag("0.0.10"));
  CHECK(is_version_tag("12.34.56"));
  CHECK_FALSE(is_version_tag("v1.0.0"));
  CHECK_FALSE(is_version_tag("01.0.0"));
  CHECK_FALSE(is_version_tag("1.2"));
  CHECK_FALSE(is_version_tag("1.2.3-rc1"));
  CHECK_FALSE(is_version_tag("latest"));
  CHECK_FALSE(is_version_tag("1000000000.0.0"));  // > 9 digits
  CHECK_FALSE(is_version_tag(""));

  CHECK(suggested_git_tag({}) == "0.0.1");
  CHECK(suggested_git_tag({GitTag{"0.0.9", "a", "a"}, GitTag{"0.0.10", "b", "b"}}) == "0.0.11");
  CHECK(suggested_git_tag({GitTag{"0.2.0", "a", "a"}, GitTag{"0.1.7", "b", "b"}}) == "0.2.1");
  CHECK(suggested_git_tag({GitTag{"v1.0.0", "a", "a"}, GitTag{"01.0.0", "b", "b"},
                           GitTag{"latest", "c", "c"}}) == "0.0.1");
}

TEST_CASE("D4: valid_git_tag_name accepts valid names and rejects bad ones") {
  CHECK(valid_git_tag_name("0.0.1"));
  CHECK(valid_git_tag_name("rel/1"));
  CHECK_FALSE(valid_git_tag_name("-x"));
  CHECK_FALSE(valid_git_tag_name("a b"));
  CHECK_FALSE(valid_git_tag_name("a..b"));
  CHECK_FALSE(valid_git_tag_name("a.lock"));
  CHECK_FALSE(valid_git_tag_name(""));
}

TEST_CASE("D5: git_action_args for create_tag and push_tag are exact") {
  GitAction create;
  create.op = GitOp::create_tag;
  create.text = "0.0.1";
  create.oid = kOid;
  const auto create_cmds = git_action_args(create);
  REQUIRE(create_cmds.size() == 1);
  CHECK(create_cmds[0] == std::vector<std::string>{"tag", "--no-sign", "--", "0.0.1", kOid});

  GitAction push;
  push.op = GitOp::push_tag;
  push.text = "0.0.1";
  push.oid = kOid;
  push.remote = "origin";
  const auto push_cmds = git_action_args(push);
  REQUIRE(push_cmds.size() == 1);
  CHECK(push_cmds[0] ==
        std::vector<std::string>{"push", "--porcelain", "--no-progress", "--no-follow-tags", "--",
                                 "origin", "refs/tags/0.0.1:refs/tags/0.0.1"});
}

TEST_CASE("section 4.2: check_git_action and explain_git_failure for tags") {
  SUBCASE("check_git_action validates name, oid and remote") {
    GitAction bad_create;
    bad_create.op = GitOp::create_tag;
    bad_create.text = "-x";
    bad_create.oid = kOid;
    CHECK(check_git_action(bad_create) == "That is not a valid tag name.");

    GitAction no_oid;
    no_oid.op = GitOp::create_tag;
    no_oid.text = "0.0.1";
    CHECK(check_git_action(no_oid) == "There is no commit yet.");

    GitAction good_create;
    good_create.op = GitOp::create_tag;
    good_create.text = "0.0.1";
    good_create.oid = kOid;
    CHECK(check_git_action(good_create).empty());

    GitAction bad_push_name;
    bad_push_name.op = GitOp::push_tag;
    bad_push_name.text = "a b";
    bad_push_name.oid = kOid;
    bad_push_name.remote = "origin";
    CHECK(check_git_action(bad_push_name) == "That is not a valid tag name.");

    GitAction no_remote;
    no_remote.op = GitOp::push_tag;
    no_remote.text = "0.0.1";
    no_remote.oid = kOid;
    CHECK(check_git_action(no_remote) == "Choose a remote.");

    GitAction dash_remote = no_remote;
    dash_remote.remote = "-origin";
    CHECK(check_git_action(dash_remote) == "Choose a remote.");

    GitAction nul_remote = no_remote;
    nul_remote.remote = std::string("ori\0gin", 7);
    CHECK(check_git_action(nul_remote) == "Choose a remote.");

    GitAction no_tag_oid;
    no_tag_oid.op = GitOp::push_tag;
    no_tag_oid.text = "0.0.1";
    no_tag_oid.remote = "origin";
    CHECK(check_git_action(no_tag_oid) == "Choose a tag.");

    GitAction good_push = no_tag_oid;
    good_push.oid = kOid;
    CHECK(check_git_action(good_push).empty());
  }

  SUBCASE("explain_git_failure maps tag errors and keeps [rejected] branch-only") {
    const GitError dup_local = explain_git_failure(
        GitOp::create_tag, failed_exit("fatal: tag '0.0.1' already exists\n"), "");
    CHECK(dup_local.kind == GitErrorKind::exists);
    CHECK(dup_local.text == "There is already a tag with this name.");

    const GitError dup_remote = explain_git_failure(
        GitOp::push_tag,
        failed_exit("error: failed to push some refs\n"),
        "To origin\n!\trefs/tags/0.0.1:refs/tags/0.0.1\t[rejected] (already exists)\nDone\n");
    CHECK(dup_remote.kind == GitErrorKind::exists);
    CHECK(dup_remote.text ==
          "The remote already has another tag with this name. Choose the next version.");

    const GitError remote_rejected = explain_git_failure(
        GitOp::push_tag,
        failed_exit("! [remote rejected] 0.0.1 -> 0.0.1 (hook declined)\n"), "");
    CHECK(remote_rejected.kind == GitErrorKind::rejected);
    CHECK(remote_rejected.text == "The remote refused the push.");

    // Generic [rejected] without "already exists" must not say "Pull first" for push_tag.
    const GitError non_branch_reject = explain_git_failure(
        GitOp::push_tag, failed_exit("! [rejected] 0.0.1 -> 0.0.1 (non-fast-forward)\n"), "");
    CHECK(non_branch_reject.text.find("Pull first") == std::string::npos);

    const GitError fallback_create =
        explain_git_failure(GitOp::create_tag, failed_exit("fatal: something\n"), "");
    CHECK(fallback_create.kind == GitErrorKind::failed);
    CHECK(fallback_create.text == "Git could not create the tag.");

    const GitError fallback_push =
        explain_git_failure(GitOp::push_tag, failed_exit("fatal: something\n"), "");
    CHECK(fallback_push.kind == GitErrorKind::failed);
    CHECK(fallback_push.text == "Git could not push the tag.");
  }
}
