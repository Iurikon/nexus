// Provider fallback order and no-lead-to-DeepSeek contract tests (checks F17-F21).
// Spec: docs/design/releases-ports-scores.md sections 6.3 and 6.5.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/config.h>
#include <nexus/engine.h>
#include <nexus/events.h>
#include <nexus/provider_order.h>
#include <nexus/session.h>
#include <nexus/turn.h>

namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;

namespace {

const std::string kNoLeadDeepSeek =
    "No provider is available to lead. DeepSeek does not take over on its own; choose it as the "
    "lead to go on with it.";

ProviderStatus make_status(std::string id, bool available) {
  ProviderStatus s;
  s.id = std::move(id);
  s.label = s.id;
  s.available = available;
  return s;
}

std::vector<ProviderStatus> four_providers(bool claude = true, bool codex = true,
                                           bool gemini = true, bool deepseek = true) {
  return {
      make_status("claude", claude),
      make_status("codex", codex),
      make_status("gemini", gemini),
      make_status("deepseek", deepseek),
  };
}

std::string utf8(const fs::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

void write_file(const fs::path& path, std::string_view text = "x") {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

fs::path fake_exe(const fs::path& dir, std::string_view name) {
#ifdef _WIN32
  const fs::path path = dir / (std::string(name) + ".exe");
#else
  const fs::path path = dir / std::string(name);
#endif
  write_file(path, "fake");
#ifndef _WIN32
  fs::permissions(path, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec,
                  fs::perm_options::add);
#endif
  return path;
}

struct FakeRunner final : TurnRunner {
  std::function<TurnEvent(std::uint64_t, const TurnRequest&)> on_start;
  std::vector<TurnRequest> calls;

  void start(std::uint64_t id, const TurnRequest& req) override {
    calls.push_back(req);
    TurnEvent session;
    session.turn = id;
    session.kind = TurnEventKind::session;
    session.ref = "session-" + req.agent + "-" + req.provider;
    events_.push_back(std::move(session));
    events_.push_back(on_start(id, req));
  }
  void cancel(std::uint64_t) override {}
  std::vector<TurnEvent> poll() override {
    std::vector<TurnEvent> out;
    out.swap(events_);
    return out;
  }

  std::vector<TurnEvent> events_;
};

TurnEvent ok_turn(std::uint64_t id, std::string text) {
  TurnEvent e;
  e.turn = id;
  e.kind = TurnEventKind::finished;
  e.outcome = TurnOutcome::ok;
  e.result = std::move(text);
  return e;
}

TurnEvent limited_turn(std::uint64_t id, std::string text = "Usage limit reached") {
  TurnEvent e;
  e.turn = id;
  e.kind = TurnEventKind::finished;
  e.outcome = TurnOutcome::limited;
  e.text = std::move(text);
  return e;
}

std::string one_task_plan(const std::string& provider) {
  return json{
      {"reply", ""},
      {"tasks",
       json::array({{{"id", "t1"},
                     {"title", "Work"},
                     {"role", "agent-implementer"},
                     {"provider", provider},
                     {"instructions", "Do it."},
                     {"access", "read"},
                     {"paths", json::array()},
                     {"depends_on", json::array()},
                     {"reviews", json::array()}}})},
      {"user_question", ""}}
      .dump();
}

std::string done_report() {
  return json{{"status", "done"},
              {"summary", "Done"},
              {"report", "Done"},
              {"files_changed", json::array()},
              {"messages", json::array()},
              {"verdict", "none"},
              {"findings", json::array()},
              {"user_question", ""}}
      .dump();
}

}  // namespace

TEST_CASE("section 6.3: fallback_providers order and no_lead_text") {
  const auto all = four_providers();
  CHECK(fallback_providers(all, {}, "claude", false) ==
        std::vector<std::string>{"codex", "gemini", "deepseek"});
  CHECK(fallback_providers(all, {}, "claude", true) ==
        std::vector<std::string>{"codex", "gemini"});
  CHECK(fallback_providers(all, {}, "codex", true) ==
        std::vector<std::string>{"gemini", "claude"});
  CHECK(fallback_providers(all, {"codex", "gemini"}, "claude", false) ==
        std::vector<std::string>{"deepseek"});
  CHECK(fallback_providers(all, {"codex", "gemini"}, "claude", true).empty());

  CHECK(no_lead_text(four_providers(false, false, false, true), {}) == kNoLeadDeepSeek);
  CHECK(no_lead_text(four_providers(false, false, false, false), {}) ==
        "No provider is available");
  CHECK(no_lead_text(four_providers(false, false, false, true), {"deepseek"}) ==
        "No provider is available");
}

TEST_CASE("F17: task fallback order is codex -> gemini -> deepseek") {
  FakeRunner runner;
  std::vector<std::string> task_providers;
  runner.on_start = [&](std::uint64_t id, const TurnRequest& req) {
    if (req.agent == "lead" && req.purpose == TurnPurpose::plan)
      return ok_turn(id, one_task_plan("claude"));
    if (req.agent == "t1") {
      task_providers.push_back(req.provider);
      if (req.provider == "claude" || req.provider == "codex" || req.provider == "gemini")
        return limited_turn(id);
      return ok_turn(id, done_report());
    }
    return ok_turn(id, done_report());
  };

  std::int64_t clock = 1000;
  EngineDeps deps;
  deps.runner = &runner;
  deps.now_ms = [&] { return clock += 10; };
  Engine engine(deps);

  RunRequest req;
  req.prompt = "Go";
  req.workspace = ".";
  req.lead_provider = "claude";
  std::string err;
  REQUIRE(engine.start(req, four_providers(), Limits{}, err));
  RunState state;
  for (int i = 0; i < 100 && engine.active(); ++i)
    for (const Event& e : engine.pump()) apply(state, e);

  CHECK(task_providers == std::vector<std::string>{"claude", "codex", "gemini", "deepseek"});
  CHECK(state.status == RunStatus::done);
}

TEST_CASE("F18: lead unavailable with only DeepSeek left refuses start with no events") {
  FakeRunner runner;
  EngineDeps deps;
  deps.runner = &runner;
  deps.now_ms = [] { return std::int64_t{1000}; };
  Engine engine(deps);

  RunRequest req;
  req.prompt = "Go";
  req.workspace = ".";
  req.lead_provider = "claude";
  std::string err;
  CHECK_FALSE(engine.start(req, four_providers(false, false, false, true), Limits{}, err));
  CHECK(err == kNoLeadDeepSeek);
  CHECK(engine.pump().empty());
  CHECK(runner.calls.empty());
}

TEST_CASE("F19: lead reaches limit while planning with only DeepSeek left") {
  FakeRunner runner;
  runner.on_start = [](std::uint64_t id, const TurnRequest&) {
    return limited_turn(id, "Usage limit reached");
  };

  std::int64_t clock = 1000;
  EngineDeps deps;
  deps.runner = &runner;
  deps.now_ms = [&] { return clock += 10; };
  Engine engine(deps);

  RunRequest req;
  req.prompt = "Go";
  req.workspace = ".";
  req.lead_provider = "claude";
  std::string err;
  REQUIRE(engine.start(req, four_providers(true, false, false, true), Limits{}, err));

  RunState state;
  for (int i = 0; i < 50 && engine.active(); ++i)
    for (const Event& e : engine.pump()) apply(state, e);

  CHECK(state.status == RunStatus::failed);
  CHECK(state.summary.find("Usage limit reached") != std::string::npos);
  CHECK(state.summary.find(kNoLeadDeepSeek) != std::string::npos);
  for (const TurnRequest& call : runner.calls) CHECK(call.provider != "deepseek");
}

TEST_CASE("F20: lead on codex out with gemini and claude available moves to gemini") {
  FakeRunner runner;
  runner.on_start = [](std::uint64_t id, const TurnRequest& req) {
    if (req.provider == "codex") return limited_turn(id);
    return ok_turn(
        id, json{{"reply", "Done on gemini"}, {"tasks", json::array()}, {"user_question", ""}}.dump());
  };

  std::int64_t clock = 1000;
  EngineDeps deps;
  deps.runner = &runner;
  deps.now_ms = [&] { return clock += 10; };
  Engine engine(deps);

  RunRequest req;
  req.prompt = "Go";
  req.workspace = ".";
  req.lead_provider = "codex";
  std::string err;
  REQUIRE(engine.start(req, four_providers(), Limits{}, err));

  RunState state;
  for (int i = 0; i < 50 && engine.active(); ++i)
    for (const Event& e : engine.pump()) apply(state, e);

  REQUIRE(runner.calls.size() == 2);
  CHECK(runner.calls[0].provider == "codex");
  CHECK(runner.calls[1].provider == "gemini");
  CHECK(state.status == RunStatus::done);
}

TEST_CASE("F21: session replay_provider follows fallback order and respects explicit DeepSeek pick") {
  static std::atomic<int> count{0};
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("nexus-test-fallback-" + std::to_string(stamp) + "-" +
                         std::to_string(++count));
  struct Cleanup {
    fs::path p;
    ~Cleanup() {
      std::error_code ignored;
      fs::remove_all(p, ignored);
    }
  } cleanup{root};

  const fs::path local = root / "local";
  const fs::path home = root / "home";
  const fs::path work = root / "work";
  const fs::path bin = root / "bin";
  for (const fs::path& d : {local, home, work, bin}) fs::create_directories(d);
  const fs::path exe = fake_exe(bin, "cli");

  HostEnv host;
  host.home = home;
  host.local_app_data = local;
  host.vars["DEEPSEEK_API_KEY"] = "fake-key";
  host.registry = [](EnvScope, std::string_view) { return std::optional<std::string>(); };

  auto write_cfg = [&](const std::vector<std::string>& enabled) {
    json providers = json::array();
    for (const char* id : {"claude", "codex", "gemini", "deepseek"})
      providers.push_back(
          json{{"id", id},
               {"enabled", std::find(enabled.begin(), enabled.end(), id) != enabled.end()},
               {"exe", utf8(exe)}});
    write_file(local / "Nexus" / "config.json",
               json{{"schema", 1}, {"lead", "claude"}, {"providers", providers}}.dump());
  };

  std::int64_t clock = 1'798'081'445'000;
  std::string last_lead_provider;
  auto make_runner = [&](const Config&, const HostEnv&) {
    auto r = std::make_unique<FakeRunner>();
    r->on_start = [&](std::uint64_t id, const TurnRequest& req) {
      if (req.agent == "lead") last_lead_provider = req.provider;
      return ok_turn(
          id, json{{"reply", "Hi"}, {"tasks", json::array()}, {"user_question", ""}}.dump());
    };
    return r;
  };

  // Run 1: chat led by claude.
  write_cfg({"claude", "codex", "deepseek"});
  std::string run_id;
  {
    SessionOptions opts;
    opts.host = host;
    opts.now_ms = [&] { return clock += 10; };
    opts.workspace = utf8(work);
    opts.make_runner = make_runner;
    Session s(opts);
    SubmitRequest req;
    req.prompt = "First turn";
    req.workspace = utf8(work);
    req.lead = "claude";
    std::string err;
    REQUIRE(s.submit(req, err));
    for (int i = 0; i < 100 && s.busy(); ++i) s.update();
    REQUIRE(!s.busy());
    REQUIRE(!s.history().empty());
    run_id = s.history()[0].id;
  }

  // Case 1: claude gone, codex and deepseek available -> replay picks codex.
  write_cfg({"codex", "deepseek"});
  {
    SessionOptions opts;
    opts.host = host;
    opts.now_ms = [&] { return clock += 10; };
    opts.workspace = utf8(work);
    opts.make_runner = make_runner;
    Session s(opts);
    std::string err;
    REQUIRE(s.open_run(run_id, err));
    const Continuation c = s.continuation();
    CHECK(c.mode == ContinueMode::replay);
    CHECK(c.provider == "codex");
  }

  // Case 2: claude gone, only deepseek available -> not automatic (no_lead_text), unless user picks deepseek.
  write_cfg({"deepseek"});
  {
    SessionOptions opts;
    opts.host = host;
    opts.now_ms = [&] { return clock += 10; };
    opts.workspace = utf8(work);
    opts.make_runner = make_runner;
    Session s(opts);
    std::string err;
    REQUIRE(s.open_run(run_id, err));
    const Continuation c = s.continuation();
    CHECK(c.mode == ContinueMode::none);
    CHECK(c.reason == kNoLeadDeepSeek);

    SubmitRequest req;
    req.prompt = "Explicit deepseek";
    req.workspace = utf8(work);
    req.lead = "deepseek";
    req.continue_conversation = true;
    REQUIRE(s.submit(req, err));
    for (int i = 0; i < 100 && s.busy(); ++i) s.update();
    CHECK(last_lead_provider == "deepseek");
  }
}
