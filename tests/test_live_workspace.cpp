// Live workspace: engine steering, races, reports, workspace selection and an end-to-end fake
// session. Spec: docs/design/nexus-live-workspace.md, Shared contracts, engine and test order.
// Every run uses an injected ManualRunner and moved clock; persistence uses temporary folders.
#include <doctest/doctest.h>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <share.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <app/agent_windows.h>
#include <nexus/engine.h>
#include <nexus/events.h>
#include <nexus/plan.h>
#include <nexus/session.h>

namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;

namespace {

std::string utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_file(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

fs::path canonical_path(const fs::path& path) {
  std::error_code error;
  const fs::path result = fs::canonical(path, error);
  return error ? path : result;
}

std::string canonical_utf8(const fs::path& path) { return utf8(canonical_path(path)); }

bool same_path_text(std::string a, std::string b) {
  for (char& c : a)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  for (char& c : b)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  while (a.find("\\\\") != std::string::npos) a.replace(a.find("\\\\"), 2, "/");
  while (b.find("\\\\") != std::string::npos) b.replace(b.find("\\\\"), 2, "/");
  return a == b;
}

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

// ---- model answers -------------------------------------------------------------------

json task(const std::string& id, const std::string& provider,
          const json& changes = json::object()) {
  json t = {{"id", id},
            {"title", "Title of " + id},
            {"role", "general"},
            {"provider", provider},
            {"depends_on", json::array()},
            {"access", "read"},
            {"paths", json::array()},
            {"reviews", json::array()},
            {"instructions", "Do " + id + "."}};
  t.update(changes);
  return t;
}

json writer(const std::string& id, const std::string& provider,
            const std::vector<std::string>& paths) {
  return task(id, provider, {{"access", "write"}, {"paths", paths}});
}

json reviewer(const std::string& id, const std::string& provider,
              const std::vector<std::string>& reviews) {
  return task(id, provider, {{"role", "reviewer"}, {"reviews", reviews}});
}

std::string plan_text(const std::vector<json>& tasks, const std::string& reply = "") {
  return json{{"reply", reply}, {"tasks", tasks}}.dump();
}

json steering_entry(const std::string& id, const std::string& ack,
                    const json& forward = json::array()) {
  return {{"id", id}, {"ack", ack}, {"forward", forward}};
}

json forward_entry(const std::string& to, const std::string& body) {
  return {{"to", to}, {"body", body}};
}

std::string plan_with_steering(const std::vector<json>& tasks, const json& steering,
                               const std::string& reply = "") {
  json p = {{"reply", reply}, {"tasks", tasks}, {"steering", steering}};
  return p.dump();
}

std::string report_text(const std::string& summary, const std::string& report,
                        const json& changes = json::object()) {
  json r = {{"status", "done"},
            {"summary", summary},
            {"report", report},
            {"files_changed", json::array()},
            {"messages", json::array()},
            {"verdict", "none"},
            {"findings", json::array()}};
  r.update(changes);
  return r.dump();
}

std::string report_with_steering(const std::string& summary, const std::string& report,
                                 const json& steering,
                                 const json& changes = json::object()) {
  json r = {{"status", "done"},
            {"summary", summary},
            {"report", report},
            {"files_changed", json::array()},
            {"messages", json::array()},
            {"verdict", "none"},
            {"findings", json::array()},
            {"steering", steering}};
  r.update(changes);
  return r.dump();
}

json finding(const std::string& about, const std::string& severity, const std::string& body) {
  return {{"task", about}, {"severity", severity}, {"body", body}};
}

// ---- a runner the test advances ------------------------------------------------------

struct AccountFeed {
  std::vector<AccountTelemetry> items;
};

struct ManualCall {
  std::uint64_t id = 0;
  TurnRequest request;
  bool ended = false;
};

struct RunnerSteer {
  std::uint64_t turn = 0;
  std::string id, text;
};

class ManualRunner final : public TurnRunner {
 public:
  using Offer = std::function<SteerOffer(std::uint64_t, std::string_view, std::string_view)>;

  explicit ManualRunner(AccountFeed* feed = nullptr) : account(feed) {}

  void start(std::uint64_t id, const TurnRequest& request) override {
    calls.push_back({id, request, false});
    ++active;
    max_active = std::max(max_active, active);
    TurnEvent session_event;
    session_event.turn = id;
    session_event.kind = TurnEventKind::session;
    session_event.ref = request.session.empty() ? "sess-" + std::to_string(id) : request.session;
    pending.push_back(session_event);
  }

  void cancel(std::uint64_t id) override {
    cancelled.insert(id);
    for (ManualCall& call : calls) {
      if (call.id != id || call.ended) continue;
      call.ended = true;
      --active;
      TurnEvent end;
      end.turn = id;
      end.kind = TurnEventKind::finished;
      end.outcome = TurnOutcome::cancelled;
      end.text = "Cancelled";
      pending.push_back(std::move(end));
    }
  }

  std::vector<TurnEvent> poll() override {
    std::vector<TurnEvent> out;
    out.swap(pending);
    return out;
  }

  SteerOffer steer(std::uint64_t turn, std::string_view id, std::string_view text) override {
    steers.push_back({turn, std::string(id), std::string(text)});
    return offer ? offer(turn, id, text) : SteerOffer::unsupported;
  }

  void refresh_account(std::string_view provider) override { refreshed.push_back(std::string(provider)); }

  std::vector<AccountTelemetry> poll_account() override {
    return account ? account->items : std::vector<AccountTelemetry>{};
  }

  void emit(std::uint64_t turn, TurnEvent event) {
    event.turn = turn;
    pending.push_back(std::move(event));
  }

  void accept(std::uint64_t turn, const std::string& id) {
    TurnEvent event;
    event.kind = TurnEventKind::steer_accepted;
    event.ref = id;
    emit(turn, std::move(event));
  }

  void retry(std::uint64_t turn, const std::string& id, const std::string& reason) {
    TurnEvent event;
    event.kind = TurnEventKind::steer_retry;
    event.ref = id;
    event.text = reason;
    emit(turn, std::move(event));
  }

  void uncertain(std::uint64_t turn, const std::string& id, const std::string& reason) {
    TurnEvent event;
    event.kind = TurnEventKind::steer_uncertain;
    event.ref = id;
    event.text = reason;
    emit(turn, std::move(event));
  }

  void tokens(std::uint64_t turn, std::optional<std::int64_t> in,
              std::optional<std::int64_t> out, bool final) {
    TurnEvent event;
    event.kind = TurnEventKind::tokens;
    event.tokens.input_tokens = in;
    event.tokens.output_tokens = out;
    event.tokens.final = final;
    emit(turn, std::move(event));
  }

  void usage(std::uint64_t turn, std::int64_t in, std::int64_t out, double cost = 0) {
    TurnEvent event;
    event.kind = TurnEventKind::usage;
    event.usage = Usage{in, out, cost};
    emit(turn, std::move(event));
  }

  void finish(std::uint64_t turn, TurnOutcome outcome, const std::string& result = {},
              const std::string& reason = {}) {
    for (ManualCall& call : calls) {
      if (call.id != turn || call.ended) continue;
      call.ended = true;
      --active;
    }
    TurnEvent event;
    event.kind = TurnEventKind::finished;
    event.outcome = outcome;
    event.result = result;
    event.text = reason;
    emit(turn, std::move(event));
  }

  const ManualCall* find(std::uint64_t id) const {
    for (const ManualCall& call : calls)
      if (call.id == id) return &call;
    return nullptr;
  }

  std::vector<std::uint64_t> ids(const std::string& agent, TurnPurpose purpose) const {
    std::vector<std::uint64_t> out;
    for (const ManualCall& call : calls)
      if (call.request.agent == agent && call.request.purpose == purpose) out.push_back(call.id);
    return out;
  }

  std::optional<std::uint64_t> active_call(const std::string& agent, TurnPurpose purpose) const {
    for (auto it = calls.rbegin(); it != calls.rend(); ++it)
      if (!it->ended && it->request.agent == agent && it->request.purpose == purpose)
        return it->id;
    return std::nullopt;
  }

  Offer offer;
  std::vector<ManualCall> calls;
  std::vector<RunnerSteer> steers;
  std::set<std::uint64_t> cancelled;
  std::vector<std::string> refreshed;
  AccountFeed* account = nullptr;
  std::vector<TurnEvent> pending;
  int active = 0;
  int max_active = 0;
};

// ---- engine rig ----------------------------------------------------------------------

struct Rig {
  std::int64_t now = 1'000'000;
  Limits limits;
  std::vector<ProviderStatus> providers;
  RunRequest request;
  ManualRunner runner;
  std::unique_ptr<Engine> engine;
  std::vector<Event> events;
  RunState state;
  std::map<std::string, std::vector<std::string>> paths;
  bool path_violation = false;

  Rig() {
    for (const auto& [id, label] : {std::pair{"claude", "Claude"},
                                    std::pair{"codex", "Codex"},
                                    std::pair{"deepseek", "DeepSeek"}}) {
      ProviderStatus provider;
      provider.id = id;
      provider.label = label;
      provider.available = true;
      providers.push_back(provider);
    }
    request.prompt = "Build the weather app.";
    request.workspace = "C:/work";
    request.lead_provider = "codex";
    EngineDeps deps;
    deps.runner = &runner;
    deps.now_ms = [this] { return now; };
    deps.role_text = [](std::string_view role) { return "ROLETEXT<" + std::string(role) + ">"; };
    engine = std::make_unique<Engine>(std::move(deps));
  }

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
    check_paths();
  }

  void check_paths() {
    for (std::size_t i = 0; i < runner.calls.size(); ++i) {
      const ManualCall& a = runner.calls[i];
      if (a.ended || a.request.access != Access::write) continue;
      const auto pa = paths.find(a.request.agent);
      if (pa == paths.end() || pa->second.empty()) continue;
      for (std::size_t j = i + 1; j < runner.calls.size(); ++j) {
        const ManualCall& b = runner.calls[j];
        if (b.ended || b.request.access != Access::write) continue;
        const auto pb = paths.find(b.request.agent);
        if (pb == paths.end() || pb->second.empty()) continue;
        if (paths_overlap(pa->second, pb->second)) path_violation = true;
      }
    }
  }

  bool run_until(const std::function<bool()>& reached, int ticks = 2000) {
    for (int i = 0; i < ticks; ++i) {
      if (reached()) return true;
      tick();
    }
    return reached();
  }

  bool finished() const {
    return !events.empty() && events.back().kind == EventKind::run_finished;
  }

  std::optional<std::uint64_t> call_id(const std::string& agent, TurnPurpose purpose,
                                       int nth = -1) const {
    const auto ids = runner.ids(agent, purpose);
    if (ids.empty()) return std::nullopt;
    if (nth < 0) return ids.back();
    if (static_cast<std::size_t>(nth) >= ids.size()) return std::nullopt;
    return ids[static_cast<std::size_t>(nth)];
  }

  std::optional<std::uint64_t> active_call(const std::string& agent, TurnPurpose purpose) const {
    return runner.active_call(agent, purpose);
  }

  int count(EventKind kind) const {
    return static_cast<int>(
        std::count_if(events.begin(), events.end(), [&](const Event& e) { return e.kind == kind; }));
  }

  int count_steer(EventKind kind, const std::string& id) const {
    return static_cast<int>(std::count_if(events.begin(), events.end(), [&](const Event& e) {
      return e.kind == kind && e.ref == id;
    }));
  }

  const SteeringEntry* steering(const std::string& id) const {
    for (const SteeringEntry& entry : state.steering)
      if (entry.id == id) return &entry;
    return nullptr;
  }

  std::string event_text(EventKind kind, const std::string& ref = {}) const {
    for (const Event& event : events)
      if (event.kind == kind && (ref.empty() || event.ref == ref)) return event.text;
    return {};
  }

  void finish(std::uint64_t id, const std::string& result = {},
              TurnOutcome outcome = TurnOutcome::ok) {
    runner.finish(id, outcome, result);
  }

  const std::string& prompt_of(std::uint64_t id) const {
    static const std::string empty;
    const ManualCall* call = runner.find(id);
    return call ? call->request.prompt : empty;
  }
};

}  // namespace

