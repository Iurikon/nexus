// Window design handoff, sections 2 and 3. Simulated events follow
// docs/design/nexus.md, section 4 (Event fields).
#include <doctest/doctest.h>

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <app/agent_windows.h>

using namespace nexus;
using namespace nexus::app;

namespace {

Event event(EventKind kind, std::int64_t time_ms, std::string agent = {},
            std::string text = {}, std::string ref = {}) {
  Event e;
  e.kind = kind;
  e.time_ms = time_ms;
  e.agent = std::move(agent);
  e.text = std::move(text);
  e.ref = std::move(ref);
  return e;
}

PlanTask task(std::string id, std::string title, std::string provider) {
  PlanTask result;
  result.id = std::move(id);
  result.title = std::move(title);
  result.role = "implementer";
  result.provider = std::move(provider);
  return result;
}

RunState planned(std::vector<PlanTask> tasks = {task("z-build", "Build the window", "codex"),
                                               task("a-check", "Check the window", "deepseek")}) {
  RunState run;
  Event start = event(EventKind::run_started, 100);
  start.provider = "claude";
  apply(run, start);
  Event plan = event(EventKind::plan_ready, 200);
  plan.plan = Plan{};
  plan.plan->tasks = std::move(tasks);
  apply(run, plan);
  Event running = event(EventKind::run_status, 200);
  running.run_status = RunStatus::running;
  apply(run, running);
  return run;
}

void status(RunState& run, std::string id, TaskStatus value, std::int64_t time_ms,
            std::string text = {}, std::string provider = {}) {
  Event e = event(EventKind::task_status, time_ms, std::move(id), std::move(text));
  e.status = value;
  e.provider = std::move(provider);
  apply(run, e);
}

void check_row(const SubagentRow& row, const RunState& run, std::size_t index,
               const char* id, const char* title, TaskStatus value, std::int64_t elapsed) {
  CHECK(row.agent_index == index);
  CHECK(row.agent == &run.agents.at(index));
  REQUIRE(row.agent != nullptr);
  CHECK(row.agent->id == id);
  CHECK(row.agent->title == title);
  CHECK(row.agent->status == value);
  CHECK(row.elapsed_ms == elapsed);
}

ProviderConfig provider(std::string id, std::string label = {}, std::string model = {},
                        CliKind kind = CliKind::claude) {
  ProviderConfig result;
  result.id = std::move(id);
  result.label = std::move(label);
  result.model = std::move(model);
  result.kind = kind;
  return result;
}

void check_identity(const ProviderIdentity& identity, ProviderMark mark, std::uint32_t colour,
                    const char* label, const char* accessible_name, const char* model = "") {
  CHECK(identity.mark == mark);
  CHECK(identity.colour == colour);
  CHECK(identity.label == label);
  CHECK(identity.accessible_name == accessible_name);
  CHECK(identity.model == model);
}

}  // namespace

TEST_CASE("Output merges live entries with their agents and breaks ties in plan and transcript order") {
  RunState run = planned();
  status(run, "a-check", TaskStatus::running, 210);
  status(run, "z-build", TaskStatus::running, 220);
  apply(run, event(EventKind::text, 300, "a-check", "Checked first"));
  apply(run, event(EventKind::text, 300, "z-build", "Build first"));
  apply(run, event(EventKind::text, 300, "z-build", "Build second"));
  apply(run, event(EventKind::text, 300, "lead", "Lead update"));
  // Replay can carry a timestamp older than an entry already received.
  apply(run, event(EventKind::text, 250, "a-check", "Earlier timestamp"));

  const auto entries = output_feed(run);
  REQUIRE(entries.size() == 5);
  struct ExpectedEntry {
    std::size_t agent_index, entry_index;
    const char* id;
    const char* text;
    std::int64_t time_ms;
  };
  const ExpectedEntry expected[] = {
      {2, 1, "a-check", "Earlier timestamp", 250},
      {0, 0, "lead", "Lead update", 300},
      {1, 0, "z-build", "Build first", 300},
      {1, 1, "z-build", "Build second", 300},
      {2, 0, "a-check", "Checked first", 300},
  };
  for (std::size_t i = 0; i < entries.size(); ++i) {
    CAPTURE(i);
    const auto& want = expected[i];
    const auto& entry = entries[i];
    CHECK(entry.agent_index == want.agent_index);
    CHECK(entry.entry_index == want.entry_index);
    const auto& agent = run.agents.at(want.agent_index);
    CHECK(entry.agent == &agent);
    CHECK(entry.entry == &agent.transcript.at(want.entry_index));
    REQUIRE(entry.agent != nullptr);
    REQUIRE(entry.entry != nullptr);
    CHECK(entry.agent->id == want.id);
    CHECK(entry.entry->text == want.text);
    CHECK(entry.entry->time_ms == want.time_ms);
  }
}

