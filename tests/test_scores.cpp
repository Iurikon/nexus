// Scores, ranking, next lead and persistence tests (checks F1-F16).
// Spec: docs/design/releases-ports-scores.md sections 6.1, 6.2 and 6.5.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/config.h>
#include <nexus/events.h>
#include <nexus/scores.h>
#include <nexus/session.h>
#include <nexus/session_hub.h>
#include <nexus/turn.h>

namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;

namespace {

constexpr std::int64_t kStart = 1'798'366'500'000;

std::string utf8(const fs::path& path) {
  const auto text = path.generic_u8string();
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

PlanTask make_task(std::string id, std::string role, std::string provider,
                   std::vector<std::string> reviews = {}) {
  PlanTask t;
  t.id = std::move(id);
  t.title = t.id;
  t.role = std::move(role);
  t.provider = std::move(provider);
  t.reviews = std::move(reviews);
  return t;
}

AgentState make_agent(std::string id, std::string role, std::string provider, TaskStatus status) {
  AgentState a;
  a.id = std::move(id);
  a.title = a.id;
  a.role = std::move(role);
  a.provider = std::move(provider);
  a.status = status;
  return a;
}

RunState base_f1_run() {
  RunState run;
  run.status = RunStatus::done;
  run.plan.tasks = {
      make_task("t1", "designer", "codex"),
      make_task("t2", "agent-implementer", "claude"),
      make_task("t3", "frontend-implementer", "codex"),
      make_task("t4", "backend-implementer", "gemini"),
      make_task("t5", "reviewer", "gemini", {"t2", "t3"}),
  };
  run.agents = {
      make_agent("lead", "lead", "claude", TaskStatus::done),
      make_agent("t1", "designer", "codex", TaskStatus::done),
      make_agent("t2", "agent-implementer", "claude", TaskStatus::done),
      make_agent("t3", "frontend-implementer", "codex", TaskStatus::done),
      make_agent("t4", "backend-implementer", "gemini", TaskStatus::failed),
      make_agent("t5", "reviewer", "gemini", TaskStatus::done),
  };
  return run;
}

struct ReplyRunner final : TurnRunner {
  std::function<std::string(const TurnRequest&)> respond;
  std::vector<TurnRequest> requests;

  void start(std::uint64_t id, const TurnRequest& req) override {
    requests.push_back(req);
    TurnEvent session;
    session.turn = id;
    session.kind = TurnEventKind::session;
    session.ref = "sess-" + req.agent + "-" + req.provider;
    events_.push_back(std::move(session));
    TurnEvent ev;
    ev.turn = id;
    ev.kind = TurnEventKind::finished;
    ev.outcome = TurnOutcome::ok;
    ev.result = respond ? respond(req) : "";
    events_.push_back(std::move(ev));
  }
  void cancel(std::uint64_t) override {}
  std::vector<TurnEvent> poll() override {
    std::vector<TurnEvent> out;
    out.swap(events_);
    return out;
  }

  std::vector<TurnEvent> events_;
};

struct Machine {
  fs::path root, local, home, work, bin;
  std::atomic<std::int64_t> now{kStart};
  HostEnv host;

  Machine() {
    static std::atomic<int> count{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = fs::temp_directory_path() /
           ("nexus-test-scores-" + std::to_string(stamp) + "-" + std::to_string(++count));
    local = root / "local";
    home = root / "home";
    work = root / "work";
    bin = root / "bin";
    for (const fs::path& d : {local, home, work, bin}) fs::create_directories(d);
    host.home = home;
    host.local_app_data = local;
    host.registry = [](EnvScope, std::string_view) { return std::optional<std::string>(); };
    host.vars["DEEPSEEK_API_KEY"] = "fake-key";
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }

  void write_all_providers_config(std::string lead = "claude", bool winner_leads = true) {
    const fs::path exe = fake_exe(bin, "cli");
    json providers = json::array();
    for (const char* id : {"claude", "codex", "gemini", "deepseek"})
      providers.push_back(json{{"id", id}, {"enabled", true}, {"exe", utf8(exe)}});
    write_file(data() / "config.json",
               json{{"schema", 1},
                    {"lead", lead},
                    {"winner_leads", winner_leads},
                    {"providers", providers}}
                   .dump());
  }
};

std::string one_task_plan(const std::string& provider) {
  return json{
      {"reply", ""},
      {"tasks",
       json::array({{{"id", "t1"},
                     {"title", "Implement feature"},
                     {"role", "agent-implementer"},
                     {"provider", provider},
                     {"instructions", "Build it."},
                     {"access", "write"},
                     {"paths", json::array({"src"})},
                     {"depends_on", json::array()},
                     {"reviews", json::array()}}})},
      {"user_question", ""}}
      .dump();
}

std::string done_report(const std::string& summary = "Done.") {
  return json{{"status", "done"},
              {"summary", summary},
              {"report", summary},
              {"files_changed", json::array()},
              {"messages", json::array()},
              {"verdict", "none"},
              {"findings", json::array()},
              {"user_question", ""}}
      .dump();
}

void pump_until_idle(Session& session, Machine& m) {
  for (int i = 0; i < 200; ++i) {
    m.now.fetch_add(10);
    session.update();
    if (!session.busy()) return;
  }
  FAIL("session did not become idle");
}

}  // namespace

TEST_CASE("F1-F6: round_points awards implementers per review rules") {
  SUBCASE("F1: done implementers whose reviewer is done get one point each") {
    const RunState run = base_f1_run();
    const auto pts = round_points(run);
    REQUIRE(pts.has_value());
    CHECK(*pts == std::map<std::string, int>{{"claude", 1}, {"codex", 1}});
  }

  SUBCASE("F2: failed reviewer uses last done report; blocker denies only that task") {
    RunState run = base_f1_run();
    run.agents[5].status = TaskStatus::failed;
    AgentReport rep;
    rep.report.status = ReportStatus::done;
    rep.report.findings = {Finding{"t3", true, "Broken layout"}};
    run.agents[5].reports.push_back(rep);

    const auto pts = round_points(run);
    REQUIRE(pts.has_value());
    CHECK(*pts == std::map<std::string, int>{{"claude", 1}});
  }

  SUBCASE("F3: failed reviewer without a done report, or cancelled reviewer, clears nobody") {
    RunState no_report = base_f1_run();
    no_report.agents[5].status = TaskStatus::failed;
    const auto pts1 = round_points(no_report);
    REQUIRE(pts1.has_value());
    CHECK(pts1->empty());

    RunState cancelled = base_f1_run();
    cancelled.agents[5].status = TaskStatus::cancelled;
    const auto pts2 = round_points(cancelled);
    REQUIRE(pts2.has_value());
    CHECK(pts2->empty());
  }

  SUBCASE("F4: blocker about unknown task counts for the first reviewed task") {
    RunState run = base_f1_run();
    run.agents[5].status = TaskStatus::failed;
    AgentReport rep;
    rep.report.status = ReportStatus::done;
    rep.report.findings = {Finding{"t9", true, "Unknown task blocker"}};
    run.agents[5].reports.push_back(rep);

    const auto pts = round_points(run);
    REQUIRE(pts.has_value());
    CHECK(*pts == std::map<std::string, int>{{"codex", 1}});
  }

  SUBCASE("F5: task moved to another provider credits the last provider") {
    RunState run;
    run.status = RunStatus::cancelled;  // run status does not matter
    run.plan.tasks = {make_task("t2", "agent-implementer", "codex")};
    run.agents = {
        make_agent("lead", "lead", "claude", TaskStatus::done),
        make_agent("t2", "agent-implementer", "gemini", TaskStatus::done),
    };
    const auto pts = round_points(run);
    REQUIRE(pts.has_value());
    CHECK(*pts == std::map<std::string, int>{{"gemini", 1}});
  }

  SUBCASE("F6: answer without tasks, or only design/test/general tasks, is not a round") {
    RunState reply_only;
    reply_only.status = RunStatus::done;
    reply_only.plan.reply = "Just an answer.";
    CHECK_FALSE(round_points(reply_only).has_value());

    RunState non_impl;
    non_impl.status = RunStatus::done;
    non_impl.plan.tasks = {
        make_task("t1", "designer", "codex"),
        make_task("t2", "test-writer", "claude"),
        make_task("t3", "general", "gemini"),
    };
    non_impl.agents = {
        make_agent("lead", "lead", "claude", TaskStatus::done),
        make_agent("t1", "designer", "codex", TaskStatus::done),
        make_agent("t2", "test-writer", "claude", TaskStatus::done),
        make_agent("t3", "general", "gemini", TaskStatus::done),
    };
    CHECK_FALSE(round_points(non_impl).has_value());

    // blender-implementer IS an implementer role.
    RunState blender;
    blender.plan.tasks = {make_task("t1", "blender-implementer", "claude")};
    blender.agents = {
        make_agent("lead", "lead", "claude", TaskStatus::done),
        make_agent("t1", "blender-implementer", "claude", TaskStatus::done),
    };
    const auto pts = round_points(blender);
    REQUIRE(pts.has_value());
    CHECK(*pts == std::map<std::string, int>{{"claude", 1}});
  }
}

TEST_CASE("F7: add_round ignores duplicate run ids") {
  const Config cfg = Config::defaults();
  Scores scores;
  ScoreRound r1{"run-1", kStart, {{"codex", 2}}};
  CHECK(add_round(scores, r1, cfg, "claude"));
  CHECK_FALSE(add_round(scores, r1, cfg, "claude"));
  CHECK(scores.rounds.size() == 1);
  CHECK(scores.lead == "codex");
}

TEST_CASE("F11, F12, F13: score_rows ranking, ties, DeepSeek never leads, disabled leader") {
  SUBCASE("F11: DeepSeek ranks first by points but never becomes leader") {
    const Config cfg = Config::defaults();
    Scores scores;
    scores.rounds.push_back(ScoreRound{
        "r1", kStart, {{"claude", 2}, {"codex", 3}, {"gemini", 1}, {"deepseek", 9}}});

    const auto rows = score_rows(scores, cfg);
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].provider == "deepseek");
    CHECK(rows[0].rank == 1);
    CHECK(rows[0].points == 9);
    CHECK(rows[1].provider == "codex");
    CHECK(rows[1].rank == 2);
    CHECK(rows[1].points == 3);
    CHECK(rows[2].provider == "claude");
    CHECK(rows[2].rank == 3);
    CHECK(rows[2].points == 2);
    CHECK(rows[3].provider == "gemini");
    CHECK(rows[3].rank == 4);
    CHECK(rows[3].points == 1);

    CHECK(score_leader(scores, cfg, "claude") == "codex");
  }

