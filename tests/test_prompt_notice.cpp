// Behaviour tests for the floating prompt notice logic (src/app/prompt_notice.h).
#include <doctest/doctest.h>

#include <cstdint>
#include <string>

#include <app/prompt_notice.h>
#include <nexus/events.h>

using namespace nexus;
using namespace nexus::app;

namespace {

UserPrompt make_prompt(std::string id, PromptState state = PromptState::pending,
                       std::int64_t deadline_ms = 0, PromptKind kind = PromptKind::command) {
  UserPrompt p;
  p.id = std::move(id);
  p.agent = "t2";
  p.provider = "claude";
  p.text = "Run command";
  p.cwd = "C:/work";
  p.turn = 1;
  p.kind = kind;
  p.state = state;
  p.deadline_ms = deadline_ms;
  return p;
}

RunState make_live_run(std::initializer_list<UserPrompt> prompts = {}) {
  RunState run;
  run.status = RunStatus::running;
  run.live = true;
  run.viewing_history = false;
  run.prompts.assign(prompts.begin(), prompts.end());
  return run;
}

}  // namespace

TEST_CASE("PN1 prompt_actionable checks pending state and deadline boundary") {
  constexpr std::int64_t kNow = 1000;

  SUBCASE("pending with no deadline or future deadline is actionable") {
    CHECK(prompt_actionable(make_prompt("p0", PromptState::pending, 0), kNow));
    CHECK(prompt_actionable(make_prompt("p1", PromptState::pending, kNow + 1), kNow));
    CHECK(prompt_actionable(make_prompt("p2", PromptState::pending, kNow + 5000), kNow));
  }

  SUBCASE("pending at or past deadline has expired") {
    CHECK_FALSE(prompt_actionable(make_prompt("p1", PromptState::pending, kNow), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("p2", PromptState::pending, kNow - 1), kNow));
  }

  SUBCASE("every non-pending state is not actionable even without a deadline") {
    CHECK_FALSE(prompt_actionable(make_prompt("s1", PromptState::submitted, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s2", PromptState::approved, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s3", PromptState::denied, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s4", PromptState::answered, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s5", PromptState::timed_out, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s6", PromptState::cancelled, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s7", PromptState::withdrawn, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s8", PromptState::uncertain, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s9", PromptState::interrupted, 0), kNow));
    CHECK_FALSE(prompt_actionable(make_prompt("s10", PromptState::approved, kNow + 5000), kNow));
  }
}

TEST_CASE("PN2 inactive runs hide the notice and reset state so a new run starts fresh") {
  auto check_resets = [](const RunState& run, bool busy) {
    PromptNoticeState state;
    state.shown = "p1";
    state.minimized = true;
    state.armed_at_ms = 2500;
    state.seen = {"p1", "p2"};

    const PromptNoticeView view = prompt_notice(state, run, busy, false, 3000);
    CHECK(view.mode == PromptNoticeMode::hidden);
    CHECK(view.id.empty());
    CHECK(view.waiting == 0);
    CHECK_FALSE(view.armed);

    CHECK(state.shown.empty());
    CHECK_FALSE(state.minimized);
    CHECK(state.armed_at_ms == 0);
    CHECK(state.seen.empty());
  };

  SUBCASE("not busy") {
    check_resets(make_live_run({make_prompt("p1")}), false);
  }
  SUBCASE("run not live") {
    RunState run = make_live_run({make_prompt("p1")});
    run.live = false;
    check_resets(run, true);
  }
  SUBCASE("viewing history") {
    RunState run = make_live_run({make_prompt("p1")});
    run.viewing_history = true;
    check_resets(run, true);
  }

  SUBCASE("next run reusing the same prompt id starts fresh and re-arms") {
    PromptNoticeState state;
    RunState first = make_live_run({make_prompt("p1")});
    (void)prompt_notice(state, first, true, false, 1000);
    minimize_notice(state);
    CHECK(prompt_notice(state, first, true, false, 2000).mode == PromptNoticeMode::strip);

    // Run ends: resets state.
    CHECK(prompt_notice(state, first, false, false, 2500).mode == PromptNoticeMode::hidden);
    CHECK(state.seen.empty());
    CHECK_FALSE(state.minimized);

    // New run reuses id "p1".
    RunState second = make_live_run({make_prompt("p1")});
    const PromptNoticeView reopened = prompt_notice(state, second, true, false, 3000);
    CHECK(reopened.mode == PromptNoticeMode::card);
    CHECK(reopened.id == "p1");
    CHECK(reopened.waiting == 1);
    CHECK_FALSE(reopened.armed);
    CHECK(state.armed_at_ms == 3000 + kPromptArmMs);
    CHECK(state.seen.count("p1") == 1);
    CHECK_FALSE(prompt_notice(state, second, true, false, 3499).armed);
    CHECK(prompt_notice(state, second, true, false, 3500).armed);
  }
}