TEST_CASE("Output agent filters include the lead and return no entries for an unknown agent") {
  RunState run = planned();
  apply(run, event(EventKind::text, 310, "z-build", "First build update"));
  apply(run, event(EventKind::text, 320, "lead", "Lead update"));
  apply(run, event(EventKind::text, 330, "a-check", "Check update"));
  apply(run, event(EventKind::text, 340, "z-build", "Second build update"));

  const auto build = output_feed(run, "z-build");
  REQUIRE(build.size() == 2);
  REQUIRE(build[0].entry != nullptr);
  REQUIRE(build[1].entry != nullptr);
  CHECK(build[0].entry->text == "First build update");
  CHECK(build[1].entry->text == "Second build update");
  const auto lead = output_feed(run, "lead");
  REQUIRE(lead.size() == 1);
  REQUIRE(lead.front().entry != nullptr);
  CHECK(lead.front().entry->text == "Lead update");
  CHECK(output_feed(run, "unknown").empty());
}

TEST_CASE("Output has an empty feed before entries and clears its empty text when entries arrive") {
  CHECK(output_feed(RunState{}).empty());
  RunState run = planned();
  CHECK(output_feed(run).empty());
  apply(run, event(EventKind::text, 310, "z-build", "Live update"));
  CHECK(output_feed(run, "a-check").empty());
  CHECK(output_empty_text(run) == "");
  CHECK(output_empty_text(run, "z-build") == "");
}

TEST_CASE("Output reflects a tool completion in its existing live entry") {
  RunState run = planned();
  apply(run, event(EventKind::tool_started, 310, "z-build", "Read file", "read-1"));
  {
    const auto entries = output_feed(run);
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.front().entry != nullptr);
    CHECK(entries.front().entry->kind == EntryKind::tool);
    CHECK(entries.front().entry->text == "Read file");
    CHECK_FALSE(entries.front().entry->finished);
  }

  Event result = event(EventKind::tool_finished, 320, "z-build", "Permission denied", "read-1");
  result.error = true;
  apply(run, result);
  const auto entries = output_feed(run);
  REQUIRE(entries.size() == 1);
  REQUIRE(entries.front().entry != nullptr);
  const auto& entry = *entries.front().entry;
  CHECK(entry.kind == EntryKind::tool);
  CHECK(entry.time_ms == 310);
  CHECK(entry.text == "Read file");
  CHECK(entry.detail == "Permission denied");
  CHECK(entry.finished);
  CHECK(entry.error);
}

TEST_CASE("Output includes attributed messages, notices and errors") {
  RunState run = planned();
  Event question = event(EventKind::message_sent, 310);
  question.message = Message{"m1", "z-build", "a-check", MessageKind::question, "Which label?"};
  apply(run, question);
  apply(run, event(EventKind::message_delivered, 320, {}, {}, "m1"));
  apply(run, event(EventKind::notice, 330, "a-check", "Agent moved"));
  apply(run, event(EventKind::notice, 340, {}, "Run-wide notice"));
  Event failure = event(EventKind::turn_finished, 350, "z-build", "Turn failed");
  failure.error = true;
  apply(run, failure);

  const auto entries = output_feed(run);
  REQUIRE(entries.size() == 4);
  for (const auto& entry : entries) {
    REQUIRE(entry.agent != nullptr);
    REQUIRE(entry.entry != nullptr);
  }
  CHECK(entries[0].agent->id == "z-build");
  CHECK(entries[0].entry->kind == EntryKind::message_out);
  CHECK(entries[0].entry->ref == "m1");
  CHECK(entries[1].agent->id == "a-check");
  CHECK(entries[1].entry->kind == EntryKind::message_in);
  CHECK(entries[1].entry->ref == "m1");
  CHECK(entries[2].agent->id == "a-check");
  CHECK(entries[2].entry->kind == EntryKind::notice);
  CHECK(entries[2].entry->text == "Agent moved");
  CHECK(entries[3].agent->id == "z-build");
  CHECK(entries[3].entry->kind == EntryKind::error);
  CHECK(entries[3].entry->text == "Turn failed");
}