  SUBCASE("F12: ties keep current_lead if tied, else claude, codex, gemini, others, deepseek") {
    const Config cfg = Config::defaults();
    Scores scores;
    scores.rounds.push_back(ScoreRound{"r1", kStart, {{"claude", 3}, {"codex", 3}, {"gemini", 1}}});

    const auto rows = score_rows(scores, cfg);
    REQUIRE(rows.size() >= 3);
    CHECK(rows[0].provider == "claude");
    CHECK(rows[0].rank == 1);
    CHECK(rows[1].provider == "codex");
    CHECK(rows[1].rank == 1);
    CHECK(rows[2].provider == "gemini");
    CHECK(rows[2].rank == 3);

    CHECK(score_leader(scores, cfg, "codex") == "codex");
    CHECK(score_leader(scores, cfg, "gemini") == "claude");
  }

  SUBCASE("F13: disabled leader is skipped for leadership but stays in rows if it has points") {
    Config cfg = Config::defaults();
    for (auto& p : cfg.providers)
      if (p.id == "codex") p.enabled = false;
    Scores scores;
    scores.rounds.push_back(ScoreRound{"r1", kStart, {{"claude", 2}, {"codex", 5}}});

    CHECK(score_leader(scores, cfg, "codex") == "claude");
    const auto rows = score_rows(scores, cfg);
    REQUIRE(!rows.empty());
    CHECK(rows[0].provider == "codex");
    CHECK(rows[0].points == 5);
  }
}

