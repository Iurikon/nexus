// The engine: planning, scheduling, messages, reviews, repair, rerouting and cancelling.
// Spec: docs/design/nexus.md, section 3 (behaviour), section 4 (engine.h, turn.h, event fields),
// section 5 (prompts), checks N1 to N18.
//
// Every run is driven by a ScriptedRunner and a clock that the test moves. `Spy` stands between
// the engine and that runner and notes what the engine asks for. Rules that hold for every run
// are checked once: access, schema and session of each purpose in Rig::play, the end of the run
// and N17 in Rig::verify.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/engine.h>

using namespace nexus;
using nlohmann::json;

namespace {

using Steps = std::vector<ScriptStep>;
using Items = std::initializer_list<json>;
using P = TurnPurpose;

const char* const kPrompt = "Build the weather app.\nUse \"quotes\", č and š as they are.";

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

// --- what models answer ---------------------------------------------------------------

json list(Items items) {
  json out = json::array();
  for (const json& item : items) out.push_back(item);
  return out;
}

json task(const std::string& id, const json& changes = json::object()) {
  json t = {{"id", id},
            {"title", "Title of " + id},
            {"role", "general"},
            {"provider", "claude"},
            {"depends_on", json::array()},
            {"access", "read"},
            {"paths", json::array()},
            {"reviews", json::array()},
            {"instructions", "Instructions for " + id + "."}};
  t.update(changes);
  return t;
}

json writer(const std::string& id, const std::vector<std::string>& paths) {
  return task(id, {{"access", "write"}, {"paths", paths}});
}

json reviewer(const std::string& id, const std::vector<std::string>& of) {
  return task(id, {{"role", "reviewer"}, {"provider", "codex"}, {"reviews", of}});
}

json after(const std::string& id, const std::vector<std::string>& dependencies) {
  return task(id, {{"depends_on", dependencies}});
}

std::string plan(Items tasks) { return json{{"reply", ""}, {"tasks", list(tasks)}}.dump(); }

std::string plan_reply(const std::string& reply) {
  return json{{"reply", reply}, {"tasks", json::array()}}.dump();
}

std::string report(const json& changes = json::object()) {
  json r = {{"status", "done"},
            {"summary", "fine"},
            {"report", "All went well."},
            {"files_changed", json::array()},
            {"messages", json::array()},
            {"verdict", "none"},
            {"findings", json::array()}};
  r.update(changes);
  return r.dump();
}

json message(const std::string& to, const std::string& kind, const std::string& body) {
  return {{"to", to}, {"kind", kind}, {"body", body}};
}

std::string asks(const std::string& to, const std::string& body) {
  return report({{"status", "waiting"}, {"messages", list({message(to, "question", body)})}});
}

json finding(const std::string& about, const std::string& severity, const std::string& body) {
  return {{"task", about}, {"severity", severity}, {"body", body}};
}

std::string rejects(Items findings) {
  return report({{"verdict", "changes_requested"}, {"findings", list(findings)}});
}

std::string approves() { return report({{"verdict", "approved"}}); }

// --- scripts --------------------------------------------------------------------------

ScriptStep step(int delay_ms, TurnEventKind kind, const std::string& ref = "",
                const std::string& text = "", bool error = false) {
  ScriptStep s;
  s.delay_ms = delay_ms;
  s.event.kind = kind;
  s.event.ref = ref;
  s.event.text = text;
  s.event.error = error;
  return s;
}

// A turn of `ms` that ends with this final answer.
Steps ok(const std::string& result, int ms = 100) {
  ScriptStep use = step(0, TurnEventKind::usage);
  use.event.usage = {10, 5, 0};
  ScriptStep end = step(ms, TurnEventKind::finished);
  end.event.outcome = TurnOutcome::ok;
  end.event.result = result;
  return {use, end};
}

Steps ends(TurnOutcome outcome, const std::string& reason) {
  ScriptStep end = step(100, TurnEventKind::finished, "", reason);
  end.event.outcome = outcome;
  return {end};
}

Steps hangs() { return {step(0, TurnEventKind::text, "", "Still working")}; }

// --- between the engine and the runner --------------------------------------------------

struct Call {
  std::uint64_t id = 0;
  TurnRequest request;
  bool ended = false;
};

class Spy final : public TurnRunner {
 public:
  Spy(ScriptedRunner::Script script, std::function<std::int64_t()> now)
      : runner_(std::move(script), std::move(now)) {}

  void start(std::uint64_t id, const TurnRequest& request) override {
    int active = 1;
    for (const Call& call : calls) {
      if (call.ended) continue;
      ++active;
      together.insert({call.request.agent, request.agent});
      together.insert({request.agent, call.request.agent});
    }
    max_active = std::max(max_active, active);
    calls.push_back({id, request, false});
    runner_.start(id, request);
  }
  void cancel(std::uint64_t id) override {
    cancelled.insert(id);
    runner_.cancel(id);
  }
  std::vector<TurnEvent> poll() override {
    std::vector<TurnEvent> out = std::exchange(held_, {});
    for (TurnEvent& event : runner_.poll()) out.push_back(std::move(event));
    if (hold) {
      const auto keep = std::stable_partition(out.begin(), out.end(), [](const TurnEvent& e) {
        return e.kind != TurnEventKind::finished;
      });
      held_.assign(std::make_move_iterator(keep), std::make_move_iterator(out.end()));
      out.erase(keep, out.end());
    }
    for (const TurnEvent& event : out) {
      if (event.kind == TurnEventKind::usage) ++usages;
      if (event.kind != TurnEventKind::finished) continue;
      for (Call& call : calls)
        if (call.id == event.turn) call.ended = true;
    }
    return out;
  }

  std::vector<Call> calls;
  std::set<std::uint64_t> cancelled;
  std::set<std::pair<std::string, std::string>> together;  // agents with turns at the same time
  int max_active = 0;
  int usages = 0;
  bool hold = false;  // keeps every `finished` back, like children that take time to die

 private:
  ScriptedRunner runner_;
  std::vector<TurnEvent> held_;
};

// --- comparing states (the types have no operator==) ------------------------------------

json to_json(const Usage& u) {
  return {{"in", u.input_tokens}, {"out", u.output_tokens}, {"cost", u.cost_usd}};
}

json to_json(const RunState& s) {
  json out = {{"status", static_cast<int>(s.status)},
              {"started", s.started_ms},
              {"finished", s.finished_ms},
              {"prompt", s.prompt},
              {"workspace", s.workspace},
              {"summary", s.summary},
              {"notices", s.notices},
              {"usage", to_json(s.usage)},
              {"reply", s.plan.reply}};
  for (const PlanTask& t : s.plan.tasks)
    out["plan"].push_back(json{{"id", t.id},
                               {"title", t.title},
                               {"role", t.role},
                               {"provider", t.provider},
                               {"instructions", t.instructions},
                               {"depends_on", t.depends_on},
                               {"paths", t.paths},
                               {"reviews", t.reviews},
                               {"access", static_cast<int>(t.access)}});
  for (const AgentState& a : s.agents) {
    json transcript = json::array();
    for (const TranscriptEntry& e : a.transcript)
      transcript.push_back(json{{"time", e.time_ms},
                                {"kind", static_cast<int>(e.kind)},
                                {"text", e.text},
                                {"ref", e.ref},
                                {"detail", e.detail},
                                {"finished", e.finished},
                                {"error", e.error}});
    out["agents"].push_back(json{{"id", a.id},
                                 {"title", a.title},
                                 {"role", a.role},
                                 {"provider", a.provider},
                                 {"session", a.session},
                                 {"status", static_cast<int>(a.status)},
                                 {"since", a.status_since_ms},
                                 {"talk", a.last_talk_ms},
                                 {"active", a.turn_active},
                                 {"turns", a.turns},
                                 {"activity", a.activity},
                                 {"summary", a.summary},
                                 {"usage", to_json(a.usage)},
                                 {"transcript", transcript}});
  }
  for (const MessageState& m : s.messages)
    out["messages"].push_back(json{{"id", m.message.id},
                                   {"from", m.message.from},
                                   {"to", m.message.to},
                                   {"kind", static_cast<int>(m.message.kind)},
                                   {"body", m.message.body},
                                   {"sent", m.sent_ms},
                                   {"state", static_cast<int>(m.state)},
                                   {"reason", m.reason}});
  return out;
}

// --- the test bench -----------------------------------------------------------------------

std::string purpose_name(TurnPurpose purpose) {
  switch (purpose) {
    case P::plan: return "plan";
    case P::work: return "work";
    case P::continue_: return "continue";
    case P::reply: return "reply";
    case P::fix: return "fix";
    case P::review: return "review";
    case P::repair: return "repair";
    case P::summary: return "summary";
  }
  return "?";
}

struct Rig {
  std::int64_t now = 1'798'081'445'000;
  Limits limits;
  std::vector<ProviderStatus> providers;
  RunRequest request;
  std::map<std::pair<std::string, TurnPurpose>, std::deque<Steps>> script;
  std::map<std::string, std::string> sessions;   // agent -> the session its last turn had
  std::map<std::string, std::string> last_used;  // agent -> the provider its last turn had
  Spy spy;
  std::unique_ptr<Engine> engine;
  std::vector<Event> events;
  RunState state;

