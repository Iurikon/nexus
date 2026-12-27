// Source Control model tests for tags (checks D11, D12 and section 4.3).
// Spec: docs/design/releases-ports-scores.md section 4.3 and 4.5.
#include <doctest/doctest.h>

#include <string>

#include <app/source_control_model.h>

using namespace nexus;
using namespace nexus::app;

namespace {

const std::string kOid = "1a2b3c456789abcdef0123456789abcdef012345";

GitSnapshot ready_snapshot() {
  GitSnapshot snap;
  snap.workspace = "C:/work";
  snap.root = "C:/work";
  snap.state = GitRepoState::ready;
  snap.status.oid = kOid;
  snap.status.branch = "main";
  snap.remotes = {"origin"};
  return snap;
}

}  // namespace

TEST_CASE("D11: action_blocks for create_tag and push_tag") {
  SUBCASE("ready repo with commit and remote allows both, even during agent run, detached HEAD or merge") {
    GitSnapshot snap = ready_snapshot();
    snap.status.branch.clear();
    snap.progress = GitProgress::merge;
    const ActionBlocks blocks = action_blocks(snap, true, "");
    CHECK(blocks.create_tag.empty());
    CHECK(blocks.push_tag.empty());
  }

  SUBCASE("no commit blocks create_tag only") {
    GitSnapshot snap = ready_snapshot();
    snap.status.oid.clear();
    const ActionBlocks blocks = action_blocks(snap, false, "");
    CHECK(blocks.create_tag == "There is no commit yet.");
    CHECK(blocks.push_tag.empty());
  }

  SUBCASE("no remote blocks push_tag only") {
    GitSnapshot snap = ready_snapshot();
    snap.remotes.clear();
    const ActionBlocks blocks = action_blocks(snap, false, "");
    CHECK(blocks.create_tag.empty());
    CHECK(blocks.push_tag == "This repository has no remote.");
  }

  SUBCASE("a running git command blocks both") {
    GitSnapshot snap = ready_snapshot();
    snap.running = 7;
    const ActionBlocks blocks = action_blocks(snap, false, "");
    CHECK_FALSE(blocks.create_tag.empty());
    CHECK_FALSE(blocks.push_tag.empty());
  }
}

TEST_CASE("D12: tag actions, push prompt and labels") {
  const GitSnapshot snap = ready_snapshot();
  const GitAction create = create_tag_action(snap, "0.0.1");
  CHECK(create.op == GitOp::create_tag);
  CHECK(create.text == "0.0.1");
  CHECK(create.oid == kOid);

  const GitTag version_tag{"0.0.1", kOid, kOid};
  const GitAction push = push_tag_action(version_tag, "origin");
  CHECK(push.op == GitOp::push_tag);
  CHECK(push.text == "0.0.1");
  CHECK(push.oid == kOid);
  CHECK(push.remote == "origin");

  const DiscardPrompt release_prompt = push_tag_prompt(version_tag, "origin");
  CHECK(release_prompt.title == "Push tag 0.0.1?");
  CHECK(release_prompt.button == "Push tag");
  CHECK(release_prompt.text ==
        "This sends 0.0.1 (commit 1a2b3c4) to origin. It can start a release build that publishes "
        "files, and a published tag should not be changed.");

  const GitTag plain_tag{"test", kOid, kOid};
  const DiscardPrompt plain_prompt = push_tag_prompt(plain_tag, "origin");
  CHECK(plain_prompt.title == "Push tag test?");
  CHECK(plain_prompt.button == "Push tag");
  CHECK(plain_prompt.text ==
        "This sends test (commit 1a2b3c4) to origin. A published tag should not be changed.");

  CHECK(busy_label(create) == "Creating tag...");
  CHECK(busy_label(push) == "Pushing tag...");
  CHECK(done_label(create) == "Created tag 0.0.1. It is not pushed yet.");
  CHECK(done_label(push) == "Pushed tag 0.0.1 to origin.");
}