TEST_CASE("Running Subagents keeps concurrent children in plan order through lifecycle changes") {
  RunState run = planned();
  // Give the queued rows an explicit clock input for the elapsed-time check.
  run.agents.at(1).status_since_ms = 200;
  run.agents.at(2).status_since_ms = 200;
  status(run, "lead", TaskStatus::running, 210);
  {
    const auto view = running_subagents(run, 220);
    REQUIRE(view.active.size() == 2);
    CHECK(view.counts.active == 2);
    CHECK(view.empty_text == "");
    check_row(view.active[0], run, 1, "z-build", "Build the window", TaskStatus::pending, 20);
    check_row(view.active[1], run, 2, "a-check", "Check the window", TaskStatus::pending, 20);
  }

  status(run, "a-check", TaskStatus::running, 230);
  status(run, "z-build", TaskStatus::running, 250);
  {
    const auto view = running_subagents(run, 280);
    REQUIRE(view.active.size() == 2);
    check_row(view.active[0], run, 1, "z-build", "Build the window", TaskStatus::running, 30);
    check_row(view.active[1], run, 2, "a-check", "Check the window", TaskStatus::running, 50);
  }

  status(run, "z-build", TaskStatus::waiting, 300, "Asked for clarification");
  status(run, "a-check", TaskStatus::done, 310);
  {
    const auto view = running_subagents(run, 340);
    REQUIRE(view.active.size() == 1);
    CHECK(view.counts.active == 1);
    CHECK(view.counts.done == 1);
    check_row(view.active[0], run, 1, "z-build", "Build the window", TaskStatus::waiting, 40);
  }

  status(run, "z-build", TaskStatus::running, 350);
  status(run, "z-build", TaskStatus::running, 360, "Still working");
  const auto resumed = running_subagents(run, 380);
  REQUIRE(resumed.active.size() == 1);
  check_row(resumed.active[0], run, 1, "z-build", "Build the window", TaskStatus::running, 30);
}

TEST_CASE("Running Subagents counts each terminal child status and excludes a terminal lead") {
  RunState run = planned({task("complete", "Completed task", "codex"),
                          task("failure", "Failed task", "claude"),
                          task("cancel", "Cancelled task", "deepseek"),
                          task("skip", "Skipped task", "codex")});
  status(run, "complete", TaskStatus::done, 300);
  status(run, "failure", TaskStatus::failed, 310);
  status(run, "cancel", TaskStatus::cancelled, 320);
  status(run, "skip", TaskStatus::skipped, 330);
  status(run, "lead", TaskStatus::done, 340);

  const auto view = running_subagents(run, 350);
  CHECK(view.active.empty());
  CHECK(view.counts.active == 0);
  CHECK(view.counts.done == 1);
  CHECK(view.counts.failed == 1);
  CHECK(view.counts.cancelled == 1);
  CHECK(view.counts.skipped == 1);
}

TEST_CASE("Running Subagents clamps elapsed time to zero before a status timestamp") {
  RunState run = planned();
  status(run, "a-check", TaskStatus::running, 200);
  status(run, "z-build", TaskStatus::running, 300);

  const auto view = running_subagents(run, 280);
  REQUIRE(view.active.size() == 2);
  check_row(view.active[0], run, 1, "z-build", "Build the window", TaskStatus::running, 0);
  check_row(view.active[1], run, 2, "a-check", "Check the window", TaskStatus::running, 80);
}

TEST_CASE("Running Subagents detail uses the active status and trims the first line") {
  AgentState agent;
  agent.status = TaskStatus::pending;
  agent.activity = "Old tool";
  agent.summary = "Old summary";
  CHECK(subagent_detail(agent) == "Queued");

  agent.status = TaskStatus::running;
  agent.activity = " \tReading files\r\nIgnore the second line";
  CHECK(subagent_detail(agent) == "Reading files");
  agent.activity = " \t";
  CHECK(subagent_detail(agent) == "Starting");

  agent.status = TaskStatus::waiting;
  agent.activity = "Previous run activity";
  agent.summary = "\tAsked for approval\nIgnore the second line";
  CHECK(subagent_detail(agent) == "Asked for approval");
  agent.summary.clear();
  CHECK(subagent_detail(agent) == "Waiting for a reply");
}

