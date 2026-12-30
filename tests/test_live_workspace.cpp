// Live workspace: engine steering, races, reports, workspace selection and an end-to-end fake
// session. Spec: docs/design/nexus-live-workspace.md, Shared contracts, engine and test order;
// account usage in docs/design/provider-usage-and-marks.md, checks U13 to U17, S7 to S9 and M8 to M10.
// Every run uses an injected ManualRunner and moved clock; persistence uses temporary folders.
#include <doctest/doctest.h>

#include "multi_root_fixture.h"
#include "platform_support.h"
#ifdef _WIN32
#include <share.h>
#endif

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
#include <nexus/usage_store.h>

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
    if (starts) starts->fetch_add(1);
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

  void refresh_account(std::string_view provider) override {
    refreshed.push_back(std::string(provider));
    if (refresh_log) refresh_log->push_back(std::string(provider));
  }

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
  std::vector<std::string>* refresh_log = nullptr;  // shared by all runners of a session
  AccountFeed* account = nullptr;
  std::atomic<int>* starts = nullptr;               // survives a runner replacement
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
           ("nexus-live-session-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++count));
    local = root / "local";
    home = root / "home";
    log = root / "log";
    work_a = root / "work-a";
    work_b = root / "work-b";
    for (const fs::path& folder : {local, home, log, work_a, work_b}) fs::create_directories(folder);
    host.home = home;
    host.local_app_data = local;
    nexus_test::add_base_env(host.vars);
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
               {"exe", nexus_test::fake_program("fake_cli").string()}});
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
                                   AccountFeed* feed = nullptr, std::atomic<int>* starts = nullptr) {
  SessionOptions out = m.options();
  out.make_runner = [&made, feed, starts](const Config&, const HostEnv&) {
    auto runner = std::make_unique<ManualRunner>(feed);
    runner->starts = starts;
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
    alias = multi_root_test::case_alias({}, a, alias);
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

#ifdef _WIN32
  // Windows-only: mandatory deny-write lock via _SH_DENYWR (POSIX has no mandatory lock, and CI runs as root).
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

  // Windows-only: mandatory deny-rw lock via _SH_DENYRW.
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
#endif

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

#ifdef _WIN32
// Windows-only: mandatory deny-write lock via _SH_DENYWR (POSIX has no mandatory lock, and CI runs as root).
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
#endif

TEST_CASE("Workspace selection: stale draft, history open and continuation workspace") {
  Machine m;
  m.settings({"claude"});
  std::vector<ManualRunner*> made;
  std::atomic<int> starts{0};
  std::string run_id;
  const std::string a = canonical_utf8(m.work_a);
  const std::string b = canonical_utf8(m.work_b);
  {
    Session session(options_with_runner(m, made, nullptr, &starts));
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
    const AgentState* first_lead = session.run().agent("lead");
    REQUIRE(first_lead != nullptr);
    const std::string conversation_session = first_lead->session;
    REQUIRE_FALSE(conversation_session.empty());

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
    CHECK(session.can_continue());
    CHECK(session.continuation().mode == ContinueMode::resume);
    CHECK(same_path_text(session.target_workspace(), a));
    const int before = starts.load();
    SubmitRequest cont = submit_request("More", "");
    cont.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(cont, error));
    REQUIRE(drive(session, m, [&] { return starts.load() > before; }));
    ManualRunner* continued = running_runner(made);
    REQUIRE(continued != nullptr);
    const TurnRequest& request = continued->calls.back().request;
    CHECK(same_path_text(path_to_utf8(request.workspace), a));
    CHECK(request.session == conversation_session);
    continued->finish(continued->calls.back().id, TurnOutcome::ok, plan_text({}, "More answer"));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(same_path_text(session.workspace(), b));
    CHECK(same_path_text(session.config().last_workspace, b));
    std::string saved_error;
    CHECK(same_path_text(load_config(m.host, saved_error).last_workspace, b));
  }
  {
    Session restarted(m.options());
    CHECK(same_path_text(restarted.workspace(), b));
    CHECK_FALSE(restarted.can_continue());
  }
}

TEST_CASE("Continue uses the shown chat") {
  Machine m;
  m.settings({"claude", "codex"});
  std::vector<ManualRunner*> made;
  const std::string a = canonical_utf8(m.work_a);
  const std::string b = canonical_utf8(m.work_b);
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
  const AgentState* b_lead = session.run().agent("lead");
  REQUIRE(b_lead != nullptr);
  const std::string run_b_session = b_lead->session;
  REQUIRE_FALSE(run_b_session.empty());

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
  REQUIRE_FALSE(lead->session.empty());
  REQUIRE(session.history().size() == 2);
  const std::string run_a = session.history()[0].id == run_b ? session.history()[1].id
                                                            : session.history()[0].id;

  error.clear();
  REQUIRE(session.open_run(run_b, error));
  CHECK(session.can_continue());
  CHECK(session.continuation().mode == ContinueMode::resume);
  const int before_starts = total_starts(made);
  SubmitRequest cont = submit_request("Continue it", "");
  cont.continue_conversation = true;
  error.clear();
  REQUIRE(session.submit(cont, error));
  REQUIRE(drive(session, m, [&] { return total_starts(made) > before_starts; }));
  ManualRunner* continued = running_runner(made);
  REQUIRE(continued != nullptr);
  const TurnRequest& request = continued->calls.back().request;
  CHECK(request.provider == "codex");
  CHECK(same_path_text(path_to_utf8(request.workspace), b));
  CHECK(request.session == run_b_session);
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

// ---- session: account usage over failures, settings, time and restarts -----------------

namespace {

constexpr std::int64_t kHour = 3'600'000;

// A session whose runners report only what a test delivers. Runners are replaced when the
// settings are saved, so a test keeps no pointer to an idle one.
struct AccountRig {
  Machine m;
  AccountFeed feed;                       // of every runner without a feed of its own
  std::vector<std::string> refreshes;     // requests to all runners, in order
  std::vector<Config> configs;            // one for each runner that was made
  ManualRunner* newest = nullptr;
  std::unique_ptr<Session> session;

  explicit AccountRig(const std::vector<std::string>& enabled) { m.settings(enabled); }

  void open() {
    SessionOptions options = m.options();
    options.make_runner = [this](const Config& config, const HostEnv&) {
      auto runner = std::make_unique<ManualRunner>(&feed);
      runner->refresh_log = &refreshes;
      configs.push_back(config);
      newest = runner.get();
      return runner;
    };
    session = std::make_unique<Session>(options);
  }

  // One update with one report, as a runner gives it.
  void deliver(AccountTelemetry item) { deliver_all({std::move(item)}, true); }
  // Several reports, in one update or in one update each.
  void deliver_all(const std::vector<AccountTelemetry>& items, bool together) {
    if (together) feed.items = items;
    for (const AccountTelemetry& item : items) {
      if (!together) feed.items = {item};
      session->update();
      feed.items.clear();
      if (together) break;
    }
  }

  const AccountTelemetry* account(const std::string& provider) const {
    return telemetry_for(session->account_telemetry(), provider);
  }
  std::optional<UsageWindow> short_window(const std::string& provider) const {
    const AccountTelemetry* found = account(provider);
    return found ? found->short_window : std::nullopt;
  }
  std::optional<UsageWindow> weekly_window(const std::string& provider) const {
    const AccountTelemetry* found = account(provider);
    return found ? found->weekly_window : std::nullopt;
  }
  double percent(const std::string& provider) const {
    const auto window = short_window(provider);
    return window ? window->used_percent.value_or(-1) : -1;
  }
  double weekly_percent(const std::string& provider) const {
    const auto window = weekly_window(provider);
    return window ? window->used_percent.value_or(-1) : -1;
  }
  int refreshed(const std::string& provider) const {
    return static_cast<int>(std::count(refreshes.begin(), refreshes.end(), provider));
  }
  void updates(int count) {
    for (int i = 0; i < count; ++i) session->update();
  }

  void save(const std::function<void(Config&)>& change) {
    Config draft = session->config();
    change(draft);
    std::string error;
    REQUIRE(session->save_config(draft, error));
  }

  // Starts a run and gives the runner that executes it.
  ManualRunner* start_run() {
    std::string error;
    REQUIRE(session->submit(submit_request("Hello", utf8(m.work_a)), error));
    REQUIRE(drive(*session, m, [&] { return newest && !newest->calls.empty(); }));
    return newest;
  }
  void end_run() {
    session->cancel();
    REQUIRE(drive(*session, m, [&] { return !session->busy(); }));
  }

  fs::path usage_file() const { return m.data() / "account-usage.json"; }
};

AccountTelemetry reported(const std::string& provider, const std::string& window_id,
                          std::optional<double> percent, std::int64_t observed_ms,
                          std::optional<std::int64_t> resets_ms) {
  AccountTelemetry out;
  out.provider = provider;
  UsageWindow window;
  window.id = window_id;
  window.label = usage_window_label(window_id);
  window.used_percent = percent;
  window.resets_ms = resets_ms;
  window.observed_ms = observed_ms;
  window.state = MeterState::fresh;
  (is_weekly_window(window_id) ? out.weekly_window : out.short_window) = window;
  return out;
}

// Without a time the read counts as ended at the present clock.
AccountTelemetry failed_read(const std::string& provider, const std::string& problem,
                             std::int64_t read_ms = 0) {
  AccountTelemetry out;
  out.provider = provider;
  out.probe_failed = true;
  out.problem = problem;
  out.read_ms = read_ms;
  return out;
}

// A complete reply that has only what the caller adds.
AccountTelemetry complete_read(const std::string& provider, const std::string& problem,
                               std::int64_t read_ms) {
  AccountTelemetry out;
  out.provider = provider;
  out.full_snapshot = true;
  out.problem = problem;
  out.read_ms = read_ms;
  return out;
}

// A window as a failed read repeats it.
std::optional<UsageWindow> old_copy(std::optional<UsageWindow> window) {
  REQUIRE(window.has_value());
  window->state = MeterState::stale;
  return window;
}

constexpr std::int64_t NOW = 1'800'000'000'000;
const std::string kNoLimits = "No usage limits reported for this account";
const std::string kNoAnswer = "Codex did not answer in time";

}  // namespace

TEST_CASE("U13 a later window clears a failed read, an aged copy does not") {
  AccountRig rig({"claude", "codex"});
  rig.open();
  rig.deliver(failed_read("codex", "Codex closed before reporting usage"));
  REQUIRE(rig.account("codex") != nullptr);
  CHECK(rig.account("codex")->problem == "Codex closed before reporting usage");
  CHECK(rig.account("codex")->probe_failed);
  CHECK(rig.account("codex")->note.empty());

  rig.m.now += 1000;
  const AccountTelemetry window = reported("codex", "300m", 25.0, rig.m.now, rig.m.now + kHour);
  rig.deliver(window);
  CHECK(rig.percent("codex") == doctest::Approx(25.0));
  CHECK(rig.short_window("codex")->state == MeterState::fresh);
  CHECK(rig.account("codex")->problem.empty());
  CHECK_FALSE(rig.account("codex")->probe_failed);

  rig.m.now += 1000;
  rig.deliver(failed_read("codex", "Codex did not answer in time"));
  AccountTelemetry aged = window;
  aged.short_window->state = MeterState::stale;
  rig.deliver(aged);
  CHECK(rig.percent("codex") == doctest::Approx(25.0));
  CHECK(rig.short_window("codex")->state == MeterState::stale);
  CHECK(rig.account("codex")->problem == "Codex did not answer in time");
  CHECK(rig.account("codex")->probe_failed);
}

TEST_CASE("U13b a failed read and a notification give the same result in either order") {
  const std::string problem = "Codex did not answer in time";
  for (const std::int64_t after_read : {-1000, 0, 1}) {
    for (const bool account_first : {true, false}) {
      CAPTURE(after_read);
      CAPTURE(account_first);
      AccountRig rig({"claude", "codex"});
      rig.open();
      ManualRunner* running = rig.start_run();
      AccountFeed from_run;
      running->account = &from_run;
      rig.m.now += 10'000;
      const std::int64_t read = rig.m.now;
      rig.m.now += 10;
      AccountTelemetry failure = failed_read("codex", problem);
      failure.read_ms = read;
      from_run.items = {reported("codex", "300m", 25.0, read + after_read, read + kHour)};
      if (!account_first) {
        rig.session->update();
        from_run.items.clear();  // a runner gives each change once
      }
      rig.feed.items = {failure};
      rig.session->update();  // the account runner is polled before the one of the run

      const bool cleared = after_read > 0;
      const auto check = [&] {
        REQUIRE(rig.short_window("codex").has_value());
        CHECK(rig.percent("codex") == doctest::Approx(25.0));
        CHECK(rig.short_window("codex")->state ==
              (cleared ? MeterState::fresh : MeterState::stale));
        CHECK(rig.account("codex")->problem == (cleared ? "" : problem));
        CHECK(rig.account("codex")->probe_failed == !cleared);
      };
      check();
      from_run.items.clear();
      rig.session->update();  // the same failure once more
      check();
      rig.end_run();
    }
  }
}

TEST_CASE("U13b in separate updates a notification renews only its window, in either order") {
  const std::string closed = "Codex closed before reporting usage";
  const std::int64_t t1 = NOW + 1000, t2 = NOW + 2000, t3 = NOW + 3000, t4 = NOW + 4000;
  for (const bool failure_first : {true, false}) {
    CAPTURE(failure_first);
    AccountRig rig({"codex"});
    rig.m.now = NOW;
    rig.open();
    rig.m.now = t4;
    const AccountTelemetry weekly = reported("codex", "10080m", 60.0, t1, NOW + 24 * kHour);
    rig.deliver(weekly);
    AccountTelemetry failure = failed_read("codex", kNoAnswer, t2);
    failure.weekly_window = old_copy(weekly.weekly_window);
    failure.short_window =
        old_copy(reported("codex", "300m", 25.0, t1, NOW + kHour).short_window);
    const AccountTelemetry notified = reported("codex", "300m", 30.0, t3, NOW + kHour);

    const auto check = [&] {
      CHECK(rig.percent("codex") == doctest::Approx(30.0));
      REQUIRE(rig.short_window("codex").has_value());
      CHECK(rig.short_window("codex")->observed_ms == t3);
      CHECK(rig.short_window("codex")->state == MeterState::fresh);
      CHECK(rig.weekly_percent("codex") == doctest::Approx(60.0));
      REQUIRE(rig.weekly_window("codex").has_value());
      CHECK(rig.weekly_window("codex")->state == MeterState::stale);
      CHECK(rig.account("codex")->problem.empty());
      CHECK_FALSE(rig.account("codex")->probe_failed);
    };
    if (failure_first) rig.deliver_all({failure, notified}, false);
    else rig.deliver_all({notified, failure}, false);
    check();
    rig.deliver(failure);
    check();

    rig.deliver(failed_read("codex", closed, t4));
    CHECK(rig.percent("codex") == doctest::Approx(30.0));
    REQUIRE(rig.short_window("codex").has_value());
    CHECK(rig.short_window("codex")->state == MeterState::stale);
    REQUIRE(rig.weekly_window("codex").has_value());
    CHECK(rig.weekly_window("codex")->state == MeterState::stale);
    CHECK(rig.account("codex")->problem == closed);
    CHECK(rig.account("codex")->probe_failed);

    // A complete read that ended before that failure still clears; its outcome is not shown.
    for (const AccountTelemetry& late : {complete_read("codex", kNoLimits, t3), failure}) {
      rig.deliver(late);
      CHECK_FALSE(rig.short_window("codex").has_value());
      CHECK_FALSE(rig.weekly_window("codex").has_value());
      CHECK(rig.account("codex")->problem == closed);
      CHECK(rig.account("codex")->probe_failed);
    }
  }
}

TEST_CASE("U13c a full reply without windows clears only what is older than its read") {
  AccountRig rig({"claude", "codex"});
  rig.open();
  rig.m.now += 10'000;
  const std::int64_t observed = rig.m.now;
  const AccountTelemetry window = reported("codex", "300m", 25.0, observed, observed + kHour);
  rig.deliver(window);
  AccountTelemetry empty;
  empty.provider = "codex";
  empty.full_snapshot = true;
  empty.problem = "No usage limits reported for this account";
  empty.read_ms = observed - 1000;
  rig.deliver(empty);
  CHECK(rig.percent("codex") == doctest::Approx(25.0));

  rig.m.now += 2000;
  for (const std::int64_t later : {0, 1000}) {  // a read that ended just then clears too
    CAPTURE(later);
    AccountRig each({"claude", "codex"});
    each.m.now = rig.m.now.load();
    each.open();
    each.deliver(window);
    REQUIRE(each.percent("codex") == doctest::Approx(25.0));
    const std::int64_t read = observed + later;
    empty.read_ms = read;
    each.deliver(empty);
    CHECK_FALSE(each.short_window("codex").has_value());
    CHECK(each.account("codex")->problem == kNoLimits);
    // What was observed until the read does not come back.
    each.deliver(window);
    CHECK_FALSE(each.short_window("codex").has_value());
    each.deliver(reported("codex", "300m", 26.0, read, observed + kHour));
    CHECK_FALSE(each.short_window("codex").has_value());
    CHECK(each.account("codex")->problem == kNoLimits);
    each.deliver(reported("codex", "300m", 27.0, read + 1, observed + kHour));
    CHECK(each.percent("codex") == doctest::Approx(27.0));
    CHECK(each.account("codex")->problem.empty());
  }
}

TEST_CASE("U13e a window that lost its period is read again, a full reply without reset is not") {
  for (const bool full : {false, true}) {
    CAPTURE(full);
    AccountRig rig({"codex"});
    rig.open();
    REQUIRE(rig.refreshed("codex") == 1);
    const std::int64_t start = rig.m.now;
    rig.m.now = start + 1000;
    rig.deliver(reported("codex", "300m", 25.0, rig.m.now, start + 100 * kHour));
    rig.m.now = start + 2000;
    // In a partial update 10% cannot be the period of 25%. In a full one 40% could be, but
    // there the missing reset is a fact.
    AccountTelemetry next =
        reported("codex", "300m", full ? 40.0 : 10.0, rig.m.now, std::nullopt);
    next.full_snapshot = full;
    if (full) next.read_ms = rig.m.now;
    rig.deliver(next);
    CHECK(rig.percent("codex") == doctest::Approx(full ? 40.0 : 10.0));
    REQUIRE(rig.short_window("codex").has_value());
    CHECK_FALSE(rig.short_window("codex")->resets_ms.has_value());

    rig.m.now = start + 299'999;
    rig.updates(10);
    CHECK(rig.refreshed("codex") == 1);
    rig.m.now = start + 300'000;  // the window itself is not stale yet
    rig.updates(10);
    CHECK(rig.refreshed("codex") == (full ? 1 : 2));
  }
}

namespace {

// A Codex session that made its first request at NOW and is delivered to a little later.
struct LossRig : AccountRig {
  LossRig() : AccountRig({"codex"}) {
    m.now = NOW;
    open();
    REQUIRE(refreshed("codex") == 1);
    m.now = NOW + 5000;
  }
  // The next request can come five minutes after the first. All windows are fresh until then.
  void check_request(bool expected) {
    m.now = NOW + 299'999;
    updates(10);
    CHECK(refreshed("codex") == 1);
    m.now = NOW + 300'000;
    updates(10);
    CHECK(refreshed("codex") == (expected ? 2 : 1));
  }
};

const char* window_id(bool weekly) { return weekly ? "10080m" : "300m"; }
AccountTelemetry known_period(bool weekly = false) {
  return reported("codex", window_id(weekly), 25.0, NOW, NOW + 10 * kHour);
}
AccountTelemetry lost_period(bool weekly = false) {
  return reported("codex", window_id(weekly), 10.0, NOW + 1000, std::nullopt);
}
// A successful read that brought only one of the two windows.
AccountTelemetry partial_read(bool weekly, double percent, std::optional<std::int64_t> resets_ms) {
  AccountTelemetry out = reported("codex", window_id(weekly), percent, NOW + 2000, resets_ms);
  out.read_ms = NOW + 2000;
  (weekly ? out.weekly_times : out.short_times).answered_ms = NOW + 2000;
  return out;
}

}  // namespace

TEST_CASE("U13e a failed read does not end the request for a lost period") {
  LossRig rig;
  rig.deliver_all({known_period(), lost_period(), failed_read("codex", kNoAnswer, NOW + 3000)},
                  false);
  CHECK(rig.percent("codex") == doctest::Approx(10.0));
  rig.check_request(true);
}

TEST_CASE("U13f a loss that only the runner saw makes the session read again") {
  for (const bool lost : {true, false}) {
    CAPTURE(lost);
    LossRig rig;
    AccountTelemetry combined = lost_period();
    if (lost) combined.short_times.reset_lost_ms = combined.short_window->observed_ms;
    rig.deliver(combined);
    CHECK(rig.percent("codex") == doctest::Approx(10.0));
    rig.check_request(lost);
  }
}

TEST_CASE("U13g a complete read clears each window, whatever arrives after it") {
  const AccountTelemetry weekly = reported("codex", "10080m", 60.0, NOW, std::nullopt);
  const AccountTelemetry empty = complete_read("codex", kNoLimits, NOW + 10'000);
  const AccountTelemetry failure = failed_read("codex", kNoAnswer, NOW + 20'000);
  const auto open = [&](AccountRig& rig) {
    rig.m.now = NOW;
    rig.open();
    rig.m.now = NOW + 20'000;
    rig.deliver(weekly);
    REQUIRE(rig.weekly_percent("codex") == doctest::Approx(60.0));
  };
  const auto check_failure = [&](const AccountRig& rig) {
    REQUIRE(rig.account("codex") != nullptr);
    CHECK(rig.account("codex")->problem == kNoAnswer);
    CHECK(rig.account("codex")->probe_failed);
  };

  for (const bool copy : {false, true})
    for (const bool failure_first : {false, true})
      for (const bool together : {false, true}) {
        CAPTURE(copy);
        CAPTURE(failure_first);
        CAPTURE(together);
        AccountTelemetry failed = failure;
        if (copy) failed.weekly_window = old_copy(weekly.weekly_window);
        const auto both = [&](const AccountTelemetry& complete) {
          return failure_first ? std::vector{failed, complete} : std::vector{complete, failed};
        };
        AccountRig rig({"codex"});
        open(rig);
        for (int round = 0; round < 2; ++round) {
          rig.deliver_all(both(empty), together);
          CHECK_FALSE(rig.short_window("codex").has_value());
          CHECK_FALSE(rig.weekly_window("codex").has_value());
          check_failure(rig);
        }
        rig.deliver(reported("codex", "10080m", 61.0, NOW + 10'000, std::nullopt));
        CHECK_FALSE(rig.weekly_window("codex").has_value());
        rig.deliver(reported("codex", "10080m", 61.0, NOW + 10'001, std::nullopt));
        CHECK(rig.weekly_percent("codex") == doctest::Approx(61.0));
        REQUIRE(rig.weekly_window("codex").has_value());
        CHECK(rig.weekly_window("codex")->state == MeterState::stale);
        check_failure(rig);

        // A complete reply that lacks only the weekly window.
        AccountRig one({"codex"});
        open(one);
        AccountTelemetry short_only = complete_read("codex", "", NOW + 10'000);
        short_only.short_window =
            reported("codex", "300m", 30.0, NOW + 10'000, std::nullopt).short_window;
        one.deliver_all(both(short_only), together);
        CHECK(one.percent("codex") == doctest::Approx(30.0));
        REQUIRE(one.short_window("codex").has_value());
        CHECK(one.short_window("codex")->state == MeterState::stale);
        CHECK_FALSE(one.weekly_window("codex").has_value());
        check_failure(one);
      }

  // The runner's snapshot of the clearing was replaced by that of the failure.
  AccountRig carried({"codex"});
  open(carried);
  AccountTelemetry failed = failure;
  failed.weekly_times.cleared_ms = NOW + 10'000;
  carried.deliver(failed);
  CHECK_FALSE(carried.weekly_window("codex").has_value());
  check_failure(carried);
}

TEST_CASE("U13g a reset kept from a cleared window goes with it, and nothing is read again") {
  const AccountTelemetry weekly = reported("codex", "10080m", 60.0, NOW, NOW + kHour);
  const AccountTelemetry more = reported("codex", "10080m", 70.0, NOW + 15'000, std::nullopt);
  const AccountTelemetry empty = complete_read("codex", kNoLimits, NOW + 10'000);
  for (const bool cleared_first : {false, true}) {
    CAPTURE(cleared_first);
    AccountRig rig({"codex"});
    rig.m.now = NOW;
    rig.open();
    REQUIRE(rig.refreshed("codex") == 1);
    rig.m.now = NOW + 20'000;
    rig.deliver(weekly);
    if (cleared_first) {
      rig.deliver_all({empty, more}, false);
    } else {
      rig.deliver(more);
      REQUIRE(rig.weekly_window("codex").has_value());
      REQUIRE(rig.weekly_window("codex")->resets_ms == NOW + kHour);  // the same period so far
      rig.deliver(empty);
    }
    CHECK(rig.weekly_percent("codex") == doctest::Approx(70.0));
    REQUIRE(rig.weekly_window("codex").has_value());
    CHECK(rig.weekly_window("codex")->state == MeterState::fresh);
    CHECK_FALSE(rig.weekly_window("codex")->resets_ms.has_value());
    CHECK(rig.account("codex")->problem.empty());
    CHECK_FALSE(rig.account("codex")->probe_failed);
    rig.m.now = NOW + 300'000;
    rig.updates(10);
    CHECK(rig.refreshed("codex") == 1);
  }
}

TEST_CASE("U13h a balance and its note are cleared and replaced together") {
  const std::string unreachable = "DeepSeek could not be reached";
  const auto balance = [](const char* total, const char* note, std::int64_t read) {
    AccountTelemetry out = complete_read("deepseek", "", read);
    out.balances = {{"CNY", total}};
    out.balance_available = std::string(note).empty();
    out.balance_state = MeterState::fresh;
    out.balance_observed_ms = read;
    out.note = note;
    return out;
  };
  const AccountTelemetry known = balance("0.00", "Balance insufficient for API calls", NOW);
  const AccountTelemetry no_key =
      complete_read("deepseek", "No API key for the balance", NOW + 10'000);
  const auto open = [&](AccountRig& rig) {
    rig.m.now = NOW;
    rig.open();
    rig.m.now = NOW + 20'000;
    rig.deliver(known);
    REQUIRE(rig.account("deepseek") != nullptr);
    REQUIRE(rig.account("deepseek")->balances.size() == 1);
  };
  const auto check = [&](const AccountRig& rig, const char* total, const std::string& note) {
    const AccountTelemetry& shown = *rig.account("deepseek");
    REQUIRE(shown.balances.size() == (total ? 1 : 0));
    if (total) CHECK(shown.balances[0].total == total);
    CHECK(shown.balance_state == (total ? MeterState::stale : MeterState::unavailable));
    CHECK(shown.note == note);
    CHECK(shown.problem == unreachable);
    CHECK(shown.probe_failed);
  };

  for (const bool copy : {false, true}) {
    CAPTURE(copy);
    AccountTelemetry failure = failed_read("deepseek", unreachable, NOW + 20'000);
    if (copy) {
      failure.balances = known.balances;
      failure.balance_available = known.balance_available;
      failure.balance_state = MeterState::stale;
      failure.balance_observed_ms = known.balance_observed_ms;
      failure.note = known.note;
    }
    for (const bool failure_first : {false, true})
      for (const bool together : {false, true}) {
        CAPTURE(failure_first);
        CAPTURE(together);
        AccountRig rig({"deepseek"});
        open(rig);
        rig.deliver_all(failure_first ? std::vector{failure, no_key} : std::vector{no_key, failure},
                        together);
        check(rig, nullptr, "");
        rig.deliver(balance("5.00", "", NOW + 15'000));
        check(rig, "5.00", "");
      }
    AccountRig kept({"deepseek"});
    open(kept);
    kept.deliver(failure);
    check(kept, "0.00", "Balance insufficient for API calls");
  }
}

TEST_CASE("U13i a lost period is answered only by a read of its own window") {
  const auto request_after = [](const std::vector<AccountTelemetry>& items, bool expected) {
    LossRig rig;
    rig.deliver_all(items, false);
    rig.check_request(expected);
  };
  for (const bool weekly : {false, true}) {
    CAPTURE(weekly);
    const AccountTelemetry known = known_period(weekly), lost = lost_period(weekly);
    // The read brought the other window. An old copy of the lost one proves nothing.
    AccountTelemetry other = partial_read(!weekly, 60.0, std::nullopt);
    for (const bool copy : {false, true}) {
      CAPTURE(copy);
      if (copy) (weekly ? other.weekly_window : other.short_window) =
          weekly ? lost.weekly_window : lost.short_window;
      request_after({known, lost, other}, true);
      request_after({known, other, lost}, true);
    }
    const AccountTelemetry own = partial_read(weekly, 12.0, NOW + 2 * kHour);
    request_after({known, lost, own}, false);
    request_after({known, own, lost}, false);
    request_after({known, lost, partial_read(weekly, 5.0, std::nullopt)}, false);
  }
}

TEST_CASE("U13i a complete read answers a loss from its own time on, a failed one never") {
  for (const bool in_time : {false, true}) {
    CAPTURE(in_time);
    LossRig rig;
    rig.deliver_all({known_period(), lost_period(),
                     complete_read("codex", kNoLimits, NOW + (in_time ? 1000 : 999))},
                    false);
    CHECK(rig.short_window("codex").has_value() == !in_time);
    if (!in_time) CHECK(rig.percent("codex") == doctest::Approx(10.0));
    rig.check_request(!in_time);
  }

  // The notification after the failure hides it, so only the loss is left to ask.
  LossRig rig;
  rig.deliver_all({known_period(), lost_period(), failed_read("codex", kNoAnswer, NOW + 3000),
                   reported("codex", "300m", 11.0, NOW + 4000, std::nullopt)},
                  false);
  CHECK(rig.percent("codex") == doctest::Approx(11.0));
  CHECK_FALSE(rig.account("codex")->probe_failed);
  rig.check_request(true);
}

TEST_CASE("U14 a failed read keeps the window that came with it") {
  AccountRig rig({"claude", "codex"});
  rig.open();
  AccountTelemetry item = reported("codex", "300m", 25.0, rig.m.now, rig.m.now + kHour);
  item.probe_failed = true;
  item.problem = "Codex did not answer in time";
  rig.deliver(item);
  REQUIRE(rig.short_window("codex").has_value());
  CHECK(rig.percent("codex") == doctest::Approx(25.0));
  CHECK(rig.short_window("codex")->state == MeterState::stale);
  CHECK(rig.account("codex")->problem == "Codex did not answer in time");
}

TEST_CASE("Session: an event without a percentage keeps the known one of the same period") {
  AccountRig rig({"claude"});
  rig.open();
  const std::int64_t reset = rig.m.now + kHour;
  rig.deliver(reported("claude", "five_hour", 25.0, rig.m.now, reset));
  rig.m.now += 1000;
  rig.deliver(reported("claude", "five_hour", std::nullopt, rig.m.now, reset));
  CHECK(rig.percent("claude") == doctest::Approx(25.0));

  // A new period has no known use yet.
  rig.deliver(reported("claude", "five_hour", std::nullopt, rig.m.now, reset + 5 * kHour));
  REQUIRE(rig.short_window("claude").has_value());
  CHECK_FALSE(rig.short_window("claude")->used_percent.has_value());
  CHECK(rig.short_window("claude")->resets_ms == reset + 5 * kHour);
}

TEST_CASE("Session: a full reply replaces windows and problem, a failed balance keeps its note") {
  AccountRig rig({"codex", "deepseek"});
  rig.open();
  rig.deliver(reported("codex", "300m", 25.0, rig.m.now, rig.m.now + kHour));
  rig.m.now += 1000;
  AccountTelemetry signed_out;
  signed_out.provider = "codex";
  signed_out.full_snapshot = true;
  signed_out.problem = "Sign in to Codex with ChatGPT to see usage";
  rig.deliver(signed_out);
  REQUIRE(rig.account("codex") != nullptr);
  CHECK_FALSE(rig.short_window("codex").has_value());
  CHECK(rig.account("codex")->problem == "Sign in to Codex with ChatGPT to see usage");
  CHECK_FALSE(rig.account("codex")->probe_failed);

  AccountTelemetry balance;
  balance.provider = "deepseek";
  balance.full_snapshot = true;
  balance.balances = {{"CNY", "0.00"}};
  balance.balance_available = false;
  balance.balance_state = MeterState::fresh;
  balance.balance_observed_ms = rig.m.now;
  balance.note = "Balance insufficient for API calls";
  rig.deliver(balance);
  rig.m.now += 1000;
  rig.deliver(failed_read("deepseek", "DeepSeek could not be reached"));
  const AccountTelemetry* deepseek = rig.account("deepseek");
  REQUIRE(deepseek != nullptr);
  REQUIRE(deepseek->balances.size() == 1);
  CHECK(deepseek->balances[0].total == "0.00");
  CHECK(deepseek->balance_state == MeterState::stale);
  CHECK(deepseek->note == "Balance insufficient for API calls");
  CHECK(deepseek->problem == "DeepSeek could not be reached");
}

TEST_CASE("U15 saving settings keeps usage until the account settings change") {
  AccountRig rig({"claude"});
  rig.open();
  ManualRunner* running = rig.start_run();
  AccountFeed from_run;  // only the runner of the active run reports from here on
  running->account = &from_run;
  const auto report = [&](double percent) {
    rig.m.now += 1000;
    from_run.items = {
        reported("claude", "five_hour", percent, rig.m.now, rig.m.now + kHour)};
    rig.session->update();
  };
  report(25.0);
  REQUIRE(rig.percent("claude") == doctest::Approx(25.0));

  rig.save([](Config& config) { config.limits.max_parallel = 2; });
  CHECK(rig.percent("claude") == doctest::Approx(25.0));
  report(30.0);
  CHECK(rig.percent("claude") == doctest::Approx(30.0));
  rig.save([](Config& config) { config.providers.at(0).model = "model-b"; });
  CHECK(rig.percent("claude") == doctest::Approx(30.0));

  rig.save([](Config& config) { config.providers.at(0).api_key_env = "CLAUDE_KEY"; });
  CHECK_FALSE(rig.short_window("claude").has_value());
  report(35.0);
  CHECK_FALSE(rig.short_window("claude").has_value());

  // Back to the first settings: the old runner still dates from before the last change.
  rig.save([](Config& config) { config.providers.at(0).api_key_env.clear(); });
  report(40.0);
  CHECK_FALSE(rig.short_window("claude").has_value());
  rig.end_run();
}

TEST_CASE("U16 stale or failed Codex usage is read again, at most every five minutes") {
  AccountRig rig({"claude", "codex", "deepseek"});
  rig.open();
  REQUIRE(rig.refreshed("codex") == 1);
  const int claude = rig.refreshed("claude"), deepseek = rig.refreshed("deepseek");
  const std::int64_t start = rig.m.now;
  rig.deliver(reported("codex", "300m", 25.0, start, start + 100 * kHour));
  rig.deliver(reported("claude", "five_hour", 25.0, start, start + kHour));
  rig.deliver(failed_read("deepseek", "DeepSeek could not be reached"));
  rig.updates(10);
  CHECK(rig.refreshed("codex") == 1);

  rig.m.now = start + 300'001;
  rig.updates(10);
  CHECK(rig.refreshed("codex") == 2);
  rig.m.now = start + 300'001 + 299'999;
  rig.updates(10);
  CHECK(rig.refreshed("codex") == 2);
  rig.m.now = start + 300'001 + 300'000;
  rig.updates(10);
  CHECK(rig.refreshed("codex") == 3);

  // The failure alone is a reason too, without any window.
  rig.save([](Config& config) { config.providers.at(1).enabled = false; });
  rig.save([](Config& config) { config.providers.at(1).enabled = true; });
  REQUIRE_FALSE(rig.short_window("codex").has_value());
  const int before = rig.refreshed("codex");
  rig.deliver(failed_read("codex", "Codex did not answer in time"));
  rig.updates(10);
  CHECK(rig.refreshed("codex") == before);
  rig.m.now += 300'000;
  rig.updates(10);
  CHECK(rig.refreshed("codex") == before + 1);

  // Time never asks for the others. Each of the two saves read DeepSeek once.
  CHECK(rig.refreshed("claude") == claude);
  CHECK(rig.refreshed("deepseek") == deepseek + 2);
}

TEST_CASE("U16 a Codex provider without a window and without a failure is not polled") {
  AccountRig rig({"codex"});
  rig.open();
  REQUIRE(rig.refreshed("codex") == 1);
  rig.m.now += 300'001;
  rig.updates(10);
  CHECK(rig.refreshed("codex") == 1);
}

TEST_CASE("U17 every enabled Codex provider is read at the start and after a save") {
  AccountRig rig({"codex"});
  const std::string exe = nexus_test::fake_program("fake_cli").string();
  json providers = json::array();
  for (const char* id : {"codex", "codex-2", "codex-off"})
    providers.push_back(json{{"id", id}, {"kind", "codex"}, {"exe", exe},
                             {"enabled", std::string(id) != "codex-off"}});
  write_file(rig.m.config_file(),
             json{{"schema", 1}, {"lead", "codex"}, {"providers", providers}}.dump());
  rig.open();
  REQUIRE(rig.session->config().providers.size() == 3);
  REQUIRE(rig.session->config().providers[1].kind == CliKind::codex);
  CHECK(rig.refreshed("codex") == 1);
  CHECK(rig.refreshed("codex-2") == 1);
  CHECK(rig.refreshed("codex-off") == 0);

  rig.save([](Config& config) { config.limits.max_parallel = 2; });
  CHECK(rig.refreshed("codex") == 2);
  CHECK(rig.refreshed("codex-2") == 2);
  CHECK(rig.refreshed("codex-off") == 0);
}

TEST_CASE("S7 the last usage is there after a restart, as stale") {
  AccountRig rig({"claude", "codex"});
  rig.open();
  const std::int64_t observed = rig.m.now;
  rig.deliver(reported("claude", "five_hour", 25.0, observed, observed + kHour));
  rig.deliver(reported("codex", "10080m", 60.0, observed, observed + 24 * kHour));
  rig.session.reset();

  rig.m.now += 60'000;
  rig.open();
  const auto claude = rig.short_window("claude");  // before any update
  REQUIRE(claude.has_value());
  CHECK(claude->used_percent.value_or(-1) == doctest::Approx(25.0));
  CHECK(claude->label == "5-hour limit");
  CHECK(claude->state == MeterState::stale);
  CHECK(claude->observed_ms == observed);
  REQUIRE(rig.account("codex") != nullptr);
  REQUIRE(rig.account("codex")->weekly_window.has_value());
  CHECK(rig.account("codex")->weekly_window->used_percent.value_or(-1) == doctest::Approx(60.0));

  // Restored times count: an older report loses, a newer one wins.
  rig.deliver(reported("claude", "five_hour", 10.0, observed - 1, observed + kHour));
  CHECK(rig.percent("claude") == doctest::Approx(25.0));
  rig.deliver(reported("claude", "five_hour", 40.0, rig.m.now, observed + kHour));
  CHECK(rig.percent("claude") == doctest::Approx(40.0));
  CHECK(rig.short_window("claude")->state == MeterState::fresh);
}

TEST_CASE("S8 usage is saved at most every five seconds, and at the latest at the end") {
  AccountRig rig({"claude"});
  rig.open();
  const std::int64_t observed = rig.m.now;
  const auto deliver = [&](double percent) {
    rig.deliver(reported("claude", "five_hour", percent, observed, observed + kHour));
  };
  const auto saved = [&] {
    const auto items = load_account_usage(rig.m.host, rig.session ? rig.session->config()
                                                                  : Config::defaults(),
                                          rig.m.now);
    const AccountTelemetry* found = telemetry_for(items, "claude");
    return found && found->short_window ? found->short_window->used_percent.value_or(-1) : -1;
  };

  // The file stays where it is and gets an old time after each write. Writing or replacing it
  // changes that time, so writing the same content again counts too.
  int writes = 0;
  std::optional<fs::file_time_type> marked;
  for (int i = 1; i <= 100; ++i) {
    deliver(i);
    if (!fs::exists(rig.usage_file())) continue;
    const fs::file_time_type written = fs::last_write_time(rig.usage_file());
    if (marked && written == *marked) continue;
    ++writes;
    fs::last_write_time(rig.usage_file(), written - std::chrono::hours(24));
    marked = fs::last_write_time(rig.usage_file());
  }
  REQUIRE(rig.percent("claude") == doctest::Approx(100.0));
  CHECK(writes <= 1);

  // Five seconds later the last change is written while the session goes on.
  rig.m.now += 5000;
  rig.session->update();
  CHECK(saved() == doctest::Approx(100.0));

  // Saving the settings writes it at once.
  deliver(55.0);
  rig.save([](Config& config) { config.limits.max_parallel = 2; });
  CHECK(saved() == doctest::Approx(55.0));

  deliver(66.0);
  rig.session.reset();
  CHECK(saved() == doctest::Approx(66.0));
}

TEST_CASE("S9 the demo neither reads nor writes saved usage") {
  for (const bool existing : {false, true}) {
    CAPTURE(existing);
    Machine m;
    const fs::path file = m.data() / "account-usage.json";
    const std::string text =
        json{{"schema", 1},
             {"accounts",
              json::array({json{{"provider", "claude"},
                                {"windows", json::array({json{{"id", "five_hour"},
                                                              {"used_percent", 25.0},
                                                              {"observed_ms", m.now.load()}}})}}})}}
            .dump();
    if (existing) {
      write_file(file, text);
      REQUIRE(load_account_usage(m.host, Config::defaults(), m.now).size() == 1);
    }
    SessionOptions options = m.options();
    options.demo = true;
    {
      Session session(options);
      CHECK(session.account_telemetry().empty());
      for (int i = 0; i < 20; ++i) {
        session.update();
        m.now += 1000;
      }
    }
    CHECK(fs::exists(file) == existing);
    if (existing) CHECK(read_file(file) == text);
  }
}

// ---- the runner of a run keeps the settings it was made with ------------------------------

TEST_CASE("Settings saved during a run give the next run its model and effort, not this one") {
  AccountRig rig({"claude"});
  rig.open();
  rig.save([](Config& config) {
    config.providers.at(0).model = "model-a";
    config.providers.at(0).effort = "low";
  });
  ManualRunner* running = rig.start_run();
  CHECK(rig.configs.back().providers.at(0).model == "model-a");
  CHECK(rig.configs.back().providers.at(0).effort == "low");

  rig.save([](Config& config) {
    config.providers.at(0).model = "model-b";
    config.providers.at(0).effort = "high";
  });
  CHECK(rig.session->busy());
  const auto plan = running->active_call("lead", TurnPurpose::plan);
  REQUIRE(plan.has_value());
  // The rest of this run stays with the runner that has the old settings.
  running->finish(*plan, TurnOutcome::ok, plan_text({writer("t1", "claude", {"src/a.txt"})}));
  REQUIRE(drive(*rig.session, rig.m, [&] {
    return running->active_call("t1", TurnPurpose::work).has_value();
  }));
  rig.end_run();

  rig.newest = nullptr;
  rig.start_run();
  CHECK(rig.configs.back().providers.at(0).model == "model-b");
  CHECK(rig.configs.back().providers.at(0).effort == "high");
  rig.end_run();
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
  const std::string cli_exe = nexus_test::fake_program("fake_cli").string();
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

// ---- M8 to M10: the model and reasoning level of each agent -------------------------------

namespace {

TurnEvent model_event(const std::string& model, bool model_reported, const std::string& effort,
                      bool effort_reported) {
  TurnEvent event;
  event.kind = TurnEventKind::model;
  event.model.model = model;
  event.model.effort = effort;
  event.model.model_reported = model_reported;
  event.model.effort_reported = effort_reported;
  return event;
}

void check_lead_model(const RunState& run, const std::string& model, bool model_reported,
                      const std::string& effort, bool effort_reported) {
  const AgentState* lead = run.agent("lead");
  REQUIRE(lead != nullptr);
  const std::optional<ModelInfo> info = current_model(*lead);
  REQUIRE(info.has_value());
  CHECK(info->model == model);
  CHECK(info->model_reported == model_reported);
  CHECK(info->effort == effort);
  CHECK(info->effort_reported == effort_reported);
}

}  // namespace

TEST_CASE("M8 a run shows the models of its events, whatever the settings say later") {
  AccountRig rig({"claude"});
  rig.open();
  const auto save_model = [&](const std::string& model, const std::string& effort) {
    rig.save([&](Config& config) {
      config.providers.at(0).model = model;
      config.providers.at(0).effort = effort;
    });
  };
  const auto finish_run = [&](ManualRunner* runner) {
    const auto plan = runner->active_call("lead", TurnPurpose::plan);
    REQUIRE(plan.has_value());
    runner->finish(*plan, TurnOutcome::ok, plan_text({}, "Answer"));
    REQUIRE(drive(*rig.session, rig.m, [&] { return !rig.session->busy(); }));
  };
  save_model("model-a", "low");
  ManualRunner* running = rig.start_run();
  const auto first_turn = running->active_call("lead", TurnPurpose::plan);
  REQUIRE(first_turn.has_value());
  running->emit(*first_turn, model_event("model-a", false, "low", false));
  running->emit(*first_turn, model_event("full-model-a", true, "low", false));
  rig.session->update();
  check_lead_model(rig.session->run(), "full-model-a", true, "low", false);

  save_model("model-b", "high");
  rig.updates(3);
  REQUIRE(rig.session->busy());
  check_lead_model(rig.session->run(), "full-model-a", true, "low", false);
  finish_run(running);
  REQUIRE(rig.session->history().size() == 1);
  const std::string first_run = rig.session->history()[0].id;

  rig.newest = nullptr;
  ManualRunner* second = rig.start_run();
  const auto second_turn = second->active_call("lead", TurnPurpose::plan);
  REQUIRE(second_turn.has_value());
  second->emit(*second_turn, model_event("model-b", false, "high", false));
  rig.session->update();
  check_lead_model(rig.session->run(), "model-b", false, "high", false);
  finish_run(second);

  std::string error;
  REQUIRE(rig.session->open_run(first_run, error));
  check_lead_model(rig.session->run(), "full-model-a", true, "low", false);
  rig.session.reset();  // and after a restart
  rig.open();
  REQUIRE(rig.session->open_run(first_run, error));
  check_lead_model(rig.session->run(), "full-model-a", true, "low", false);
}

// V4 of docs/design/chat-markdown-chrome.md, section 4: the configured models captured at
// the start of a run do not change when settings are saved, and a key in one is redacted.
TEST_CASE("V4 configured models are fixed at the start of a run and a key in one is redacted") {
  AccountRig rig({"claude", "deepseek"});
  const std::string key = "registry-only-key-0123456789";
  rig.m.user["DEEPSEEK_API_KEY"] = key;
  rig.open();
  rig.save([&](Config& config) {
    for (ProviderConfig& provider : config.providers) {
      if (provider.id == "claude") {
        provider.model = "model-a";
        provider.effort = "low";
      } else if (provider.id == "deepseek") {
        provider.model = "ds-" + key;
        provider.effort = "max";
      }
    }
  });
  rig.start_run();
  rig.updates(2);
  const AgentState* lead = rig.session->run().agent("lead");
  REQUIRE(lead != nullptr);
  const RunState& run = rig.session->run();
  std::optional<ModelInfo> info = current_model(run, *lead);
  REQUIRE(info.has_value());
  CHECK(info->model == "model-a");
  CHECK_FALSE(info->model_reported);
  CHECK(info->effort == "low");
  CHECK_FALSE(info->effort_reported);
  REQUIRE(run.configured_models.count("deepseek") == 1);
  CHECK(run.configured_models.at("deepseek").model == "ds-[redacted]");
  CHECK_FALSE(has(run.configured_models.at("deepseek").model, key));

  // Saving different settings during the run changes nothing in this run.
  rig.save([&](Config& config) {
    for (ProviderConfig& provider : config.providers) {
      if (provider.id == "claude") {
        provider.model = "model-b";
        provider.effort = "high";
      }
    }
  });
  rig.updates(2);
  const AgentState* lead_after = rig.session->run().agent("lead");
  REQUIRE(lead_after != nullptr);
  info = current_model(rig.session->run(), *lead_after);
  REQUIRE(info.has_value());
  CHECK(info->model == "model-a");
  CHECK(info->effort == "low");
  rig.end_run();
  for (const fs::path& file : files_below(rig.m.data())) {
    CAPTURE(utf8(file));
    CHECK_FALSE(has(read_file(file), key));
  }
}

TEST_CASE("M9 a turn that only names its model is still a rejected start") {
  for (const bool named : {false, true}) {
    CAPTURE(named);
    Rig rig;
    rig.request.lead_provider = "claude";
    REQUIRE(rig.start());
    REQUIRE(rig.run_until([&] { return rig.call_id("lead", TurnPurpose::plan).has_value(); }));
    const std::uint64_t planning = *rig.call_id("lead", TurnPurpose::plan);
    std::string steer, error;
    REQUIRE(rig.engine->steer("Use CMake", steer, error));
    rig.tick();
    // The direction waits for the next turn of the lead, whose prompt carries it.
    rig.finish(planning, plan_text({task("t1", "claude")}));
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::plan).size() == 2;
    }));
    const std::uint64_t first = rig.runner.ids("lead", TurnPurpose::plan)[1];
    REQUIRE(has(rig.prompt_of(first), "[Nexus steering " + steer + "]\nUse CMake"));
    if (named) {
      rig.runner.emit(first, model_event("model-a", false, "high", false));
      rig.tick();
      check_lead_model(rig.state, "model-a", false, "high", false);
      const Event& event = rig.events.back();
      CHECK(event.kind == EventKind::model);
      CHECK(event.agent == "lead");
      CHECK(event.provider == "claude");
      CHECK(event.turn == first);
    }
    rig.runner.finish(first, TurnOutcome::unavailable, "", "Not logged in");
    REQUIRE(rig.run_until([&] {
      return rig.runner.ids("lead", TurnPurpose::plan).size() == 3;
    }));
    const std::uint64_t second = rig.runner.ids("lead", TurnPurpose::plan)[2];
    REQUIRE(rig.runner.find(second)->request.provider == "codex");
    // A lost turn would leave the direction uncertain. A rejected start delivers it again.
    CHECK(has(rig.prompt_of(second), "[Nexus steering " + steer + "]\nUse CMake"));
    CHECK(rig.steering(steer)->state == SteeringState::delivered);
    CHECK(rig.count(EventKind::steering_uncertain) == 0);

    // The model of the first provider is not carried over to the second.
    REQUIRE(rig.state.agent("lead") != nullptr);
    CHECK_FALSE(current_model(*rig.state.agent("lead")).has_value());
    rig.runner.emit(second, model_event("gpt-x", true, "", false));
    rig.tick();
    check_lead_model(rig.state, "gpt-x", true, "", false);
  }
}

TEST_CASE("M10 a key inside a model name is redacted in state and file") {
  AccountRig rig({"claude", "deepseek"});
  const std::string key = "registry-only-key-0123456789";
  rig.m.user["DEEPSEEK_API_KEY"] = key;
  rig.open();
  ManualRunner* running = rig.start_run();
  const auto turn = running->active_call("lead", TurnPurpose::plan);
  REQUIRE(turn.has_value());
  running->emit(*turn, model_event("proxy-" + key, true, "level-" + key, true));
  rig.session->update();
  check_lead_model(rig.session->run(), "proxy-[redacted]", true, "level-[redacted]", true);
  rig.end_run();
  rig.session.reset();

  int model_lines = 0;
  for (const fs::path& file : files_below(rig.m.data() / "runs")) {
    CHECK_FALSE(has(read_file(file), key));
    for (const Event& event : read_events(file)) {
      if (event.kind != EventKind::model) continue;
      ++model_lines;
      REQUIRE(event.model.has_value());
      CHECK(event.model->model == "proxy-[redacted]");
      CHECK(event.model->effort == "level-[redacted]");
    }
  }
  CHECK(model_lines == 1);
}

TEST_CASE("M10 the session redacts a value before it shortens it to 128 bytes") {
  // The scripted runner sends each value as it is, so only the session can know the key.
  // A cut before the redaction would leave only the first few bytes of it, so these are unique.
  const std::string key = "zqx-registry-only-key-0123456789";
  REQUIRE(key.size() == 32);
  const std::string start(120, 'm'), longest(128, 'm');
  for (const bool has_key : {true, false}) {
    CAPTURE(has_key);
    AccountRig rig({"claude", "deepseek"});
    if (has_key) rig.m.user["DEEPSEEK_API_KEY"] = key;
    rig.open();
    ManualRunner* running = rig.start_run();
    const auto turn = running->active_call("lead", TurnPurpose::plan);
    REQUIRE(turn.has_value());
    const auto shown = [&](const std::string& value) {
      running->emit(*turn, model_event(value, true, value, true));
      rig.session->update();
      const AgentState* lead = rig.session->run().agent("lead");
      REQUIRE(lead != nullptr);
      const std::optional<ModelInfo> info = current_model(*lead);
      REQUIRE(info.has_value());
      CHECK(info->effort == info->model);  // the same rule for both
      return info->model;
    };

    if (has_key) {
      const std::string crossing = shown(start + key);
      CHECK(crossing.size() <= 128);
      CHECK(crossing.starts_with(start));
      CHECK_FALSE(has(crossing, key.substr(0, 3)));
    }
    CHECK(shown(longest) == longest);
    const std::string cut = shown(std::string(200, 'n'));
    CHECK(cut.size() <= 128);
    CHECK(cut.starts_with("nnnn"));
    CHECK(shown("model-a\nsecond line") == "model-a");
    rig.end_run();
    rig.session.reset();

    int model_lines = 0;
    for (const fs::path& file : files_below(rig.m.data() / "runs")) {
      const std::string text = read_file(file);
      CHECK_FALSE(has(text, key.substr(0, 3)));
      CHECK_FALSE(has(text, "second line"));
      for (const Event& event : read_events(file)) {
        if (event.kind != EventKind::model) continue;
        ++model_lines;
        REQUIRE(event.model.has_value());
        CHECK(event.model->model.size() <= 128);
        CHECK(event.model->effort.size() <= 128);
      }
    }
    CHECK(model_lines == (has_key ? 4 : 3));
  }
}

TEST_CASE("The demo names a model and a reasoning level for its turns") {
  Machine m;
  SessionOptions options = m.options();
  options.demo = true;
  Session session(options);
  const auto shown = [&]() -> std::optional<ModelInfo> {
    const AgentState* lead = session.run().agent("lead");
    return lead ? current_model(*lead) : std::nullopt;
  };
  for (int i = 0; i < 200 && !shown(); ++i) {
    session.update();
    m.now += 10;
  }
  REQUIRE(shown().has_value());
  CHECK(shown()->model == "demo-" + session.run().agent("lead")->provider);
  CHECK(shown()->effort == "medium");
}

// ---- desktop user prompts: events, history and stale ids (t1 design, H1 to H3) --------

TEST_CASE("H1 and H2 prompt metadata replays as interrupted or uncertain and history is not actionable") {
  // Metadata round trip: previews and deadlines stay in memory.
  Event open = event_of(EventKind::prompt_opened, 1, 10);
  open.agent = "lead";
  open.provider = "claude";
  open.turn = 2;
  UserPrompt question;
  question.id = "inst-1-p1";
  question.agent = "lead";
  question.provider = "claude";
  question.text = "Which branch?";
  question.cwd = "C:/work";
  question.turn = 2;
  question.kind = PromptKind::question;
  question.state = PromptState::pending;
  question.deadline_ms = 123456;
  open.prompt = question;
  const std::string line = to_line(open);
  const json doc = json::parse(line);
  CHECK(doc["kind"] == "prompt_opened");
  CHECK(doc["agent"] == "lead");
  CHECK(doc["provider"] == "claude");
  CHECK(doc["turn"] == 2);
  REQUIRE(doc.contains("prompt"));
  CHECK(doc["prompt"]["id"] == "inst-1-p1");
  CHECK(doc["prompt"]["kind"] == "question");
  CHECK(doc["prompt"]["state"] == "pending");
  CHECK_FALSE(doc["prompt"].contains("text"));
  CHECK_FALSE(doc["prompt"].contains("cwd"));
  CHECK_FALSE(doc["prompt"].contains("deadline_ms"));
  const std::optional<Event> read = event_from_line(line);
  REQUIRE(read.has_value());
  REQUIRE(read->prompt.has_value());
  CHECK(read->prompt->id == "inst-1-p1");
  CHECK(read->prompt->kind == PromptKind::question);
  CHECK(read->prompt->state == PromptState::pending);
  CHECK(read->agent == "lead");
  CHECK(read->provider == "claude");
  CHECK(read->turn == 2);
  CHECK(read->prompt->text.empty());
  CHECK(read->prompt->cwd.empty());
  CHECK(read->prompt->deadline_ms == 0);

  Event changed = event_of(EventKind::prompt_changed, 2, 11);
  changed.agent = "t1";
  changed.provider = "claude";
  changed.turn = 3;
  UserPrompt approval;
  approval.id = "inst-1-p2";
  approval.agent = "t1";
  approval.provider = "claude";
  approval.text = "echo secret";
  approval.cwd = "C:/work";
  approval.turn = 3;
  approval.kind = PromptKind::command;
  approval.state = PromptState::submitted;
  approval.deadline_ms = 999999;
  changed.prompt = approval;
  const std::string changed_line = to_line(changed);
  const json changed_doc = json::parse(changed_line);
  CHECK(changed_doc["kind"] == "prompt_changed");
  CHECK(changed_doc["agent"] == "t1");
  CHECK(changed_doc["provider"] == "claude");
  CHECK(changed_doc["turn"] == 3);
  CHECK(changed_doc["prompt"]["kind"] == "command");
  CHECK(changed_doc["prompt"]["state"] == "submitted");
  CHECK_FALSE(changed_doc["prompt"].contains("text"));
  const std::optional<Event> changed_read = event_from_line(changed_line);
  REQUIRE(changed_read.has_value());
  REQUIRE(changed_read->prompt.has_value());
  CHECK(changed_read->prompt->state == PromptState::submitted);
  CHECK(changed_read->prompt->text.empty());
  CHECK(changed_read->prompt->cwd.empty());
  CHECK(changed_read->prompt->deadline_ms == 0);

  Machine m;
  m.settings({"claude"});
  const fs::path run_folder = m.data() / "runs" / "prompt-history";
  fs::create_directories(run_folder);
  std::vector<std::string> lines;
  Event start = event_of(EventKind::run_started, 1, 100);
  start.text = "Old prompt";
  start.ref = canonical_utf8(m.work_a);
  start.provider = "claude";
  lines.push_back(to_line(start));
  Event plan_event = event_of(EventKind::plan_ready, 2, 101);
  Plan plan;
  PlanTask task_one;
  task_one.id = "t1";
  task_one.title = "Title of t1";
  task_one.role = "general";
  task_one.provider = "claude";
  task_one.instructions = "Do t1";
  plan.tasks.push_back(task_one);
  plan_event.plan = plan;
  lines.push_back(to_line(plan_event));

  Event pending = event_of(EventKind::prompt_opened, 3, 102);
  pending.agent = "lead";
  pending.provider = "claude";
  pending.turn = 1;
  pending.prompt = question;
  lines.push_back(to_line(pending));

  Event open_approval = event_of(EventKind::prompt_opened, 4, 103);
  open_approval.agent = "t1";
  open_approval.provider = "claude";
  open_approval.turn = 2;
  approval.state = PromptState::pending;
  open_approval.prompt = approval;
  lines.push_back(to_line(open_approval));
  Event submitted = event_of(EventKind::prompt_changed, 5, 104);
  submitted.agent = "t1";
  submitted.provider = "claude";
  submitted.turn = 2;
  UserPrompt submitted_prompt = approval;
  submitted_prompt.state = PromptState::submitted;
  submitted.prompt = submitted_prompt;
  lines.push_back(to_line(submitted));

  // A malformed prompt record between old events must not break later lines.
  lines.push_back(R"({"seq":6,"time_ms":105,"kind":"prompt_opened","agent":"lead","provider":"claude","turn":1,"prompt":{"id":"inst-1-p3","kind":"bogus","state":"pending"}})");
  Event after = event_of(EventKind::text, 7, 106);
  after.agent = "lead";
  after.provider = "claude";
  after.turn = 1;
  after.text = "Still readable";
  lines.push_back(to_line(after));
  std::string file_text;
  for (const std::string& entry : lines) file_text += entry + "\n";
  write_file(run_folder / "events.jsonl", file_text);

  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.open_run("prompt-history", error));
  CHECK(error.empty());
  CHECK(session.run().viewing_history);
  CHECK_FALSE(session.run().live);
  CHECK_FALSE(session.busy());
  CHECK(total_starts(made) == 0);
  session.update();
  CHECK(total_starts(made) == 0);
  REQUIRE(session.run().prompts.size() == 2);
  CHECK(session.run().prompts[0].id == "inst-1-p1");
  const UserPrompt* interrupted = nullptr;
  const UserPrompt* uncertain = nullptr;
  for (const UserPrompt& prompt : session.run().prompts) {
    if (prompt.id == "inst-1-p1") interrupted = &prompt;
    if (prompt.id == "inst-1-p2") uncertain = &prompt;
  }
  REQUIRE(interrupted != nullptr);
  REQUIRE(uncertain != nullptr);
  CHECK(interrupted->state == PromptState::interrupted);
  CHECK(uncertain->state == PromptState::uncertain);
  CHECK(interrupted->agent == "lead");
  CHECK(interrupted->provider == "claude");
  CHECK(interrupted->turn == 1);
  CHECK(uncertain->agent == "t1");
  CHECK(uncertain->provider == "claude");
  CHECK(uncertain->turn == 2);
  for (const UserPrompt* prompt : {interrupted, uncertain}) {
    CHECK(prompt->text.empty());
    CHECK(prompt->cwd.empty());
    CHECK(prompt->deadline_ms == 0);
  }
  const AgentState* lead = session.run().agent("lead");
  REQUIRE(lead != nullptr);
  bool readable = false;
  for (const TranscriptEntry& entry : lead->transcript)
    if (entry.text == "Still readable") readable = true;
  CHECK(readable);
  error.clear();
  CHECK_FALSE(session.respond_to_prompt("inst-1-p1", PromptAction::answer, "main", error));
  CHECK(error == "No active run");
  CHECK(total_starts(made) == 0);

  // An old log without prompt events keeps its transcript and shows no prompt rows.
  const fs::path old_folder = m.data() / "runs" / "old-log";
  fs::create_directories(old_folder);
  std::vector<std::string> old_lines;
  Event old_start = event_of(EventKind::run_started, 1, 200);
  old_start.text = "Older prompt";
  old_start.ref = canonical_utf8(m.work_a);
  old_start.provider = "claude";
  old_lines.push_back(to_line(old_start));
  Event old_text = event_of(EventKind::text, 2, 201);
  old_text.agent = "lead";
  old_text.provider = "claude";
  old_text.turn = 1;
  old_text.text = "Old transcript";
  old_lines.push_back(to_line(old_text));
  std::string old_file;
  for (const std::string& entry : old_lines) old_file += entry + "\n";
  write_file(old_folder / "events.jsonl", old_file);
  error.clear();
  REQUIRE(session.open_run("old-log", error));
  CHECK(error.empty());
  CHECK(session.run().prompts.empty());
  const AgentState* old_lead = session.run().agent("lead");
  REQUIRE(old_lead != nullptr);
  bool old_readable = false;
  for (const TranscriptEntry& entry : old_lead->transcript)
    if (entry.text == "Old transcript") old_readable = true;
  CHECK(old_readable);
  CHECK(total_starts(made) == 0);
}

TEST_CASE("H3 a stale prompt id from an earlier run cannot match a new run") {
  const auto asking_plan = [](const std::string& question) {
    return json{{"reply", ""},
                {"tasks", json::array()},
                {"user_question", question},
                {"steering", json::array()}}
        .dump();
  };

  SUBCASE("a new conversation after cancellation does not accept the old id") {
    Machine m;
    m.settings({"claude"});
    std::vector<ManualRunner*> made;
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.select_workspace(utf8(m.work_a), error));
    REQUIRE(session.submit(submit_request("First", ""), error));
    REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));
    ManualRunner* runner = execution_runner(made);
    REQUIRE(runner != nullptr);
    REQUIRE(runner->calls.size() == 1);
    const std::uint64_t plan = runner->calls.back().id;
    runner->finish(plan, TurnOutcome::ok, asking_plan("Which branch?"));
    REQUIRE(drive(session, m, [&] { return !session.run().prompts.empty(); }));
    REQUIRE(session.run().prompts.size() == 1);
    const std::string stale_id = session.run().prompts[0].id;
    CHECK(session.run().prompts[0].state == PromptState::pending);
    session.cancel();
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(session.run().prompts[0].state == PromptState::cancelled);

    const int before = total_starts(made);
    error.clear();
    REQUIRE(session.submit(submit_request("Second", ""), error));
    REQUIRE(drive(session, m, [&] { return total_starts(made) > before; }));
    ManualRunner* second = running_runner(made);
    REQUIRE(second != nullptr);
    CHECK(session.run().prompts.empty());
    error.clear();
    CHECK_FALSE(session.respond_to_prompt(stale_id, PromptAction::answer, "main", error));
    CHECK(error == "Prompt is no longer pending");
    CHECK(session.run().prompts.empty());

    const std::uint64_t second_plan = second->calls.back().id;
    second->finish(second_plan, TurnOutcome::ok, plan_text({}, "Second answer"));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(session.run().status == RunStatus::done);
  }

  SUBCASE("in-session Continue conversation starts a new run with no pending prompt") {
    Machine m;
    m.settings({"claude"});
    std::vector<ManualRunner*> made;
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.select_workspace(utf8(m.work_a), error));
    REQUIRE(session.submit(submit_request("Conversation", ""), error));
    REQUIRE(drive(session, m, [&] { return execution_runner(made) != nullptr; }));
    ManualRunner* runner = execution_runner(made);
    REQUIRE(runner != nullptr);
    const std::uint64_t plan = runner->calls.back().id;
    runner->finish(plan, TurnOutcome::ok, plan_text({}, "Conversation answer"));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    REQUIRE(session.can_continue());

    const int before = total_starts(made);
    SubmitRequest cont = submit_request("Continue", "");
    cont.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(cont, error));
    REQUIRE(drive(session, m, [&] { return total_starts(made) > before; }));
    ManualRunner* continued = running_runner(made);
    REQUIRE(continued != nullptr);
    const TurnRequest& request = continued->calls.back().request;
    CHECK_FALSE(has(request.prompt, "[Nexus user answer]"));
    CHECK(session.run().prompts.empty());
    const std::uint64_t continued_plan = continued->calls.back().id;
    continued->finish(continued_plan, TurnOutcome::ok, plan_text({}, "Continued answer"));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(session.run().status == RunStatus::done);
  }
}