TEST_CASE("F15: damaged scores.json reports error and is renamed to scores.json.bad on next save") {
  Machine m;
  write_file(m.data() / "scores.json", "{");

  std::string err;
  Scores loaded = load_scores(m.host, err);
  CHECK(loaded.rounds.empty());
  CHECK(err == "The scores could not be read. A new file starts with the next round.");

  const Config cfg = Config::defaults();
  CHECK(add_round(loaded, ScoreRound{"run-1", kStart, {{"codex", 1}}}, cfg, "claude"));
  std::string save_err;
  REQUIRE(save_scores(m.host, loaded, save_err));
  CHECK(save_err.empty());
  CHECK(read_file(m.data() / "scores.json.bad") == "{");

  std::string err2;
  const Scores reloaded = load_scores(m.host, err2);
  CHECK(err2.empty());
  REQUIRE(reloaded.rounds.size() == 1);
  CHECK(reloaded.rounds[0].run == "run-1");
  CHECK(reloaded.rounds[0].points == std::map<std::string, int>{{"codex", 1}});
}

TEST_CASE("F16: config.json winner_leads defaults true and persists false") {
  Machine m;
  write_file(m.data() / "config.json", R"({"schema":1,"lead":"claude"})");
  std::string err;
  Config loaded = load_config(m.host, err);
  CHECK(err.empty());
  CHECK(loaded.winner_leads);

  write_file(m.data() / "config.json", R"({"schema":1,"lead":"claude","winner_leads":false})");
  loaded = load_config(m.host, err);
  CHECK(err.empty());
  CHECK_FALSE(loaded.winner_leads);

  REQUIRE(save_config(m.host, loaded, err));
  CHECK(err.empty());
  const Config reloaded = load_config(m.host, err);
  CHECK(err.empty());
  CHECK_FALSE(reloaded.winner_leads);
}