TEST_CASE("Provider badges use resolved agent providers and refresh after mid-run moves") {
  Config config;
  config.lead = "codex";
  config.providers = {provider("claude", "Claude", "claude-model"),
                      provider("codex", "Codex", "codex-model", CliKind::codex),
                      provider("deepseek", "DeepSeek via gateway", "deepseek-chat")};
  config.providers.back().base_url = "https://example.invalid";
  RunState run = planned();
  status(run, "z-build", TaskStatus::running, 220);
  status(run, "a-check", TaskStatus::running, 230);
  apply(run, event(EventKind::text, 240, "lead", "Planning output"));
  apply(run, event(EventKind::text, 250, "z-build", "Before moving"));

  {
    const auto feed = output_feed(run);
    REQUIRE(feed.size() == 2);
    REQUIRE(feed[0].agent != nullptr);
    REQUIRE(feed[1].agent != nullptr);
    check_identity(provider_identity(config, feed[0].agent->provider), ProviderMark::claude,
                   0xF08A5D, "Claude", "Provider: Claude", "claude-model");
    check_identity(provider_identity(config, feed[1].agent->provider), ProviderMark::codex,
                   0xE8E8E8, "Codex", "Provider: Codex", "codex-model");
  }
  {
    const auto view = running_subagents(run, 260);
    REQUIRE(view.active.size() == 2);
    REQUIRE(view.active[1].agent != nullptr);
    check_identity(provider_identity(config, view.active[1].agent->provider), ProviderMark::deepseek,
                   0x4D7CFE, "DeepSeek via gateway", "Provider: DeepSeek via gateway (DeepSeek)",
                   "deepseek-chat");
  }

  status(run, "z-build", TaskStatus::running, 270, {}, "deepseek");
  apply(run, event(EventKind::notice, 280, "z-build", "Moved from codex to deepseek"));
  Event lead_turn = event(EventKind::turn_started, 290, "lead", {}, "summary");
  lead_turn.provider = "codex";
  apply(run, lead_turn);

  const auto view = running_subagents(run, 300);
  REQUIRE(view.active.size() == 2);
  check_row(view.active[0], run, 1, "z-build", "Build the window", TaskStatus::running, 80);
  check_row(view.active[1], run, 2, "a-check", "Check the window", TaskStatus::running, 70);
  check_identity(provider_identity(config, view.active[0].agent->provider), ProviderMark::deepseek,
                 0x4D7CFE, "DeepSeek via gateway", "Provider: DeepSeek via gateway (DeepSeek)",
                 "deepseek-chat");

  const auto feed = output_feed(run);
  REQUIRE(feed.size() == 3);
  for (const auto& entry : feed) {
    REQUIRE(entry.agent != nullptr);
    REQUIRE(entry.entry != nullptr);
  }
  check_identity(provider_identity(config, feed[0].agent->provider), ProviderMark::codex,
                 0xE8E8E8, "Codex", "Provider: Codex", "codex-model");
  CHECK(feed[1].entry->text == "Before moving");
  check_identity(provider_identity(config, feed[1].agent->provider), ProviderMark::deepseek,
                 0x4D7CFE, "DeepSeek via gateway", "Provider: DeepSeek via gateway (DeepSeek)",
                 "deepseek-chat");
  CHECK(feed[2].entry->text == "Moved from codex to deepseek");
}

TEST_CASE("Known provider IDs keep their marks and canonical labels without a configured label") {
  Config config;
  config.providers = {provider("codex", "", "codex-model", CliKind::codex)};
  check_identity(provider_identity(config, "claude"), ProviderMark::claude,
                 0xF08A5D, "Claude", "Provider: Claude");
  check_identity(provider_identity(config, "codex"), ProviderMark::codex,
                 0xE8E8E8, "Codex", "Provider: Codex", "codex-model");
  check_identity(provider_identity(config, "deepseek"), ProviderMark::deepseek,
                 0x4D7CFE, "DeepSeek", "Provider: DeepSeek");
}

TEST_CASE("Other provider badges are case sensitive and cycle colours independently of known IDs") {
  Config config;
  config.providers = {provider("claude"), provider("acme", "Claude", "deepseek-chat"),
                      provider("deepseek"), provider("Claude"), provider("third"),
                      provider("fourth")};
  check_identity(provider_identity(config, "acme"), ProviderMark::other,
                 0x7BD88F, "Claude", "Provider: Claude (other provider)", "deepseek-chat");
  check_identity(provider_identity(config, "Claude"), ProviderMark::other,
                 0xFF9EC4, "Claude", "Provider: Claude (other provider)");
  check_identity(provider_identity(config, "third"), ProviderMark::other,
                 0xB0B8C8, "third", "Provider: third (other provider)");
  check_identity(provider_identity(config, "fourth"), ProviderMark::other,
                 0x7BD88F, "fourth", "Provider: fourth (other provider)");
  check_identity(provider_identity(config, "missing"), ProviderMark::other,
                 0xB0B8C8, "missing", "Provider: missing (other provider)");
}

TEST_CASE("An unassigned agent has a neutral provider badge with accessible text") {
  Config config;
  check_identity(provider_identity(config, ""), ProviderMark::unassigned,
                 0xB0B8C8, "Unassigned", "Provider not assigned yet");
}