TEST_CASE("PN3 stopping hides the notice without resetting state") {
  PromptNoticeState state;
  RunState run = make_live_run({make_prompt("p1")});

  (void)prompt_notice(state, run, true, false, 1000);
  minimize_notice(state);

  const PromptNoticeView stopping_view = prompt_notice(state, run, true, true, 1600);
  CHECK(stopping_view.mode == PromptNoticeMode::hidden);
  CHECK(stopping_view.id.empty());
  CHECK(stopping_view.waiting == 0);
  CHECK_FALSE(stopping_view.armed);

  CHECK(state.shown == "p1");
  CHECK(state.minimized);
  CHECK(state.armed_at_ms == 1000 + kPromptArmMs);
  CHECK(state.seen.count("p1") == 1);

  // If stopping clears, the already-seen prompt remains minimized.
  const PromptNoticeView resumed = prompt_notice(state, run, true, false, 1700);
  CHECK(resumed.mode == PromptNoticeMode::strip);
  CHECK(resumed.id == "p1");
  CHECK(resumed.waiting == 1);
  CHECK_FALSE(resumed.armed);
}

TEST_CASE("PN4 no actionable prompt hides notice, clears shown and clears minimized") {
  PromptNoticeState state;
  RunState run = make_live_run({make_prompt("p1")});

  (void)prompt_notice(state, run, true, false, 1000);
  minimize_notice(state);
  CHECK(state.shown == "p1");
  CHECK(state.minimized);

  SUBCASE("empty prompts") {
    run.prompts.clear();
    const PromptNoticeView view = prompt_notice(state, run, true, false, 1200);
    CHECK(view.mode == PromptNoticeMode::hidden);
    CHECK(view.id.empty());
    CHECK(view.waiting == 0);
    CHECK_FALSE(view.armed);
    CHECK(state.shown.empty());
    CHECK_FALSE(state.minimized);
  }

  SUBCASE("only answered or expired prompts") {
    run.prompts = {
        make_prompt("p1", PromptState::answered, 0),
        make_prompt("p2", PromptState::pending, 1200),
    };
    const PromptNoticeView view = prompt_notice(state, run, true, false, 1200);
    CHECK(view.mode == PromptNoticeMode::hidden);
    CHECK(view.id.empty());
    CHECK(view.waiting == 0);
    CHECK_FALSE(view.armed);
    CHECK(state.shown.empty());
    CHECK_FALSE(state.minimized);
  }
}

TEST_CASE("PN5 oldest actionable prompt is shown and waiting counts all actionable prompts") {
  PromptNoticeState state;
  RunState run = make_live_run({
      make_prompt("p0", PromptState::approved, 0),
      make_prompt("p1", PromptState::pending, 0),
      make_prompt("p2", PromptState::pending, 900),
      make_prompt("p3", PromptState::pending, 1500),
      make_prompt("p4", PromptState::pending, 0),
  });

  const PromptNoticeView first = prompt_notice(state, run, true, false, 1000);
  CHECK(first.mode == PromptNoticeMode::card);
  CHECK(first.id == "p1");
  CHECK(first.waiting == 3);
  CHECK_FALSE(first.armed);

  // Advance until armed and append a newer prompt; p1 stays shown and armed.
  CHECK(prompt_notice(state, run, true, false, 1000 + kPromptArmMs).armed);
  run.prompts.push_back(make_prompt("p5", PromptState::pending, 0));
  const PromptNoticeView with_newer = prompt_notice(state, run, true, false, 1550);
  CHECK(with_newer.mode == PromptNoticeMode::card);
  CHECK(with_newer.id == "p1");
  CHECK(with_newer.waiting == 3);  // p3 expired at 1500; p1, p4, p5 remain
  CHECK(with_newer.armed);
}