  Rig() : spy([this](const TurnRequest& r) { return play(r); }, [this] { return now; }) {
    for (const auto& [id, label] : {std::pair{"claude", "Claude"}, std::pair{"codex", "Codex"},
                                    std::pair{"deepseek", "DeepSeek"}}) {
      ProviderStatus provider;
      provider.id = id;
      provider.label = label;
      provider.available = true;
      providers.push_back(provider);
    }
    request.prompt = kPrompt;
    request.workspace = "C:/work";
    request.lead_provider = "claude";
    EngineDeps deps;
    deps.runner = &spy;
    deps.now_ms = [this] { return now; };
    deps.role_text = [](std::string_view role) { return "ROLETEXT<" + std::string(role) + ">"; };
    engine = std::make_unique<Engine>(std::move(deps));
  }
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;

  // The next turn of this agent with this purpose plays these steps. Turns without a script
  // end with a plain `done` report.
  void on(const std::string& agent, TurnPurpose purpose, Steps steps) {
    script[{agent, purpose}].push_back(std::move(steps));
  }
  void on_plan(Items tasks) { on("lead", P::plan, ok(plan(tasks))); }

  bool start() {
    std::string error;
    const bool started = engine->start(request, providers, limits, error);
    CHECK(error == "");
    return started;
  }
  void tick(int ms = 10) {
    now += ms;
    for (Event& event : engine->pump()) {
      apply(state, event);
      events.push_back(std::move(event));
    }
  }
  bool run_until(const std::function<bool()>& reached) {
    for (int i = 0; i < 3000; ++i) {  // 30 s of the moved clock
      if (reached()) return true;
      tick();
    }
    return reached();
  }
  bool finished() const {
    return !events.empty() && events.back().kind == EventKind::run_finished;
  }
  // Runs to the end and checks what holds for every run.
  bool finish() {
    if (!run_until([this] { return finished(); })) return false;
    verify();
    return true;
  }
  bool run() { return start() && finish(); }

  std::vector<const TurnRequest*> turns(const std::string& agent) const {
    std::vector<const TurnRequest*> out;
    for (const Call& call : spy.calls)
      if (call.request.agent == agent) out.push_back(&call.request);
    return out;
  }
  std::vector<const TurnRequest*> turns(const std::string& agent, TurnPurpose purpose) const {
    std::vector<const TurnRequest*> out;
    for (const TurnRequest* r : turns(agent))
      if (r->purpose == purpose) out.push_back(r);
    return out;
  }
  // "work continue" for an agent with those two turns.
  std::string purposes(const std::string& agent) const {
    std::string out;
    for (const TurnRequest* r : turns(agent))
      out += (out.empty() ? "" : " ") + purpose_name(r->purpose);
    return out;
  }
  // "lead:plan t1:work" and so on, in order of their start.
  std::string order() const {
    std::string out;
    for (const Call& call : spy.calls)
      out += (out.empty() ? "" : " ") + call.request.agent + ":" +
             purpose_name(call.request.purpose);
    return out;
  }
  bool together(const std::string& a, const std::string& b) const {
    return spy.together.count({a, b}) > 0;
  }
  TaskStatus status(const std::string& agent) const {
    const AgentState* a = state.agent(agent);
    REQUIRE_MESSAGE(a != nullptr, "no agent ", agent);
    return a->status;
  }
  std::string summary(const std::string& agent) const {
    const AgentState* a = state.agent(agent);
    REQUIRE_MESSAGE(a != nullptr, "no agent ", agent);
    return a->summary;
  }
  const MessageState* message_with(const std::string& body) const {
    for (const MessageState& m : state.messages)
      if (has(m.message.body, body)) return &m;
    return nullptr;
  }
  int count(EventKind kind) const {
    return static_cast<int>(std::count_if(events.begin(), events.end(),
                                          [&](const Event& e) { return e.kind == kind; }));
  }
  // Whether a notice names this, in its agent or its text.
  bool noticed(const std::string& part) const {
    for (const Event& e : events)
      if (e.kind == EventKind::notice && (e.agent == part || has(e.text, part))) return true;
    return false;
  }
  int notices_of(const std::string& agent) const {
    return static_cast<int>(std::count_if(events.begin(), events.end(), [&](const Event& e) {
      return e.kind == EventKind::notice && e.agent == agent;
    }));
  }
  // The place in `events` of the nth event of this kind for a turn with this purpose, from 0.
  // A turn_finished has no purpose of its own: it belongs to the last turn_started of the agent.
  std::size_t place(EventKind kind, const std::string& agent, const std::string& purpose,
                    int nth = 0) const {
    std::string current;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.agent != agent) continue;
      if (e.kind == EventKind::turn_started) current = e.ref;
      if (e.kind == kind && current == purpose && nth-- == 0) return i;
    }
    FAIL("no such event: " << agent << " " << purpose);
    return 0;
  }
  bool in_an_event(const std::string& part) const {
    for (const Event& e : events) {
      if (has(e.text, part)) return true;
      if (e.message && has(e.message->body, part)) return true;
    }
    return false;
  }

 private:
  Steps play(const TurnRequest& r) {
    // The access, schema and session of each purpose: section 3, "Turns".
    const std::string purpose = purpose_name(r.purpose);
    CAPTURE(r.agent);
    CAPTURE(purpose);
    const bool first = r.purpose == P::plan || r.purpose == P::work;
    if (r.purpose == P::work) CHECK(r.session == "");
    // Only the lead moves after its first turn, and then it has a new session.
    const bool moved = r.agent == "lead" && last_used[r.agent] != r.provider;
    if (!first && moved) CHECK(r.session == "");
    if (!first && !moved) {
      CHECK(r.session != "");
      CHECK(r.session == sessions[r.agent]);
    }
    last_used[r.agent] = r.provider;
    if (r.purpose != P::work && r.purpose != P::continue_ && r.purpose != P::fix)
      CHECK(r.access == Access::read);
    // Lead schemas carry the steering extension; task report schemas stay the base schema.
    const auto schema_has = [](const std::string& text, const char* key) {
      const json parsed = json::parse(text, nullptr, false);
      return parsed.is_object() && parsed.value("properties", json::object()).contains(key);
    };
    if (r.purpose == P::plan) {
      CHECK(schema_has(r.schema, "tasks"));
      if (r.agent == "lead") CHECK(schema_has(r.schema, "steering"));
      else CHECK(r.schema == plan_schema());
    } else if (r.agent != "lead" || r.purpose != P::repair) {
      CHECK(schema_has(r.schema, "status"));
      if (r.agent == "lead") CHECK(schema_has(r.schema, "steering"));
      else CHECK(r.schema == report_schema());
    }
    CHECK(r.workspace == request.workspace);

    sessions[r.agent] = r.session.empty() ? "session-of-" + r.agent + "-" + r.provider : r.session;
    Steps steps;
    auto& waiting = script[{r.agent, r.purpose}];
    if (waiting.empty()) {
      steps = ok(report());
    } else {
      steps = waiting.front();
      waiting.pop_front();
    }
    steps.insert(steps.begin(), step(0, TurnEventKind::session, sessions[r.agent]));
    return steps;
  }

  void verify() {
    // The end.
    CHECK_FALSE(engine->active());
    CHECK(count(EventKind::run_finished) == 1);
    CHECK(events.back().run_status == state.status);
    CHECK(state.finished_ms == events.back().time_ms);
    const std::size_t length = events.size();
    tick();
    CHECK(events.size() == length);  // nothing comes after it

    // The turns that events tell of are the turns that were started, one at a time per agent.
    CHECK_FALSE(spy.calls.empty());
    CHECK(spy.max_active <= limits.max_parallel);
    std::vector<std::string> told, started;
    for (const Event& e : events)
      if (e.kind == EventKind::turn_started)
        told.push_back(e.agent + " " + e.ref + " " + e.provider);
    for (const Call& call : spy.calls) {
      const TurnRequest& r = call.request;
      CHECK(call.ended);
      CHECK_FALSE(together(r.agent, r.agent));
      started.push_back(r.agent + " " + purpose_name(r.purpose) + " " + r.provider);
    }
    CHECK(told == started);
    CHECK(count(EventKind::turn_finished) == static_cast<int>(spy.calls.size()));
    CHECK(state.usage.input_tokens == 10 * spy.usages);

    // N17.
    RunState again;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (events[i].seq != static_cast<std::int64_t>(i) + 1) {
        FAIL_CHECK("event " << i << " has seq " << events[i].seq);
        break;
      }
      const std::optional<Event> read = event_from_line(to_line(events[i]));
      REQUIRE(read.has_value());
      apply(again, *read);
    }
    CHECK((to_json(again) == to_json(state)));
  }
};

}  // namespace

// --- start ----------------------------------------------------------------------------------

TEST_CASE("engine start: a run that cannot start gives the exact error") {
  Rig rig;
  std::string error;

  SUBCASE("empty prompt") {
    rig.request.prompt = "";
    CHECK_FALSE(rig.engine->start(rig.request, rig.providers, rig.limits, error));
    CHECK(error == "The prompt is empty");
    CHECK(rig.spy.calls.empty());
  }
  SUBCASE("no provider") {
    for (ProviderStatus& provider : rig.providers) provider.available = false;
    CHECK_FALSE(rig.engine->start(rig.request, rig.providers, rig.limits, error));
    CHECK(error == "No provider is available");
    CHECK(rig.spy.calls.empty());
  }
  SUBCASE("already active, and free again after the end") {
    rig.on("lead", P::plan, ok(plan_reply("One")));
    rig.on("lead", P::plan, ok(plan_reply("Two")));
    REQUIRE(rig.start());
    CHECK(rig.engine->active());
    CHECK_FALSE(rig.engine->start(rig.request, rig.providers, rig.limits, error));
    CHECK(error == "A run is already active");
    REQUIRE(rig.finish());
    CHECK(rig.state.summary == "One");

    rig.events.clear();
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.events.front().seq == 1);
    CHECK(rig.state.summary == "Two");
  }
}