// ---- live provider status, token and reset text, activity selection ------------------

TEST_CASE("Provider Working status follows active turns only in a live run") {
  RunState run;
  run.live = true;
  AgentState lead;
  lead.id = "lead";
  lead.provider = "claude";
  lead.turn_active = true;
  AgentState first;
  first.id = "t1";
  first.provider = "claude";
  first.turn_active = true;
  run.agents = {lead, first};
  CHECK(provider_work_text(run, "claude") == "Working");
  CHECK(provider_work_text(run, "codex").empty());

  run.agents[1].turn_active = false;
  CHECK(provider_work_text(run, "claude") == "Working");
  run.agents[0].turn_active = false;
  CHECK(provider_work_text(run, "claude").empty());

  run.agents[0].turn_active = true;
  run.agents[1].turn_active = true;
  run.live = false;
  CHECK(provider_work_text(run, "claude").empty());

  run.live = true;
  run.agents[0].provider = "codex";
  run.agents[1].provider = "codex";
  CHECK(provider_work_text(run, "codex") == "Working");
  CHECK(provider_work_text(run, "claude").empty());
}

TEST_CASE("Agent token text uses reported snapshots, partial and unavailable labels") {
  AgentState agent;
  agent.id = "t1";

  agent.turns = 1;
  TokenSnapshot final_snapshot;
  final_snapshot.input_tokens = 22;
  final_snapshot.output_tokens = 7;
  final_snapshot.final = true;
  agent.turn_tokens[1] = final_snapshot;
  CHECK(agent_tokens_text(agent) == "22 in, 7 out");

  AgentState missing_output;
  missing_output.id = "t1";
  missing_output.turns = 1;
  TokenSnapshot partial;
  partial.input_tokens = 22;
  partial.final = true;
  missing_output.turn_tokens[1] = partial;
  CHECK(agent_tokens_text(missing_output) ==
        std::string("22 in, \xE2\x80\x94 out (Partial)"));

  AgentState none;
  none.id = "t1";
  CHECK(agent_tokens_text(none) == "Unavailable");

  AgentState active_empty;
  active_empty.id = "t1";
  active_empty.turn_active = true;
  CHECK(agent_tokens_text(active_empty) == "Updates on completion");

  AgentState summed;
  summed.id = "t1";
  summed.turns = 2;
  TokenSnapshot one;
  one.input_tokens = 10;
  one.output_tokens = 2;
  one.final = true;
  TokenSnapshot two;
  two.input_tokens = 12;
  two.output_tokens = 5;
  two.final = true;
  summed.turn_tokens[1] = one;
  summed.turn_tokens[2] = two;
  CHECK(agent_tokens_text(summed) == "22 in, 7 out");

  AgentState saturated;
  saturated.id = "t1";
  saturated.turns = 2;
  TokenSnapshot huge;
  huge.input_tokens = std::numeric_limits<std::int64_t>::max();
  huge.output_tokens = 1;
  huge.final = true;
  TokenSnapshot more;
  more.input_tokens = 5;
  more.output_tokens = 2;
  more.final = true;
  saturated.turn_tokens[1] = huge;
  saturated.turn_tokens[2] = more;
  CHECK(agent_tokens_text(saturated) ==
        std::to_string(std::numeric_limits<std::int64_t>::max()) + " in, 3 out");
}

TEST_CASE("Usage reset text rounds up, waits at the reset and reports a missing reset") {
  UsageWindow window;
  window.resets_ms = 3'661'001;
  CHECK(usage_reset_text(window, 1) == "Resets in 1h 01m 01s");

  window.resets_ms = 100;
  CHECK(usage_reset_text(window, 100) == "Awaiting reset update");
  CHECK(usage_reset_text(window, 101) == "Awaiting reset update");

  window.resets_ms = 2'000;
  CHECK(usage_reset_text(window, 1) == "Resets in 0h 00m 02s");

  window.resets_ms.reset();
  CHECK(usage_reset_text(window, 1) == "Reset unavailable");
}

TEST_CASE("Activity selection accepts a known agent and leaves the choice steady otherwise") {
  RunState run;
  AgentState lead;
  lead.id = "lead";
  AgentState t1;
  t1.id = "t1";
  run.agents = {lead, t1};
  std::string selected = "lead";
  CHECK(select_activity_view("t1", run, selected));
  CHECK(selected == "t1");
  CHECK_FALSE(select_activity_view("x", run, selected));
  CHECK(selected == "t1");
  CHECK_FALSE(select_activity_view("", run, selected));
  CHECK(selected == "t1");
}