TEST_CASE("PN6 arming delay at 499 ms and 500 ms, and re-arming when the next prompt appears") {
  CHECK(kPromptArmMs == 500);

  PromptNoticeState state;
  RunState run = make_live_run({
      make_prompt("p1", PromptState::pending, 3000),
      make_prompt("p2", PromptState::pending, 0),
  });

  const PromptNoticeView initial = prompt_notice(state, run, true, false, 1000);
  CHECK(initial.mode == PromptNoticeMode::card);
  CHECK(initial.id == "p1");
  CHECK(state.shown == "p1");
  CHECK(state.armed_at_ms == 1500);
  CHECK_FALSE(initial.armed);

  CHECK_FALSE(prompt_notice(state, run, true, false, 1499).armed);
  CHECK(prompt_notice(state, run, true, false, 1500).armed);
  CHECK(prompt_notice(state, run, true, false, 2000).armed);

  SUBCASE("answering the first prompt moves to the second and re-arms") {
    run.prompts[0].state = PromptState::answered;
    const PromptNoticeView next = prompt_notice(state, run, true, false, 2100);
    CHECK(next.mode == PromptNoticeMode::card);
    CHECK(next.id == "p2");
    CHECK(next.waiting == 1);
    CHECK(state.shown == "p2");
    CHECK(state.armed_at_ms == 2600);
    CHECK_FALSE(next.armed);

    CHECK_FALSE(prompt_notice(state, run, true, false, 2599).armed);
    CHECK(prompt_notice(state, run, true, false, 2600).armed);
  }

  SUBCASE("expiry of the first prompt moves to the second and re-arms") {
    const PromptNoticeView expired = prompt_notice(state, run, true, false, 3000);
    CHECK(expired.mode == PromptNoticeMode::card);
    CHECK(expired.id == "p2");
    CHECK(expired.waiting == 1);
    CHECK(state.shown == "p2");
    CHECK(state.armed_at_ms == 3500);
    CHECK_FALSE(expired.armed);

    CHECK_FALSE(prompt_notice(state, run, true, false, 3499).armed);
    CHECK(prompt_notice(state, run, true, false, 3500).armed);
  }
}

TEST_CASE("PN7 minimize_notice shows strip unarmed and restore_notice re-arms the card") {
  PromptNoticeState state;
  RunState run = make_live_run({make_prompt("p1")});

  (void)prompt_notice(state, run, true, false, 1000);
  CHECK(prompt_notice(state, run, true, false, 1500).armed);

  minimize_notice(state);
  CHECK(state.minimized);
  const PromptNoticeView strip = prompt_notice(state, run, true, false, 1600);
  CHECK(strip.mode == PromptNoticeMode::strip);
  CHECK(strip.id == "p1");
  CHECK(strip.waiting == 1);
  CHECK_FALSE(strip.armed);

  restore_notice(state, 2000);
  CHECK_FALSE(state.minimized);
  CHECK(state.armed_at_ms == 2500);

  const PromptNoticeView restored = prompt_notice(state, run, true, false, 2000);
  CHECK(restored.mode == PromptNoticeMode::card);
  CHECK(restored.id == "p1");
  CHECK(restored.waiting == 1);
  CHECK_FALSE(restored.armed);

  CHECK_FALSE(prompt_notice(state, run, true, false, 2499).armed);
  CHECK(prompt_notice(state, run, true, false, 2500).armed);
}