TEST_CASE("engine start: the session of the lead") {
  Rig rig;
  rig.on("lead", P::plan, ok(plan_reply("Hello")));
  rig.request.lead_session = "earlier-session";

  SUBCASE("an earlier session is resumed") {
    REQUIRE(rig.run());
    CHECK(rig.spy.calls[0].request.session == "earlier-session");
    CHECK(rig.spy.calls[0].request.provider == "claude");
  }
  SUBCASE("an unavailable lead is replaced by the first available provider, without it") {
    rig.providers[0].available = false;
    REQUIRE(rig.run());
    CHECK(rig.spy.calls[0].request.session == "");
    CHECK(rig.spy.calls[0].request.provider == "codex");
    CHECK(rig.count(EventKind::notice) == 1);
    CHECK(rig.notices_of("lead") == 1);
    CHECK(rig.state.agent("lead")->provider == "codex");
  }
}

// --- plan and work ----------------------------------------------------------------------------

TEST_CASE("N1: a plan with a reply and no tasks is the answer") {
  Rig rig;
  rig.providers[2].available = false;
  rig.limits.max_tasks = 13;
  rig.on("lead", P::plan, ok(plan_reply("It is a weather app.")));
  REQUIRE(rig.run());

  CHECK(rig.state.status == RunStatus::done);
  CHECK(rig.state.summary == "It is a weather app.");
  CHECK(rig.order() == "lead:plan");
  CHECK(rig.status("lead") == TaskStatus::done);

  const Event& first = rig.events.front();
  CHECK(first.kind == EventKind::run_started);
  CHECK(first.text == kPrompt);
  CHECK(first.ref == "C:/work");
  CHECK(first.provider == "claude");

  // Section 5, "Plan".
  const std::string& prompt = rig.spy.calls[0].request.prompt;
  CHECK(has(prompt, kPrompt));
  CHECK(has(prompt, "claude"));
  CHECK(has(prompt, "Claude"));
  CHECK(has(prompt, "codex"));
  CHECK(has(prompt, "Codex"));
  CHECK_FALSE(has(prompt, "DeepSeek"));
  CHECK(has(prompt, "13"));
  REQUIRE_FALSE(plan_roles().empty());
  for (const std::string& role : plan_roles()) CHECK(has(prompt, role));
}

TEST_CASE("N2: a task starts after its dependency and is told its result") {
  Rig rig;
  rig.on_plan({task("t1", {{"title", "Collect the data"}, {"role", "designer"}}),
               task("t2", {{"title", "Draw the chart"},
                           {"role", "test-writer"},
                           {"provider", "codex"},
                           {"depends_on", list({"t1"})},
                           {"instructions", "Draw \"it\" in blue.\nThen stop."}})});
  rig.on("t1", P::work,
         ok(report({{"summary", "Data is collected"},
                    {"report", "Forty rows of data."},
                    {"files_changed", list({"data/rows.csv"})},
                    {"messages", list({message("t2", "info", "Mind the gaps.")})}})));
  rig.on("lead", P::summary, ok(report({{"report", "The chart is ready."}})));
  REQUIRE(rig.run());

  CHECK(rig.order() == "lead:plan t1:work t2:work lead:summary");
  CHECK_FALSE(rig.together("t1", "t2"));
  CHECK(rig.state.status == RunStatus::done);
  CHECK(rig.state.summary == "The chart is ready.");
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.status("t2") == TaskStatus::done);
  CHECK(rig.summary("t1") == "Data is collected");

  REQUIRE(rig.turns("t2").size() == 1);
  const std::string& prompt = rig.turns("t2")[0]->prompt;
  CAPTURE(prompt);
  // Role text, rules with the other agents, results, messages, instructions: section 5.
  const auto role = prompt.find("ROLETEXT<test-writer>");
  const auto other = prompt.find("Collect the data");
  const auto result = prompt.find("Forty rows of data.");
  const auto told = prompt.find("Mind the gaps.");
  const auto instructions = prompt.find("Draw \"it\" in blue.\nThen stop.");
  REQUIRE(role != std::string::npos);
  REQUIRE(other != std::string::npos);
  REQUIRE(result != std::string::npos);
  REQUIRE(told != std::string::npos);
  REQUIRE(instructions != std::string::npos);
  CHECK(role < other);
  CHECK(other < result);
  CHECK(result < told);
  CHECK(told < instructions);
  CHECK(has(prompt, "Data is collected"));
  CHECK(has(prompt, "data/rows.csv"));
  CHECK(has(prompt, "t2"));

  REQUIRE(rig.turns("lead", P::summary).size() == 1);
  const std::string& last = rig.turns("lead", P::summary)[0]->prompt;
  CHECK(has(last, "Forty rows of data."));
  CHECK(has(last, "Data is collected"));
}

TEST_CASE("N2: a long report of a dependency is cut at 8,000 bytes in the prompt") {
  Rig rig;
  rig.on_plan({task("t1"), after("t2", {"t1"})});
  rig.on("t1", P::work, ok(report({{"report", std::string(9000, '~')}})));
  REQUIRE(rig.run());
  REQUIRE(rig.order() == "lead:plan t1:work t2:work lead:summary");
  // At most 8,000 bytes with the "..." at the end: section 4, "Cuts".
  const std::string cut = std::string(7997, '~') + "...";
  const std::string longer(7998, '~');
  CHECK_MESSAGE(has(rig.turns("t2")[0]->prompt, cut), "in the prompt of the dependent");
  CHECK_FALSE_MESSAGE(has(rig.turns("t2")[0]->prompt, longer), "in the prompt of the dependent");
  CHECK_MESSAGE(has(rig.turns("lead", P::summary)[0]->prompt, cut), "in the summary prompt");
  CHECK_FALSE_MESSAGE(has(rig.turns("lead", P::summary)[0]->prompt, longer),
                      "in the summary prompt");
}

// --- scheduling ---------------------------------------------------------------------------------

TEST_CASE("N3: writers run together only on separate paths") {
  Rig rig;
  bool expected_together = false;
  SUBCASE("src/a and src/b") {
    rig.on_plan({writer("t1", {"src/a"}), writer("t2", {"src/b"})});
    expected_together = true;
  }
  SUBCASE("src and src/a") {
    rig.on_plan({writer("t1", {"src"}), writer("t2", {"src/a"})});
  }
  SUBCASE("SRC/A and src/a/b, without regard to case") {
    rig.on_plan({writer("t1", {"SRC/A"}), writer("t2", {"src/a/b"})});
  }
  SUBCASE("the whole workspace and docs") {
    rig.on_plan({writer("t1", {}), writer("t2", {"docs"})});
  }
  REQUIRE(rig.run());
  CHECK(rig.state.status == RunStatus::done);
  CHECK(rig.together("t1", "t2") == expected_together);
  CHECK(rig.order() == "lead:plan t1:work t2:work lead:summary");
}

TEST_CASE("N3: a reader does not wait for a writer") {
  Rig rig;
  rig.on_plan({writer("t1", {}), task("t2", {{"paths", list({"src"})}})});
  REQUIRE(rig.run());
  CHECK(rig.together("t1", "t2"));
}

TEST_CASE("N3: a writer keeps its paths while it waits for an answer") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), writer("t2", {"src/a"})});
  rig.on("t1", P::work, ok(asks("lead", "Which colour?")));
  REQUIRE(rig.run());
  CHECK(rig.order() == "lead:plan t1:work lead:reply t1:continue t2:work lead:summary");
}

TEST_CASE("N4: never more turns than max_parallel") {
  Rig rig;
  rig.limits.max_parallel = 2;
  rig.on_plan({task("t1"), task("t2"), task("t3"), task("t4"), task("t5")});
  REQUIRE(rig.run());
  CHECK(rig.spy.max_active == 2);
  CHECK(rig.state.status == RunStatus::done);
  CHECK(rig.order() == "lead:plan t1:work t2:work t3:work t4:work t5:work lead:summary");
}

TEST_CASE("N4: reply, continue and repair go before new work") {
  Rig rig;
  rig.limits.max_parallel = 1;
  rig.on_plan({task("t1"), task("t2"), task("t3")});
  rig.on("t1", P::work, ok(asks("lead", "Which colour?")));
  rig.on("t2", P::work, ok("not a report"));
  REQUIRE(rig.run());
  CHECK(rig.order() ==
        "lead:plan t1:work lead:reply t1:continue t2:work t2:repair t3:work lead:summary");
}

// --- messages ---------------------------------------------------------------------------------