// ---- engine steering -----------------------------------------------------------------

TEST_CASE("Engine steering: Codex plan accepts ordered ids, acks, forwards once and flags unacked") {
  Rig rig;
  rig.runner.offer = [](std::uint64_t, std::string_view, std::string_view) {
    return SteerOffer::submitted;
  };
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);
  const json plan_schema_json =
      json::parse(rig.runner.find(plan_id)->request.schema, nullptr, false);
  REQUIRE(plan_schema_json.is_object());
  CHECK(has(rig.runner.find(plan_id)->request.prompt, "steering"));

  std::string s1, s2, error;
  CHECK(rig.engine->steer("Use CMake", s1, error));
  CHECK_FALSE(s1.empty());
  CHECK(error.empty());
  REQUIRE(rig.run_until([&] { return rig.runner.steers.size() == 1; }));
  CHECK(rig.runner.steers[0].turn == plan_id);
  CHECK(rig.runner.steers[0].id == s1);
  CHECK(rig.runner.steers[0].text == "[Nexus steering " + s1 + "]\nUse CMake");

  CHECK(rig.engine->steer("Keep logs", s2, error));
  REQUIRE_FALSE(s2.empty());
  rig.tick();
  CHECK(rig.runner.steers.size() == 1);  // one unresolved offer at a time

  rig.runner.accept(plan_id, s1);
  REQUIRE(rig.run_until([&] { return rig.runner.steers.size() == 2; }));
  CHECK(rig.runner.steers[1].turn == plan_id);
  CHECK(rig.runner.steers[1].id == s2);
  CHECK(rig.runner.steers[1].text == "[Nexus steering " + s2 + "]\nKeep logs");
  rig.runner.accept(plan_id, s2);
  rig.tick();

  rig.finish(plan_id,
             plan_with_steering({writer("t1", "claude", {"src/a.txt"})},
                                json::array({steering_entry(
                                    s1, "Using CMake",
                                    json::array({forward_entry("t1", "Use CMake")}))})));
  REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));

  CHECK(rig.count(EventKind::run_started) == 1);
  CHECK(rig.runner.cancelled.empty());
  CHECK(rig.runner.ids("lead", TurnPurpose::plan).size() == 1);

  const SteeringEntry* first = rig.steering(s1);
  const SteeringEntry* second = rig.steering(s2);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK(first->state == SteeringState::acknowledged);
  CHECK(first->body == "Use CMake");
  CHECK(second->state == SteeringState::unacknowledged);
  CHECK(second->body == "Keep logs");
  CHECK(rig.count_steer(EventKind::steering_acknowledged, s1) == 1);
  CHECK(rig.event_text(EventKind::steering_acknowledged, s1) == "Using CMake");
  CHECK(rig.count_steer(EventKind::steering_unacknowledged, s2) == 1);
  CHECK(rig.event_text(EventKind::steering_unacknowledged, s2) == "Lead did not acknowledge");

  int forwarded = 0;
  for (const MessageState& message : rig.state.messages) {
    if (message.message.steering_id == s1) {
      ++forwarded;
      CHECK(message.message.from == "lead");
      CHECK(message.message.to == "t1");
      CHECK(message.message.kind == MessageKind::info);
      CHECK(has(message.message.body, "Use CMake"));
      CHECK(message.state == MessageState::State::delivered);
    }
  }
  CHECK(forwarded == 1);

  const std::uint64_t work_id = *rig.call_id("t1", TurnPurpose::work);
  CHECK(has(rig.prompt_of(work_id), "Use CMake"));
  const json work_schema =
      json::parse(rig.runner.find(work_id)->request.schema, nullptr, false);
  REQUIRE(work_schema.is_object());
  CHECK_FALSE(work_schema.value("properties", json::object()).contains("steering"));

  rig.finish(work_id, report_text("done", "All good"));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::summary), report_text("done", "Finished"));
  REQUIRE(rig.run_until([&] { return rig.finished(); }));
  CHECK(rig.state.status == RunStatus::done);
}

TEST_CASE("Engine steering: plan returns with queued input, defers plan and resumes read-only") {
  for (const std::string provider : {"claude", "codex"}) {
    CAPTURE(provider);
    Rig rig;
    rig.request.lead_provider = provider;
    // The default offer is unsupported, which is what Claude and an exec fallback do.
    rig.runner.offer = [](std::uint64_t, std::string_view, std::string_view) {
      return SteerOffer::unsupported;
    };
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t first = *rig.call_id("lead", TurnPurpose::plan);

    std::string id, error;
    CHECK(rig.engine->steer("Skip tasks", id, error));
    REQUIRE_FALSE(id.empty());
    rig.tick();

    rig.finish(first, plan_text({task("t1", "claude")}));
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::plan).size() >= 2 ||
             rig.runner.ids("lead", TurnPurpose::repair).size() >= 1;
    }));
    CHECK(rig.runner.ids("t1", TurnPurpose::work).empty());
    CHECK(rig.state.agents.size() == 1);

    const auto second_or = rig.call_id("lead", TurnPurpose::plan).has_value() &&
                                   *rig.call_id("lead", TurnPurpose::plan) != first
                               ? rig.call_id("lead", TurnPurpose::plan)
                               : rig.call_id("lead", TurnPurpose::repair);
    REQUIRE(second_or.has_value());
    const std::uint64_t second = *second_or;
    const ManualCall* call = rig.runner.find(second);
    REQUIRE(call != nullptr);
    CHECK(call->request.access == Access::read);
    CHECK(call->request.session == "sess-" + std::to_string(first));
    const json schema = json::parse(call->request.schema, nullptr, false);
    REQUIRE(schema.is_object());
    CHECK(schema.value("properties", json::object()).contains("tasks"));
    CHECK(has(call->request.prompt, "[Nexus steering " + id + "]\nSkip tasks"));

    const SteeringEntry* entry = rig.steering(id);
    REQUIRE(entry != nullptr);
    CHECK(entry->state == SteeringState::delivered);
    CHECK(entry->body == "Skip tasks");
    CHECK(rig.count_steer(EventKind::steering_delivered, id) >= 1);

    rig.finish(second, plan_text({}, "No tasks needed"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.plan.reply == "No tasks needed");
    CHECK(rig.state.summary == "No tasks needed");
    CHECK(rig.state.status == RunStatus::done);
    CHECK(rig.count(EventKind::run_started) == 1);
    CHECK(rig.runner.cancelled.empty());
  }
}

TEST_CASE("Engine steering: retry keeps the id queued; uncertainty is never resent") {
  SUBCASE("definitive rejection at the plan race is delivered at the boundary") {
    Rig rig;
    int offers = 0;
    rig.runner.offer = [&](std::uint64_t, std::string_view, std::string_view) {
      return offers++ == 0 ? SteerOffer::submitted : SteerOffer::not_ready;
    };
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);
    std::string id, error;
    REQUIRE(rig.engine->steer("Use CMake", id, error));
    REQUIRE(rig.run_until([&] { return rig.runner.steers.size() == 1; }));
    rig.runner.retry(plan_id, id, "stale turn id");
    rig.tick();
    const SteeringEntry* queued = rig.steering(id);
    REQUIRE(queued != nullptr);
    CHECK(queued->state == SteeringState::queued);
    CHECK(queued->body == "Use CMake");
    CHECK(rig.count_steer(EventKind::steering_dropped, id) == 0);
    CHECK(rig.count_steer(EventKind::steering_uncertain, id) == 0);

    rig.finish(plan_id, plan_text({task("t1", "claude")}));
    REQUIRE(rig.run_until([&] {
      const auto ids = rig.runner.ids("lead", TurnPurpose::plan);
      return ids.size() >= 2 || rig.runner.ids("lead", TurnPurpose::repair).size() >= 1;
    }));
    const auto plans = rig.runner.ids("lead", TurnPurpose::plan);
    const auto repairs = rig.runner.ids("lead", TurnPurpose::repair);
    std::optional<std::uint64_t> next;
    if (plans.size() >= 2) next = plans[1];
    else if (!repairs.empty()) next = repairs[0];
    REQUIRE(next.has_value());
    CHECK(has(rig.prompt_of(*next), "[Nexus steering " + id + "]\nUse CMake"));
    rig.finish(*next, plan_text({}, "No tasks needed"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.status == RunStatus::done);
  }

  SUBCASE("a lost acknowledgment is uncertain and the id is not sent again") {
    Rig rig;
    rig.runner.offer = [](std::uint64_t, std::string_view, std::string_view) {
      return SteerOffer::submitted;
    };
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);
    std::string id, error;
    REQUIRE(rig.engine->steer("Use CMake", id, error));
    REQUIRE(rig.run_until([&] { return rig.runner.steers.size() == 1; }));
    rig.runner.uncertain(plan_id, id, "connection lost");
    rig.tick();
    const SteeringEntry* entry = rig.steering(id);
    REQUIRE(entry != nullptr);
    CHECK(entry->state == SteeringState::uncertain);
    CHECK(entry->body == "Use CMake");
    CHECK(rig.count_steer(EventKind::steering_uncertain, id) == 1);

    rig.finish(plan_id, plan_text({}, "No tasks needed"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.plan.reply == "No tasks needed");
    CHECK(rig.state.status == RunStatus::done);
    CHECK(rig.runner.steers.size() == 1);
    CHECK(rig.runner.ids("lead", TurnPurpose::plan).size() == 1);
    for (const ManualCall& call : rig.runner.calls)
      CHECK_FALSE(has(call.request.prompt, "[Nexus steering " + id + "]"));
  }
}

