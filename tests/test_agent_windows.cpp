// Window design handoff, sections 2 and 3. Simulated events follow
// docs/design/nexus.md, section 4 (Event fields). The usage panel and the provider marks
// follow docs/design/provider-usage-and-marks.md, section 5 and checks A1 to A11.
#include <doctest/doctest.h>

#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include <app/agent_windows.h>
#include <app/provider_marks_font.h>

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
  check_identity(provider_identity(config, "gemini"), ProviderMark::gemini,
                 0xB18CFF, "Gemini", "Provider: Gemini");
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

// ---- account usage text -------------------------------------------------------------

namespace {

constexpr std::int64_t NOW = 1'800'000'000'000;
using Messages = std::vector<std::string>;

ProviderConfig default_provider(std::string_view id) {
  for (const ProviderConfig& provider : Config::defaults().providers)
    if (provider.id == id) return provider;
  FAIL("no such default provider");
  return {};
}

UsageWindow usage(std::string id, std::string label, std::optional<double> percent,
                  std::optional<std::int64_t> resets_ms = NOW + 3'661'000) {
  UsageWindow window;
  window.id = std::move(id);
  window.label = std::move(label);
  window.used_percent = percent;
  window.resets_ms = resets_ms;
  window.observed_ms = NOW;
  window.state = MeterState::fresh;
  return window;
}

AccountTelemetry claude_usage(std::optional<double> percent) {
  AccountTelemetry account;
  account.provider = "claude";
  account.short_window = usage("five_hour", "5-hour limit", percent);
  account.weekly_window = usage("seven_day", "Weekly limit", 60.0);
  return account;
}

// The short-window meter of a Claude account.
UsageMeterView short_meter(const AccountTelemetry& account, std::int64_t now_ms = NOW) {
  const AccountView view = account_view(default_provider("claude"), true, &account, now_ms);
  CHECK(view.heading == "Account usage");
  CHECK(view.balances.empty());
  REQUIRE(view.meters.size() == 2);
  return view.meters[0];
}

void check_only_title(const UsageMeterView& meter, const char* title) {
  CHECK(meter.title == title);
  CHECK(meter.value.empty());
  CHECK(meter.reset.empty());
  CHECK(meter.freshness.empty());
  CHECK_FALSE(meter.fraction.has_value());
  CHECK_FALSE(meter.over_limit);
}

bool matches(const std::string& text, const char* pattern) {
  return std::regex_match(text, std::regex(pattern));
}
constexpr const char* kUpdated = R"(Updated \d{4}-\d{2}-\d{2} \d{2}:\d{2})";
constexpr const char* kStale = "Stale \xC2\xB7 \\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}";

}  // namespace

TEST_CASE("A1 Claude usage that was never observed shows one message") {
  const ProviderConfig claude = default_provider("claude");
  AccountTelemetry empty;
  empty.provider = "claude";
  for (const AccountTelemetry* account : {static_cast<const AccountTelemetry*>(nullptr),
                                          static_cast<const AccountTelemetry*>(&empty)}) {
    const AccountView view = account_view(claude, true, account, NOW);
    CHECK(view.heading == "Account usage");
    CHECK(view.meters.empty());
    CHECK(view.balances.empty());
    CHECK(view.freshness.empty());
    CHECK(view.messages == Messages{"Updates when Claude reports usage"});
  }
  const AccountView missing = account_view(claude, false, nullptr, NOW);
  CHECK(missing.heading == "Account usage");
  CHECK(missing.messages == Messages{"Unavailable"});
}

TEST_CASE("A2 Codex usage without windows shows that it is read, or why it is missing") {
  ProviderConfig codex = default_provider("codex");
  for (const char* id : {"codex", "codex-2"}) {
    CAPTURE(id);
    codex.id = id;
    const AccountView reading = account_view(codex, true, nullptr, NOW);
    CHECK(reading.heading == "Account usage");
    CHECK(reading.meters.empty());
    CHECK(reading.messages == Messages{"Reading usage..."});

    AccountTelemetry account;
    account.provider = id;
    account.problem = "Sign in to Codex with ChatGPT to see usage";
    const AccountView signed_out = account_view(codex, true, &account, NOW);
    CHECK(signed_out.heading == "Account usage");
    CHECK(signed_out.meters.empty());
    CHECK(signed_out.messages == Messages{"Sign in to Codex with ChatGPT to see usage"});
  }
}