TEST_CASE("N5: a question to an agent that is done") {
  Rig rig;
  rig.on_plan({writer("t2", {"src"}), task("t1", {{"depends_on", list({"t2"})},
                                                 {"access", "write"},
                                                 {"paths", list({"docs"})}})});
  rig.on("t1", P::work, ok(asks("t2", "Metric or imperial?")));
  std::string expected;
  bool answered = true;

  SUBCASE("answered by a message") {
    rig.on("t2", P::reply, ok(report({{"messages", list({message("t1", "answer", "Use metric.")})},
                                      {"report", "Not this text."}})));
    expected = "Use metric.";
  }
  SUBCASE("answered by the report") {
    rig.on("t2", P::reply, ok(report({{"report", "Metric, please."}, {"summary", "Not this."}})));
    expected = "Metric, please.";
  }
  SUBCASE("answered by the summary") {
    rig.on("t2", P::reply, ok(report({{"report", ""}, {"summary", "Metric it is."}})));
    expected = "Metric it is.";
  }
  SUBCASE("the reply turn fails") {
    rig.on("t2", P::reply, ends(TurnOutcome::failed, "Exited with code 1"));
    expected = "No answer: Exited with code 1. Decide yourself and state the assumption.";
    answered = false;
  }

  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return !rig.turns("t2", P::reply).empty(); }));
  CHECK(rig.status("t1") == TaskStatus::waiting);
  CHECK(rig.status("t2") == TaskStatus::done);
  REQUIRE(rig.finish());

  REQUIRE(rig.order() == "lead:plan t2:work t1:work t2:reply t1:continue lead:summary");
  CHECK(rig.turns("t2", P::reply)[0]->access == Access::read);
  CHECK(has(rig.turns("t2", P::reply)[0]->prompt, "Metric or imperial?"));
  CHECK(rig.turns("t1", P::continue_)[0]->access == Access::write);
  CHECK(has(rig.turns("t1", P::continue_)[0]->prompt, expected));
  CHECK_FALSE(has(rig.turns("t1", P::continue_)[0]->prompt, "Not this"));
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.status("t2") == TaskStatus::done);
  CHECK(rig.state.status == RunStatus::done);

  REQUIRE_FALSE(rig.state.messages.empty());
  const MessageState& question = rig.state.messages[0];
  CHECK(question.message.id == "m1");
  CHECK(question.message.from == "t1");
  CHECK(question.message.to == "t2");
  CHECK(question.message.kind == MessageKind::question);
  CHECK(question.state == MessageState::State::delivered);
  if (answered) {
    const MessageState* answer = rig.message_with(expected);
    REQUIRE(answer != nullptr);
    CHECK(answer->message.from == "t2");
    CHECK(answer->message.to == "t1");
    CHECK(answer->message.kind == MessageKind::answer);
    CHECK(answer->state == MessageState::State::delivered);
  }
}

TEST_CASE("N5: a busy agent answers all its questions in one turn") {
  Rig rig;
  rig.on_plan({task("t1"), task("t2"), task("t3")});
  rig.on("t1", P::work, ok(asks("t2", "First question?")));
  rig.on("t2", P::work, ok(report(), 500));
  rig.on("t3", P::work, ok(asks("t2", "Second question?"), 200));
  rig.on("t2", P::reply, ok(report({{"messages", list({message("t1", "answer", "Only for one.")})},
                                    {"report", "For everybody else."}})));
  REQUIRE(rig.run());
  REQUIRE(rig.purposes("t2") == "work reply");
  CHECK(has(rig.turns("t2", P::reply)[0]->prompt, "First question?"));
  CHECK(has(rig.turns("t2", P::reply)[0]->prompt, "Second question?"));
  REQUIRE(rig.purposes("t1") == "work continue");
  REQUIRE(rig.purposes("t3") == "work continue");
  CHECK(has(rig.turns("t1", P::continue_)[0]->prompt, "Only for one."));
  CHECK(has(rig.turns("t3", P::continue_)[0]->prompt, "For everybody else."));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N6, N6a: the lead answers for an agent that has not started") {
  Rig rig;
  rig.on_plan({task("t1"), after("t3", {"t1"})});
  rig.on("t1", P::work, ok(asks("t3", "Which file will you read?")));
  rig.on("lead", P::reply, ok(report({{"report", "The third file."}})));
  REQUIRE(rig.run());

  REQUIRE(rig.order() == "lead:plan t1:work lead:reply t1:continue t3:work lead:summary");
  const Event* sent = nullptr;
  for (const Event& e : rig.events)
    if (e.kind == EventKind::message_sent && !sent) sent = &e;
  REQUIRE(sent != nullptr);
  REQUIRE(sent->message.has_value());
  CHECK(sent->message->from == "t1");
  CHECK(sent->message->to == "lead");
  CHECK(sent->message->kind == MessageKind::question);
  CHECK(sent->message->body == "Which file will you read?");
  const std::string& asked = rig.turns("lead", P::reply)[0]->prompt;
  CHECK(has(asked, "Which file will you read?"));
  CHECK(has(asked, "t3"));
  CHECK(has(rig.turns("t1", P::continue_)[0]->prompt, "The third file."));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N6: a question to nobody does not hold up the other one") {
  Rig rig;
  rig.on_plan({task("t1")});
  rig.on("t1", P::work,
         ok(report({{"status", "waiting"},
                    {"messages", list({message("nobody", "question", "Is anybody there?"),
                                       message("lead", "question", "May I go on?")})}})));
  rig.on("lead", P::reply, ok(report({{"report", "Yes, go on."}})));
  REQUIRE(rig.run());

  REQUIRE(rig.order() == "lead:plan t1:work lead:reply t1:continue lead:summary");
  const MessageState* lost = rig.message_with("Is anybody there?");
  REQUIRE(lost != nullptr);
  CHECK(lost->state == MessageState::State::dropped);
  CHECK(lost->reason == "Unknown recipient");
  CHECK_FALSE(has(rig.turns("lead", P::reply)[0]->prompt, "Is anybody there?"));
  const std::string& next = rig.turns("t1", P::continue_)[0]->prompt;
  CHECK(has(next, "Yes, go on."));
  CHECK(has(next, "No answer: Unknown recipient. Decide yourself and state the assumption."));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("messages: info and answers follow the table of section 3") {
  Rig rig;
  rig.on_plan({task("t1"), after("t2", {"t1"})});
  rig.on("t1", P::work,
         ok(report({{"messages", list({message("t2", "info", "Info before the start."),
                                       message("t2", "answer", "Answer before the start."),
                                       message("lead", "info", "Info for the lead."),
                                       message("nobody", "info", "Info for nobody.")})}})));
  // A question from a report that is not `waiting` becomes info, so nobody replies.
  rig.on("t2", P::work,
         ok(report({{"messages", list({message("t1", "question", "Question too late?")})}})));
  REQUIRE(rig.run());
  REQUIRE(rig.order() == "lead:plan t1:work t2:work lead:summary");

  struct Expected {
    std::string body;
    MessageKind kind;
    MessageState::State state;
    std::string reason;
  };
  const std::vector<Expected> expected = {
      {"Info before the start.", MessageKind::info, MessageState::State::delivered, ""},
      {"Answer before the start.", MessageKind::answer, MessageState::State::dropped,
       "Recipient has not started"},
      {"Info for the lead.", MessageKind::info, MessageState::State::delivered, ""},
      {"Info for nobody.", MessageKind::info, MessageState::State::dropped, "Unknown recipient"},
      {"Question too late?", MessageKind::info, MessageState::State::dropped,
       "Recipient has finished"},
  };
  CHECK(rig.state.messages.size() == expected.size());
  for (const Expected& e : expected) {
    CAPTURE(e.body);
    const MessageState* m = rig.message_with(e.body);
    REQUIRE(m != nullptr);
    CHECK(m->message.kind == e.kind);
    CHECK(m->state == e.state);
    CHECK(m->reason == e.reason);
  }
  CHECK(has(rig.turns("t2")[0]->prompt, "Info before the start."));
  CHECK_FALSE(has(rig.turns("t2")[0]->prompt, "Answer before the start."));
  CHECK(has(rig.turns("lead", P::summary)[0]->prompt, "Info for the lead."));
}

TEST_CASE("N7: two agents that ask each other both get an answer") {
  Rig rig;
  rig.on_plan({task("t1"), task("t2")});
  rig.on("t1", P::work, ok(asks("t2", "What do you need?")));
  rig.on("t2", P::work, ok(asks("t1", "What do you offer?")));
  rig.on("t1", P::reply, ok(report({{"report", "I offer a table."}})));
  rig.on("t2", P::reply, ok(report({{"report", "I need a list."}})));
  REQUIRE(rig.run());

  REQUIRE(rig.purposes("t1") == "work reply continue");
  REQUIRE(rig.purposes("t2") == "work reply continue");
  CHECK(has(rig.turns("t1", P::continue_)[0]->prompt, "I need a list."));
  CHECK(has(rig.turns("t2", P::continue_)[0]->prompt, "I offer a table."));
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.status("t2") == TaskStatus::done);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N8: an agent that asks too often") {
  Rig rig;
  rig.on_plan({task("t1")});
  std::string turns;
  int replies = 0;
  SUBCASE("max_questions 1") {
    rig.limits.max_questions = 1;
    rig.on("t1", P::work, ok(asks("lead", "The first question?")));
    rig.on("t1", P::continue_, ok(asks("lead", "One too many?")));
    rig.on("t1", P::continue_, ok(asks("lead", "And another?")));
    turns = "work continue continue";
    replies = 1;
  }
  SUBCASE("max_questions 0") {
    rig.limits.max_questions = 0;
    rig.on("t1", P::work, ok(asks("lead", "One too many?")));
    rig.on("t1", P::continue_, ok(asks("lead", "And another?")));
    turns = "work continue";
  }
  REQUIRE(rig.run());

  REQUIRE(rig.purposes("t1") == turns);
  CHECK(static_cast<int>(rig.turns("lead", P::reply).size()) == replies);
  const MessageState* question = rig.message_with("One too many?");
  REQUIRE(question != nullptr);
  CHECK(question->message.from == "t1");
  CHECK(question->message.kind == MessageKind::question);
  CHECK(question->state == MessageState::State::dropped);
  CHECK(question->reason == "Question limit reached");

  const std::string text = "Question limit reached. Decide yourself and state the assumption.";
  CHECK(has(rig.turns("t1").back()->prompt, text));
  CHECK_FALSE(rig.in_an_event(text));
  CHECK(rig.status("t1") == TaskStatus::failed);
  CHECK(rig.summary("t1") == "Question limit reached");
  CHECK(rig.state.status == RunStatus::failed);
}