TEST_CASE("Engine steer validation: inactive, blank, oversized, multiline and the queue limit") {
  Rig idle;
  std::string id, error;
  CHECK_FALSE(idle.engine->steer("hello", id, error));
  CHECK(id.empty());
  CHECK(error == "No active run");

  Rig rig;
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);

  id = "keep";
  CHECK_FALSE(rig.engine->steer("   \n\t", id, error));
  CHECK(id.empty());
  CHECK(error == "The steering message is empty");

  id = "keep";
  CHECK_FALSE(rig.engine->steer(std::string(16'385, 'a'), id, error));
  CHECK(id.empty());
  CHECK(error == "Steering message exceeds 16384 bytes");

  id.clear();
  error.clear();
  CHECK(rig.engine->steer("line one\nline two", id, error));
  REQUIRE_FALSE(id.empty());
  CHECK(error.empty());
  rig.tick();
  const SteeringEntry* entry = rig.steering(id);
  REQUIRE(entry != nullptr);
  CHECK(entry->body == "line one\nline two");
  CHECK(rig.event_text(EventKind::steering_queued, id) == "line one\nline two");
  rig.finish(plan_id, plan_text({task("t1", "claude")}));
  REQUIRE(rig.run_until([&] {
    return rig.runner.ids("lead", TurnPurpose::plan).size() >= 2 ||
           !rig.runner.ids("lead", TurnPurpose::repair).empty();
  }));
  const auto next_plans = rig.runner.ids("lead", TurnPurpose::plan);
  const std::uint64_t second =
      next_plans.size() >= 2 ? next_plans[1] : rig.runner.ids("lead", TurnPurpose::repair)[0];
  CHECK(has(rig.prompt_of(second), "[Nexus steering " + id + "]\nline one\nline two"));
  rig.finish(second, plan_text({}, "Done"));
  REQUIRE(rig.run_until([&] { return rig.finished(); }));

  Rig full;
  REQUIRE(full.start());
  REQUIRE(full.run_until([&] { return full.call_id("lead", TurnPurpose::plan).has_value(); }));
  for (int i = 0; i < 32; ++i) {
    std::string queued_id, queued_error;
    CAPTURE(i);
    CHECK(full.engine->steer("message " + std::to_string(i), queued_id, queued_error));
    CHECK_FALSE(queued_id.empty());
    CHECK(queued_error.empty());
  }
  std::string rejected = "keep";
  CHECK_FALSE(full.engine->steer("one too many", rejected, error));
  CHECK(rejected.empty());
  CHECK(error == "Too many steering messages queued");
}

TEST_CASE("Engine steering: saturation schedules a read-only steer turn and forwards once") {
  Rig rig;
  rig.limits.max_parallel = 2;
  rig.paths["t1"] = {"src/a.txt"};
  rig.paths["t2"] = {"src/b.txt"};
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);
  rig.finish(plan_id,
             plan_text({writer("t1", "claude", {"src/a.txt"}),
                        writer("t2", "deepseek", {"src/b.txt"}), task("t3", "claude")}));
  REQUIRE(rig.run_until([&] {
    return rig.call_id("t1", TurnPurpose::work).has_value() &&
           rig.call_id("t2", TurnPurpose::work).has_value();
  }));
  CHECK(rig.runner.ids("t3", TurnPurpose::work).empty());

  std::string s1, error;
  REQUIRE(rig.engine->steer("Use Debug", s1, error));
  rig.tick();
  CHECK_FALSE(rig.call_id("lead", TurnPurpose::steer).has_value());

  const std::uint64_t t1_work = *rig.call_id("t1", TurnPurpose::work);
  const std::uint64_t t2_work = *rig.call_id("t2", TurnPurpose::work);
  rig.finish(t1_work, report_text("done", "t1 finished"));
  REQUIRE(rig.run_until([&] {
    return rig.call_id("lead", TurnPurpose::steer).has_value();
  }));
  CHECK_FALSE(rig.runner.find(t2_work)->ended);
  CHECK(rig.runner.ids("t3", TurnPurpose::work).empty());
  const std::uint64_t steer_id = *rig.call_id("lead", TurnPurpose::steer);
  const ManualCall* steer_call = rig.runner.find(steer_id);
  REQUIRE(steer_call != nullptr);
  CHECK(steer_call->request.agent == "lead");
  CHECK(steer_call->request.access == Access::read);
  CHECK(steer_call->request.session == "sess-" + std::to_string(plan_id));
  CHECK(has(rig.prompt_of(steer_id), "[Nexus steering " + s1 + "]\nUse Debug"));
  const json steer_schema = json::parse(steer_call->request.schema, nullptr, false);
  REQUIRE(steer_schema.is_object());
  CHECK(steer_schema.value("properties", json::object()).contains("steering"));

  rig.finish(steer_id,
             report_with_steering(
                 "Steered", "Handled",
                 json::array({steering_entry(
                     s1, "Using Debug",
                     json::array({forward_entry("t3", "Use Debug"),
                                  forward_entry("t1", "late note")}))})));
  REQUIRE(rig.run_until([&] { return rig.call_id("t3", TurnPurpose::work).has_value(); }));
  const std::uint64_t t3_work = *rig.call_id("t3", TurnPurpose::work);
  CHECK(has(rig.prompt_of(t3_work), "Use Debug"));

  int to_t3 = 0;
  for (const MessageState& message : rig.state.messages) {
    if (message.message.to == "t3" && message.message.steering_id == s1) {
      ++to_t3;
      CHECK(message.message.from == "lead");
      CHECK(message.message.kind == MessageKind::info);
      CHECK(message.message.body == "Use Debug");
      CHECK(message.state == MessageState::State::delivered);
    }
  }
  CHECK(to_t3 == 1);

  const MessageState* late = nullptr;
  for (const MessageState& message : rig.state.messages)
    if (message.message.to == "t1" && message.message.body == "late note") late = &message;
  REQUIRE(late != nullptr);
  CHECK(late->state == MessageState::State::dropped);
  CHECK(late->reason == "Recipient has finished");

  CHECK(rig.runner.max_active <= 2);
  CHECK_FALSE(rig.path_violation);
  CHECK(rig.steering(s1)->state == SteeringState::acknowledged);
  CHECK(rig.count_steer(EventKind::steering_delivered, s1) >= 1);

  rig.finish(t2_work, report_text("done", "t2 finished"));
  rig.finish(t3_work, report_text("done", "t3 finished"));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::summary), report_text("done", "All done"));
  REQUIRE(rig.run_until([&] { return rig.finished(); }));
  CHECK(rig.state.status == RunStatus::done);
  CHECK(rig.count(EventKind::run_started) == 1);
  CHECK(rig.runner.cancelled.empty());
}

TEST_CASE("Engine steering: overlapping writers never run together with a steer turn") {
  Rig rig;
  rig.limits.max_parallel = 2;
  rig.paths["a"] = {"src/same"};
  rig.paths["b"] = {"src/same"};
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::plan),
             plan_text({writer("a", "claude", {"src/same"}),
                        writer("b", "claude", {"src/same"}), task("c", "claude")}));
  REQUIRE(rig.run_until([&] { return rig.call_id("a", TurnPurpose::work).has_value(); }));
  rig.tick();
  CHECK_FALSE(rig.call_id("b", TurnPurpose::work).has_value());
  CHECK_FALSE(rig.path_violation);
  std::string id, error;
  REQUIRE(rig.engine->steer("Check the lock", id, error));
  rig.tick();
  CHECK_FALSE(rig.path_violation);
  rig.finish(*rig.call_id("a", TurnPurpose::work), report_text("done", "a done"));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::steer).has_value(); }));
  CHECK_FALSE(rig.call_id("b", TurnPurpose::work).has_value());
  const std::uint64_t steer_id = *rig.call_id("lead", TurnPurpose::steer);
  rig.finish(steer_id,
             report_with_steering("Steered", "Handled",
                                  json::array({steering_entry(id, "Noted")})));
  REQUIRE(rig.run_until([&] { return rig.call_id("b", TurnPurpose::work).has_value(); }));
  CHECK_FALSE(rig.path_violation);
  CHECK(rig.runner.max_active <= 2);
}

TEST_CASE("Engine steering: a forward to a waiting agent is delivered in its continue turn") {
  Rig rig;
  rig.limits.max_parallel = 2;
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::plan),
             plan_text({task("t2", "claude"), task("t3", "claude")}));
  REQUIRE(rig.run_until([&] {
    return rig.call_id("t2", TurnPurpose::work).has_value() &&
           rig.call_id("t3", TurnPurpose::work).has_value();
  }));
  const std::uint64_t t2_work = *rig.call_id("t2", TurnPurpose::work);
  const std::uint64_t t3_work = *rig.call_id("t3", TurnPurpose::work);
  const json question = {{"to", "t3"}, {"kind", "question"}, {"body", "Which colour?"}};
  rig.finish(t2_work,
             report_text("waiting", "Question",
                         {{"status", "waiting"}, {"messages", json::array({question})}}));
  rig.tick();

  std::string s1, error;
  REQUIRE(rig.engine->steer("Forwarded note", s1, error));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::steer).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::steer),
             report_with_steering(
                 "Steered", "Handled",
                 json::array({steering_entry(
                     s1, "Noted", json::array({forward_entry("t2", "Forwarded note")}))})));
  rig.tick();

  rig.finish(t3_work, report_text("done", "Worked"));
  REQUIRE(rig.run_until([&] { return rig.call_id("t3", TurnPurpose::reply).has_value(); }));
  rig.finish(*rig.call_id("t3", TurnPurpose::reply), report_text("Blue", "Blue"));
  REQUIRE(rig.run_until([&] { return rig.call_id("t2", TurnPurpose::continue_).has_value(); }));
  const std::uint64_t cont = *rig.call_id("t2", TurnPurpose::continue_);
  CHECK(has(rig.prompt_of(cont), "Forwarded note"));
  CHECK(has(rig.prompt_of(cont), "Blue"));

  const MessageState* forwarded = nullptr;
  for (const MessageState& message : rig.state.messages)
    if (message.message.to == "t2" && message.message.steering_id == s1) forwarded = &message;
  REQUIRE(forwarded != nullptr);
  CHECK(forwarded->state == MessageState::State::delivered);
}