TEST_CASE("A3 a meter shows its use, reset and age") {
  const AccountTelemetry account = claude_usage(25.0);
  const UsageMeterView fresh = short_meter(account);
  CHECK(fresh.title == "5-hour limit");
  CHECK(fresh.value == "25.0% used");
  CHECK(fresh.reset == "Resets in 1h 01m 01s");
  CHECK(fresh.fraction.value_or(-1) == doctest::Approx(0.25));
  CHECK_FALSE(fresh.over_limit);
  CHECK_FALSE(fresh.stale);
  CAPTURE(fresh.freshness);
  CHECK(matches(fresh.freshness, kUpdated));

  CHECK_FALSE(short_meter(account, NOW + 300'000).stale);
  const UsageMeterView old = short_meter(account, NOW + 300'001);
  CHECK(old.stale);
  CHECK(old.value == "25.0% used");
  CHECK(old.fraction.value_or(-1) == doctest::Approx(0.25));
  CAPTURE(old.freshness);
  CHECK(matches(old.freshness, kStale));

  // Restored after a restart: marked stale, although it is young.
  AccountTelemetry restored = account;
  restored.short_window->state = MeterState::stale;
  CHECK(short_meter(restored).stale);
  CHECK(matches(short_meter(restored).freshness, kStale));

  const AccountView view = account_view(default_provider("claude"), true, &account, NOW);
  REQUIRE(view.meters.size() == 2);
  CHECK(view.meters[1].title == "Weekly limit");
  CHECK(view.meters[1].value == "60.0% used");
  CHECK(view.messages.empty());
}

TEST_CASE("A4 use of the whole limit or more fills the bar and keeps the true number") {
  const UsageMeterView over = short_meter(claude_usage(112.0));
  CHECK(over.value == "112.0% used");
  REQUIRE(over.fraction.has_value());
  CHECK(*over.fraction == 1.0f);
  CHECK(over.over_limit);

  const UsageMeterView full = short_meter(claude_usage(100.0));
  CHECK(full.value == "100.0% used");
  CHECK(full.fraction.value_or(-1) == 1.0f);
  CHECK(full.over_limit);

  const UsageMeterView almost = short_meter(claude_usage(99.9));
  CHECK(almost.value == "99.9% used");
  CHECK_FALSE(almost.over_limit);
}

TEST_CASE("A5 at its reset a meter keeps the last percentage and waits") {
  const UsageMeterView meter = [] {
    AccountTelemetry account = claude_usage(25.0);
    account.short_window->resets_ms = NOW + 10;
    return short_meter(account, NOW + 10);
  }();
  CHECK(meter.value == "25.0% used");
  CHECK(meter.fraction.value_or(-1) == doctest::Approx(0.25));
  CHECK(meter.reset == "Awaiting reset update");
  CHECK(meter.stale);
  CHECK(matches(meter.freshness, kStale));
}

TEST_CASE("A6 unknown parts of the usage are named, without a bar") {
  const UsageMeterView unknown = short_meter(claude_usage(std::nullopt));
  CHECK(unknown.title == "5-hour limit");
  CHECK(unknown.value == "Usage unavailable");
  CHECK_FALSE(unknown.fraction.has_value());
  CHECK_FALSE(unknown.over_limit);

  AccountTelemetry weekly_only = claude_usage(25.0);
  weekly_only.short_window.reset();
  check_only_title(short_meter(weekly_only), "Short-window usage unavailable");

  AccountTelemetry short_only = claude_usage(25.0);
  short_only.weekly_window.reset();
  const AccountView view = account_view(default_provider("claude"), true, &short_only, NOW);
  REQUIRE(view.meters.size() == 2);
  CHECK(view.meters[0].value == "25.0% used");
  check_only_title(view.meters[1], "Weekly usage unavailable");
}

TEST_CASE("A failed read shows the known meters as stale, then the reason once") {
  AccountTelemetry account;
  account.provider = "codex";
  account.short_window = usage("300m", "5h limit", 25.0);
  account.weekly_window = usage("10080m", "Weekly limit", 60.0);
  account.short_window->state = account.weekly_window->state = MeterState::stale;
  account.probe_failed = true;
  account.problem = "Codex did not answer in time";
  const AccountView view = account_view(default_provider("codex"), true, &account, NOW);
  REQUIRE(view.meters.size() == 2);
  for (const UsageMeterView& meter : view.meters) CHECK(meter.stale);
  CHECK(view.meters[0].value == "25.0% used");
  CHECK(view.messages == Messages{"Codex did not answer in time"});
}

TEST_CASE("A7 DeepSeek shows its balance, note and problem once each") {
  const ProviderConfig deepseek = default_provider("deepseek");
  AccountTelemetry account;
  account.provider = "deepseek";
  account.balances = {{"CNY", "0.00"}};
  account.balance_available = false;
  account.balance_state = MeterState::fresh;
  account.balance_observed_ms = NOW;
  account.note = "Balance insufficient for API calls";
  const AccountView fresh = account_view(deepseek, true, &account, NOW);
  CHECK(fresh.heading == "Remaining balance");
  CHECK(fresh.meters.empty());
  CHECK(fresh.balances == Messages{"CNY 0.00"});
  CHECK(matches(fresh.freshness, kUpdated));
  CHECK(fresh.messages == Messages{"Balance insufficient for API calls"});

  account.balance_state = MeterState::stale;
  account.probe_failed = true;
  account.problem = "DeepSeek rejected the API key";
  const AccountView failed = account_view(deepseek, true, &account, NOW);
  CHECK(failed.balances == Messages{"CNY 0.00"});
  CHECK(matches(failed.freshness, kStale));
  CHECK(failed.messages ==
        Messages{"Balance insufficient for API calls", "DeepSeek rejected the API key"});

  const AccountView none = account_view(deepseek, true, nullptr, NOW);
  CHECK(none.heading == "Remaining balance");
  CHECK(none.balances.empty());
  CHECK(none.freshness.empty());
  CHECK(none.messages == Messages{"Unavailable"});

  AccountTelemetry no_key;
  no_key.provider = "deepseek";
  no_key.problem = "No API key for the balance";
  CHECK(account_view(deepseek, false, &no_key, NOW).messages ==
        Messages{"Unavailable", "No API key for the balance"});
}

TEST_CASE("A8 providers that are disabled or have no usage source show no meters") {
  const AccountTelemetry account = claude_usage(25.0);
  ProviderConfig disabled = default_provider("claude");
  disabled.enabled = false;
  const AccountView nothing = account_view(disabled, false, &account, NOW);
  CHECK(nothing.heading.empty());
  CHECK(nothing.meters.empty());
  CHECK(nothing.balances.empty());
  CHECK(nothing.freshness.empty());
  CHECK(nothing.messages.empty());

  ProviderConfig with_key = default_provider("claude");
  with_key.api_key_env = "CLAUDE_KEY";
  ProviderConfig gateway = default_provider("deepseek");
  gateway.base_url = "https://other.test";
  for (const ProviderConfig& provider : {with_key, gateway}) {
    CAPTURE(provider.id);
    const AccountView view = account_view(provider, true, &account, NOW);
    CHECK(view.heading.empty());
    CHECK(view.meters.empty());
    CHECK(view.balances.empty());
    CHECK(view.messages == Messages{"Account usage is not available for this provider"});
  }
}

// ---- provider marks --------------------------------------------------------------------

TEST_CASE("A9 each known provider has its glyph in the marks font") {
  CHECK(provider_mark_glyph(ProviderMark::claude) == "\xEE\x80\x81");
  CHECK(provider_mark_glyph(ProviderMark::codex) == "\xEE\x80\x82");
  CHECK(provider_mark_glyph(ProviderMark::deepseek) == "\xEE\x80\x83");
  CHECK(provider_mark_glyph(ProviderMark::other).empty());
  CHECK(provider_mark_glyph(ProviderMark::unassigned).empty());

  REQUIRE(std::size(provider_marks_ttf) > 4);
  CHECK(provider_marks_ttf[0] == 0x00);
  CHECK(provider_marks_ttf[1] == 0x01);
  CHECK(provider_marks_ttf[2] == 0x00);
  CHECK(provider_marks_ttf[3] == 0x00);
}

// ---- model and reasoning level ----------------------------------------------------------

namespace {

void check_model_text(const std::optional<ModelInfo>& info, const std::string& model,
                      const std::string& effort) {
  const ModelText text = model_text(info);
  CHECK(text.model == model);
  CHECK(text.effort == effort);
}

}  // namespace

TEST_CASE("A10 model and reasoning say whether they are reported, set or unknown") {
  ModelInfo info;
  check_model_text(info, "Provider default", "Provider default");
  check_model_text(std::nullopt, "Unknown", "Unknown");
  info.model = "claude-haiku-5-5";
  info.model_reported = true;
  info.effort = "high";
  check_model_text(info, "claude-haiku-5-5", "high (configured)");
  info.model = "sonnet";
  info.model_reported = false;
  info.effort_reported = true;
  check_model_text(info, "sonnet (configured)", "high");
}

TEST_CASE("A11 an output row gets the model of its own turn") {
  RunState run = planned();
  for (const auto& [turn, model] : {std::pair{1, "model-a"}, std::pair{2, "model-b"}}) {
    Event started = event(EventKind::turn_started, 300, "z-build");
    started.turn = turn;
    started.provider = "codex";
    apply(run, started);
    Event named = event(EventKind::model, 300, "z-build");
    named.turn = turn;
    named.model = ModelInfo{};
    named.model->model = model;
    named.model->model_reported = true;
    apply(run, named);
  }
  const AgentState* agent = run.agent("z-build");
  REQUIRE(agent != nullptr);
  REQUIRE(turn_model(*agent, 1).has_value());
  CHECK(turn_model(*agent, 1)->model == "model-a");
  REQUIRE(turn_model(*agent, 2).has_value());
  CHECK(turn_model(*agent, 2)->model == "model-b");
  CHECK_FALSE(turn_model(*agent, 9).has_value());
}

// CH3 of docs/design/chat-markdown-chrome.md, section 4: the UI uses the overload that fills
// an empty field from the run's configured models.
TEST_CASE("CH3 model_text of current_model(run, agent) for pending, starting and reporting agents") {
  RunState run;
  Event start = event(EventKind::run_started, 100);
  start.provider = "claude";
  start.models = {{"codex", ModelInfo{"gpt-x", "high", false, false}},
                  {"claude", ModelInfo{"claude-y", "medium", false, false}}};
  apply(run, start);
  Event plan = event(EventKind::plan_ready, 200);
  plan.plan = Plan{};
  plan.plan->tasks = {task("z-build", "Build", "codex")};
  apply(run, plan);
  const AgentState* agent = run.agent("z-build");
  REQUIRE(agent != nullptr);

  // Pending: the provider's configured values, unconfirmed.
  ModelText text = model_text(current_model(run, *agent));
  CHECK(text.model == "gpt-x (configured)");
  CHECK(text.effort == "high (configured)");

  // Starting: the first frame of the turn, before any model event.
  Event started = event(EventKind::turn_started, 300, "z-build");
  started.turn = 1;
  started.provider = "codex";
  apply(run, started);
  agent = run.agent("z-build");
  REQUIRE(agent != nullptr);
  text = model_text(current_model(run, *agent));
  CHECK(text.model == "gpt-x (configured)");
  CHECK(text.effort == "high (configured)");

  // Reporting: a reported model replaces only its own field.
  Event named = event(EventKind::model, 310, "z-build");
  named.turn = 1;
  named.model = ModelInfo{"reported-m", "", true, false};
  apply(run, named);
  agent = run.agent("z-build");
  REQUIRE(agent != nullptr);
  text = model_text(current_model(run, *agent));
  CHECK(text.model == "reported-m");
  CHECK(text.effort == "high (configured)");

  Event effort = event(EventKind::model, 320, "z-build");
  effort.turn = 1;
  effort.model = ModelInfo{"", "max", false, true};
  apply(run, effort);
  agent = run.agent("z-build");
  REQUIRE(agent != nullptr);
  text = model_text(current_model(run, *agent));
  CHECK(text.model == "reported-m");
  CHECK(text.effort == "max");

  // A changed provider uses that provider's configured values.
  status(run, "z-build", TaskStatus::running, 400, "", "claude");
  agent = run.agent("z-build");
  REQUIRE(agent != nullptr);
  text = model_text(current_model(run, *agent));
  CHECK(text.model == "claude-y (configured)");
  CHECK(text.effort == "medium (configured)");
}

TEST_CASE("Gemini usage shows the weekly limit, and the short one only when there is one") {
  auto gemini = provider("gemini", "Gemini", "gemini-helium", CliKind::antigravity);
  CHECK(account_view(gemini, true, nullptr, 1000).messages == std::vector<std::string>{"Reading usage..."});
  AccountTelemetry account;
  account.provider = "gemini";
  account.weekly_window = UsageWindow{"10080m", "Weekly limit", 25.0, 5000, 1000, MeterState::fresh};
  auto view = account_view(gemini, true, &account, 1000);
  CHECK(view.heading == "Account usage");
  REQUIRE(view.meters.size() == 1);
  CHECK(view.meters[0].title == "Weekly limit");
  CHECK(view.meters[0].value == "25.0% used");
  account.short_window = UsageWindow{"300m", "5-hour limit", 5.0, 5000, 1000, MeterState::fresh};
  view = account_view(gemini, true, &account, 1000);
  REQUIRE(view.meters.size() == 2);
  CHECK(view.meters[0].title == "5-hour limit");
}