TEST_CASE("N18: the only question goes to an unknown recipient") {
  Rig rig;
  rig.on_plan({task("t1")});
  rig.on("t1", P::work, ok(asks("nobody", "Is anybody there?")));
  REQUIRE(rig.run());
  REQUIRE(rig.order() == "lead:plan t1:work t1:continue lead:summary");
  CHECK(has(rig.turns("t1", P::continue_)[0]->prompt,
            "No answer: Unknown recipient. Decide yourself and state the assumption."));
  CHECK_FALSE(rig.in_an_event("No answer:"));
  const MessageState* lost = rig.message_with("Is anybody there?");
  REQUIRE(lost != nullptr);
  CHECK(lost->message.to == "nobody");
  CHECK(lost->state == MessageState::State::dropped);
  CHECK(lost->reason == "Unknown recipient");
  CHECK(rig.state.status == RunStatus::done);
}

// --- reviews ------------------------------------------------------------------------------------

TEST_CASE("N9: a blocker is fixed and approved") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"})});
  rig.on("r1", P::work, ok(rejects({finding("t1", "blocker", "The total is wrong.")})));
  rig.on("t1", P::fix, ok(report({{"report", "The total is right now."}})));
  rig.on("r1", P::review, ok(approves()));

  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return !rig.turns("t1", P::fix).empty(); }));
  CHECK(rig.status("t1") == TaskStatus::running);
  CHECK(rig.status("r1") == TaskStatus::waiting);
  REQUIRE(rig.finish());

  REQUIRE(rig.order() == "lead:plan t1:work r1:work t1:fix r1:review lead:summary");
  CHECK(rig.turns("t1", P::fix)[0]->access == Access::write);
  CHECK(has(rig.turns("t1", P::fix)[0]->prompt, "The total is wrong."));
  CHECK(has(rig.turns("r1", P::review)[0]->prompt, "The total is right now."));
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.status("r1") == TaskStatus::done);
  CHECK(rig.state.status == RunStatus::done);

  const MessageState* findings = rig.message_with("The total is wrong.");
  REQUIRE(findings != nullptr);
  CHECK(findings->message.kind == MessageKind::findings);
  CHECK(findings->message.from == "r1");
  CHECK(findings->message.to == "t1");
  CHECK(findings->state == MessageState::State::delivered);
}

TEST_CASE("N9: changes requested without a blocker end the review") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"})});
  rig.on("r1", P::work, ok(rejects({finding("t1", "note", "A nicer name would help.")})));
  REQUIRE(rig.run());
  CHECK(rig.order() == "lead:plan t1:work r1:work lead:summary");
  CHECK(rig.status("r1") == TaskStatus::done);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N9a: a blocker decides, whatever the verdict says") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"})});
  std::string verdict;
  SUBCASE("approved") { verdict = "approved"; }
  SUBCASE("none") { verdict = "none"; }
  rig.on("r1", P::work,
         ok(report({{"verdict", verdict},
                    {"findings", list({finding("t1", "blocker", "The total is wrong.")})}})));
  rig.on("r1", P::review, ok(approves()));
  REQUIRE(rig.run());
  REQUIRE(rig.order() == "lead:plan t1:work r1:work t1:fix r1:review lead:summary");
  CHECK(has(rig.turns("t1", P::fix)[0]->prompt, "The total is wrong."));
  CHECK(rig.status("r1") == TaskStatus::done);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N9a: a review without a verdict and without a blocker is unusable") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"})});
  rig.on("r1", P::work, ok(report()));

  SUBCASE("then it has a verdict") {
    rig.on("r1", P::repair, ok(approves()));
    REQUIRE(rig.run());
    REQUIRE(rig.order() == "lead:plan t1:work r1:work r1:repair lead:summary");
    CHECK(has(rig.turns("r1", P::repair)[0]->prompt, "a review needs a verdict"));
    CHECK(rig.status("r1") == TaskStatus::done);
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("then there is none again") {
    rig.on("r1", P::repair, ok(report()));
    REQUIRE(rig.run());
    CHECK(rig.order() == "lead:plan t1:work r1:work r1:repair lead:summary");
    CHECK(rig.status("r1") == TaskStatus::failed);
    CHECK(rig.state.status == RunStatus::failed);
  }
}

TEST_CASE("N9: each author gets its own blockers, strays go to the first") {
  Rig rig;
  rig.on_plan({writer("t1", {"a"}), writer("t2", {"b"}), writer("t3", {"c"}),
               reviewer("r1", {"t1", "t2"})});
  rig.on("r1", P::work, ok(rejects({finding("t2", "blocker", "Wrong unit."),
                                    finding("t3", "blocker", "Not my task.")})));
  rig.on("r1", P::review, ok(approves()));
  REQUIRE(rig.run());
  REQUIRE(rig.purposes("t1") == "work fix");
  REQUIRE(rig.purposes("t2") == "work fix");
  CHECK(rig.purposes("t3") == "work");
  CHECK(rig.purposes("r1") == "work review");
  CHECK(has(rig.turns("t1", P::fix)[0]->prompt, "Not my task."));
  CHECK_FALSE(has(rig.turns("t1", P::fix)[0]->prompt, "Wrong unit."));
  CHECK(has(rig.turns("t2", P::fix)[0]->prompt, "Wrong unit."));
  CHECK_FALSE(has(rig.turns("t2", P::fix)[0]->prompt, "Not my task."));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N9: two reviewers of one author") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"}), reviewer("r2", {"t1"})});
  rig.on("r1", P::work, ok(rejects({finding("t1", "blocker", "Blocker of one.")})));
  rig.on("r2", P::work, ok(rejects({finding("t1", "blocker", "Blocker of two.")})));
  rig.on("r1", P::review, ok(approves()));
  rig.on("r2", P::review, ok(approves()));
  REQUIRE(rig.run());
  // Rig::verify checks that no agent has two turns at the same time.
  CHECK(rig.purposes("t1") == "work fix fix");
  CHECK(rig.purposes("r1") == "work review");
  CHECK(rig.purposes("r2") == "work review");
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N9b: two reviewers with blockers, one fix after another, then the reviews") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"}), reviewer("r2", {"t1"})});
  // The blocker of r2 comes in first; that of r1 while the first fix runs.
  rig.on("r1", P::work, ok(rejects({finding("t1", "blocker", "Blocker of one.")}), 150));
  rig.on("r2", P::work, ok(rejects({finding("t1", "blocker", "Blocker of two.")}), 100));
  rig.on("r1", P::review, ok(approves()));
  rig.on("r2", P::review, ok(approves()));
  REQUIRE(rig.run());
  REQUIRE(rig.purposes("t1") == "work fix fix");
  REQUIRE(rig.purposes("r1") == "work review");
  REQUIRE(rig.purposes("r2") == "work review");

  const std::string first = rig.turns("t1", P::fix)[0]->prompt;
  const std::string second = rig.turns("t1", P::fix)[1]->prompt;
  CHECK(has(first, "Blocker of two."));
  CHECK_FALSE(has(first, "Blocker of one."));
  CHECK(has(second, "Blocker of one."));
  CHECK_FALSE(has(second, "Blocker of two."));

  const std::size_t fixed = rig.place(EventKind::turn_finished, "t1", "fix", 1);
  CHECK(rig.place(EventKind::turn_started, "r1", "review") > fixed);
  CHECK(rig.place(EventKind::turn_started, "r2", "review") > fixed);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N9c: a fix that fails takes the queued fixes and every waiting reviewer with it") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"}), reviewer("r2", {"t1"})});
  rig.on("r1", P::work, ok(rejects({finding("t1", "blocker", "Blocker of one.")}), 150));
  rig.on("r2", P::work, ok(rejects({finding("t1", "blocker", "Blocker of two.")}), 100));
  rig.on("t1", P::fix, ends(TurnOutcome::failed, "Exited with code 1"));
  REQUIRE(rig.run());
  CHECK(rig.order() == "lead:plan t1:work r1:work r2:work t1:fix lead:summary");
  CHECK(rig.status("t1") == TaskStatus::failed);
  for (const char* id : {"r1", "r2"}) {
    CAPTURE(id);
    CHECK(rig.status(id) == TaskStatus::failed);
    CHECK(rig.summary(id) == "Fix of t1 failed");
  }
  CHECK(rig.state.status == RunStatus::failed);
}