TEST_CASE("Engine steering: a reviewer blocker through fix and review keeps its precedence") {
  Rig rig;
  rig.limits.max_parallel = 2;
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::plan),
             plan_text({writer("t1", "claude", {"src/a.txt"}),
                        reviewer("r1", "codex", {"t1"})}));
  REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));

  std::string s1, error;
  REQUIRE(rig.engine->steer("Keep focus", s1, error));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::steer).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::steer),
             report_with_steering(
                 "Steered", "Handled",
                 json::array({steering_entry(
                     s1, "Noted",
                     json::array({forward_entry("t1", "Keep scope"),
                                  forward_entry("r1", "Review carefully")}))})));
  rig.tick();

  rig.finish(*rig.call_id("t1", TurnPurpose::work), report_text("done", "Initial"));
  // The author finished, so mail still pending for it is dropped, not carried into a fix.
  REQUIRE(rig.run_until([&] { return rig.call_id("r1", TurnPurpose::work).has_value(); }));
  const MessageState* dropped = nullptr;
  for (const MessageState& message : rig.state.messages)
    if (message.message.to == "t1" && message.message.body == "Keep scope") dropped = &message;
  REQUIRE(dropped != nullptr);
  CHECK(dropped->state == MessageState::State::dropped);
  CHECK(dropped->reason == "Recipient has finished");

  const std::uint64_t r1_work = *rig.call_id("r1", TurnPurpose::work);
  CHECK(has(rig.prompt_of(r1_work), "Review carefully"));
  rig.finish(r1_work,
             report_text("done", "Review",
                         {{"verdict", "changes_requested"},
                          {"findings", json::array({finding("t1", "blocker", "Fix it")})}}));
  REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::fix).has_value(); }));
  const std::uint64_t fix = *rig.call_id("t1", TurnPurpose::fix);
  CHECK_FALSE(has(rig.prompt_of(fix), "Keep scope"));
  CHECK(has(rig.prompt_of(fix), "Fix it"));
  rig.finish(fix, report_text("done", "Fixed"));
  REQUIRE(rig.run_until([&] { return rig.call_id("r1", TurnPurpose::review).has_value(); }));
  const std::uint64_t review = *rig.call_id("r1", TurnPurpose::review);
  rig.finish(review, report_text("done", "Review", {{"verdict", "approved"}}));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::summary), report_text("done", "Done"));
  REQUIRE(rig.run_until([&] { return rig.finished(); }));

  CHECK(rig.runner.ids("t1", TurnPurpose::work).size() == 1);
  CHECK(rig.runner.ids("t1", TurnPurpose::fix).size() == 1);
  CHECK(rig.runner.ids("r1", TurnPurpose::work).size() == 1);
  CHECK(rig.runner.ids("r1", TurnPurpose::review).size() == 1);
  CHECK(rig.state.status == RunStatus::done);
  CHECK(rig.runner.cancelled.empty());
}

TEST_CASE("Engine steering: summary resumes with queued input and completion/cancel races") {
  const auto reach_summary = [](Rig& rig) {
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    rig.finish(*rig.call_id("lead", TurnPurpose::plan), plan_text({task("t1", "claude")}));
    REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));
    rig.finish(*rig.call_id("t1", TurnPurpose::work), report_text("done", "One done"));
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
  };

  SUBCASE("a summary with queued steering is replaced, never doubled") {
    Rig rig;
    rig.request.lead_provider = "claude";
    reach_summary(rig);
    std::string s1, error;
    REQUIRE(rig.engine->steer("Include failed checks", s1, error));
    rig.tick();
    const std::uint64_t old_summary = *rig.call_id("lead", TurnPurpose::summary);
    const std::string lead_session = rig.runner.find(old_summary)->request.session;
    REQUIRE_FALSE(lead_session.empty());
    rig.finish(old_summary, report_text("sum", "old"));
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::summary).size() == 2;
    }));
    CHECK_FALSE(rig.finished());
    const std::uint64_t new_summary = rig.runner.ids("lead", TurnPurpose::summary)[1];
    CHECK(has(rig.prompt_of(new_summary),
              "[Nexus steering " + s1 + "]\nInclude failed checks"));
    CHECK(rig.runner.find(new_summary)->request.access == Access::read);
    CHECK(rig.runner.find(new_summary)->request.session == lead_session);

    rig.finish(new_summary, report_text("sum", "new"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.summary == "new");
    CHECK(rig.count(EventKind::run_finished) == 1);
    CHECK(rig.runner.ids("lead", TurnPurpose::summary).size() == 2);

    std::string after_id = "keep";
    std::string after_error;
    CHECK_FALSE(rig.engine->steer("After the end", after_id, after_error));
    CHECK(after_id.empty());
    CHECK(after_error == "No active run");
    CHECK_FALSE(rig.engine->active());
  }

  SUBCASE("a steer before the terminal pump is accepted and resolved in the summary path") {
    Rig rig;
    rig.request.lead_provider = "claude";
    reach_summary(rig);
    const std::uint64_t old_summary = *rig.call_id("lead", TurnPurpose::summary);
    rig.runner.finish(old_summary, TurnOutcome::ok, report_text("sum", "old"));
    std::string s1, error;
    CHECK(rig.engine->steer("Late addition", s1, error));
    REQUIRE_FALSE(s1.empty());
    CHECK(error.empty());
    rig.tick();
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::summary).size() == 2;
    }));
    const std::uint64_t new_summary = rig.runner.ids("lead", TurnPurpose::summary)[1];
    CHECK(has(rig.prompt_of(new_summary), "[Nexus steering " + s1 + "]\nLate addition"));
    rig.finish(new_summary, report_text("sum", "final"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.summary == "final");
    CHECK(rig.count(EventKind::run_finished) == 1);
  }

  SUBCASE("cancel makes steer say Run is stopping and drops queued ids before the end") {
    Rig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    std::string s1, error;
    REQUIRE(rig.engine->steer("Still queued", s1, error));
    rig.tick();
    rig.engine->cancel();
    std::string rejected = "keep";
    CHECK_FALSE(rig.engine->steer("Another", rejected, error));
    CHECK(rejected.empty());
    CHECK(error == "Run is stopping");
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    const SteeringEntry* entry = rig.steering(s1);
    REQUIRE(entry != nullptr);
    CHECK(entry->state == SteeringState::dropped);
    CHECK(entry->detail == "Run cancelled");
    CHECK(entry->body == "Still queued");
    CHECK(rig.event_text(EventKind::steering_dropped, s1) == "Run cancelled");
    CHECK(rig.events.back().kind == EventKind::run_finished);
    CHECK(rig.count(EventKind::run_finished) == 1);
    const auto dropped_at =
        std::find_if(rig.events.begin(), rig.events.end(), [&](const Event& event) {
          return event.kind == EventKind::steering_dropped && event.ref == s1;
        });
    REQUIRE(dropped_at != rig.events.end());
    CHECK(std::distance(dropped_at, rig.events.end()) >= 2);
    CHECK(rig.events.back().kind == EventKind::run_finished);
    rig.tick();
    CHECK(rig.events.back().kind == EventKind::run_finished);
    rejected = "keep";
    CHECK_FALSE(rig.engine->steer("After", rejected, error));
    CHECK(error == "No active run");
  }
}

TEST_CASE("Engine steering: lead failover carries definite undelivered ids and acknowledged context") {
  SUBCASE("a definite miss reaches the replacement lead with the same id") {
    Rig rig;
    rig.request.lead_provider = "claude";
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t first = *rig.call_id("lead", TurnPurpose::plan);
    std::string s1, error;
    REQUIRE(rig.engine->steer("Use CMake", s1, error));
    rig.tick();
    rig.runner.finish(first, TurnOutcome::limited, "", "Usage limit reached");
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::plan).size() == 2;
    }));
    const std::uint64_t second = rig.runner.ids("lead", TurnPurpose::plan)[1];
    const ManualCall* call = rig.runner.find(second);
    REQUIRE(call != nullptr);
    CHECK(call->request.provider == "codex");
    CHECK(has(rig.prompt_of(second), "[Nexus steering " + s1 + "]\nUse CMake"));
    REQUIRE(rig.state.steering.size() == 1);
    CHECK(rig.state.steering[0].id == s1);
    CHECK(rig.state.steering[0].state == SteeringState::delivered);
    CHECK(rig.state.steering[0].body == "Use CMake");
    CHECK(rig.state.steering[0].provider == "codex");
    rig.finish(second, plan_text({}, "Moved answer"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.status == RunStatus::done);
  }

  SUBCASE("an acknowledged item is context only after the lead moves") {
    Rig rig;
    rig.request.lead_provider = "codex";
    rig.runner.offer = [](std::uint64_t, std::string_view, std::string_view) {
      return SteerOffer::submitted;
    };
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);
    std::string s1, error;
    REQUIRE(rig.engine->steer("Use tabs", s1, error));
    REQUIRE(rig.run_until([&] { return rig.runner.steers.size() == 1; }));
    rig.runner.accept(plan_id, s1);
    rig.tick();
    rig.finish(plan_id,
               plan_with_steering({task("t1", "claude")},
                                  json::array({steering_entry(s1, "Using tabs")})));
    REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));
    rig.finish(*rig.call_id("t1", TurnPurpose::work), report_text("done", "One"));
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
    const std::uint64_t first_summary = *rig.call_id("lead", TurnPurpose::summary);
    rig.runner.finish(first_summary, TurnOutcome::limited, "", "Usage limit reached");
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::summary).size() == 2;
    }));
    const std::uint64_t second_summary = rig.runner.ids("lead", TurnPurpose::summary)[1];
    CHECK(rig.runner.find(second_summary)->request.provider != "codex");
    CHECK(has(rig.prompt_of(second_summary), "Use tabs"));
    CHECK(rig.steering(s1)->state == SteeringState::acknowledged);
    CHECK(rig.count_steer(EventKind::steering_delivered, s1) == 1);
    CHECK(rig.count_steer(EventKind::steering_acknowledged, s1) == 1);
    rig.finish(second_summary, report_text("done", "Final"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.status == RunStatus::done);
    CHECK(rig.count(EventKind::run_started) == 1);
  }
}