TEST_CASE("F8, F9, F10, F14: Session integration for scores, hub sharing, demo and next_lead") {
  SUBCASE("F8 and F9: run ends -> saved to scores.json, shared across hub, history open does not double count") {
    Machine m;
    m.write_all_providers_config("claude", true);

    auto make_runner = [](const Config&, const HostEnv&) {
      auto r = std::make_unique<ReplyRunner>();
      r->respond = [](const TurnRequest& req) {
        if (req.agent == "lead" && req.purpose == TurnPurpose::plan) return one_task_plan("codex");
        return done_report("Finished");
      };
      return r;
    };

    auto hub = std::make_shared<SessionHub>();
    SessionOptions opts;
    opts.host = m.host;
    opts.now_ms = [&] { return m.now.load(); };
    opts.workspace = utf8(m.work);
    opts.make_runner = make_runner;
    opts.hub = hub;

    Session s1(opts);
    Session s2(opts);
    REQUIRE(s1.scores().rounds.empty());

    SubmitRequest req;
    req.prompt = "Build feature";
    req.workspace = utf8(m.work);
    std::string error;
    REQUIRE(s1.submit(req, error));
    pump_until_idle(s1, m);

    REQUIRE(s1.scores().rounds.size() == 1);
    CHECK(s1.scores().rounds[0].points == std::map<std::string, int>{{"codex", 1}});
    // F9: second session on the same hub sees the new totals at once.
    CHECK(s2.scores().rounds == s1.scores().rounds);
    CHECK(fs::exists(m.data() / "scores.json"));

    // F8: new hub on the same folder sees the same totals, and opening from History does not double count.
    SessionOptions fresh_opts = opts;
    fresh_opts.hub = std::make_shared<SessionHub>();
    Session s3(fresh_opts);
    REQUIRE(s3.scores().rounds.size() == 1);
    CHECK(s3.scores().rounds[0].points == std::map<std::string, int>{{"codex", 1}});
    const auto hist = s3.history();
    REQUIRE(!hist.empty());
    REQUIRE(s3.open_run(hist[0].id, error));
    s3.update();
    CHECK(s3.scores().rounds.size() == 1);
  }

  SUBCASE("F10: demo run does not write scores.json") {
    Machine m;
    SessionOptions opts;
    opts.demo = true;
    opts.host = m.host;
    opts.now_ms = [&] { return m.now.load(); };
    Session demo(opts);
    demo.update();
    REQUIRE(demo.busy());
    for (int i = 0; i < 400 && demo.busy(); ++i) {
      m.now.fetch_add(1000);
      demo.update();
    }
    REQUIRE_FALSE(demo.busy());
    REQUIRE(demo.run().status == RunStatus::done);
    CHECK(demo.scores().rounds.empty());
    CHECK_FALSE(fs::exists(m.data() / "scores.json"));
  }

  SUBCASE("F14: winner_leads selects leader for new chats, config.lead when off, continued chat keeps its lead") {
    Machine m;
    m.write_all_providers_config("claude", true);

    std::vector<std::string> lead_providers;
    auto make_runner = [&](const Config&, const HostEnv&) {
      auto r = std::make_unique<ReplyRunner>();
      r->respond = [&](const TurnRequest& req) {
        if (req.agent == "lead" && req.purpose == TurnPurpose::plan) {
          lead_providers.push_back(req.provider);
          return one_task_plan("codex");
        }
        return done_report("Finished");
      };
      return r;
    };

    SessionOptions opts;
    opts.host = m.host;
    opts.now_ms = [&] { return m.now.load(); };
    opts.workspace = utf8(m.work);
    opts.make_runner = make_runner;

    Session session(opts);
    std::string error;

    // Round 1: no rounds yet -> config.lead ("claude"), awards point to codex.
    CHECK(session.next_lead() == "claude");
    SubmitRequest r1;
    r1.prompt = "Round 1";
    r1.workspace = utf8(m.work);
    REQUIRE(session.submit(r1, error));
    pump_until_idle(session, m);
    REQUIRE(session.next_lead() == "codex");
    CHECK(session.config().lead == "claude");  // Settings lead is never overwritten.

    // New chat with winner_leads on -> codex leads.
    REQUIRE(session.new_chat(error));
    SubmitRequest r2;
    r2.prompt = "Round 2";
    r2.workspace = utf8(m.work);
    REQUIRE(session.submit(r2, error));
    pump_until_idle(session, m);
    REQUIRE(lead_providers.size() == 2);
    CHECK(lead_providers[1] == "codex");

    // Turn switch off -> next_lead() returns config.lead ("claude"), but continuing the old chat keeps codex.
    Config cfg = session.config();
    cfg.winner_leads = false;
    REQUIRE(session.save_config(cfg, error));
    CHECK(session.next_lead() == "claude");

    SubmitRequest cont;
    cont.prompt = "Continue round 2";
    cont.workspace = utf8(m.work);
    cont.continue_conversation = true;
    REQUIRE(session.submit(cont, error));
    pump_until_idle(session, m);
    REQUIRE(lead_providers.size() == 3);
    CHECK(lead_providers[2] == "codex");

    // New chat with switch off -> claude leads.
    REQUIRE(session.new_chat(error));
    SubmitRequest r3;
    r3.prompt = "Round 3";
    r3.workspace = utf8(m.work);
    REQUIRE(session.submit(r3, error));
    pump_until_idle(session, m);
    REQUIRE(lead_providers.size() == 4);
    CHECK(lead_providers[3] == "claude");
  }
}