TEST_CASE("N9: a fix that fails") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"})});
  rig.on("r1", P::work, ok(rejects({finding("t1", "blocker", "The total is wrong.")})));
  rig.on("t1", P::fix, ends(TurnOutcome::failed, "Exited with code 1"));
  REQUIRE(rig.run());
  CHECK(rig.order() == "lead:plan t1:work r1:work t1:fix lead:summary");
  CHECK(rig.status("t1") == TaskStatus::failed);
  CHECK(rig.status("r1") == TaskStatus::failed);
  CHECK(rig.summary("r1") == "Fix of t1 failed");
  CHECK(rig.state.status == RunStatus::failed);
}

TEST_CASE("N10: blockers in every review") {
  Rig rig;
  rig.limits.max_reviews = 3;
  rig.on_plan({writer("t1", {"src"}), reviewer("r1", {"t1"}), after("t3", {"r1"}),
               after("t4", {"t3"})});
  const std::string blocked = rejects({finding("t1", "blocker", "Still wrong.")});
  rig.on("r1", P::work, ok(blocked));
  rig.on("r1", P::review, ok(blocked));
  rig.on("r1", P::review, ok(blocked));
  rig.on("lead", P::summary, ok(report({{"report", "It did not work out."}})));
  REQUIRE(rig.run());

  CHECK(rig.order() ==
        "lead:plan t1:work r1:work t1:fix r1:review t1:fix r1:review lead:summary");
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.status("r1") == TaskStatus::failed);
  CHECK(rig.summary("r1") == "Blockers remain after 3 reviews");
  CHECK(rig.status("t3") == TaskStatus::skipped);
  CHECK(rig.summary("t3") == "Dependency r1 did not finish");
  CHECK(rig.status("t4") == TaskStatus::skipped);
  CHECK(rig.summary("t4") == "Dependency t3 did not finish");
  CHECK(rig.state.status == RunStatus::failed);
  CHECK(rig.state.summary == "It did not work out.");
}

// --- unusable answers -----------------------------------------------------------------------------