TEST_CASE("Engine reports: every full report is kept in order through a blocker and fix") {
  Rig rig;
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::plan),
             plan_text({writer("t1", "claude", {"src/a.txt"}),
                        reviewer("r1", "codex", {"t1"})}));
  REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));
  const std::uint64_t t1_work = *rig.call_id("t1", TurnPurpose::work);
  rig.finish(t1_work, report_text("Initial", "Initial full report"));
  REQUIRE(rig.run_until([&] { return rig.call_id("r1", TurnPurpose::work).has_value(); }));
  const AgentState& t1 = *rig.state.agent("t1");
  REQUIRE(t1.reports.size() == 1);
  CHECK(t1.reports[0].report.report == "Initial full report");
  CHECK(t1.reports[0].turn == t1_work);
  CHECK(t1.reports[0].provider == "claude");
  CHECK(rig.count(EventKind::agent_report) >= 1);

  const std::uint64_t review1 = *rig.call_id("r1", TurnPurpose::work);
  rig.finish(review1,
             report_text("Review", "Blocked",
                         {{"verdict", "changes_requested"},
                          {"findings", json::array({finding("t1", "blocker", "Fix it")})}}));
  REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::fix).has_value(); }));
  // Immediately after reactivation and before the fix, the first report remains visible.
  REQUIRE(rig.state.agent("t1")->reports.size() == 1);
  CHECK(rig.state.agent("t1")->reports[0].report.report == "Initial full report");
  REQUIRE(rig.state.agent("r1")->reports.size() == 1);
  CHECK(rig.state.agent("r1")->reports[0].report.verdict == Verdict::changes_requested);
  CHECK(rig.state.agent("r1")->reports[0].report.findings.size() == 1);

  const std::uint64_t fix = *rig.call_id("t1", TurnPurpose::fix);
  rig.finish(fix, report_text("Fixed", "Full fix report"));
  REQUIRE(rig.run_until([&] { return rig.call_id("r1", TurnPurpose::review).has_value(); }));
  const std::uint64_t review2 = *rig.call_id("r1", TurnPurpose::review);
  rig.finish(review2, report_text("Approved", "Passed", {{"verdict", "approved"}}));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::summary), report_text("done", "All done"));
  REQUIRE(rig.run_until([&] { return rig.finished(); }));

  REQUIRE(rig.state.agent("t1")->reports.size() == 2);
  CHECK(rig.state.agent("t1")->reports[0].report.report == "Initial full report");
  CHECK(rig.state.agent("t1")->reports[1].report.report == "Full fix report");
  CHECK(rig.state.agent("t1")->reports[1].turn == fix);
  REQUIRE(rig.state.agent("r1")->reports.size() == 2);
  CHECK(rig.state.agent("r1")->reports[0].report.verdict == Verdict::changes_requested);
  CHECK(rig.state.agent("r1")->reports[1].report.verdict == Verdict::approved);
}

TEST_CASE("Engine reports: a waiting task result is stored with its full report") {
  Rig rig;
  REQUIRE(rig.start());
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::plan), plan_text({task("t2", "claude")}));
  REQUIRE(rig.run_until([&] { return rig.call_id("t2", TurnPurpose::work).has_value(); }));
  const json question = {{"to", "lead"}, {"kind", "question"}, {"body", "Which colour?"}};
  rig.finish(*rig.call_id("t2", TurnPurpose::work),
             report_text("Waiting", "Waiting report",
                         {{"status", "waiting"}, {"messages", json::array({question})}}));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::reply).has_value(); }));
  REQUIRE(rig.state.agent("t2")->reports.size() == 1);
  CHECK(rig.state.agent("t2")->reports[0].report.status == ReportStatus::waiting);
  CHECK(rig.state.agent("t2")->reports[0].report.report == "Waiting report");
  CHECK(rig.state.agent("t2")->reports[0].report.messages.size() == 1);
  const json answer = {{"to", "t2"}, {"kind", "answer"}, {"body", "Blue"}};
  rig.finish(*rig.call_id("lead", TurnPurpose::reply),
             report_text("Answer", "Blue", {{"messages", json::array({answer})}}));
  REQUIRE(rig.run_until([&] { return rig.call_id("t2", TurnPurpose::continue_).has_value(); }));
  rig.finish(*rig.call_id("t2", TurnPurpose::continue_), report_text("Finished", "Done"));
  REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
  rig.finish(*rig.call_id("lead", TurnPurpose::summary), report_text("done", "All done"));
  REQUIRE(rig.run_until([&] { return rig.finished(); }));
}

TEST_CASE("Engine steering extension: malformed lead payloads get one repair; missing target drops") {
  const std::vector<json> malformed = {
      json::array({json{{"id", "s1"}, {"ack", ""}, {"forward", json::array()}}}),
      json::array({json{{"id", "s1"}, {"ack", "ok"}, {"forward", json::array()}, {"extra", 1}}}),
      json::array({json{{"id", "s1"},
                        {"ack", "ok"},
                        {"forward", json::array({forward_entry("t1", "   ")})}}}),
  };
  for (const json& steering : malformed) {
    CAPTURE(steering.dump());
    Rig rig;
    rig.request.lead_provider = "codex";
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t first = *rig.call_id("lead", TurnPurpose::plan);
    rig.finish(first, plan_with_steering({}, steering, "bad"));
    REQUIRE(rig.run_until([&] {
      return rig.runner.calls.size() >= 2 && rig.runner.calls.back().request.agent == "lead";
    }));
    CHECK(rig.state.agents.size() == 1);
    CHECK_FALSE(rig.finished());
    const std::uint64_t repair = rig.runner.calls.back().id;
    rig.finish(repair, plan_text({}, "Repaired"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.status == RunStatus::done);
    CHECK(rig.state.summary == "Repaired");
    CHECK(rig.runner.calls.size() == 2);
    CHECK(rig.count(EventKind::run_started) == 1);
  }

  SUBCASE("a malformed lead report extension also gets one repair") {
    Rig rig;
    rig.request.lead_provider = "codex";
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    rig.finish(*rig.call_id("lead", TurnPurpose::plan), plan_text({task("t1", "claude")}));
    REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));
    rig.finish(*rig.call_id("t1", TurnPurpose::work), report_text("done", "One"));
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
    const std::uint64_t summary = *rig.call_id("lead", TurnPurpose::summary);
    rig.finish(summary,
               report_with_steering("sum", "old",
                                    json::array({json{{"id", "s1"}, {"ack", ""}}})));
    REQUIRE(rig.run_until([&] {
      return rig.runner.calls.size() >= 4 &&
             rig.runner.calls.back().request.agent == "lead" &&
             !rig.runner.calls.back().ended;
    }));
    CHECK_FALSE(rig.finished());
    rig.finish(rig.runner.calls.back().id, report_text("sum", "fixed"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
    CHECK(rig.state.summary == "fixed");
    CHECK(rig.count(EventKind::run_finished) == 1);
  }

  SUBCASE("a valid forward to an unknown agent is visible as dropped") {
    Rig rig;
    rig.request.lead_provider = "codex";
    rig.runner.offer = [](std::uint64_t, std::string_view, std::string_view) {
      return SteerOffer::submitted;
    };
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t plan_id = *rig.call_id("lead", TurnPurpose::plan);
    std::string s1, error;
    REQUIRE(rig.engine->steer("Use CMake", s1, error));
    REQUIRE(rig.run_until([&] { return rig.runner.steers.size() == 1; }));
    rig.runner.accept(plan_id, s1);
    rig.tick();
    rig.finish(plan_id,
               plan_with_steering(
                   {task("t1", "claude")},
                   json::array({steering_entry(
                       s1, "Using CMake",
                       json::array({forward_entry("missing", "Nobody")}))})));
    REQUIRE(rig.run_until([&] { return rig.call_id("t1", TurnPurpose::work).has_value(); }));
    const MessageState* dropped = nullptr;
    int matching = 0;
    for (const MessageState& message : rig.state.messages) {
      if (message.message.to == "missing") {
        ++matching;
        dropped = &message;
      }
    }
    CHECK(matching == 1);
    REQUIRE(dropped != nullptr);
    CHECK(dropped->state == MessageState::State::dropped);
    CHECK(dropped->reason == "Unknown recipient");
    CHECK(rig.event_text(EventKind::message_dropped) == "Unknown recipient");
    CHECK(rig.steering(s1)->state == SteeringState::acknowledged);
    rig.finish(*rig.call_id("t1", TurnPurpose::work), report_text("done", "One"));
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::summary).has_value(); }));
    rig.finish(*rig.call_id("lead", TurnPurpose::summary), report_text("done", "Done"));
    REQUIRE(rig.run_until([&] { return rig.finished(); }));
  }
}

// ---- session: workspace selection, history and account merge -------------------------

namespace {

struct Machine {
  fs::path root, local, home, log, work_a, work_b;
  std::atomic<std::int64_t> now{1'798'081'445'000};
  std::map<std::string, std::string> user;
  HostEnv host;

  Machine() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-live-session-" + std::to_string(GetCurrentProcessId()) + "-" +
            std::to_string(++count));
    local = root / "local";
    home = root / "home";
    log = root / "log";
    work_a = root / "work-a";
    work_b = root / "work-b";
    for (const fs::path& folder : {local, home, log, work_a, work_b}) fs::create_directories(folder);
    host.home = home;
    host.local_app_data = local;
    host.vars["SystemRoot"] = "C:\\Windows";
    host.vars["NEXUS_FAKE_LOG"] = utf8(log);
    host.registry = [this](EnvScope, std::string_view name) -> std::optional<std::string> {
      const auto it = user.find(std::string(name));
      return it == user.end() ? std::nullopt : std::optional(it->second);
    };
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }
  fs::path config_file() const { return data() / "config.json"; }

  void settings(const std::vector<std::string>& enabled, const std::string& last_workspace = {},
                const std::string& lead = "claude") {
    json providers = json::array();
    for (const char* id : {"claude", "codex", "deepseek"})
      providers.push_back(
          json{{"id", id},
               {"enabled", std::find(enabled.begin(), enabled.end(), id) != enabled.end()},
               {"exe", (fs::path(NEXUS_FAKES) / "fake_cli.exe").string()}});
    write_file(config_file(),
               json{{"schema", 1}, {"lead", lead}, {"last_workspace", last_workspace},
                    {"providers", providers}}.dump());
  }

  SessionOptions options() const {
    SessionOptions out;
    out.host = host;
    out.now_ms = [this] { return now.load(); };
    return out;
  }
};

SessionOptions options_with_runner(Machine& m, std::vector<ManualRunner*>& made,
                                   AccountFeed* feed = nullptr) {
  SessionOptions out = m.options();
  out.make_runner = [&made, feed](const Config&, const HostEnv&) {
    auto runner = std::make_unique<ManualRunner>(feed);
    made.push_back(runner.get());
    return runner;
  };
  return out;
}

ManualRunner* execution_runner(const std::vector<ManualRunner*>& made) {
  for (auto it = made.rbegin(); it != made.rend(); ++it)
    if (!(*it)->calls.empty()) return *it;
  return nullptr;
}

