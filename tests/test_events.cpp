// Done checks E1 to E6 of docs/design/nexus.md. Expected values come from the
// tables under nexus/events.h in section 4 and the roles of section 3. The model of a turn
// follows docs/design/provider-usage-and-marks.md, section 3 and checks M1, M6 and M7.
#include <doctest/doctest.h>

#include <cstdint>
#include <optional>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nexus/events.h>

using namespace nexus;
using nlohmann::json;

namespace {

Event make(EventKind kind, std::int64_t time_ms = 0) {
  Event e;
  e.kind = kind;
  e.time_ms = time_ms;
  return e;
}

Event on(EventKind kind, const std::string& agent, const std::string& text = "",
         const std::string& ref = "", std::int64_t time_ms = 0) {
  Event e = make(kind, time_ms);
  e.agent = agent;
  e.text = text;
  e.ref = ref;
  return e;
}

Event task_status(const std::string& agent, TaskStatus status, std::int64_t time_ms,
                  const std::string& provider = "", const std::string& text = "") {
  Event e = on(EventKind::task_status, agent, text, "", time_ms);
  e.status = status;
  e.provider = provider;
  return e;
}

Event usage(const std::string& agent, std::int64_t in, std::int64_t out, double cost) {
  Event e = on(EventKind::usage, agent);
  e.usage = Usage{in, out, cost};
  return e;
}

Event sent(const std::string& id, const std::string& from, const std::string& to,
           std::int64_t time_ms) {
  Event e = make(EventKind::message_sent, time_ms);
  e.message = Message{id, from, to, MessageKind::question, "Which colour?"};
  return e;
}

PlanTask plan_task(const std::string& id, const std::string& role, const std::string& provider) {
  PlanTask t;
  t.id = id;
  t.title = "Title of " + id;
  t.role = role;
  t.provider = provider;
  t.instructions = "Do " + id;
  return t;
}

Event run_started() {
  Event e = make(EventKind::run_started, 100);
  e.text = "Build it";
  e.ref = "C:/work";
  e.provider = "claude";
  return e;
}

Event plan_ready() {
  Event e = make(EventKind::plan_ready, 200);
  Plan plan;
  plan.reply = "Two tasks";
  plan.tasks = {plan_task("t1", "designer", "codex"), plan_task("t2", "reviewer", "deepseek")};
  e.plan = plan;
  return e;
}

// A run with the lead, t1 and t2.
RunState planned() {
  RunState run;
  apply(run, run_started());
  apply(run, plan_ready());
  return run;
}

const AgentState& agent(const RunState& run, const std::string& id) {
  CAPTURE(id);
  const AgentState* found = run.agent(id);
  REQUIRE(found != nullptr);
  return *found;
}

void check_same(const Event& a, const Event& b) {
  CHECK(a.seq == b.seq);
  CHECK(a.time_ms == b.time_ms);
  CHECK(a.kind == b.kind);
  CHECK(a.agent == b.agent);
  CHECK(a.provider == b.provider);
  CHECK(a.text == b.text);
  CHECK(a.ref == b.ref);
  CHECK(a.error == b.error);
  CHECK((a.status == b.status));
  CHECK((a.run_status == b.run_status));
  REQUIRE(a.usage.has_value() == b.usage.has_value());
  if (a.usage) {
    CHECK(a.usage->input_tokens == b.usage->input_tokens);
    CHECK(a.usage->output_tokens == b.usage->output_tokens);
    CHECK(a.usage->cost_usd == b.usage->cost_usd);
  }
  REQUIRE(a.model.has_value() == b.model.has_value());
  if (a.model) {
    CHECK(a.model->model == b.model->model);
    CHECK(a.model->effort == b.model->effort);
    CHECK(a.model->model_reported == b.model->model_reported);
    CHECK(a.model->effort_reported == b.model->effort_reported);
  }
  REQUIRE(a.message.has_value() == b.message.has_value());
  if (a.message) {
    CHECK(a.message->id == b.message->id);
    CHECK(a.message->from == b.message->from);
    CHECK(a.message->to == b.message->to);
    CHECK(a.message->kind == b.message->kind);
    CHECK(a.message->body == b.message->body);
  }
  REQUIRE(a.plan.has_value() == b.plan.has_value());
  if (a.plan) {
    CHECK(a.plan->reply == b.plan->reply);
    REQUIRE(a.plan->tasks.size() == b.plan->tasks.size());
    for (std::size_t i = 0; i < a.plan->tasks.size(); ++i) {
      const PlanTask& x = a.plan->tasks[i];
      const PlanTask& y = b.plan->tasks[i];
      CHECK(x.id == y.id);
      CHECK(x.title == y.title);
      CHECK(x.role == y.role);
      CHECK(x.provider == y.provider);
      CHECK(x.instructions == y.instructions);
      CHECK((x.depends_on == y.depends_on));
      CHECK((x.paths == y.paths));
      CHECK((x.reviews == y.reviews));
      CHECK(x.access == y.access);
    }
  }
}

void check_round_trip(const Event& event) {
  const std::string line = to_line(event);
  CAPTURE(line);
  CHECK(line.find('\n') == std::string::npos);
  CHECK(line.find('\r') == std::string::npos);
  const auto back = event_from_line(line);
  REQUIRE(back.has_value());
  check_same(event, *back);
}

json line_as_json(const Event& event) {
  json parsed = json::parse(to_line(event), nullptr, false);
  REQUIRE(parsed.is_object());
  return parsed;
}

// Line ends, quotes, a backslash, a tab, a two byte and a four byte character.
const std::string kTricky = "one\ntwo\r\n\"quoted\" \\ \t\xC4\x8D \xF0\x9F\x99\x82";

std::vector<Event> one_of_every_kind() {
  std::vector<Event> events;
  Event e = run_started();
  e.text = kTricky;
  events.push_back(e);
  e = make(EventKind::run_status);
  e.run_status = RunStatus::summarizing;
  events.push_back(e);
  e = plan_ready();
  e.plan->tasks[0].paths = {"src/app", "docs"};
  e.plan->tasks[0].access = Access::write;
  e.plan->tasks[1].depends_on = {"t1"};
  e.plan->tasks[1].reviews = {"t1"};
  events.push_back(e);
  events.push_back(task_status("t1", TaskStatus::skipped, 0, "codex", kTricky));
  e = on(EventKind::turn_started, "t1", "", "continue");
  e.provider = "codex";
  events.push_back(e);
  e = on(EventKind::turn_finished, "t1", "Exited with code 3");
  e.error = true;
  events.push_back(e);
  events.push_back(on(EventKind::session, "t1", "", "5b1f"));
  events.push_back(on(EventKind::text, "t1", kTricky));
  events.push_back(on(EventKind::tool_started, "t1", "Read a.txt", "call_1"));
  e = on(EventKind::tool_finished, "t1", kTricky, "call_1");
  e.error = true;
  events.push_back(e);
  e = sent("m1", "t1", "lead", 0);
  e.message->body = kTricky;
  events.push_back(e);
  events.push_back(on(EventKind::message_delivered, "", "", "m1"));
  events.push_back(on(EventKind::message_dropped, "", "Recipient has finished", "m1"));
  events.push_back(usage("t1", 9'000'000'000, 12, 0.125));
  events.push_back(on(EventKind::notice, "", "Careful"));
  e = make(EventKind::run_finished);
  e.run_status = RunStatus::done;
  e.text = "All done";
  events.push_back(e);
  std::int64_t seq = 0;
  for (Event& event : events) {
    event.seq = ++seq;
    event.time_ms = 1'766'500'000'000 + seq;
  }
  return events;
}

}  // namespace

// ---- E1, E2: lines ----------------------------------------------------------------

TEST_CASE("E1 one event of every kind survives the trip through a line") {
  const auto events = one_of_every_kind();
  std::set<EventKind> kinds;
  for (const Event& event : events) {
    kinds.insert(event.kind);
    check_round_trip(event);
  }
  CHECK(kinds.size() == 16);
}

TEST_CASE("E1 every status and message kind survives, the first of each enum too") {
  for (const TaskStatus status :
       {TaskStatus::pending, TaskStatus::running, TaskStatus::waiting, TaskStatus::done,
        TaskStatus::failed, TaskStatus::cancelled, TaskStatus::skipped}) {
    check_round_trip(task_status("t1", status, 1));
  }
  for (const RunStatus status :
       {RunStatus::idle, RunStatus::planning, RunStatus::running, RunStatus::summarizing,
        RunStatus::done, RunStatus::failed, RunStatus::cancelled}) {
    Event e = make(EventKind::run_status, 1);
    e.run_status = status;
    check_round_trip(e);
  }
  for (const MessageKind kind : {MessageKind::info, MessageKind::question, MessageKind::answer,
                                 MessageKind::findings}) {
    Event e = sent("m1", "t1", "t2", 1);
    e.message->kind = kind;
    check_round_trip(e);
  }
}

TEST_CASE("E1 a plan with only a reply survives") {
  Event e = make(EventKind::plan_ready, 1);
  e.plan = Plan{"Four.", {}};
  check_round_trip(e);
}

TEST_CASE("E1 seq, time_ms and kind are always in the line, the rest only when set") {
  CHECK(line_as_json(make(EventKind::notice)) ==
        json{{"seq", 0}, {"time_ms", 0}, {"kind", "notice"}});

  Event failed = on(EventKind::turn_finished, "t1", "No output for 15 minutes", "", 7);
  failed.seq = 3;
  failed.error = true;
  CHECK(line_as_json(failed) == json{{"seq", 3},
                                     {"time_ms", 7},
                                     {"kind", "turn_finished"},
                                     {"agent", "t1"},
                                     {"text", "No output for 15 minutes"},
                                     {"error", true}});
}

TEST_CASE("E1 keys are named like the fields and enum values like the enumerators") {
  const json status = line_as_json(task_status("t1", TaskStatus::waiting, 1, "codex"));
  CHECK(status.value("kind", "") == "task_status");
  CHECK(status.value("status", "") == "waiting");
  CHECK(status.value("provider", "") == "codex");

  Event run = make(EventKind::run_status, 1);
  run.run_status = RunStatus::summarizing;
  CHECK(line_as_json(run).value("run_status", "") == "summarizing");

  const json tokens = line_as_json(usage("t1", 10, 20, 0.5));
  REQUIRE(tokens.contains("usage"));
  CHECK(tokens["usage"].value("input_tokens", 0) == 10);
  CHECK(tokens["usage"].value("output_tokens", 0) == 20);
  CHECK(tokens["usage"].value("cost_usd", 0.0) == 0.5);

  const json message = line_as_json(sent("m1", "t1", "t2", 1));
  REQUIRE(message.contains("message"));
  CHECK(message["message"].value("id", "") == "m1");
  CHECK(message["message"].value("from", "") == "t1");
  CHECK(message["message"].value("to", "") == "t2");
  CHECK(message["message"].value("kind", "") == "question");
  CHECK(message["message"].value("body", "") == "Which colour?");

  Event ready = plan_ready();
  ready.plan->tasks[0].access = Access::write;
  ready.plan->tasks[0].paths = {"src"};
  const json line = line_as_json(ready);
  REQUIRE(line.contains("plan"));
  CHECK(line["plan"].value("reply", "") == "Two tasks");
  REQUIRE(line["plan"].contains("tasks"));
  REQUIRE(line["plan"]["tasks"].size() == 2);
  const json& first = line["plan"]["tasks"][0];
  CHECK(first.value("id", "") == "t1");
  CHECK(first.value("instructions", "") == "Do t1");
  CHECK(first.value("access", "") == "write");
  CHECK(first.value("paths", json()) == json::array({"src"}));
}

TEST_CASE("E2 an unknown key is ignored") {
  const auto event =
      event_from_line(R"({"seq":1,"time_ms":5,"kind":"text","agent":"t1","text":"hi","new":1})");
  REQUIRE(event.has_value());
  CHECK(event->seq == 1);
  CHECK(event->time_ms == 5);
  CHECK(event->kind == EventKind::text);
  CHECK(event->agent == "t1");
  CHECK(event->text == "hi");
  CHECK_FALSE(event->error);
  CHECK_FALSE(event->status.has_value());
}

TEST_CASE("E2 lines that are not events") {
  // Without this line, a reader that refuses everything would pass.
  REQUIRE(event_from_line(R"({"seq":1,"time_ms":5,"kind":"text"})").has_value());
  for (const std::string line :
       {"{}", "x", "", "[]", "null", R"({"seq":1,"time_ms":5,"kind":"wat"})",
        R"({"seq":1,"time_ms":5})", R"({"seq":1,"time_ms":5,"kind":"text","agent":"t1","te)"}) {
    CAPTURE(line);
    CHECK_FALSE(event_from_line(line).has_value());
  }
}

TEST_CASE("E2a a recognized field with the wrong type invalidates the event") {
  const json event = {{"seq", 1}, {"time_ms", 5}, {"kind", "text"}, {"text", "Hello"}};
  REQUIRE(event_from_line(event.dump()).has_value());
  const json wrong = {{"agent", 7}, {"error", "yes"}, {"usage", "x"},
                      {"message", json::array()}, {"plan", 1}, {"seq", "1"}};
  for (const auto& field : wrong.items()) {
    CAPTURE(field.key());
    json broken = event;
    broken[field.key()] = field.value();
    CHECK_FALSE(event_from_line(broken.dump()).has_value());
  }
}

TEST_CASE("E2b text with invalid UTF-8 round-trips with a replacement character") {
  Event event = on(EventKind::text, "t1", "a\xFF" "b");
  const auto decoded = event_from_line(to_line(event));
  REQUIRE(decoded.has_value());
  CHECK(decoded->text == "a\xEF\xBF\xBD" "b");
}

// ---- The table of effects in apply ----------------------------------------------------

TEST_CASE("run_started resets the state and adds the lead") {
  RunState run = planned();
  apply(run, on(EventKind::notice, "", "Old notice"));
  apply(run, sent("m1", "t1", "t2", 300));
  apply(run, usage("t1", 5, 5, 1));
  Event finished = make(EventKind::run_finished, 800);
  finished.run_status = RunStatus::done;
  finished.text = "Old summary";
  apply(run, finished);

  Event again = make(EventKind::run_started, 9000);
  again.text = "Next";
  again.ref = "D:/other";
  again.provider = "codex";
  apply(run, again);
  CHECK(run.prompt == "Next");
  CHECK(run.workspace == "D:/other");
  CHECK(run.summary == "");
  CHECK(run.started_ms == 9000);
  CHECK(run.finished_ms == 0);
  CHECK(run.plan.tasks.empty());
  CHECK(run.messages.empty());
  CHECK(run.notices.empty());
  CHECK(run.usage.input_tokens == 0);
  REQUIRE(run.agents.size() == 1);
  CHECK(run.agents[0].id == "lead");
  CHECK(run.agents[0].title == "Lead");
  CHECK(run.agents[0].role == "lead");
  CHECK(run.agents[0].provider == "codex");
}

TEST_CASE("plan_ready adds one pending agent per task after the lead") {
  const RunState run = planned();
  REQUIRE(run.agents.size() == 3);
  CHECK(run.agents[0].id == "lead");
  CHECK(run.agents[1].id == "t1");
  CHECK(run.agents[1].title == "Title of t1");
  CHECK(run.agents[1].role == "designer");
  CHECK(run.agents[1].provider == "codex");
  CHECK(run.agents[1].status == TaskStatus::pending);
  CHECK(run.agents[2].id == "t2");
  CHECK(run.agents[2].role == "reviewer");
  CHECK(run.agents[2].provider == "deepseek");
  CHECK(run.plan.reply == "Two tasks");
  CHECK(run.plan.tasks.size() == 2);
  CHECK(run.agent("t2") == &run.agents[2]);
  CHECK(run.agent("t9") == nullptr);
}

TEST_CASE("run_status and run_finished set the run") {
  RunState run = planned();
  Event status = make(EventKind::run_status, 300);
  status.run_status = RunStatus::running;
  apply(run, status);
  CHECK(run.status == RunStatus::running);
  CHECK(run.finished_ms == 0);
  Event finished = make(EventKind::run_finished, 800);
  finished.run_status = RunStatus::failed;
  finished.text = "t1 failed";
  apply(run, finished);
  CHECK(run.status == RunStatus::failed);
  CHECK(run.summary == "t1 failed");
  CHECK(run.started_ms == 100);
  CHECK(run.finished_ms == 800);
}

TEST_CASE("task_status sets status and summary; an empty provider changes nothing") {
  RunState run = planned();
  apply(run, task_status("t1", TaskStatus::running, 300));
  CHECK(agent(run, "t1").status == TaskStatus::running);
  CHECK(agent(run, "t1").provider == "codex");
  apply(run, task_status("t1", TaskStatus::done, 700, "claude", "Drew it"));
  CHECK(agent(run, "t1").status == TaskStatus::done);
  CHECK(agent(run, "t1").provider == "claude");
  CHECK(agent(run, "t1").summary == "Drew it");
  CHECK(agent(run, "t2").status == TaskStatus::pending);
  apply(run, task_status("lead", TaskStatus::waiting, 710));
  CHECK(agent(run, "lead").status == TaskStatus::waiting);
}

TEST_CASE("turns are counted, and the activity is the purpose until the turn ends") {
  RunState run = planned();
  apply(run, on(EventKind::turn_started, "t1", "", "work"));
  CHECK(agent(run, "t1").turn_active);
  CHECK(agent(run, "t1").turns == 1);
  CHECK(agent(run, "t1").activity == "work");
  apply(run, on(EventKind::turn_finished, "t1"));
  CHECK_FALSE(agent(run, "t1").turn_active);
  CHECK(agent(run, "t1").activity == "");
  CHECK(agent(run, "t1").transcript.empty());

  apply(run, on(EventKind::turn_started, "t1", "", "fix"));
  CHECK(agent(run, "t1").turns == 2);
  Event failed = on(EventKind::turn_finished, "t1", "Exited with code 3", "", 900);
  failed.error = true;
  apply(run, failed);
  CHECK_FALSE(agent(run, "t1").turn_active);
  REQUIRE(agent(run, "t1").transcript.size() == 1);
  CHECK(agent(run, "t1").transcript[0].kind == EntryKind::error);
  CHECK(agent(run, "t1").transcript[0].text == "Exited with code 3");
  CHECK(agent(run, "t1").transcript[0].time_ms == 900);
  CHECK(agent(run, "t2").turns == 0);
}

TEST_CASE("session and text reach their agent; the activity is the first line") {
  RunState run = planned();
  apply(run, on(EventKind::session, "t1", "", "5b1f"));
  apply(run, on(EventKind::text, "t1", "Reading the code.\nThen writing.", "", 400));
  const AgentState& t1 = agent(run, "t1");
  CHECK(t1.session == "5b1f");
  CHECK(t1.activity == "Reading the code.");
  REQUIRE(t1.transcript.size() == 1);
  CHECK(t1.transcript[0].kind == EntryKind::text);
  CHECK(t1.transcript[0].text == "Reading the code.\nThen writing.");
  CHECK(t1.transcript[0].time_ms == 400);
}

TEST_CASE("a notice goes to its agent, or to the run") {
  RunState run = planned();
  apply(run, on(EventKind::notice, "", "Codex is out"));
  apply(run, on(EventKind::notice, "t1", "Changed docs/x.md"));
  REQUIRE(run.notices.size() == 1);
  CHECK(run.notices[0] == "Codex is out");
  REQUIRE(agent(run, "t1").transcript.size() == 1);
  CHECK(agent(run, "t1").transcript[0].kind == EntryKind::notice);
  CHECK(agent(run, "t1").transcript[0].text == "Changed docs/x.md");
}

// ---- E3: tools ------------------------------------------------------------------

TEST_CASE("E3 a tool is one entry, finished with an error") {
  RunState run = planned();
  apply(run, on(EventKind::tool_started, "t1", "Read src/a.cpp", "a", 500));
  CHECK(agent(run, "t1").activity == "Read src/a.cpp");
  REQUIRE(agent(run, "t1").transcript.size() == 1);
  CHECK(agent(run, "t1").transcript[0].kind == EntryKind::tool);
  CHECK_FALSE(agent(run, "t1").transcript[0].finished);

  Event finished = on(EventKind::tool_finished, "t1", "File not found", "a", 650);
  finished.error = true;
  apply(run, finished);
  REQUIRE(agent(run, "t1").transcript.size() == 1);
  const TranscriptEntry& entry = agent(run, "t1").transcript[0];
  CHECK(entry.kind == EntryKind::tool);
  CHECK(entry.finished);
  CHECK(entry.error);
  CHECK(entry.ref == "a");
  CHECK(entry.text == "Read src/a.cpp");
  CHECK(entry.detail == "File not found");
}

TEST_CASE("E3 a result completes the entry with its own ref") {
  RunState run = planned();
  apply(run, on(EventKind::tool_started, "t1", "Shell one", "a"));
  apply(run, on(EventKind::tool_started, "t1", "Shell two", "b"));
  apply(run, on(EventKind::tool_finished, "t1", "result of one", "a"));
  const auto& transcript = agent(run, "t1").transcript;
  REQUIRE(transcript.size() == 2);
  CHECK(transcript[0].finished);
  CHECK_FALSE(transcript[0].error);
  CHECK(transcript[0].detail == "result of one");
  CHECK_FALSE(transcript[1].finished);
  CHECK(transcript[1].detail == "");
}

TEST_CASE("E3 the activity stays after a tool until something replaces it") {
  RunState run = planned();
  apply(run, on(EventKind::tool_started, "t1", "Read src/a.cpp", "a"));
  apply(run, on(EventKind::tool_finished, "t1", "int main() {}", "a"));
  CHECK(agent(run, "t1").activity == "Read src/a.cpp");
  apply(run, on(EventKind::text, "t1", "Done."));
  CHECK(agent(run, "t1").activity == "Done.");
}

// ---- E4: messages ---------------------------------------------------------------

TEST_CASE("E4 a message marks both agents, each at its own time") {
  RunState run = planned();
  apply(run, sent("m1", "t1", "t2", 1000));
  CHECK(agent(run, "t1").last_talk_ms == 1000);
  CHECK(agent(run, "t2").last_talk_ms == 0);
  CHECK(agent(run, "t2").transcript.empty());
  REQUIRE(run.messages.size() == 1);
  CHECK(run.messages[0].state == MessageState::State::sent);

  apply(run, on(EventKind::message_delivered, "", "", "m1", 1500));
  CHECK(agent(run, "t1").last_talk_ms == 1000);
  CHECK(agent(run, "t2").last_talk_ms == 1500);

  REQUIRE(agent(run, "t1").transcript.size() == 1);
  CHECK(agent(run, "t1").transcript[0].kind == EntryKind::message_out);
  CHECK(agent(run, "t1").transcript[0].ref == "m1");
  CHECK(agent(run, "t1").transcript[0].time_ms == 1000);
  REQUIRE(agent(run, "t2").transcript.size() == 1);
  CHECK(agent(run, "t2").transcript[0].kind == EntryKind::message_in);
  CHECK(agent(run, "t2").transcript[0].ref == "m1");
  CHECK(agent(run, "t2").transcript[0].time_ms == 1500);

  REQUIRE(run.messages.size() == 1);
  CHECK(run.messages[0].state == MessageState::State::delivered);
  CHECK(run.messages[0].sent_ms == 1000);
  CHECK(run.messages[0].message.body == "Which colour?");
}

TEST_CASE("E4 a dropped message stays visible with its reason") {
  RunState run = planned();
  apply(run, sent("m1", "t1", "t2", 1000));
  apply(run, sent("m2", "t2", "nobody", 1100));
  apply(run, on(EventKind::message_dropped, "", "Unknown recipient", "m2", 1200));
  REQUIRE(run.messages.size() == 2);
  CHECK(run.messages[0].state == MessageState::State::sent);
  CHECK(run.messages[1].state == MessageState::State::dropped);
  CHECK(run.messages[1].reason == "Unknown recipient");
  CHECK(agent(run, "t2").last_talk_ms == 1100);
}

// ---- E5: sums, and what the end of a turn leaves --------------------------------------

TEST_CASE("E5 usage is summed per agent and for the run") {
  RunState run = planned();
  apply(run, usage("t1", 100, 10, 0.25));
  apply(run, usage("t1", 200, 20, 0.5));
  apply(run, usage("t2", 1000, 1, 0.125));
  CHECK(agent(run, "t1").usage.input_tokens == 300);
  CHECK(agent(run, "t1").usage.output_tokens == 30);
  CHECK(agent(run, "t1").usage.cost_usd == 0.75);
  CHECK(agent(run, "t2").usage.input_tokens == 1000);
  CHECK(agent(run, "t2").usage.output_tokens == 1);
  CHECK(agent(run, "t2").usage.cost_usd == 0.125);
  CHECK(run.usage.input_tokens == 1300);
  CHECK(run.usage.output_tokens == 31);
  CHECK(run.usage.cost_usd == 0.875);
}

TEST_CASE("E5a the time of a status changes only with the status") {
  RunState run = planned();
  apply(run, task_status("t1", TaskStatus::running, 1000));
  CHECK(agent(run, "t1").status_since_ms == 1000);
  apply(run, task_status("t1", TaskStatus::running, 2000));
  CHECK(agent(run, "t1").status_since_ms == 1000);
  apply(run, task_status("t1", TaskStatus::done, 3000));
  CHECK(agent(run, "t1").status_since_ms == 3000);
}

TEST_CASE("E5a the end of a turn finishes open tools without changing their error") {
  RunState run = planned();
  apply(run, on(EventKind::turn_started, "t1", "", "work"));
  apply(run, on(EventKind::tool_started, "t1", "Shell one", "a"));
  Event bad = on(EventKind::tool_finished, "t1", "no", "a");
  bad.error = true;
  apply(run, bad);
  apply(run, on(EventKind::tool_started, "t1", "Shell two", "b"));
  apply(run, on(EventKind::tool_started, "t2", "Shell three", "c"));
  Event cut = on(EventKind::turn_finished, "t1", "Stopped after 60 minutes");
  cut.error = true;  // the turn failed, the tool did not
  apply(run, cut);

  const auto& transcript = agent(run, "t1").transcript;
  REQUIRE(transcript.size() == 3);
  CHECK(transcript[0].finished);
  CHECK(transcript[0].error);
  CHECK(transcript[1].ref == "b");
  CHECK(transcript[1].finished);
  CHECK_FALSE(transcript[1].error);
  REQUIRE(agent(run, "t2").transcript.size() == 1);
  CHECK_FALSE(agent(run, "t2").transcript[0].finished);
}

TEST_CASE("E5b a turn sets the provider of its agent, unless it is empty") {
  RunState run = planned();  // t2 was planned for deepseek
  Event started = on(EventKind::turn_started, "t2", "", "work");
  started.provider = "codex";
  apply(run, started);
  CHECK(agent(run, "t2").provider == "codex");
  started.provider = "";
  apply(run, started);
  CHECK(agent(run, "t2").provider == "codex");
}

// ---- E6: names --------------------------------------------------------------------

TEST_CASE("E6 each role has its archetype, any other string is an implementer") {
  const std::vector<std::pair<std::string, std::string>> table = {
      {"lead", "lead"},
      {"designer", "designer"},
      {"test-writer", "tester"},
      {"reviewer", "reviewer"},
      {"agent-implementer", "implementer"},
      {"ai-implementer", "implementer"},
      {"backend-implementer", "implementer"},
      {"frontend-implementer", "implementer"},
      {"web-server-implementer", "implementer"},
      {"web-ui-implementer", "implementer"},
      {"general", "implementer"},
      {"blender-designer", "artist"},
      {"blender-implementer", "artist"},
      {"x", "implementer"},
  };
  for (const auto& [role, archetype] : table) {
    CAPTURE(role);
    CHECK(std::string(to_string(archetype_for(role))) == archetype);
  }
  CHECK(archetype_for("x") == Archetype::implementer);
  CHECK(archetype_for("test-writer") == Archetype::tester);
}

TEST_CASE("E6 the names of the turn purposes") {
  const std::vector<std::pair<TurnPurpose, std::string>> table = {
      {TurnPurpose::plan, "plan"},          {TurnPurpose::work, "work"},
      {TurnPurpose::continue_, "continue"}, {TurnPurpose::reply, "reply"},
      {TurnPurpose::fix, "fix"},            {TurnPurpose::review, "review"},
      {TurnPurpose::repair, "repair"},      {TurnPurpose::summary, "summary"},
  };
  for (const auto& [purpose, name] : table) CHECK(std::string(to_string(purpose)) == name);
}

// ---- live workspace additions: steering, tokens, reports, text deltas -----------------

TEST_CASE("E1 live event kinds serialize with snake_case names and new fields") {
  struct Named {
    EventKind kind;
    const char* name;
  };
  const Named named[] = {
      {EventKind::steering_queued, "steering_queued"},
      {EventKind::steering_delivered, "steering_delivered"},
      {EventKind::steering_acknowledged, "steering_acknowledged"},
      {EventKind::steering_dropped, "steering_dropped"},
      {EventKind::steering_uncertain, "steering_uncertain"},
      {EventKind::steering_unacknowledged, "steering_unacknowledged"},
      {EventKind::agent_report, "agent_report"},
      {EventKind::text_delta, "text_delta"},
      {EventKind::tokens, "tokens"},
  };
  for (const Named& item : named) {
    CAPTURE(item.name);
    Event event = make(item.kind, 7);
    CHECK(line_as_json(event).value("kind", "") == item.name);
    const auto back = event_from_line(to_line(event));
    REQUIRE(back.has_value());
    CHECK(back->kind == item.kind);
  }

  Event steering = on(EventKind::steering_queued, "lead", "Use CMake\nPlease", "s1", 7);
  steering.provider = "codex";
  steering.turn = 7;
  const json line = line_as_json(steering);
  CHECK(line.value("kind", "") == "steering_queued");
  CHECK(line.value("agent", "") == "lead");
  CHECK(line.value("ref", "") == "s1");
  CHECK(line.value("text", "") == "Use CMake\nPlease");
  CHECK(line.value("provider", "") == "codex");
  CHECK(line.value("turn", 0) == 7);
  const auto steering_back = event_from_line(to_line(steering));
  REQUIRE(steering_back.has_value());
  CHECK(steering_back->turn == 7);
  CHECK(steering_back->text == steering.text);

  Event no_turn = make(EventKind::notice, 1);
  CHECK_FALSE(line_as_json(no_turn).contains("turn"));

  Event tokens = make(EventKind::tokens, 8);
  tokens.agent = "t1";
  tokens.turn = 3;
  TokenSnapshot snapshot;
  snapshot.input_tokens = 22;
  snapshot.output_tokens.reset();
  snapshot.final = true;
  tokens.tokens = snapshot;
  const json token_line = line_as_json(tokens);
  REQUIRE(token_line.contains("tokens"));
  CHECK(token_line["tokens"]["input_tokens"] == 22);
  CHECK(token_line["tokens"]["output_tokens"].is_null());
  CHECK(token_line["tokens"]["final"] == true);
  const auto token_back = event_from_line(to_line(tokens));
  REQUIRE(token_back.has_value());
  REQUIRE(token_back->tokens.has_value());
  CHECK(token_back->tokens->input_tokens == std::optional<std::int64_t>(22));
  CHECK_FALSE(token_back->tokens->output_tokens.has_value());
  CHECK(token_back->tokens->final);

  Event report_event = make(EventKind::agent_report, 9);
  report_event.agent = "t1";
  report_event.provider = "claude";
  report_event.turn = 12;
  Report report;
  report.status = ReportStatus::waiting;
  report.summary = "summary";
  report.report = "full report";
  report.files_changed = {"src/a.txt"};
  report.messages.push_back(OutMessage{"lead", MessageKind::question, "Which colour?"});
  report.verdict = Verdict::changes_requested;
  report.findings.push_back(Finding{"t1", true, "Missing test"});
  report_event.report = report;
  const json report_line = line_as_json(report_event);
  REQUIRE(report_line.contains("report"));
  const json& stored = report_line["report"];
  CHECK(stored.value("status", "") == "waiting");
  CHECK(stored.value("summary", "") == "summary");
  CHECK(stored.value("report", "") == "full report");
  CHECK(stored.value("files_changed", json()) == json::array({"src/a.txt"}));
  REQUIRE(stored["messages"].size() == 1);
  CHECK(stored["messages"][0].value("to", "") == "lead");
  CHECK(stored["messages"][0].value("kind", "") == "question");
  CHECK(stored["messages"][0].value("body", "") == "Which colour?");
  CHECK(stored.value("verdict", "") == "changes_requested");
  REQUIRE(stored["findings"].size() == 1);
  CHECK(stored["findings"][0].value("task", "") == "t1");
  CHECK(stored["findings"][0].value("severity", "") == "blocker");
  CHECK(stored["findings"][0].value("body", "") == "Missing test");
  const auto report_back = event_from_line(to_line(report_event));
  REQUIRE(report_back.has_value());
  REQUIRE(report_back->report.has_value());
  CHECK(report_back->report->summary == "summary");
  CHECK(report_back->report->messages.size() == 1);
  CHECK(report_back->report->findings.size() == 1);
  CHECK(report_back->turn == 12);

  Event message = sent("m1", "lead", "t1", 10);
  message.message->steering_id = "s1";
  const json message_line = line_as_json(message);
  REQUIRE(message_line.contains("message"));
  CHECK(message_line["message"].value("steering_id", "") == "s1");
  const auto message_back = event_from_line(to_line(message));
  REQUIRE(message_back.has_value());
  CHECK(message_back->message->steering_id == "s1");

  message.message->steering_id.clear();
  CHECK_FALSE(line_as_json(message)["message"].contains("steering_id"));

  // Legacy usage stays alongside tokens for old saved runs.
  tokens.usage = Usage{1, 2, 0.5};
  const json both = line_as_json(tokens);
  CHECK(both.contains("usage"));
  CHECK(both.contains("tokens"));

  CHECK(to_string(TurnPurpose::steer) == "steer");
}

TEST_CASE("apply steering keeps the original body and updates provider, turn and detail") {
  RunState run = planned();
  Event queued = make(EventKind::steering_queued, 300);
  queued.agent = "lead";
  queued.ref = "s1";
  queued.text = "Use CMake\nPlease";
  apply(run, queued);
  REQUIRE(run.steering.size() == 1);
  CHECK(run.steering[0].id == "s1");
  CHECK(run.steering[0].body == "Use CMake\nPlease");
  CHECK(run.steering[0].state == SteeringState::queued);

  Event delivered = make(EventKind::steering_delivered, 310);
  delivered.agent = "lead";
  delivered.provider = "codex";
  delivered.turn = 7;
  delivered.ref = "s1";
  apply(run, delivered);
  CHECK(run.steering[0].state == SteeringState::delivered);
  CHECK(run.steering[0].provider == "codex");
  CHECK(run.steering[0].turn == 7);
  CHECK(run.steering[0].body == "Use CMake\nPlease");

  Event acknowledged = make(EventKind::steering_acknowledged, 320);
  acknowledged.agent = "lead";
  acknowledged.ref = "s1";
  acknowledged.text = "Using CMake";
  apply(run, acknowledged);
  CHECK(run.steering[0].state == SteeringState::acknowledged);
  CHECK(run.steering[0].detail == "Using CMake");
  CHECK(run.steering[0].body == "Use CMake\nPlease");

  // First acknowledgment per id wins; orphan updates do nothing.
  Event again = acknowledged;
  again.text = "Again";
  apply(run, again);
  CHECK(run.steering[0].detail == "Using CMake");
  Event orphan = acknowledged;
  orphan.ref = "s9";
  orphan.text = "Nobody";
  apply(run, orphan);
  CHECK(run.steering.size() == 1);

  Event dropped = make(EventKind::steering_dropped, 330);
  dropped.agent = "lead";
  dropped.ref = "s2";
  dropped.text = "Run cancelled";
  Event s2 = make(EventKind::steering_queued, 301);
  s2.agent = "lead";
  s2.ref = "s2";
  s2.text = "Second";
  apply(run, s2);
  apply(run, dropped);
  REQUIRE(run.steering.size() == 2);
  CHECK(run.steering[1].state == SteeringState::dropped);
  CHECK(run.steering[1].detail == "Run cancelled");
  CHECK(run.steering[1].body == "Second");

  Event uncertain = make(EventKind::steering_uncertain, 340);
  uncertain.agent = "lead";
  uncertain.ref = "s2";
  uncertain.text = "Delivery lost";
  apply(run, uncertain);
  // A later uncertainty reason on an already dropped id is not required to reopen it;
  // test the state on a fresh id instead.
  Event s3 = make(EventKind::steering_queued, 302);
  s3.agent = "lead";
  s3.ref = "s3";
  s3.text = "Third";
  apply(run, s3);
  Event s3_uncertain = uncertain;
  s3_uncertain.ref = "s3";
  apply(run, s3_uncertain);
  const SteeringEntry* entry = nullptr;
  for (const SteeringEntry& candidate : run.steering)
    if (candidate.id == "s3") entry = &candidate;
  REQUIRE(entry != nullptr);
  CHECK(entry->state == SteeringState::uncertain);
  CHECK(entry->detail == "Delivery lost");

  Event s4 = make(EventKind::steering_queued, 303);
  s4.agent = "lead";
  s4.ref = "s4";
  s4.text = "Fourth";
  apply(run, s4);
  Event unacknowledged = make(EventKind::steering_unacknowledged, 350);
  unacknowledged.agent = "lead";
  unacknowledged.ref = "s4";
  unacknowledged.text = "Lead did not acknowledge";
  apply(run, unacknowledged);
  const SteeringEntry* fourth = nullptr;
  for (const SteeringEntry& candidate : run.steering)
    if (candidate.id == "s4") fourth = &candidate;
  REQUIRE(fourth != nullptr);
  CHECK(fourth->state == SteeringState::unacknowledged);
  CHECK(fourth->body == "Fourth");

  Event message = sent("m1", "lead", "t1", 400);
  message.message->steering_id = "s1";
  apply(run, message);
  REQUIRE_FALSE(run.messages.empty());
  CHECK(run.messages.back().message.steering_id == "s1");
}

TEST_CASE("apply text deltas replaces one row by ref; legacy text appends") {
  RunState run = planned();
  Event delta = make(EventKind::text_delta, 300);
  delta.seq = 10;
  delta.agent = "t1";
  delta.ref = "i1";
  delta.text = "he";
  apply(run, delta);
  const AgentState& t1 = agent(run, "t1");
  REQUIRE(t1.transcript.size() == 1);
  CHECK(t1.transcript[0].text == "he");
  CHECK(t1.transcript[0].seq == 10);

  delta.seq = 11;
  delta.text = "llo";
  apply(run, delta);
  CHECK(t1.transcript.size() == 1);
  CHECK(t1.transcript[0].text == "hello");
  CHECK(t1.transcript[0].seq == 10);

  Event canonical = make(EventKind::text, 320);
  canonical.seq = 12;
  canonical.agent = "t1";
  canonical.ref = "i1";
  canonical.text = "hello";
  apply(run, canonical);
  CHECK(t1.transcript.size() == 1);
  CHECK(t1.transcript[0].text == "hello");
  CHECK(t1.transcript[0].seq == 10);

  Event legacy = make(EventKind::text, 330);
  legacy.seq = 13;
  legacy.agent = "t1";
  legacy.text = "second row";
  apply(run, legacy);
  CHECK(t1.transcript.size() == 2);
  CHECK(t1.transcript[1].text == "second row");
  CHECK(t1.transcript[1].seq == 13);

  // A tool entry keeps its original sequence when its result arrives later.
  Event tool_start = make(EventKind::tool_started, 340);
  tool_start.seq = 20;
  tool_start.agent = "t2";
  tool_start.ref = "call_1";
  tool_start.text = "Read a.txt";
  apply(run, tool_start);
  Event tool_end = make(EventKind::tool_finished, 350);
  tool_end.seq = 21;
  tool_end.agent = "t2";
  tool_end.ref = "call_1";
  tool_end.text = "done";
  apply(run, tool_end);
  const AgentState& t2 = agent(run, "t2");
  REQUIRE(t2.transcript.size() == 1);
  CHECK(t2.transcript[0].seq == 20);
  CHECK(t2.transcript[0].finished);
  CHECK(t2.transcript[0].detail == "done");
}

TEST_CASE("token snapshots replace per started turn; turn provider and live state are kept") {
  RunState run = planned();
  Event started = make(EventKind::turn_started, 300);
  started.agent = "t1";
  started.provider = "claude";
  started.turn = 3;
  started.ref = "work";
  apply(run, started);
  const AgentState& t1 = agent(run, "t1");
  CHECK(t1.turn_active);
  CHECK(t1.turn_providers.at(3) == "claude");

  Event first = make(EventKind::tokens, 310);
  first.agent = "t1";
  first.turn = 3;
  TokenSnapshot snapshot;
  snapshot.input_tokens = 10;
  snapshot.output_tokens = 1;
  snapshot.final = false;
  first.tokens = snapshot;
  apply(run, first);
  REQUIRE(t1.turn_tokens.count(3) == 1);
  CHECK(t1.turn_tokens.at(3).input_tokens == std::optional<std::int64_t>(10));
  CHECK(t1.turn_tokens.at(3).output_tokens == std::optional<std::int64_t>(1));
  CHECK_FALSE(t1.turn_tokens.at(3).final);

  Event second = first;
  snapshot.output_tokens = 4;
  snapshot.final = true;
  second.tokens = snapshot;
  apply(run, second);
  CHECK(t1.turn_tokens.size() == 1);
  CHECK(t1.turn_tokens.at(3).input_tokens == std::optional<std::int64_t>(10));
  CHECK(t1.turn_tokens.at(3).output_tokens == std::optional<std::int64_t>(4));
  CHECK(t1.turn_tokens.at(3).final);

  Event finished = make(EventKind::turn_finished, 320);
  finished.agent = "t1";
  finished.provider = "codex";
  finished.turn = 3;
  finished.ref = "work";
  apply(run, finished);
  CHECK_FALSE(t1.turn_active);
  CHECK(t1.turn_tokens.count(3) == 1);
  CHECK(t1.turn_tokens.at(3).final);

  CHECK(run.live);
  apply(run, on(EventKind::run_status, "", "", "", 330));
  // run_started sets live until run_finished.
  Event end = make(EventKind::run_finished, 400);
  end.run_status = RunStatus::done;
  apply(run, end);
  CHECK_FALSE(run.live);

  RunState fresh;
  apply(fresh, run_started());
  CHECK(fresh.live);
  CHECK(fresh.steering.empty());
}

TEST_CASE("agent_report keeps every full report in order and ignores unknown agents") {
  RunState run = planned();
  Report initial;
  initial.status = ReportStatus::done;
  initial.summary = "initial";
  initial.report = "Initial full report";
  initial.files_changed = {"src/a.txt"};

  Event first = make(EventKind::agent_report, 300);
  first.agent = "t1";
  first.provider = "claude";
  first.turn = 5;
  first.report = initial;
  apply(run, first);
  const AgentState& t1 = agent(run, "t1");
  REQUIRE(t1.reports.size() == 1);
  CHECK(t1.reports[0].turn == 5);
  CHECK(t1.reports[0].provider == "claude");
  CHECK(t1.reports[0].report.report == "Initial full report");
  CHECK(t1.reports[0].report.files_changed == std::vector<std::string>{"src/a.txt"});

  Report fix;
  fix.status = ReportStatus::done;
  fix.summary = "fixed";
  fix.report = "Full fix report";
  Event second = first;
  second.turn = 9;
  second.provider = "codex";
  second.report = fix;
  apply(run, second);
  REQUIRE(t1.reports.size() == 2);
  CHECK(t1.reports[0].report.report == "Initial full report");
  CHECK(t1.reports[1].report.report == "Full fix report");
  CHECK(t1.reports[1].turn == 9);
  CHECK(t1.reports[1].provider == "codex");

  Report blocker;
  blocker.status = ReportStatus::done;
  blocker.verdict = Verdict::changes_requested;
  blocker.findings.push_back(Finding{"t1", true, "Missing test"});
  Event review = make(EventKind::agent_report, 310);
  review.agent = "t2";
  review.provider = "deepseek";
  review.turn = 6;
  review.report = blocker;
  apply(run, review);
  const AgentState& t2 = agent(run, "t2");
  REQUIRE(t2.reports.size() == 1);
  CHECK(t2.reports[0].report.verdict == Verdict::changes_requested);
  REQUIRE(t2.reports[0].report.findings.size() == 1);
  CHECK(t2.reports[0].report.findings[0].body == "Missing test");

  const std::size_t messages = run.messages.size();
  Event orphan = first;
  orphan.agent = "missing";
  apply(run, orphan);
  CHECK(run.messages.size() == messages);
  CHECK(t1.reports.size() == 2);
}

TEST_CASE("E6 the names of statuses and message kinds") {
  const std::vector<std::pair<TaskStatus, std::string>> tasks = {
      {TaskStatus::pending, "pending"},     {TaskStatus::running, "running"},
      {TaskStatus::waiting, "waiting"},     {TaskStatus::done, "done"},
      {TaskStatus::failed, "failed"},       {TaskStatus::cancelled, "cancelled"},
      {TaskStatus::skipped, "skipped"},
  };
  for (const auto& [status, name] : tasks) CHECK(std::string(to_string(status)) == name);
  const std::vector<std::pair<RunStatus, std::string>> runs = {
      {RunStatus::idle, "idle"},       {RunStatus::planning, "planning"},
      {RunStatus::running, "running"}, {RunStatus::summarizing, "summarizing"},
      {RunStatus::done, "done"},       {RunStatus::failed, "failed"},
      {RunStatus::cancelled, "cancelled"},
  };
  for (const auto& [status, name] : runs) CHECK(std::string(to_string(status)) == name);
  const std::vector<std::pair<MessageKind, std::string>> kinds = {
      {MessageKind::info, "info"},
      {MessageKind::question, "question"},
      {MessageKind::answer, "answer"},
      {MessageKind::findings, "findings"},
  };
  for (const auto& [kind, name] : kinds) CHECK(std::string(to_string(kind)) == name);
}

// ---- M1, M6, M7: the model and reasoning level of a turn -------------------------------

namespace {

Event turn_started(const std::string& id, const std::string& provider, std::uint64_t turn) {
  Event e = on(EventKind::turn_started, id, "", "work");
  e.provider = provider;
  e.turn = turn;
  return e;
}

Event model_event(const std::string& id, std::uint64_t turn, const std::string& model,
                  bool model_reported, const std::string& effort = "",
                  bool effort_reported = false) {
  Event e = on(EventKind::model, id);
  e.turn = turn;
  ModelInfo info;
  info.model = model;
  info.effort = effort;
  info.model_reported = model_reported;
  info.effort_reported = effort_reported;
  e.model = info;
  return e;
}

void check_model(const RunState& run, const std::string& model, bool model_reported,
                 const std::string& effort, bool effort_reported) {
  const std::optional<ModelInfo> info = current_model(agent(run, "t1"));
  REQUIRE(info.has_value());
  CHECK(info->model == model);
  CHECK(info->model_reported == model_reported);
  CHECK(info->effort == effort);
  CHECK(info->effort_reported == effort_reported);
}

}  // namespace

TEST_CASE("M1 a model event survives as a line, and a wrong type makes the line invalid") {
  Event event = model_event("t1", 3, "claude-haiku-5-5", true, "high", false);
  event.seq = 7;
  event.time_ms = 1;
  event.provider = "claude";
  CHECK(line_as_json(event) == json::parse(R"({"seq":7,"time_ms":1,"kind":"model","agent":"t1",
      "provider":"claude","turn":3,"model":{"model":"claude-haiku-5-5","model_reported":true,
      "effort":"high","effort_reported":false}})"));
  check_round_trip(event);

  // Empty and false fields are written too.
  event.model = ModelInfo{};
  CHECK(line_as_json(event)["model"] == json::parse(
      R"({"model":"","model_reported":false,"effort":"","effort_reported":false})"));
  check_round_trip(event);

  CHECK_FALSE(event_from_line(
      R"({"seq":7,"time_ms":1,"kind":"model","agent":"t1","turn":3,"model":"x"})").has_value());
  CHECK_FALSE(event_from_line(
      R"({"seq":7,"time_ms":1,"kind":"model","agent":"t1","turn":3,"model":{"model":5}})")
                  .has_value());
}

TEST_CASE("M1 a run saved without model events has no current model") {
  RunState run = planned();
  CHECK_FALSE(current_model(agent(run, "t1")).has_value());
  apply(run, turn_started("t1", "codex", 1));
  apply(run, on(EventKind::text, "t1", "Working"));
  CHECK_FALSE(current_model(agent(run, "t1")).has_value());

  // An event of this kind without the value changes nothing.
  Event empty = model_event("t1", 1, "", false);
  empty.model.reset();
  apply(run, empty);
  CHECK_FALSE(current_model(agent(run, "t1")).has_value());
}

TEST_CASE("M6 a reported value beats a setting, the latest report wins, for each field") {
  RunState run = planned();
  apply(run, turn_started("t1", "codex", 1));
  apply(run, model_event("t1", 1, "setting-a", false, "high"));
  check_model(run, "setting-a", false, "high", false);
  apply(run, model_event("t1", 1, "model-a", true, "high"));
  check_model(run, "model-a", true, "high", false);
  apply(run, model_event("t1", 1, "setting-s", false, "low"));
  check_model(run, "model-a", true, "low", false);
  apply(run, model_event("t1", 1, "model-b", true));
  check_model(run, "model-b", true, "low", false);
  apply(run, model_event("t1", 1, "", false, "medium", true));
  check_model(run, "model-b", true, "medium", true);
  // An empty value clears nothing, even when it is marked as reported.
  apply(run, model_event("t1", 1, "", true, "", true));
  check_model(run, "model-b", true, "medium", true);

  apply(run, turn_started("t1", "codex", 2));
  apply(run, model_event("t1", 2, "model-c", true));
  apply(run, model_event("t1", 1, "model-late", true));
  check_model(run, "model-c", true, "", false);
  CHECK(agent(run, "t1").turn_models.at(1).model == "model-late");

  // A turn that never started is ignored.
  apply(run, model_event("t1", 9, "model-x", true));
  CHECK(agent(run, "t1").turn_models.count(9) == 0);
  check_model(run, "model-c", true, "", false);
}

TEST_CASE("M7 a new turn or a new provider starts without a model") {
  RunState run = planned();
  apply(run, turn_started("t1", "claude", 1));
  apply(run, task_status("t1", TaskStatus::running, 300, "claude"));
  apply(run, model_event("t1", 1, "model-a", true, "high"));
  check_model(run, "model-a", true, "high", false);

  RunState next = run;
  apply(next, turn_started("t1", "claude", 2));
  CHECK_FALSE(current_model(agent(next, "t1")).has_value());

  apply(run, task_status("t1", TaskStatus::running, 400, "codex"));
  REQUIRE(agent(run, "t1").provider == "codex");
  CHECK_FALSE(current_model(agent(run, "t1")).has_value());
  apply(run, turn_started("t1", "codex", 2));
  CHECK_FALSE(current_model(agent(run, "t1")).has_value());
  apply(run, model_event("t1", 2, "gpt-x", false));
  check_model(run, "gpt-x", false, "", false);
}

// ---- PromptKind::read, parent and models on run_started (chat-markdown-chrome design) ------

TEST_CASE("E1 the prompt kinds include read and survive a line") {
  const std::vector<std::pair<PromptKind, std::string>> kinds = {
      {PromptKind::command, "command"},
      {PromptKind::file_change, "file_change"},
      {PromptKind::question, "question"},
      {PromptKind::read, "read"},
  };
  for (const auto& [kind, name] : kinds) {
    CAPTURE(name);
    Event event = make(EventKind::prompt_opened, 1);
    event.agent = "t1";
    event.provider = "claude";
    event.turn = 1;
    UserPrompt prompt;
    prompt.id = "p1";
    prompt.kind = kind;
    prompt.state = PromptState::pending;
    event.prompt = prompt;
    const json line = line_as_json(event);
    CHECK(line["prompt"].value("kind", "") == name);
    const auto back = event_from_line(to_line(event));
    REQUIRE(back.has_value());
    REQUIRE(back->prompt.has_value());
    CHECK(back->prompt->kind == kind);
  }
}

TEST_CASE("E1 run_started carries parent and models, and leaves them out when empty") {
  Event event = run_started();
  event.parent = "20261224-010000-0001";
  event.models = {{"claude", ModelInfo{"claude-x", "high", false, false}},
                  {"codex", ModelInfo{"gpt-x", "medium", true, false}}};
  const json line = line_as_json(event);
  CHECK(line.value("parent", "") == "20261224-010000-0001");
  REQUIRE(line.contains("models"));
  CHECK(line["models"]["claude"].value("model", "") == "claude-x");
  CHECK(line["models"]["claude"].value("effort", "") == "high");
  CHECK(line["models"]["claude"].value("model_reported", true) == false);
  CHECK(line["models"]["codex"].value("model_reported", true) == true);

  const auto back = event_from_line(to_line(event));
  REQUIRE(back.has_value());
  CHECK(back->parent == event.parent);
  REQUIRE(back->models.size() == 2);
  CHECK(back->models.at("claude").model == "claude-x");
  CHECK(back->models.at("claude").effort == "high");
  CHECK(back->models.at("claude").model_reported == false);
  CHECK(back->models.at("codex").model == "gpt-x");
  CHECK(back->models.at("codex").model_reported == true);
  CHECK(back->models.at("codex").effort_reported == false);

  Event empty = run_started();
  const json plain = line_as_json(empty);
  CHECK_FALSE(plain.contains("parent"));
  CHECK_FALSE(plain.contains("models"));
  const auto plain_back = event_from_line(to_line(empty));
  REQUIRE(plain_back.has_value());
  CHECK(plain_back->parent.empty());
  CHECK(plain_back->models.empty());

  // The wrong type of either new field makes the line invalid.
  json broken = line;
  broken["parent"] = 7;
  CHECK_FALSE(event_from_line(broken.dump()).has_value());
  broken = line;
  broken["models"] = "x";
  CHECK_FALSE(event_from_line(broken.dump()).has_value());
}

// ---- V1 to V3: visible configured models -------------------------------------------------

TEST_CASE("V1 before the first model event a running agent has the configured values, unconfirmed") {
  RunState run;
  Event start = run_started();
  start.models = {{"claude", ModelInfo{"claude-config", "high", false, false}},
                  {"codex", ModelInfo{"gpt-config", "medium", false, false}}};
  apply(run, start);
  apply(run, plan_ready());
  apply(run, turn_started("lead", "claude", 1));

  const std::optional<ModelInfo> lead = current_model(run, agent(run, "lead"));
  REQUIRE(lead.has_value());
  CHECK(lead->model == "claude-config");
  CHECK(lead->model_reported == false);
  CHECK(lead->effort == "high");
  CHECK(lead->effort_reported == false);

  // A pending task gets its own provider's values.
  const std::optional<ModelInfo> t1 = current_model(run, agent(run, "t1"));
  REQUIRE(t1.has_value());
  CHECK(t1->model == "gpt-config");
  CHECK(t1->model_reported == false);
  CHECK(t1->effort == "medium");
  CHECK(t1->effort_reported == false);
}

TEST_CASE("V2 a reported model replaces only the model; the effort stays configured") {
  RunState run;
  Event start = run_started();
  start.models = {{"codex", ModelInfo{"gpt-config", "high", false, false}}};
  apply(run, start);
  apply(run, plan_ready());
  apply(run, turn_started("t1", "codex", 1));
  apply(run, model_event("t1", 1, "reported-model", true));
  std::optional<ModelInfo> info = current_model(run, agent(run, "t1"));
  REQUIRE(info.has_value());
  CHECK(info->model == "reported-model");
  CHECK(info->model_reported);
  CHECK(info->effort == "high");
  CHECK(info->effort_reported == false);

  // A reported effort then replaces the effort, and the model stays reported.
  apply(run, model_event("t1", 1, "", false, "max", true));
  info = current_model(run, agent(run, "t1"));
  REQUIRE(info.has_value());
  CHECK(info->model == "reported-model");
  CHECK(info->model_reported);
  CHECK(info->effort == "max");
  CHECK(info->effort_reported);

  // A configured (unreported) event also fills only its own field.
  apply(run, model_event("t1", 1, "settings-model", false));
  info = current_model(run, agent(run, "t1"));
  REQUIRE(info.has_value());
  CHECK(info->model == "reported-model");
  CHECK(info->model_reported);
  CHECK(info->effort == "max");
  CHECK(info->effort_reported);
}

TEST_CASE("V3 a pending agent and a changed provider use that provider's values; an old log has none") {
  SUBCASE("pending agent and changed provider") {
    RunState run;
    Event start = run_started();
    start.models = {{"claude", ModelInfo{"claude-config", "high", false, false}},
                    {"codex", ModelInfo{"gpt-config", "medium", false, false}}};
    apply(run, start);
    apply(run, plan_ready());
    apply(run, turn_started("t1", "codex", 1));
    apply(run, model_event("t1", 1, "gpt-reported", true));
    const std::optional<ModelInfo> before = current_model(run, agent(run, "t1"));
    REQUIRE(before.has_value());
    CHECK(before->model == "gpt-reported");

    // The agent moves to Claude: it gets Claude's configured values, unreported.
    apply(run, task_status("t1", TaskStatus::running, 300, "claude"));
    const std::optional<ModelInfo> after = current_model(run, agent(run, "t1"));
    REQUIRE(after.has_value());
    CHECK(after->model == "claude-config");
    CHECK(after->model_reported == false);
    CHECK(after->effort == "high");
    CHECK(after->effort_reported == false);
  }
  SUBCASE("an old log without configured models has nothing before a report") {
    RunState run;
    apply(run, run_started());
    apply(run, plan_ready());
    apply(run, turn_started("t1", "codex", 1));
    CHECK_FALSE(current_model(run, agent(run, "t1")).has_value());
    // A report still works.
    apply(run, model_event("t1", 1, "gpt-reported", true));
    const std::optional<ModelInfo> info = current_model(run, agent(run, "t1"));
    REQUIRE(info.has_value());
    CHECK(info->model == "gpt-reported");
    CHECK(info->model_reported);
  }
}

TEST_CASE("multi-root S1 run_started round trips workspace roots and rejects malformed roots") {
  Event event = run_started();
  CHECK_FALSE(line_as_json(event).contains("folders"));
  CHECK_FALSE(line_as_json(event).contains("workspace_file"));
  event.ref = "C:/Work/app";
  event.workspace_file = "C:/Work/project.code-workspace";
  event.folders = {{"app", "C:/Work/app"}, {"server", "C:/Work/server"}};
  auto line = line_as_json(event);
  CHECK(line.at("ref") == "C:/Work/app");
  CHECK(line.at("workspace_file") == "C:/Work/project.code-workspace");
  CHECK(line.at("folders") ==
        json::parse(R"([{"name":"app","path":"C:/Work/app"},{"name":"server","path":"C:/Work/server"}])"));
  const auto decoded = event_from_line(line.dump());
  REQUIRE(decoded.has_value());
  CHECK(decoded->folders == event.folders);
  CHECK(decoded->workspace_file == event.workspace_file);
  RunState state;
  apply(state, *decoded);
  CHECK(state.folders == event.folders);
  CHECK(state.workspace_file == event.workspace_file);
  for (const auto* invalid : {"7", "[7]", R"([{"name":"app"}])", R"([{"name":0,"path":"x"}])"}) {
    CAPTURE(invalid);
    line["folders"] = json::parse(invalid);
    CHECK_FALSE(event_from_line(line.dump()).has_value());
  }
  event.folders.clear();
  CHECK_FALSE(line_as_json(event).contains("folders"));
  CHECK(line_as_json(event).at("workspace_file") == "C:/Work/project.code-workspace");
}