TEST_CASE("N11: an unusable plan gets one repair turn") {
  Rig rig;
  rig.on("lead", P::plan, ok(plan({task("t1", {{"role", "wizard"}})})));

  SUBCASE("then it is good") {
    rig.on("lead", P::repair, ok(plan({task("t1")})));
    REQUIRE(rig.run());
    REQUIRE(rig.order() == "lead:plan lead:repair t1:work lead:summary");
    const json repair_schema =
        json::parse(rig.turns("lead", P::repair)[0]->schema, nullptr, false);
    REQUIRE(repair_schema.is_object());
    CHECK(repair_schema.value("properties", json::object()).contains("steering"));
    CHECK(repair_schema.value("properties", json::object()).contains("tasks"));
    CHECK(has(rig.turns("lead", P::repair)[0]->prompt, "task t1: unknown role \"wizard\""));
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("then it is unusable again") {
    rig.on("lead", P::repair, ok("I would rather not."));
    REQUIRE(rig.run());
    CHECK(rig.order() == "lead:plan lead:repair");
    CHECK(rig.status("lead") == TaskStatus::failed);
    CHECK(rig.state.status == RunStatus::failed);
    CHECK(rig.count(EventKind::plan_ready) == 0);
  }
}

TEST_CASE("N11: an unusable report gets one repair turn") {
  Rig rig;
  rig.on_plan({writer("t1", {"src"})});
  rig.on("t1", P::work, ok("All done!"));

  SUBCASE("then it is good") {
    rig.on("t1", P::repair, ok(report({{"summary", "Done after all"}})));
    REQUIRE(rig.run());
    REQUIRE(rig.order() == "lead:plan t1:work t1:repair lead:summary");
    CHECK(has(rig.turns("t1", P::repair)[0]->prompt, "not valid JSON"));
    CHECK(rig.status("t1") == TaskStatus::done);
    CHECK(rig.summary("t1") == "Done after all");
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("then it is unusable again, waiting without a question") {
    rig.on("t1", P::repair, ok(report({{"status", "waiting"}})));
    REQUIRE(rig.run());
    CHECK(rig.order() == "lead:plan t1:work t1:repair lead:summary");
    CHECK(rig.status("t1") == TaskStatus::failed);
    CHECK(rig.state.status == RunStatus::failed);
  }
}

// --- providers --------------------------------------------------------------------------------------

TEST_CASE("N12: tasks of an unavailable provider move before the plan is shown") {
  Rig rig;
  std::vector<std::string> expected;
  std::string moved;
  SUBCASE("to the available provider with the fewest tasks") {
    rig.providers[1].available = false;
    rig.on_plan({task("t1"), task("t2"), task("t3", {{"provider", "codex"}}),
                 task("t4", {{"provider", ""}})});
    expected = {"claude", "claude", "deepseek", "deepseek"};
    moved = "t3";
  }
  SUBCASE("ties go by the order of the settings, and nothing named is moved") {
    rig.on_plan({task("t1", {{"provider", ""}}), task("t2", {{"provider", ""}}),
                 task("t3", {{"provider", ""}})});
    expected = {"claude", "codex", "deepseek"};
  }
  REQUIRE(rig.run());

  const Event* ready = nullptr;
  for (const Event& e : rig.events)
    if (e.kind == EventKind::plan_ready) ready = &e;
  REQUIRE(ready != nullptr);
  REQUIRE(ready->plan.has_value());
  REQUIRE(ready->plan->tasks.size() == expected.size());
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const std::string id = ready->plan->tasks[i].id;
    CAPTURE(id);
    CHECK(ready->plan->tasks[i].provider == expected[i]);
    REQUIRE(rig.state.agent(id) != nullptr);
    CHECK(rig.state.agent(id)->provider == expected[i]);
    REQUIRE(rig.turns(id).size() == 1);
    CHECK(rig.turns(id)[0]->provider == expected[i]);
  }
  if (moved.empty()) {
    CHECK(rig.count(EventKind::notice) == 0);
  } else {
    CHECK(rig.count(EventKind::notice) == 1);
    CHECK(rig.notices_of(moved) == 1);
  }
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N13: a first turn that reaches a limit starts again elsewhere") {
  const std::string partial =
      "Another agent was cut off during this task. Check the workspace for partial work first.";
  Rig rig;

  SUBCASE("a writer is told of partial work, and the provider stays out") {
    rig.on_plan({writer("t1", {"src"}), after("t2", {"t1"})});
    rig.on("t1", P::work, ends(TurnOutcome::limited, "Usage limit reached"));
    REQUIRE(rig.run());
    REQUIRE(rig.purposes("t1") == "work work");
    CHECK_FALSE(has(rig.turns("t1")[0]->prompt, partial));
    CHECK(has(rig.turns("t1")[1]->prompt, partial));
    CHECK(has(rig.turns("t1")[1]->prompt, "Instructions for t1."));
    CHECK(rig.turns("t1")[1]->provider == "codex");
    CHECK(rig.state.agent("t1")->provider == "codex");
    REQUIRE(rig.turns("t2").size() == 1);
    CHECK(rig.turns("t2")[0]->provider != "claude");
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("a reader is not told of partial work") {
    rig.on_plan({task("t1")});
    rig.on("t1", P::work, ends(TurnOutcome::unavailable, "Not logged in"));
    REQUIRE(rig.run());
    REQUIRE(rig.purposes("t1") == "work work");
    CHECK(rig.turns("t1")[1]->provider == "codex");
    CHECK_FALSE(has(rig.turns("t1")[1]->prompt, partial));
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("the lead moves too") {
    rig.on("lead", P::plan, ends(TurnOutcome::limited, "Usage limit reached"));
    rig.on("lead", P::plan, ok(plan_reply("Hello from the other one.")));
    REQUIRE(rig.run());
    REQUIRE(rig.order() == "lead:plan lead:plan");
    CHECK(rig.turns("lead")[1]->provider == "codex");
    CHECK(rig.turns("lead")[1]->session == "");
    CHECK(rig.state.agent("lead")->provider == "codex");
    CHECK(rig.state.summary == "Hello from the other one.");
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("with no provider left the task fails") {
    rig.providers[2].available = false;
    rig.on_plan({task("t1", {{"provider", "codex"}})});
    rig.on("t1", P::work, ends(TurnOutcome::limited, "Usage limit reached"));
    rig.on("t1", P::work, ends(TurnOutcome::limited, "Usage limit reached"));
    REQUIRE(rig.run());
    CHECK(rig.purposes("t1") == "work work");
    CHECK(rig.status("t1") == TaskStatus::failed);
    CHECK(rig.state.status == RunStatus::failed);
  }
}

TEST_CASE("N13: a later turn that reaches a limit fails the task") {
  Rig rig;
  rig.on_plan({task("t1", {{"provider", "codex"}})});
  rig.on("t1", P::work, ok(asks("lead", "Which colour?")));
  rig.on("t1", P::continue_, ends(TurnOutcome::limited, "Usage limit reached"));
  REQUIRE(rig.run());
  CHECK(rig.purposes("t1") == "work continue");
  CHECK(rig.status("t1") == TaskStatus::failed);
  CHECK(rig.state.status == RunStatus::failed);
}

TEST_CASE("N13a: the lead moves when its summary reaches a limit") {
  Rig rig;
  rig.on_plan({task("t1"), task("t2")});
  rig.on("t1", P::work, ok(report({{"summary", "One is finished"}})));
  rig.on("t2", P::work, ok(report({{"summary", "Two is finished"}})));
  rig.on("lead", P::summary, ends(TurnOutcome::limited, "Usage limit reached"));
  rig.on("lead", P::summary, ok(report({{"report", "Final answer."}})));
  REQUIRE(rig.run());
  REQUIRE(rig.purposes("lead") == "plan summary summary");
  CHECK(rig.turns("lead")[1]->provider == "claude");

  const TurnRequest& again = *rig.turns("lead")[2];
  CHECK(again.provider == "codex");
  CHECK(again.session == "");
  CHECK(has(again.prompt, kPrompt));
  CHECK(has(again.prompt, "One is finished"));
  CHECK(has(again.prompt, "Two is finished"));

  CHECK(rig.count(EventKind::notice) == 1);
  CHECK(rig.notices_of("lead") == 1);
  CHECK(rig.state.agent("lead")->provider == "codex");
  CHECK(rig.state.agent("lead")->session == "session-of-lead-codex");
  CHECK(rig.state.summary == "Final answer.");
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N13b: the lead answers elsewhere when its provider is out") {
  Rig rig;
  rig.providers[2].available = false;  // leaves codex as the only place to go
  rig.on_plan({task("t1")});
  rig.on("t1", P::work, ends(TurnOutcome::limited, "Usage limit reached"));
  rig.on("t1", P::work, ok(asks("lead", "Which colour?")));
  rig.on("lead", P::reply, ok(report({{"report", "Blue."}})));
  REQUIRE(rig.run());
  REQUIRE(rig.order() == "lead:plan t1:work t1:work lead:reply t1:continue lead:summary");
  for (std::size_t i = 2; i < rig.spy.calls.size(); ++i) {
    CAPTURE(i);
    CHECK(rig.spy.calls[i].request.provider == "codex");
  }
  const TurnRequest& reply = *rig.turns("lead", P::reply)[0];
  CHECK(reply.session == "");
  CHECK(has(reply.prompt, kPrompt));
  CHECK(has(reply.prompt, "Which colour?"));
  CHECK(has(rig.turns("t1", P::continue_)[0]->prompt, "Blue."));
  CHECK(rig.notices_of("t1") == 1);
  CHECK(rig.notices_of("lead") == 1);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N13c: a summary that reaches a limit with no provider left is a local one") {
  Rig rig;
  rig.providers[1].available = false;
  rig.providers[2].available = false;
  rig.on_plan({task("t1", {{"title", "First"}})});
  rig.on("t1", P::work, ok(report({{"summary", "One is finished"}})));
  rig.on("lead", P::summary, ends(TurnOutcome::limited, "Usage limit reached"));
  REQUIRE(rig.run());
  CHECK(rig.order() == "lead:plan t1:work lead:summary");
  CHECK(has(rig.state.summary, "t1 First: done. One is finished"));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N13: a reply of the lead that reaches a limit runs again elsewhere") {
  Rig rig;
  json t2 = after("t2", {"t1"});
  t2["provider"] = "codex";
  rig.on_plan({task("t1", {{"provider", "codex"}}), t2});
  rig.on("t1", P::work, ok(report({{"summary", "One is finished"}})));
  rig.on("t2", P::work, ok(asks("lead", "Which colour?")));
  rig.on("lead", P::reply, ends(TurnOutcome::limited, "Usage limit reached"));
  rig.on("lead", P::reply, ok(report({{"report", "Blue."}})));
  REQUIRE(rig.run());
  REQUIRE(rig.order() ==
          "lead:plan t1:work t2:work lead:reply lead:reply t2:continue lead:summary");
  CHECK(rig.turns("lead", P::reply)[0]->provider == "claude");

  // Codex comes first in the settings, but it has two tasks and DeepSeek has none.
  const TurnRequest& again = *rig.turns("lead", P::reply)[1];
  CHECK(again.provider == "deepseek");
  CHECK(again.session == "");
  CHECK(has(again.prompt, kPrompt));
  CHECK(has(again.prompt, "Which colour?"));
  for (const char* part : {"Title of t1", "One is finished", "Title of t2"}) {
    CAPTURE(part);
    CHECK(has(again.prompt, part));
  }

  CHECK(has(rig.turns("t2", P::continue_)[0]->prompt, "Blue."));
  CHECK(rig.count(EventKind::message_sent) == 2);  // the question once, and its answer
  CHECK(rig.turns("lead", P::summary)[0]->provider == "deepseek");
  CHECK(rig.turns("lead", P::summary)[0]->session == "session-of-lead-deepseek");
  CHECK(rig.count(EventKind::notice) == 1);
  CHECK(rig.notices_of("lead") == 1);
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N13: a reply of the lead that reaches a limit with no provider left") {
  Rig rig;
  rig.providers[1].available = false;
  rig.providers[2].available = false;
  rig.on_plan({task("t1", {{"title", "First"}})});
  rig.on("t1", P::work, ok(asks("lead", "Which colour?")));
  rig.on("t1", P::continue_, ok(report({{"summary", "One is finished"}})));
  rig.on("lead", P::reply, ends(TurnOutcome::limited, "Usage limit reached"));
  rig.on("lead", P::summary, ends(TurnOutcome::limited, "Usage limit reached"));
  REQUIRE(rig.run());
  CHECK(rig.turns("lead", P::reply).size() == 1);
  REQUIRE(rig.purposes("t1") == "work continue");
  const std::string prompt = rig.turns("t1", P::continue_)[0]->prompt;
  CHECK(has(prompt, "No answer: "));
  CHECK(has(prompt, "Decide yourself and state the assumption."));
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(has(rig.state.summary, "t1 First: done. One is finished"));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N13: a repair turn of the lead that reaches a limit does not move") {
  Rig rig;  // Codex and DeepSeek are available all the time
  rig.on("lead", P::repair, ends(TurnOutcome::limited, "Usage limit reached"));

  SUBCASE("of the plan: the run fails") {
    rig.on("lead", P::plan, ok("No JSON here."));
    REQUIRE(rig.run());
    CHECK(rig.order() == "lead:plan lead:repair");
    CHECK(rig.state.status == RunStatus::failed);
  }
  SUBCASE("of the summary: it is the local one") {
    rig.on_plan({task("t1", {{"title", "First"}})});
    rig.on("t1", P::work, ok(report({{"summary", "One is finished"}})));
    rig.on("lead", P::summary, ok("No JSON here."));
    REQUIRE(rig.run());
    CHECK(rig.order() == "lead:plan t1:work lead:summary lead:repair");
    CHECK(has(rig.state.summary, "t1 First: done. One is finished"));
    CHECK(rig.state.status == RunStatus::done);
  }
  SUBCASE("of a reply: the asker decides itself") {
    rig.on_plan({task("t1", {{"provider", "codex"}})});
    rig.on("t1", P::work, ok(asks("lead", "Which colour?")));
    rig.on("lead", P::reply, ok("No JSON here."));
    REQUIRE(rig.run());
    REQUIRE(rig.order() ==
            "lead:plan t1:work lead:reply lead:repair t1:continue lead:summary");
    const std::string prompt = rig.turns("t1", P::continue_)[0]->prompt;
    CHECK(has(prompt, "No answer: "));
    CHECK(has(prompt, "Decide yourself and state the assumption."));
    CHECK(rig.state.status == RunStatus::done);
  }
}

TEST_CASE("N13d: a report with status failed gives the reason") {
  Rig rig;
  std::string summary, reason = "The agent gave no reason";
  SUBCASE("its summary") { summary = reason = "No compiler"; }
  SUBCASE("empty") { summary = ""; }
  SUBCASE("only spaces") { summary = "  "; }
  rig.on_plan({task("t1")});
  rig.on("t1", P::work, ok(report({{"status", "failed"}, {"summary", summary}})));
  REQUIRE(rig.run());
  CHECK(rig.purposes("t1") == "work");
  CHECK(rig.status("t1") == TaskStatus::failed);
  CHECK(rig.summary("t1") == reason);
  CHECK(rig.state.status == RunStatus::failed);
}

TEST_CASE("N13e: a waiting agent goes on with its own provider after that is out") {
  Rig rig;
  rig.limits.max_parallel = 4;
  TaskStatus expected = TaskStatus::done;
  RunStatus end = RunStatus::done;
  SUBCASE("the turn is ok") { rig.on("t1", P::continue_, ok(report())); }
  SUBCASE("the turn reaches the limit too") {
    rig.on("t1", P::continue_, ends(TurnOutcome::limited, "Usage limit reached"));
    expected = TaskStatus::failed;
    end = RunStatus::failed;
  }
  rig.on_plan({task("t1"), task("t2"), task("t3", {{"provider", "codex"}})});
  // t1 waits from 50 ms on, Claude is out at 100 ms, and the answer comes after 300 ms.
  rig.on("t1", P::work, ok(asks("t3", "Which colour?"), 50));
  rig.on("t2", P::work, ends(TurnOutcome::limited, "Usage limit reached"));
  rig.on("t3", P::work, ok(report(), 20));
  rig.on("t3", P::reply, ok(report({{"report", "Blue."}}), 300));
  REQUIRE(rig.run());
  REQUIRE(rig.purposes("t2") == "work work");
  CHECK(rig.turns("t2")[1]->provider == "deepseek");
  REQUIRE(rig.purposes("t1") == "work continue");
  CHECK(rig.place(EventKind::turn_finished, "t2", "work") <
        rig.place(EventKind::turn_started, "t1", "continue"));

  const TurnRequest& next = *rig.turns("t1")[1];
  CHECK(next.provider == "claude");
  CHECK(next.session == "session-of-t1-claude");
  CHECK(has(next.prompt, "Blue."));
  CHECK(rig.notices_of("t2") == 1);
  CHECK(rig.state.agent("t1")->provider == "claude");
  CHECK(rig.status("t1") == expected);
  CHECK(rig.status("t2") == TaskStatus::done);
  CHECK(rig.state.status == end);
}

// --- ends -----------------------------------------------------------------------------------------------

TEST_CASE("N14: cancel with two active turns") {
  Rig rig;
  rig.on_plan({task("t1"), task("t2"), task("t3"), after("t4", {"t2"})});
  rig.on("t2", P::work, hangs());
  rig.on("t3", P::work, hangs());
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] {
    const AgentState* t1 = rig.state.agent("t1");
    return t1 && t1->status == TaskStatus::done && rig.turns("t3").size() == 1;
  }));

  rig.spy.hold = true;  // the children take a moment to end
  rig.engine->cancel();
  rig.tick();
  CHECK(rig.status("t1") == TaskStatus::done);
  CHECK(rig.status("t2") == TaskStatus::cancelled);
  CHECK(rig.status("t3") == TaskStatus::cancelled);
  CHECK(rig.status("t4") == TaskStatus::cancelled);
  CHECK(rig.status("lead") == TaskStatus::cancelled);
  CHECK_FALSE(rig.finished());
  CHECK(rig.engine->active());

  rig.spy.hold = false;
  REQUIRE(rig.finish());  // run_finished last, then active() false: Rig::verify
  CHECK(rig.state.status == RunStatus::cancelled);
  std::set<std::uint64_t> hanging;
  for (const Call& call : rig.spy.calls)
    if (call.request.agent == "t2" || call.request.agent == "t3") hanging.insert(call.id);
  CHECK(rig.spy.cancelled == hanging);
  CHECK(rig.order() == "lead:plan t1:work t2:work t3:work");
}

TEST_CASE("N14: an engine that is destroyed cancels its turns") {
  Rig rig;
  rig.on_plan({task("t1"), task("t2")});
  rig.on("t1", P::work, hangs());
  rig.on("t2", P::work, hangs());
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.spy.calls.size() == 3; }));
  rig.engine.reset();
  CHECK(rig.spy.cancelled == std::set<std::uint64_t>{rig.spy.calls[1].id, rig.spy.calls[2].id});
}