ManualRunner* running_runner(const std::vector<ManualRunner*>& made) {
  for (auto it = made.rbegin(); it != made.rend(); ++it) {
    for (const ManualCall& call : (*it)->calls)
      if (!call.ended) return *it;
  }
  return nullptr;
}

int total_starts(const std::vector<ManualRunner*>& made) {
  int starts = 0;
  for (const ManualRunner* runner : made) starts += static_cast<int>(runner->calls.size());
  return starts;
}

bool drive(Session& session, Machine& m, const std::function<bool()>& reached,
           int iterations = 600) {
  for (int i = 0; i < iterations; ++i) {
    session.update();
    m.now += 5;
    if (reached()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return reached();
}

SubmitRequest submit_request(const std::string& prompt, const std::string& workspace,
                             const std::string& lead = "claude") {
  SubmitRequest request;
  request.prompt = prompt;
  request.workspace = workspace;
  request.lead = lead;
  return request;
}

Event event_of(EventKind kind, std::int64_t seq, std::int64_t time_ms) {
  Event event;
  event.kind = kind;
  event.seq = seq;
  event.time_ms = time_ms;
  return event;
}

Event report_event(std::int64_t seq, std::int64_t time_ms, const std::string& agent,
                   const std::string& provider, std::uint64_t turn, const std::string& report) {
  Event event = event_of(EventKind::agent_report, seq, time_ms);
  event.agent = agent;
  event.provider = provider;
  event.turn = turn;
  Report r;
  r.status = ReportStatus::done;
  r.summary = agent + " summary";
  r.report = report;
  event.report = r;
  return event;
}

AccountTelemetry telemetry(const std::string& provider, std::int64_t observed_ms,
                           double percent) {
  AccountTelemetry out;
  out.provider = provider;
  UsageWindow window;
  window.id = provider + "-short";
  window.label = "5-hour limit";
  window.used_percent = percent;
  window.resets_ms = observed_ms + 3'600'000;
  window.observed_ms = observed_ms;
  window.state = MeterState::fresh;
  out.short_window = window;
  return out;
}

const AccountTelemetry* telemetry_for(const std::vector<AccountTelemetry>& items,
                                      const std::string& provider) {
  for (const AccountTelemetry& item : items)
    if (item.provider == provider) return &item;
  return nullptr;
}

}  // namespace

TEST_CASE("Workspace selection: open, alias, restart and a missing stored folder") {
  Machine m;
  m.settings({"claude"});
  const std::string a = canonical_utf8(m.work_a);
  const std::string b = canonical_utf8(m.work_b);
  {
    Session session(m.options());
    CHECK(session.workspace().empty());
    std::string error;
    REQUIRE(session.select_workspace(utf8(m.work_a), error));
    CHECK(error.empty());
    CHECK(same_path_text(session.workspace(), a));
    CHECK(session.workspace_error().empty());
    CHECK(session.history().empty());

    error.clear();
    CHECK_FALSE(session.select_workspace(utf8(m.root / "missing"), error));
    CHECK(error == "Choose a workspace folder");
    const fs::path file = m.root / "not-a-folder.txt";
    write_file(file, "x");
    error.clear();
    CHECK_FALSE(session.select_workspace(utf8(file), error));
    CHECK(error == "Choose a workspace folder");
    CHECK(same_path_text(session.workspace(), a));

    error.clear();
    REQUIRE(session.select_workspace(utf8(m.work_a), error));  // idempotent
    CHECK(error.empty());

    std::string alias = a;
    for (char& c : alias)
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    error.clear();
    REQUIRE(session.select_workspace(alias, error));
    CHECK(same_path_text(session.workspace(), a));
    CHECK(session.history().empty());
  }
  {
    Session restarted(m.options());
    CHECK(same_path_text(restarted.workspace(), a));
    CHECK(restarted.workspace_error().empty());
    CHECK(restarted.history().empty());
    std::string error;
    REQUIRE(restarted.select_workspace(utf8(m.work_b), error));
    CHECK(same_path_text(restarted.workspace(), b));
  }
  fs::remove_all(m.work_b);
  {
    Session missing(m.options());
    CHECK(missing.workspace().empty());
    CHECK(missing.workspace_error() == "Last workspace is unavailable");
    CHECK(same_path_text(missing.config().last_workspace, b));
    std::string error;
    REQUIRE(missing.select_workspace(utf8(m.work_a), error));
    CHECK(same_path_text(missing.workspace(), a));
    CHECK(missing.workspace_error().empty());
  }
}

TEST_CASE("Workspace selection: active run, locked settings, locked startup and demo") {
  SUBCASE("a run locks the selection to its folder") {
    Machine m;
    m.settings({"claude"});
    std::vector<ManualRunner*> made;
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.select_workspace(utf8(m.work_a), error));
    REQUIRE(session.submit(submit_request("Hello", ""), error));
    REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));
    CHECK(session.busy());
    error.clear();
    CHECK_FALSE(session.select_workspace(utf8(m.work_b), error));
    CHECK(error == "A run is active");
    CHECK(same_path_text(session.workspace(), canonical_utf8(m.work_a)));
    session.cancel();
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
  }

  SUBCASE("a failed save keeps the old selection and reports the config detail") {
    Machine m;
    m.settings({"claude"});
    const std::string a = canonical_utf8(m.work_a);
    {
      Session session(m.options());
      std::string error;
      REQUIRE(session.select_workspace(utf8(m.work_a), error));
    }
    const std::string before = read_file(m.config_file());
    std::FILE* lock = _wfsopen(m.config_file().c_str(), L"rb", _SH_DENYWR);
    REQUIRE(lock != nullptr);
    {
      Session session(m.options());
      std::string error;
      CHECK_FALSE(session.select_workspace(utf8(m.work_b), error));
      CHECK(error == "Could not save workspace selection");
      CHECK(same_path_text(session.workspace(), a));
      CHECK_FALSE(session.workspace_error().empty());
      CHECK(session.workspace_error() != "Last workspace is unavailable");
      CHECK(read_file(m.config_file()) == before);
    }
    std::fclose(lock);
  }

  SUBCASE("settings locked at startup are not overwritten by a selection") {
    Machine m;
    m.settings({"claude"});
    const std::string before = read_file(m.config_file());
    std::FILE* lock = _wfsopen(m.config_file().c_str(), L"rb", _SH_DENYRW);
    REQUIRE(lock != nullptr);
    {
      Session session(m.options());
      CHECK_FALSE(session.config_error().empty());
      std::string error;
      CHECK_FALSE(session.select_workspace(utf8(m.work_a), error));
      CHECK(error == "Could not save workspace selection");
      CHECK(session.workspace().empty());
    }
    std::fclose(lock);
    CHECK(read_file(m.config_file()) == before);
    CHECK_FALSE(fs::exists(m.data() / "config.json.bad"));
  }

  SUBCASE("demo refuses selection and writes no settings") {
    Machine m;
    SessionOptions options = m.options();
    options.demo = true;
    Session session(options);
    std::string error;
    CHECK_FALSE(session.select_workspace(utf8(m.work_a), error));
    CHECK(error == "Not available in demo mode");
    session.update();
    CHECK_FALSE(fs::exists(m.config_file()));
    CHECK(session.history().empty());
  }
}

TEST_CASE("Legacy direct submit with unwritable settings runs in the chosen folder") {
  Machine m;
  const std::string a = canonical_utf8(m.work_a);
  const std::string b = canonical_utf8(m.work_b);
  m.settings({"claude"}, a);
  const std::string before = read_file(m.config_file());
  std::FILE* lock = _wfsopen(m.config_file().c_str(), L"rb", _SH_DENYWR);
  REQUIRE(lock != nullptr);
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  CHECK(session.submit(submit_request("Hello", utf8(m.work_b)), error));
  if (!error.empty()) CHECK(error == "Could not save workspace selection");
  REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));
  ManualRunner* runner = execution_runner(made);
  REQUIRE(runner != nullptr);
  REQUIRE_FALSE(runner->calls.empty());
  CHECK(same_path_text(path_to_utf8(runner->calls[0].request.workspace), b));

  bool shown = session.workspace_error() == "Could not save workspace selection" ||
               error == "Could not save workspace selection";
  for (const std::string& notice : session.run().notices)
    if (has(notice, "Could not save workspace selection")) shown = true;
  CHECK(shown);
  CHECK(read_file(m.config_file()) == before);

  const std::uint64_t plan = runner->calls.back().id;
  runner->finish(plan, TurnOutcome::ok, plan_text({}, "Ran anyway"));
  REQUIRE(drive(session, m, [&] { return !session.busy(); }));
  CHECK(session.run().status == RunStatus::done);
  CHECK(read_file(m.config_file()) == before);
  std::fclose(lock);
}

TEST_CASE("Workspace selection: stale draft, history open and continuation workspace") {
  Machine m;
  m.settings({"claude"});
  std::vector<ManualRunner*> made;
  std::string run_id;
  const std::string a = canonical_utf8(m.work_a);
  const std::string b = canonical_utf8(m.work_b);
  {
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.select_workspace(utf8(m.work_a), error));
    REQUIRE(session.submit(submit_request("A conversation", ""), error));
    REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));
    ManualRunner* runner = execution_runner(made);
    runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_text({}, "Conversation answer"));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(session.run().status == RunStatus::done);
    REQUIRE(session.history().size() == 1);
    run_id = session.history()[0].id;

    Config draft = session.config();
    draft.last_workspace = a;
    error.clear();
    REQUIRE(session.select_workspace(utf8(m.work_b), error));
    CHECK(same_path_text(session.workspace(), b));
    error.clear();
    REQUIRE(session.save_config(draft, error));
    CHECK(same_path_text(session.config().last_workspace, b));
    std::string load_error;
    CHECK(same_path_text(load_config(m.host, load_error).last_workspace, b));

    error.clear();
    REQUIRE(session.open_run(run_id, error));
    CHECK(same_path_text(session.workspace(), b));
    CHECK_FALSE(session.can_continue());
    SubmitRequest cont = submit_request("More", "");
    cont.continue_conversation = true;
    error.clear();
    CHECK_FALSE(session.submit(cont, error));
    CHECK(error == "This conversation cannot be continued");
  }
  {
    Session restarted(m.options());
    CHECK(same_path_text(restarted.workspace(), b));
    CHECK_FALSE(restarted.can_continue());
  }
}