TEST_CASE("PN8 unseen actionable prompt restores minimized notice and re-arms; seen prompt does not") {
  SUBCASE("new actionable prompt while minimized restores card and restarts arming delay") {
    PromptNoticeState state;
    RunState run = make_live_run({make_prompt("p1")});

    (void)prompt_notice(state, run, true, false, 1000);
    CHECK(prompt_notice(state, run, true, false, 1500).armed);

    minimize_notice(state);
    CHECK(prompt_notice(state, run, true, false, 1600).mode == PromptNoticeMode::strip);

    run.prompts.push_back(make_prompt("p2"));
    const PromptNoticeView restored = prompt_notice(state, run, true, false, 2000);
    CHECK(restored.mode == PromptNoticeMode::card);
    CHECK(restored.id == "p1");  // oldest actionable prompt stays on the card
    CHECK(restored.waiting == 2);
    CHECK_FALSE(restored.armed);
    CHECK_FALSE(state.minimized);
    CHECK(state.seen.count("p2") == 1);
    CHECK(state.armed_at_ms == 2500);

    CHECK_FALSE(prompt_notice(state, run, true, false, 2499).armed);
    CHECK(prompt_notice(state, run, true, false, 2500).armed);
  }

  SUBCASE("already seen prompt does not reopen a minimized notice when it becomes oldest") {
    PromptNoticeState state;
    RunState run = make_live_run({make_prompt("p1"), make_prompt("p2")});

    const PromptNoticeView both = prompt_notice(state, run, true, false, 1000);
    CHECK(both.id == "p1");
    CHECK(both.waiting == 2);
    CHECK(state.seen.count("p1") == 1);
    CHECK(state.seen.count("p2") == 1);

    minimize_notice(state);
    CHECK(prompt_notice(state, run, true, false, 1600).mode == PromptNoticeMode::strip);

    run.prompts[0].state = PromptState::answered;
    const PromptNoticeView promoted = prompt_notice(state, run, true, false, 2000);
    CHECK(promoted.mode == PromptNoticeMode::strip);
    CHECK(promoted.id == "p2");
    CHECK(promoted.waiting == 1);
    CHECK_FALSE(promoted.armed);
    CHECK(state.minimized);
    CHECK(state.shown == "p2");
    CHECK(state.armed_at_ms == 2500);
  }

  SUBCASE("new non-actionable prompt does not reopen a minimized notice") {
    PromptNoticeState state;
    RunState run = make_live_run({make_prompt("p1")});

    (void)prompt_notice(state, run, true, false, 1000);
    minimize_notice(state);

    run.prompts.push_back(make_prompt("p2", PromptState::pending, 1500));
    const PromptNoticeView still_strip = prompt_notice(state, run, true, false, 1500);
    CHECK(still_strip.mode == PromptNoticeMode::strip);
    CHECK(still_strip.id == "p1");
    CHECK(still_strip.waiting == 1);
    CHECK_FALSE(still_strip.armed);
    CHECK(state.minimized);
    CHECK(state.seen.count("p2") == 0);
  }
}


// docs/design/parallel-offices.md §5.2 and PN9.
TEST_CASE("PN9 switching office rearms its notice while preserving the card or strip") {
  PromptNoticeState state;
  const auto run = make_live_run({make_prompt("p1")});
  (void)prompt_notice(state, run, true, false, 100);
  REQUIRE(prompt_notice(state, run, true, false, 999).armed);
  bool minimized = false;
  SUBCASE("shown as a card") {}
  SUBCASE("minimized to a strip") {
    minimize_notice(state);
    minimized = true;
  }
  const auto seen = state.seen;
  rearm_notice(state, 1000);
  CHECK(state.armed_at_ms == 1500);
  CHECK(state.shown == "p1");
  CHECK(state.seen == seen);
  CHECK(state.minimized == minimized);
  const auto before = prompt_notice(state, run, true, false, 1499);
  const auto at = prompt_notice(state, run, true, false, 1500);
  const auto mode = minimized ? PromptNoticeMode::strip : PromptNoticeMode::card;
  CHECK(before.mode == mode);
  CHECK(at.mode == mode);
  CHECK_FALSE(before.armed);
  if (!minimized) CHECK(at.armed);
}