TEST_CASE("N15: without a summary turn that works, one line per task") {
  Rig rig;
  SUBCASE("the turn fails") {
    rig.on("lead", P::summary, ends(TurnOutcome::failed, "Exited with code 1"));
  }
  SUBCASE("its answer is unusable twice") {
    rig.on("lead", P::summary, ok("All fine."));
    rig.on("lead", P::repair, ok("Really."));
  }
  rig.on_plan({task("t1", {{"title", "First"}}), task("t2", {{"title", "Second"}}),
               task("t3", {{"title", "Third"}, {"depends_on", list({"t2"})}})});
  rig.on("t1", P::work, ok(report({{"summary", "One is finished"}})));
  rig.on("t2", P::work, ok(report({{"status", "failed"}, {"summary", "Could not do it"}})));
  REQUIRE(rig.run());
  std::string summary = rig.state.summary;
  while (!summary.empty() && summary.back() == '\n') summary.pop_back();
  CHECK(summary ==
        "t1 First: done. One is finished\n"
        "t2 Second: failed. Could not do it\n"
        "t3 Third: skipped. Dependency t2 did not finish");
  CHECK(rig.state.status == RunStatus::failed);
}

TEST_CASE("N15: a failed summary does not fail a run whose tasks are done") {
  Rig rig;
  rig.on_plan({task("t1", {{"title", "First"}})});
  rig.on("t1", P::work, ok(report({{"summary", "One is finished"}})));
  rig.on("lead", P::summary, ends(TurnOutcome::failed, "Exited with code 1"));
  REQUIRE(rig.run());
  CHECK(has(rig.state.summary, "t1 First: done. One is finished"));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("N16: files outside the paths of a task give a warning") {
  Rig rig;
  bool warned = true;
  SUBCASE("paths src") { rig.on_plan({writer("t1", {"src"})}); }
  SUBCASE("the whole workspace") {
    rig.on_plan({writer("t1", {})});
    warned = false;
  }
  rig.on("t1", P::work,
         ok(report({{"files_changed", list({"src/app/ok.cpp", "docs/x.md"})}})));
  REQUIRE(rig.run());
  CHECK(rig.noticed("docs/x.md") == warned);
  CHECK_FALSE(rig.noticed("src/app/ok.cpp"));
  CHECK(rig.status("t1") == TaskStatus::done);
}

// --- events ----------------------------------------------------------------------------------------------

TEST_CASE("N17: a run with everything in it survives the trip through lines") {
  // The comparison itself is in Rig::verify and holds for every test above.
  Rig rig;
  rig.on_plan({writer("t1", {"src"}), task("t2", {{"provider", "deepseek"}}),
               reviewer("r1", {"t1"})});
  Steps work = {step(10, TurnEventKind::text, "", "Čitam \"src\"\nand more"),
                step(10, TurnEventKind::tool_started, "a", "Read src/x.cpp"),
                step(10, TurnEventKind::tool_finished, "a", "no such file\r\n", true),
                step(10, TurnEventKind::notice, "", "Something odd"),
                step(10, TurnEventKind::tool_started, "b", "Edit src/x.cpp")};
  const Steps end = ok(asks("t2", "Which colour?"));
  work.insert(work.end(), end.begin(), end.end());
  rig.on("t1", P::work, work);
  rig.on("r1", P::work, ok(rejects({finding("t1", "blocker", "Wrong.")})));
  rig.on("r1", P::review, ok(approves()));
  REQUIRE(rig.run());
  CHECK(rig.state.status == RunStatus::done);

  const AgentState* t1 = rig.state.agent("t1");
  REQUIRE(t1 != nullptr);
  CHECK(t1->session == "session-of-t1-claude");
  CHECK(t1->turns == 3);  // work, continue, fix
  std::vector<TranscriptEntry> tools;
  bool text = false, notice = false;
  for (const TranscriptEntry& e : t1->transcript) {
    if (e.kind == EntryKind::tool) tools.push_back(e);
    text = text || (e.kind == EntryKind::text && e.text == "Čitam \"src\"\nand more");
    notice = notice || (e.kind == EntryKind::notice && e.text == "Something odd");
  }
  CHECK(text);
  CHECK(notice);
  REQUIRE(tools.size() == 2);
  CHECK(tools[0].text == "Read src/x.cpp");
  CHECK(tools[0].detail == "no such file\r\n");
  CHECK(tools[0].error);
  CHECK(tools[1].finished);  // its turn ended
  CHECK_FALSE(tools[1].error);
}

TEST_CASE("N17a: long texts are cut before they become events") {
  const std::string a1996(1996, 'a');
  Rig rig;
  rig.on_plan({task("t1"), after("t2", {"t1"})});
  const std::string body(70'000, 'm');
  Steps work = {step(0, TurnEventKind::tool_started, "1", "Read a"),
                step(0, TurnEventKind::tool_finished, "1", std::string(2000, 'a')),
                step(0, TurnEventKind::tool_started, "2", "Read b"),
                step(0, TurnEventKind::tool_finished, "2", a1996 + "čč"),
                step(0, TurnEventKind::tool_started, "3", "Read c"),
                step(0, TurnEventKind::tool_finished, "3", a1996 + "ččč"),
                step(0, TurnEventKind::text, "", std::string(65'536, 'x')),
                step(0, TurnEventKind::text, "", std::string(65'537, 'y'))};
  const Steps end = ok(report({{"messages", list({message("t2", "info", body)})}}));
  work.insert(work.end(), end.begin(), end.end());
  rig.on("t1", P::work, work);
  REQUIRE(rig.run());

  std::map<std::string, std::string> results;
  std::vector<std::string> texts;
  for (const Event& e : rig.events) {
    if (e.kind == EventKind::tool_finished) results[e.ref] = e.text;
    if (e.kind == EventKind::text) texts.push_back(e.text);
  }
  REQUIRE(results.size() == 3);
  // The extra parentheses keep thousands of letters out of the output.
  CHECK_MESSAGE((results["1"] == std::string(2000, 'a')), "2,000 bytes are left alone");
  CHECK_MESSAGE((results["2"] == a1996 + "čč"), "2,000 bytes with two-byte letters too");
  CHECK_MESSAGE((results["3"] == a1996 + "..."), "2,002 bytes are cut between letters");
  REQUIRE(texts.size() == 2);
  CHECK_MESSAGE((texts[0] == std::string(65'536, 'x')), "65,536 bytes are left alone");
  CHECK_MESSAGE((texts[1] == std::string(65'533, 'y') + "..."), "65,537 bytes are cut");
  REQUIRE(rig.state.messages.size() == 1);
  CHECK_MESSAGE((rig.state.messages[0].message.body == std::string(65'533, 'm') + "..."),
                "a message body in an event is cut");
  REQUIRE(rig.turns("t2").size() == 1);
  CHECK_MESSAGE(has(rig.turns("t2")[0]->prompt, body), "the prompt has the whole message");
}