TEST_CASE("Continue uses the conversation's provider and workspace with another history run shown") {
  Machine m;
  m.settings({"claude", "codex"});
  std::vector<ManualRunner*> made;
  const std::string a = canonical_utf8(m.work_a);
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.select_workspace(utf8(m.work_b), error));
  REQUIRE(session.submit(submit_request("B run", "", "codex"), error));
  REQUIRE(drive(session, m, [&] { return running_runner(made) != nullptr; }));
  ManualRunner* runner_b = running_runner(made);
  runner_b->finish(runner_b->calls.back().id, TurnOutcome::ok, plan_text({}, "B answer"));
  REQUIRE(drive(session, m, [&] { return !session.busy(); }));
  REQUIRE(session.history().size() == 1);
  const std::string run_b = session.history()[0].id;

  error.clear();
  REQUIRE(session.select_workspace(utf8(m.work_a), error));
  REQUIRE(session.submit(submit_request("A run", "", "claude"), error));
  REQUIRE(drive(session, m, [&] { return running_runner(made) != nullptr; }));
  ManualRunner* runner_a = running_runner(made);
  REQUIRE(runner_a != nullptr);
  const std::uint64_t a_plan = runner_a->calls.back().id;
  runner_a->finish(a_plan, TurnOutcome::ok, plan_text({}, "A answer"));
  REQUIRE(drive(session, m, [&] { return !session.busy(); }));
  const AgentState* lead = session.run().agent("lead");
  REQUIRE(lead != nullptr);
  const std::string conversation_session = lead->session;
  REQUIRE_FALSE(conversation_session.empty());
  REQUIRE(session.history().size() == 2);
  const std::string run_a = session.history()[0].id == run_b ? session.history()[1].id
                                                            : session.history()[0].id;

  error.clear();
  REQUIRE(session.open_run(run_b, error));
  CHECK(session.can_continue());
  const int before_starts = total_starts(made);
  SubmitRequest cont = submit_request("Continue it", "");
  cont.continue_conversation = true;
  error.clear();
  REQUIRE(session.submit(cont, error));
  REQUIRE(drive(session, m, [&] { return total_starts(made) > before_starts; }));
  ManualRunner* continued = running_runner(made);
  REQUIRE(continued != nullptr);
  const TurnRequest& request = continued->calls.back().request;
  CHECK(request.provider == "claude");
  CHECK(same_path_text(path_to_utf8(request.workspace), a));
  CHECK(request.session == conversation_session);
  CHECK_FALSE(run_a.empty());
  session.cancel();
  REQUIRE(drive(session, m, [&] { return !session.busy(); }));
}

TEST_CASE("Opening an interrupted run converts steering and replays later valid reports") {
  Machine m;
  m.settings({"claude"});
  const fs::path run_folder = m.data() / "runs" / "interrupted-1";
  fs::create_directories(run_folder);

  std::vector<std::string> lines;
  Event start = event_of(EventKind::run_started, 1, 100);
  start.text = "Old prompt";
  start.ref = canonical_utf8(m.work_a);
  start.provider = "claude";
  lines.push_back(to_line(start));

  Event plan = event_of(EventKind::plan_ready, 2, 101);
  Plan p;
  PlanTask t1;
  t1.id = "t1";
  t1.title = "Title of t1";
  t1.role = "general";
  t1.provider = "claude";
  t1.instructions = "Do t1";
  p.tasks.push_back(t1);
  plan.plan = p;
  lines.push_back(to_line(plan));

  Event queued1 = event_of(EventKind::steering_queued, 3, 102);
  queued1.agent = "lead";
  queued1.ref = "s1";
  queued1.text = "Use tabs";
  lines.push_back(to_line(queued1));
  Event queued2 = event_of(EventKind::steering_queued, 4, 103);
  queued2.agent = "lead";
  queued2.ref = "s2";
  queued2.text = "Keep logs";
  lines.push_back(to_line(queued2));
  Event delivered = event_of(EventKind::steering_delivered, 5, 104);
  delivered.agent = "lead";
  delivered.ref = "s2";
  delivered.provider = "claude";
  delivered.turn = 1;
  lines.push_back(to_line(delivered));

  lines.push_back(to_line(report_event(6, 105, "t1", "claude", 2, "First full report")));
  lines.push_back(R"({"seq":7,"time_ms":106,"kind":)");
  lines.push_back(to_line(report_event(8, 107, "t1", "claude", 3, "Second full report")));
  Event orphan = event_of(EventKind::steering_acknowledged, 9, 108);
  orphan.agent = "lead";
  orphan.ref = "s9";
  orphan.text = "Nobody";
  lines.push_back(to_line(orphan));

  std::string file_text;
  for (const std::string& line : lines) file_text += line + "\n";
  write_file(run_folder / "events.jsonl", file_text);

  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.open_run("interrupted-1", error));
  CHECK(error.empty());
  CHECK(session.run().viewing_history);
  CHECK_FALSE(session.run().live);
  CHECK_FALSE(session.busy());
  CHECK(total_starts(made) == 0);
  session.update();
  CHECK(total_starts(made) == 0);

  CHECK(session.run().prompt == "Old prompt");
  REQUIRE(session.run().steering.size() == 2);
  const SteeringEntry* first = nullptr;
  const SteeringEntry* second = nullptr;
  for (const SteeringEntry& entry : session.run().steering) {
    if (entry.id == "s1") first = &entry;
    if (entry.id == "s2") second = &entry;
  }
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK(first->body == "Use tabs");
  CHECK(first->state == SteeringState::dropped);
  CHECK(first->detail == "Run interrupted");
  CHECK(second->body == "Keep logs");
  CHECK(second->state == SteeringState::unacknowledged);

  const AgentState* agent = session.run().agent("t1");
  REQUIRE(agent != nullptr);
  REQUIRE(agent->reports.size() == 2);
  CHECK(agent->reports[0].report.report == "First full report");
  CHECK(agent->reports[1].report.report == "Second full report");
}

TEST_CASE("Session merges account telemetry by provider and observation time") {
  Machine m;
  m.settings({"claude"});
  std::vector<ManualRunner*> made;
  AccountFeed feed;
  Session session(options_with_runner(m, made, &feed));
  std::string error;
  REQUIRE(session.select_workspace(utf8(m.work_a), error));
  REQUIRE(session.submit(submit_request("Hello", ""), error));
  REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));

  feed.items.push_back(telemetry("claude", 100, 25.0));
  REQUIRE(drive(session, m, [&] {
    const AccountTelemetry* found = telemetry_for(session.account_telemetry(), "claude");
    return found && found->short_window && found->short_window->observed_ms == 100;
  }));
  const AccountTelemetry* first = telemetry_for(session.account_telemetry(), "claude");
  REQUIRE(first != nullptr);
  REQUIRE(first->short_window.has_value());
  CHECK(first->short_window->used_percent.value_or(-1) == doctest::Approx(25.0));

  feed.items.push_back(telemetry("claude", 50, 90.0));
  for (int i = 0; i < 10; ++i) session.update();
  const AccountTelemetry* older = telemetry_for(session.account_telemetry(), "claude");
  REQUIRE(older != nullptr);
  REQUIRE(older->short_window.has_value());
  CHECK(older->short_window->observed_ms == 100);
  CHECK(older->short_window->used_percent.value_or(-1) == doctest::Approx(25.0));

  feed.items.push_back(telemetry("claude", 200, 40.0));
  REQUIRE(drive(session, m, [&] {
    const AccountTelemetry* found = telemetry_for(session.account_telemetry(), "claude");
    return found && found->short_window && found->short_window->observed_ms == 200;
  }));
  feed.items.push_back(telemetry("codex", 300, 60.0));
  REQUIRE(drive(session, m, [&] {
    return telemetry_for(session.account_telemetry(), "codex") != nullptr;
  }));
  const AccountTelemetry* claude = telemetry_for(session.account_telemetry(), "claude");
  const AccountTelemetry* codex = telemetry_for(session.account_telemetry(), "codex");
  REQUIRE(claude != nullptr);
  REQUIRE(codex != nullptr);
  CHECK(claude->short_window->observed_ms == 200);
  CHECK(codex->short_window->observed_ms == 300);

  session.cancel();
  REQUIRE(drive(session, m, [&] { return !session.busy(); }));
}

// ---- end-to-end fake session ---------------------------------------------------------

namespace {

std::vector<fs::path> files_below(const fs::path& folder) {
  std::vector<fs::path> out;
  std::error_code error;
  for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end;
       it.increment(error))
    if (it->is_regular_file()) out.push_back(it->path());
  return out;
}

std::vector<Event> read_events(const fs::path& file) {
  std::vector<Event> out;
  std::ifstream in(file, std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    if (std::optional<Event> event = event_from_line(line)) out.push_back(std::move(*event));
  }
  return out;
}

}  // namespace

TEST_CASE("End-to-end fake session: steering, blocked review, token counters and replay") {
  Machine m;
  const std::string secret = "sk-registry-secret-0123456789";
  m.user["DEEPSEEK_API_KEY"] = secret;
  const std::string key_name = "DEEPSEEK_API_KEY";
  const std::string cli_exe = (fs::path(NEXUS_FAKES) / "fake_cli.exe").string();
  const json providers = json::array({
      json{{"id", "claude"}, {"enabled", true}, {"exe", cli_exe}},
      json{{"id", "codex"}, {"enabled", true}, {"exe", cli_exe}},
      json{{"id", "deepseek"},
           {"enabled", true},
           {"exe", cli_exe},
           {"base_url", "https://fake.invalid/anthropic"},
           {"api_key_env", key_name}},
  });
  write_file(m.config_file(),
             json{{"schema", 1},
                  {"lead", "codex"},
                  {"limits", {{"max_parallel", 2}}},
                  {"providers", providers}}
                 .dump());

  std::vector<ManualRunner*> made;
  AccountFeed feed;
  Session session(options_with_runner(m, made, &feed));
  std::string error;
  REQUIRE(session.select_workspace(utf8(m.work_a), error));
  REQUIRE(session.submit(submit_request("Build the feature", "", "codex"), error));
  REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));
  ManualRunner* exec = execution_runner(made);
  REQUIRE(exec != nullptr);

  const auto active = [&](const std::string& agent, TurnPurpose purpose)
      -> std::optional<std::uint64_t> { return exec->active_call(agent, purpose); };

  REQUIRE(exec->active_call("lead", TurnPurpose::plan).has_value());
  const std::uint64_t plan = *exec->active_call("lead", TurnPurpose::plan);
  CHECK(exec->find(plan)->request.provider == "codex");
  exec->finish(plan, TurnOutcome::ok,
               plan_text({writer("t1", "claude", {"src/a.txt"}),
                          writer("t2", "deepseek", {"src/b.txt"}),
                          reviewer("r1", "deepseek", {"t1"})}));
  REQUIRE(drive(session, m, [&] {
    return active("t1", TurnPurpose::work).has_value() &&
           active("t2", TurnPurpose::work).has_value();
  }));
  CHECK(exec->max_active <= 2);

  std::string s1;
  error.clear();
  REQUIRE(session.steer("Use " + secret + " cache key", s1, error));
  REQUIRE_FALSE(s1.empty());
  CHECK(error.empty());
  for (int i = 0; i < 5; ++i) session.update();
  CHECK_FALSE(active("lead", TurnPurpose::steer).has_value());
  CHECK(exec->ids("lead", TurnPurpose::steer).empty());

  const std::uint64_t t1_work = *active("t1", TurnPurpose::work);
  exec->tokens(t1_work, 10, 1, false);
  exec->tokens(t1_work, 10, 2, true);
  exec->usage(t1_work, 10, 2, 0.1);
  exec->finish(t1_work, TurnOutcome::ok,
               report_text("Initial", "Initial full report " + secret));
  REQUIRE(drive(session, m, [&] { return active("lead", TurnPurpose::steer).has_value(); }));
  CHECK(active("t2", TurnPurpose::work).has_value());
  CHECK(exec->ids("lead", TurnPurpose::steer).size() == 1);
  const std::uint64_t steer_call = *active("lead", TurnPurpose::steer);
  const ManualCall* steer_request = exec->find(steer_call);
  REQUIRE(steer_request != nullptr);
  CHECK(steer_request->request.provider == "codex");
  CHECK(steer_request->request.access == Access::read);
  CHECK(has(steer_request->request.prompt, "[Nexus steering " + s1 + "]\nUse "));
  CHECK(has(steer_request->request.prompt, "[redacted]"));
  CHECK_FALSE(has(steer_request->request.prompt, secret));
  CHECK(exec->max_active <= 2);

  exec->finish(steer_call, TurnOutcome::ok,
               report_with_steering(
                   "Steered", "Steering handled",
                   json::array({steering_entry(
                       s1, "Using cache key",
                       json::array({forward_entry("r1", "Check the cache key")}))})));
  REQUIRE(drive(session, m, [&] { return active("r1", TurnPurpose::work).has_value(); }));
  const std::uint64_t r1_work = *active("r1", TurnPurpose::work);
  CHECK(has(exec->find(r1_work)->request.prompt, "Check the cache key"));
  CHECK(active("t2", TurnPurpose::work).has_value());
  CHECK(exec->max_active <= 2);

  const MessageState* forwarded = nullptr;
  for (const MessageState& message : session.run().messages)
    if (message.message.to == "r1" && message.message.steering_id == s1) forwarded = &message;
  REQUIRE(forwarded != nullptr);
  CHECK(forwarded->message.from == "lead");
  CHECK(forwarded->message.kind == MessageKind::info);
  CHECK(forwarded->message.body == "Check the cache key");
  CHECK(forwarded->state == MessageState::State::delivered);

  const std::uint64_t t2_work = *active("t2", TurnPurpose::work);
  exec->finish(t2_work, TurnOutcome::ok, report_text("DeepSeek done", "DeepSeek full report"));
  exec->finish(r1_work, TurnOutcome::ok,
               report_text("Review", "Review blocker full",
                           {{"verdict", "changes_requested"},
                            {"findings",
                             json::array({finding("t1", "blocker", "Missing cache key test")})}}));
  REQUIRE(drive(session, m, [&] { return active("t1", TurnPurpose::fix).has_value(); }));
  const std::uint64_t fix = *active("t1", TurnPurpose::fix);
  CHECK(has(exec->find(fix)->request.prompt, "Missing cache key test"));
  exec->tokens(fix, 5, 3, true);
  exec->usage(fix, 5, 3, 0.0);
  exec->finish(fix, TurnOutcome::ok, report_text("Fixed", "Full fix report"));
  REQUIRE(drive(session, m, [&] {
    return active("r1", TurnPurpose::review).has_value();
  }));
  const std::uint64_t r1_review2 = *active("r1", TurnPurpose::review);
  exec->finish(r1_review2, TurnOutcome::ok,
               report_text("Approved", "Approved full", {{"verdict", "approved"}}));
  REQUIRE(drive(session, m, [&] { return active("lead", TurnPurpose::summary).has_value(); }));
  exec->finish(*active("lead", TurnPurpose::summary), TurnOutcome::ok,
               report_text("Final", "Final summary"));
  REQUIRE(drive(session, m, [&] { return !session.busy(); }));
  CHECK(session.run().status == RunStatus::done);
  CHECK(exec->cancelled.empty());
  CHECK(exec->max_active <= 2);

  REQUIRE(session.history().size() == 1);
  const std::string run_id = session.history()[0].id;
  const fs::path events_file = m.data() / "runs" / run_id / "events.jsonl";
  const std::vector<Event> recorded = read_events(events_file);
  const int started_events = static_cast<int>(
      std::count_if(recorded.begin(), recorded.end(),
                    [](const Event& event) { return event.kind == EventKind::run_started; }));
  const int finished_events = static_cast<int>(
      std::count_if(recorded.begin(), recorded.end(),
                    [](const Event& event) { return event.kind == EventKind::run_finished; }));
  CHECK(started_events == 1);
  CHECK(finished_events == 1);
  REQUIRE_FALSE(recorded.empty());
  CHECK(recorded.back().kind == EventKind::run_finished);

  const RunState& live = session.run();
  REQUIRE(live.steering.size() == 1);
  CHECK(live.steering[0].id == s1);
  CHECK(live.steering[0].state == SteeringState::acknowledged);
  CHECK(has(live.steering[0].body, "[redacted]"));
  CHECK_FALSE(has(live.steering[0].body, secret));
  CHECK(live.steering[0].body == "Use [redacted] cache key");
  CHECK(live.steering[0].provider == "codex");
  CHECK(live.steering[0].turn == steer_call);

  const AgentState* t1 = live.agent("t1");
  const AgentState* r1 = live.agent("r1");
  const AgentState* t2 = live.agent("t2");
  REQUIRE(t1 != nullptr);
  REQUIRE(r1 != nullptr);
  REQUIRE(t2 != nullptr);
  REQUIRE(t1->reports.size() == 2);
  CHECK(has(t1->reports[0].report.report, "Initial full report"));
  CHECK(has(t1->reports[0].report.report, "[redacted]"));
  CHECK_FALSE(has(t1->reports[0].report.report, secret));
  CHECK(t1->reports[1].report.report == "Full fix report");
  REQUIRE(r1->reports.size() == 2);
  CHECK(r1->reports[0].report.verdict == Verdict::changes_requested);
  REQUIRE(r1->reports[0].report.findings.size() == 1);
  CHECK(r1->reports[0].report.findings[0].body == "Missing cache key test");
  CHECK(r1->reports[1].report.verdict == Verdict::approved);
  REQUIRE(t2->reports.size() == 1);
  CHECK(t2->reports[0].report.report == "DeepSeek full report");

  REQUIRE(t1->turn_tokens.count(t1_work) == 1);
  CHECK(t1->turn_tokens.at(t1_work).input_tokens == std::optional<std::int64_t>(10));
  CHECK(t1->turn_tokens.at(t1_work).output_tokens == std::optional<std::int64_t>(2));
  CHECK(t1->turn_tokens.at(t1_work).final);
  REQUIRE(t1->turn_tokens.count(fix) == 1);
  CHECK(t1->turn_tokens.at(fix).input_tokens == std::optional<std::int64_t>(5));
  CHECK(t1->turn_tokens.at(fix).output_tokens == std::optional<std::int64_t>(3));
  CHECK(t1->turn_tokens.at(fix).final);
  CHECK(nexus::app::agent_tokens_text(*t1) == "15 in, 5 out");

  for (const RunnerSteer& steer : exec->steers) CHECK_FALSE(has(steer.text, secret));
  for (const fs::path& file : files_below(m.data())) {
    CAPTURE(utf8(file));
    CHECK_FALSE(has(read_file(file), secret));
  }

  std::vector<ManualRunner*> replay_made;
  Session replay(options_with_runner(m, replay_made, &feed));
  error.clear();
  REQUIRE(replay.open_run(run_id, error));
  CHECK(error.empty());
  CHECK(replay.run().viewing_history);
  CHECK_FALSE(replay.run().live);
  CHECK(replay.run().prompt == "Build the feature");
  CHECK(replay.run().status == RunStatus::done);
  CHECK(total_starts(replay_made) == 0);
  replay.update();
  CHECK(total_starts(replay_made) == 0);
  const RunState& again = replay.run();
  REQUIRE(again.steering.size() == 1);
  CHECK(again.steering[0].id == s1);
  CHECK(again.steering[0].state == SteeringState::acknowledged);
  CHECK(again.steering[0].body == live.steering[0].body);
  CHECK(again.steering[0].provider == "codex");
  REQUIRE(again.agent("t1") != nullptr);
  REQUIRE(again.agent("r1") != nullptr);
  REQUIRE(again.agent("t2") != nullptr);
  REQUIRE(again.agent("t1")->reports.size() == 2);
  CHECK(again.agent("t1")->reports[0].report.report == live.agent("t1")->reports[0].report.report);
  CHECK(again.agent("t1")->reports[1].report.report == live.agent("t1")->reports[1].report.report);
  REQUIRE(again.agent("r1")->reports.size() == 2);
  CHECK(again.agent("r1")->reports[0].report.verdict == Verdict::changes_requested);
  CHECK(again.agent("r1")->reports[1].report.verdict == Verdict::approved);
  REQUIRE(again.agent("r1")->reports[0].report.findings.size() ==
          live.agent("r1")->reports[0].report.findings.size());
  const Finding& live_finding = live.agent("r1")->reports[0].report.findings[0];
  const Finding& replay_finding = again.agent("r1")->reports[0].report.findings[0];
  CHECK(replay_finding.task == live_finding.task);
  CHECK(replay_finding.blocker == live_finding.blocker);
  CHECK(replay_finding.body == live_finding.body);
  CHECK(again.agent("t2")->reports.size() == 1);
  CHECK(again.agent("t2")->reports[0].report.report == "DeepSeek full report");
  CHECK(again.agent("t1")->turn_tokens.at(t1_work).input_tokens ==
        live.agent("t1")->turn_tokens.at(t1_work).input_tokens);
  CHECK(again.agent("t1")->turn_tokens.at(t1_work).output_tokens ==
        live.agent("t1")->turn_tokens.at(t1_work).output_tokens);
  CHECK(again.agent("t1")->turn_tokens.at(fix).input_tokens ==
        live.agent("t1")->turn_tokens.at(fix).input_tokens);
  CHECK(again.agent("t1")->turn_tokens.at(fix).output_tokens ==
        live.agent("t1")->turn_tokens.at(fix).output_tokens);
  CHECK(nexus::app::agent_tokens_text(*again.agent("t1")) == "15 in, 5 out");
}

