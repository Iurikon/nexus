// Done checks R1 to R14 of docs/design/chat-markdown-chrome.md, section 1: continuing a chat,
// history chains, context text, and turning the last ten minutes of runs into one chat.
// Expected values come from the design. Children are the ManualRunner or tests/fakes/fake_cli.
#include <doctest/doctest.h>

#include "platform_support.h"

#include <algorithm>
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
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/engine.h>
#include <nexus/events.h>
#include <nexus/session.h>
#include <nexus/turn.h>

#include "nexus_spec_constants.h"

namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;

namespace {

constexpr std::int64_t kStart = 1'798'081'445'000;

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

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

bool same_text(std::string a, std::string b) {
  for (char& c : a)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  for (char& c : b)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  while (a.find('\\') != std::string::npos) a.replace(a.find('\\'), 1, "/");
  while (b.find('\\') != std::string::npos) b.replace(b.find('\\'), 1, "/");
  while (a.find("//") != std::string::npos) a.replace(a.find("//"), 2, "/");
  while (b.find("//") != std::string::npos) b.replace(b.find("//"), 2, "/");
  return a == b;
}

std::string canonical_utf8(const fs::path& path) {
  std::error_code error;
  const fs::path resolved = fs::canonical(path, error);
  return utf8(error ? path : resolved);
}

bool valid_utf8(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    std::size_t need = 0;
    if (c < 0x80) need = 0;
    else if ((c & 0xE0) == 0xC0) need = 1;
    else if ((c & 0xF0) == 0xE0) need = 2;
    else if ((c & 0xF8) == 0xF0) need = 3;
    else return false;
    if (i + need >= text.size()) return false;
    for (std::size_t k = 1; k <= need; ++k)
      if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
    i += need + 1;
  }
  return true;
}

// ---- saved logs ---------------------------------------------------------------------

json line_event(std::int64_t seq, std::int64_t time_ms, json fields) {
  json out = {{"seq", seq}, {"time_ms", time_ms}};
  out.update(fields);
  return out;
}

// One readable run. `parent` empty: no parent key, like an old log.
void write_saved_run(const fs::path& runs, const std::string& id, const std::string& parent,
                     const std::string& prompt, const std::string& workspace,
                     const std::string& session, const std::string& summary,
                     std::int64_t start_ms, bool finish = true, bool write_models = true) {
  json lines = json::array();
  std::int64_t seq = 0;
  {
    json fields = {{"kind", "run_started"}, {"text", prompt}, {"ref", workspace},
                   {"provider", "claude"}};
    if (!parent.empty()) fields["parent"] = parent;
    if (write_models) {
      fields["models"] = {{"claude",
                           {{"model", "configured-model"}, {"model_reported", false},
                            {"effort", "high"}, {"effort_reported", false}}}};
    }
    lines.push_back(line_event(++seq, start_ms, fields));
  }
  lines.push_back(line_event(++seq, start_ms + 1,
                             {{"kind", "plan_ready"},
                              {"plan", {{"reply", ""}, {"tasks", json::array()}}}}));
  if (!session.empty())
    lines.push_back(line_event(++seq, start_ms + 2,
                               {{"kind", "session"}, {"agent", "lead"}, {"ref", session}}));
  if (finish)
    lines.push_back(line_event(++seq, start_ms + 3,
                               {{"kind", "run_finished"}, {"run_status", "done"}, {"text", summary}}));
  std::string text;
  for (const json& line : lines) text += line.dump() + "\n";
  write_file(runs / id / "events.jsonl", text);
}

// ---- a runner the test advances -------------------------------------------------------

struct Call {
  std::uint64_t id = 0;
  TurnRequest request;
  bool ended = false;
};

class ManualRunner final : public TurnRunner {
 public:
  bool emit_session = true;
  std::atomic<int>* starts = nullptr;

  void start(std::uint64_t id, const TurnRequest& request) override {
    calls.push_back({id, request, false});
    if (starts) starts->fetch_add(1);
    if (!emit_session) return;
    TurnEvent session;
    session.turn = id;
    session.kind = TurnEventKind::session;
    session.ref = request.session.empty() ? "sess-" + std::to_string(id) : request.session;
    pending.push_back(session);
  }

  void cancel(std::uint64_t id) override {
    for (Call& call : calls) {
      if (call.id != id || call.ended) continue;
      call.ended = true;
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

  void emit(std::uint64_t turn, TurnEvent event) {
    event.turn = turn;
    pending.push_back(std::move(event));
  }
  void tokens(std::uint64_t turn, std::int64_t in, std::int64_t out, bool final) {
    TurnEvent event;
    event.kind = TurnEventKind::tokens;
    event.tokens.input_tokens = in;
    event.tokens.output_tokens = out;
    event.tokens.final = final;
    emit(turn, std::move(event));
  }
  void model(std::uint64_t turn, const std::string& name, const std::string& effort,
             bool reported) {
    TurnEvent event;
    event.kind = TurnEventKind::model;
    event.model.model = name;
    event.model.effort = effort;
    event.model.model_reported = reported;
    event.model.effort_reported = reported;
    emit(turn, std::move(event));
  }
  void text(std::uint64_t turn, const std::string& value) {
    TurnEvent event;
    event.kind = TurnEventKind::text;
    event.text = value;
    emit(turn, std::move(event));
  }
  void finish(std::uint64_t turn, TurnOutcome outcome, const std::string& result = {},
              const std::string& reason = {}, bool session_lost = false) {
    for (Call& call : calls) {
      if (call.id != turn || call.ended) continue;
      call.ended = true;
    }
    TurnEvent event;
    event.kind = TurnEventKind::finished;
    event.outcome = outcome;
    event.result = result;
    event.text = reason;
    event.session_lost = session_lost;
    emit(turn, std::move(event));
  }

  std::vector<Call> calls;
  std::vector<TurnEvent> pending;
};

std::string plan_reply(const std::string& reply) {
  return json{{"reply", reply}, {"tasks", json::array()}}.dump();
}

// ---- machine --------------------------------------------------------------------------

struct Machine {
  fs::path root, local, home, log, work, other;
  std::atomic<std::int64_t> now{kStart};
  std::map<std::string, std::string> vars;
  HostEnv host;

  Machine() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-chats-" + std::to_string(nexus_test::test_process_id()) + "-" + std::to_string(++count));
    fs::create_directories(root);
    root = fs::canonical(root);  // the temporary folder can be reached through a link
    local = root / "local";
    home = root / "home";
    log = root / "log";
    work = root / "work";
    other = root / "other";
    for (const fs::path& folder : {local, home, log, work, other}) fs::create_directories(folder);
    host.home = home;
    host.local_app_data = local;
    nexus_test::add_base_env(host.vars);
    host.vars["NEXUS_FAKE_LOG"] = utf8(log);
    host.registry = [](EnvScope, std::string_view) -> std::optional<std::string> {
      return std::nullopt;
    };
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }
  fs::path runs() const { return data() / "runs"; }

  void write_settings(const std::vector<std::string>& enabled, const std::string& lead = "claude") {
    json providers = json::array();
    for (const char* id : {"claude", "codex", "deepseek"}) {
      providers.push_back(
          json{{"id", id},
               {"enabled", std::find(enabled.begin(), enabled.end(), id) != enabled.end()},
               {"exe", utf8(nexus_test::fake_program("fake_cli"))}});
    }
    write_file(data() / "config.json",
               json{{"schema", 1}, {"revision", 1}, {"lead", lead}, {"providers", providers}}
                   .dump());
  }

  SessionOptions options() const {
    SessionOptions out;
    out.host = host;
    out.now_ms = [this] { return now.load(); };
    return out;
  }
};

SessionOptions options_with_runner(Machine& m, std::vector<ManualRunner*>& made,
                                   bool emit_session = true, std::atomic<int>* starts = nullptr) {
  SessionOptions out = m.options();
  out.make_runner = [&made, emit_session, starts](const Config&, const HostEnv&) {
    auto runner = std::make_unique<ManualRunner>();
    runner->emit_session = emit_session;
    runner->starts = starts;
    made.push_back(runner.get());
    return runner;
  };
  return out;
}

ManualRunner* runner_with_calls(const std::vector<ManualRunner*>& made) {
  for (auto it = made.rbegin(); it != made.rend(); ++it)
    if (!(*it)->calls.empty()) return *it;
  return nullptr;
}

bool drive(Session& session, Machine& m, const std::function<bool()>& reached,
           int iterations = 800) {
  for (int i = 0; i < iterations; ++i) {
    session.update();
    m.now += 5;
    if (reached()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return reached();
}

int total_starts(const std::vector<ManualRunner*>& made) {
  int count = 0;
  for (const ManualRunner* runner : made) count += static_cast<int>(runner->calls.size());
  return count;
}

bool run_to_end(Session& session, Machine& m) {
  return drive(session, m, [&] { return !session.busy(); });
}

bool wait_starts(Session& session, Machine& m, const std::vector<ManualRunner*>& made,
                 int count) {
  return drive(session, m, [&] { return total_starts(made) >= count; });
}

SubmitRequest submit_request(const std::string& prompt, const std::string& workspace,
                             const std::string& lead = "claude") {
  SubmitRequest out;
  out.prompt = prompt;
  out.workspace = workspace;
  out.lead = lead;
  return out;
}

const AgentState& lead_of(const Session& session) {
  const AgentState* lead = session.run().agent("lead");
  REQUIRE_MESSAGE(lead != nullptr, "no lead");
  return *lead;
}

bool any_notice(const RunState& run, const std::string& part) {
  for (const std::string& notice : run.notices)
    if (has(notice, part)) return true;
  for (const AgentState& agent : run.agents)
    for (const TranscriptEntry& entry : agent.transcript)
      if (entry.kind == EntryKind::notice && has(entry.text, part)) return true;
  return false;
}

std::vector<fs::path> files_below(const fs::path& folder) {
  std::vector<fs::path> out;
  if (!fs::exists(folder)) return out;
  for (const auto& entry : fs::recursive_directory_iterator(folder))
    if (entry.is_regular_file()) out.push_back(entry.path());
  return out;
}

bool fake_log_has(const Machine& m, const std::string& part) {
  for (const fs::path& path : files_below(m.log)) {
    if (path.extension() != ".json") continue;
    if (has(read_file(path), part)) return true;
  }
  return false;
}

// ---- engine rig for R9 ----------------------------------------------------------------

struct EngineRig {
  std::int64_t now = kStart;
  std::vector<ProviderStatus> providers;
  RunRequest request;
  std::vector<TurnRequest> seen;
  std::vector<Event> events;
  RunState state;
  std::vector<std::vector<ScriptStep>> scripts;
  std::unique_ptr<ScriptedRunner> runner;
  std::unique_ptr<Engine> engine;

  EngineRig() {
    for (const auto& [id, label] : {std::pair{"claude", "Claude"},
                                    std::pair{"codex", "Codex"},
                                    std::pair{"deepseek", "DeepSeek"}}) {
      ProviderStatus provider;
      provider.id = id;
      provider.label = label;
      provider.available = true;
      providers.push_back(provider);
    }
    request.prompt = "Continue it";
    request.workspace = nexus_test::absolute_text("work");
    request.lead_provider = "claude";
    request.lead_session = "old-session";
    request.context = "User: First prompt\nAnswer (done): First answer";
    runner = std::make_unique<ScriptedRunner>(
        [this](const TurnRequest& turn) {
          seen.push_back(turn);
          if (scripts.empty()) return std::vector<ScriptStep>{};
          auto steps = scripts.front();
          scripts.erase(scripts.begin());
          return steps;
        },
        [this] { return now; });
    EngineDeps deps;
    deps.runner = runner.get();
    deps.now_ms = [this] { return now; };
    engine = std::make_unique<Engine>(std::move(deps));
  }

  void tick() {
    now += 10;
    for (Event& event : engine->pump()) {
      apply(state, event);
      events.push_back(std::move(event));
    }
  }
};

ScriptStep finished_step(TurnOutcome outcome, const std::string& result,
                         const std::string& reason, bool session_lost) {
  ScriptStep step;
  step.delay_ms = 10;
  step.event.kind = TurnEventKind::finished;
  step.event.outcome = outcome;
  step.event.result = result;
  step.event.text = reason;
  step.event.session_lost = session_lost;
  return step;
}

}  // namespace

// ---- R1 to R5: chains ---------------------------------------------------------------

TEST_CASE("R1 two linked runs are one history entry with first title, newest status and time") {
  Machine m;
  m.write_settings({"claude"});
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.submit(submit_request("First question\nsecond line", utf8(m.work)), error));
  REQUIRE(wait_starts(session, m, made, 1));
  ManualRunner* runner = runner_with_calls(made);
  const std::int64_t first_start = session.run().started_ms;
  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("First answer"));
  REQUIRE(run_to_end(session, m));
  const std::string first_id = session.history()[0].id;

  m.now += 5000;
  SubmitRequest next = submit_request("Second question", utf8(m.work));
  next.continue_conversation = true;
  error.clear();
  REQUIRE(session.submit(next, error));
  REQUIRE(wait_starts(session, m, made, 2));
  ManualRunner* second_runner = runner_with_calls(made);
  const std::int64_t second_start = session.run().started_ms;
  CHECK(second_start >= first_start + 4000);
  second_runner->finish(second_runner->calls.back().id, TurnOutcome::failed, "", "The provider broke");
  REQUIRE(run_to_end(session, m));
  CHECK(session.run().status == RunStatus::failed);

  const std::vector<RunInfo> history = session.history();
  REQUIRE(history.size() == 1);
  CHECK(history[0].id != first_id);
  CHECK(history[0].prompt == "First question");
  CHECK(history[0].latest_prompt == "Second question");
  CHECK(history[0].runs == 2);
  CHECK(history[0].status == RunStatus::failed);
  CHECK(history[0].started_ms == second_start);
}

TEST_CASE("R2 after a restart open_run and submit resumes the chat with its parent in the log") {
  Machine m;
  m.write_settings({"claude"}, "claude");
  std::string error;
  std::string first_session, a_id, b_id;
  std::int64_t b_start = 0;
  {
    Session session(m.options());
    REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(session.run().status == RunStatus::done);
    first_session = lead_of(session).session;
    REQUIRE_FALSE(first_session.empty());
    a_id = session.history()[0].id;

    m.now += 5000;
    SubmitRequest next = submit_request("Second prompt", utf8(m.work));
    next.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(next, error));
    REQUIRE(drive(session, m, [&] { return !session.busy(); }));
    CHECK(session.run().status == RunStatus::done);
    CHECK(lead_of(session).session == first_session);
    b_id = session.history()[0].id;
    CHECK(b_id != a_id);
    b_start = session.history()[0].started_ms;
  }

  // A new process: opening the older member opens the head.
  {
    Session restarted(m.options());
    CHECK(restarted.history().size() == 1);
    error.clear();
    REQUIRE(restarted.open_run(a_id, error));
    CHECK(restarted.run().id == b_id);
    CHECK(restarted.run().parent == a_id);
    CHECK(restarted.continuation().mode == ContinueMode::resume);
    const auto& earlier = restarted.earlier_runs();
    REQUIRE(earlier.size() == 1);
    CHECK(earlier[0]->id == a_id);
    CHECK(earlier[0]->prompt == "First prompt");
  }

  // Continue on the default CliTurnRunner against the fake CLI.
  Session live(m.options());
  error.clear();
  REQUIRE(live.open_run(a_id, error));
  CHECK(live.continuation().mode == ContinueMode::resume);
  m.now = b_start + 5000;
  SubmitRequest next = submit_request("Third prompt\n#fake hang 5", utf8(m.other));
  next.continue_conversation = true;
  error.clear();
  REQUIRE(live.submit(next, error));
  REQUIRE(drive(live, m, [&] { return fake_log_has(m, "Third prompt"); }));
  CHECK(live.busy());
  // During the run, earlier_runs has the chain up to the parent, oldest first.
  {
    const auto& earlier = live.earlier_runs();
    REQUIRE(earlier.size() == 2);
    CHECK(earlier[0]->id == a_id);
    CHECK(earlier[1]->id == b_id);
    const std::string new_id = live.history()[0].id;
    CHECK(new_id != b_id);
    // The run's log names the parent.
    bool found_parent = false;
    for (const fs::path& path : files_below(m.runs() / new_id)) {
      std::ifstream in(path, std::ios::binary);
      for (std::string line; std::getline(in, line);) {
        const json parsed = json::parse(line, nullptr, false);
        if (!parsed.is_object() || parsed.value("kind", "") != "run_started") continue;
        CHECK(parsed.value("parent", "") == b_id);
        found_parent = true;
      }
    }
    CHECK(found_parent);
  }
  // The child was given the chat's folder and --resume <id>.
  bool checked = false;
  for (const fs::path& path : files_below(m.log)) {
    if (path.extension() != ".json") continue;
    const json log = json::parse(read_file(path), nullptr, false);
    if (!log.is_object()) continue;
    if (!has(log.value("stdin", ""), "Third prompt")) continue;
    checked = true;
    CHECK(same_text(log.value("cwd", ""), canonical_utf8(m.work)));
    const std::vector<std::string> args = log.value("args", std::vector<std::string>{});
    const auto resume = std::find(args.begin(), args.end(), "--resume");
    REQUIRE(resume != args.end());
    REQUIRE(resume + 1 != args.end());
    CHECK(*(resume + 1) == first_session);
  }
  CHECK(checked);
  live.cancel();
  REQUIRE(run_to_end(live, m));
}

TEST_CASE("R3 an old log without the new fields opens as one run and continues") {
  Machine m;
  m.write_settings({"claude"});
  const std::string id = "20261224-010000-00aa";
  write_saved_run(m.runs(), id, "", "Old question", canonical_utf8(m.work), "old-sess",
                  "Old answer", kStart, true, false);
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  const std::vector<RunInfo> history = session.history();
  REQUIRE(history.size() == 1);
  CHECK(history[0].id == id);
  CHECK(history[0].runs == 1);
  CHECK(history[0].prompt == "Old question");

  std::string error;
  REQUIRE(session.open_run(id, error));
  CHECK(session.run().id == id);
  CHECK(session.run().prompt == "Old question");
  CHECK(session.earlier_runs().empty());
  CHECK(session.continuation().mode == ContinueMode::resume);
  CHECK(session.continuation().title == "Old question");

  m.now += 5000;
  SubmitRequest next = submit_request("Follow up", utf8(m.other));
  next.continue_conversation = true;
  error.clear();
  REQUIRE(session.submit(next, error));
  REQUIRE(drive(session, m, [&] { return runner_with_calls(made) != nullptr; }));
  ManualRunner* runner = runner_with_calls(made);
  const TurnRequest& request = runner->calls.back().request;
  CHECK(request.session == "old-sess");
  CHECK(request.provider == "claude");
  CHECK(same_text(path_to_utf8(request.workspace), canonical_utf8(m.work)));
  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("New answer"));
  REQUIRE(run_to_end(session, m));
}

TEST_CASE("R4 opening an older member opens the head; two children of one parent are two entries") {
  Machine m;
  m.write_settings({"claude"});
  const std::string root = "20261224-010000-0001";
  const std::string c1 = "20261224-020000-0002";
  const std::string c2 = "20261224-030000-0003";
  const std::string g = "20261224-040000-0004";
  const std::string ws = canonical_utf8(m.work);
  write_saved_run(m.runs(), root, "", "Root", ws, "s-root", "Root answer", kStart);
  write_saved_run(m.runs(), c1, root, "Child one", ws, "s-c1", "C1 answer", kStart + 1000);
  write_saved_run(m.runs(), c2, root, "Child two", ws, "s-c2", "C2 answer", kStart + 2000);
  write_saved_run(m.runs(), g, c1, "Grandchild", ws, "s-g", "G answer", kStart + 3000);

  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  const std::vector<RunInfo> history = session.history();
  REQUIRE(history.size() == 2);
  CHECK(history[0].id == g);
  CHECK(history[1].id == c2);

  std::string error;
  REQUIRE(session.open_run(root, error));
  CHECK(session.run().id == g);
  CHECK(session.run().parent == c1);
  CHECK(session.run().prompt == "Grandchild");
  const auto& earlier = session.earlier_runs();
  REQUIRE(earlier.size() == 2);
  CHECK(earlier[0]->id == root);
  CHECK(earlier[0]->parent.empty());
  CHECK(earlier[1]->id == c1);
  CHECK(earlier[1]->parent == root);

  error.clear();
  REQUIRE(session.open_run(c1, error));
  CHECK(session.run().id == g);

  error.clear();
  REQUIRE(session.open_run(c2, error));
  CHECK(session.run().id == c2);
  REQUIRE(session.earlier_runs().size() == 1);
  CHECK(session.earlier_runs()[0]->id == root);
}

TEST_CASE("R5 broken, cyclic, traversing and very long chains load and end without other reads") {
  Machine m;
  m.write_settings({"claude"});
  const std::string ws = canonical_utf8(m.work);
  // A missing parent.
  const std::string missing = "20261224-010000-1001";
  write_saved_run(m.runs(), missing, "no-such-parent", "Missing", ws, "s-m", "M", kStart);
  // A cycle reachable from a head: head -> a -> b -> a.
  const std::string head = "20261224-020000-1002";
  const std::string a = "20261224-020000-1003";
  const std::string b = "20261224-020000-1004";
  write_saved_run(m.runs(), head, a, "Head", ws, "s-h", "H", kStart + 1000);
  write_saved_run(m.runs(), a, b, "A", ws, "s-a", "A", kStart + 900);
  write_saved_run(m.runs(), b, a, "B", ws, "s-b", "B", kStart + 800);
  // A parent that is a path: it must not read runs/../x.
  const std::string traversal = "20261224-030000-1005";
  write_saved_run(m.runs(), traversal, "../x", "Traversal", ws, "s-t", "T", kStart + 2000);
  write_saved_run(m.data(), "x", "", "Outside", ws, "s-x", "X", kStart + 1500);
  // 51 runs in one chain.
  std::string previous;
  for (int i = 0; i < 51; ++i) {
    const std::string id = "20261224-040000-" + std::to_string(2000 + i);
    write_saved_run(m.runs(), id, previous, "Chain " + std::to_string(i), ws, "s-" + std::to_string(i),
                    "Answer " + std::to_string(i), kStart + 10'000 + i * 10);
    previous = id;
  }
  const std::string chain_head = previous;

  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.open_run(missing, error));
  CHECK(session.earlier_runs().empty());
  CHECK(session.continuation().mode == ContinueMode::resume);
  CHECK(any_notice(session.run(), nexus_test::kEarlierUnavailable));

  error.clear();
  REQUIRE(session.open_run(a, error));
  CHECK(session.run().id == head);
  CHECK(session.earlier_runs().size() <= 2);
  for (const auto& run : session.earlier_runs()) CHECK(run->id != "Outside");
  CHECK(any_notice(session.run(), nexus_test::kEarlierUnavailable));

  error.clear();
  REQUIRE(session.open_run(traversal, error));
  CHECK(session.run().id == traversal);
  CHECK(session.earlier_runs().empty());
  CHECK(any_notice(session.run(), nexus_test::kEarlierUnavailable));

  error.clear();
  REQUIRE(session.open_run(chain_head, error));
  CHECK(session.run().id == chain_head);
  CHECK(session.earlier_runs().size() <= 50);
  CHECK(session.earlier_runs().size() >= 1);
  CHECK(any_notice(session.run(), nexus_test::kEarlierUnavailable));
}

// ---- R6 to R14: what continues, context, state -----------------------------------------

TEST_CASE("R6 a missing chat folder gives none, the path in the reason, and submit starts nothing") {
  Machine m;
  m.write_settings({"claude"});
  const std::string stored = utf8(fs::canonical(m.root) / "work");
  fs::remove_all(m.work);
  const std::string id = "20261224-010000-2001";
  write_saved_run(m.runs(), id, "", "Old question", stored, "s-1", "Old answer", kStart);
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.open_run(id, error));
  const Continuation continuation = session.continuation();
  CHECK(continuation.mode == ContinueMode::none);
  CHECK(has(continuation.reason, nexus_test::kFolderMissingPrefix));
  CHECK(has(continuation.reason, "work"));
  CHECK_FALSE(session.can_continue());

  SubmitRequest next = submit_request("More", utf8(m.other));
  next.continue_conversation = true;
  error.clear();
  CHECK_FALSE(session.submit(next, error));
  CHECK(error == std::string(nexus_test::kCannotContinue) + ": " + continuation.reason);
  CHECK_FALSE(session.busy());
  CHECK(total_starts(made) == 0);
}

TEST_CASE("R7 a disabled provider replays through another provider with context and a notice") {
  Machine m;
  m.write_settings({"claude", "codex"});
  std::vector<ManualRunner*> made;
  std::atomic<int> starts{0};
  Session session(options_with_runner(m, made, true, &starts));
  std::string error;
  REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
  REQUIRE(drive(session, m, [&] { return runner_with_calls(made) != nullptr; }));
  ManualRunner* runner = runner_with_calls(made);
  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("First answer"));
  REQUIRE(run_to_end(session, m));
  CHECK(session.run().summary == "First answer");

  Config config = session.config();
  for (ProviderConfig& provider : config.providers)
    if (provider.id == "claude") provider.enabled = false;
  error.clear();
  REQUIRE(session.save_config(config, error));

  const Continuation continuation = session.continuation();
  CHECK(continuation.mode == ContinueMode::replay);
  CHECK(continuation.provider == "codex");
  CHECK(continuation.reason ==
        "Claude is not available. Codex gets the earlier messages as text.");

  m.now += 5000;
  const int before = starts.load();
  SubmitRequest next = submit_request("Second prompt", utf8(m.other));
  next.continue_conversation = true;
  error.clear();
  REQUIRE(session.submit(next, error));
  REQUIRE(drive(session, m, [&] { return starts.load() == before + 1; }));
  ManualRunner* replay_runner = runner_with_calls(made);
  REQUIRE(replay_runner != nullptr);
  const TurnRequest& request = replay_runner->calls.back().request;
  CHECK(request.provider == "codex");
  CHECK(request.session.empty());
  CHECK(same_text(path_to_utf8(request.workspace), canonical_utf8(m.work)));
  CHECK(has(request.prompt, "User: First prompt"));
  CHECK(has(request.prompt, "Answer (done): First answer"));
  replay_runner->finish(replay_runner->calls.back().id, TurnOutcome::ok,
                        plan_reply("Second answer"));
  REQUIRE(run_to_end(session, m));
  CHECK(any_notice(session.run(), continuation.reason));
}

TEST_CASE("R8 a missing session replays with its own provider; cancelled and interrupted runs resume with a note") {
  SUBCASE("no session id replays with the own provider") {
    Machine m;
    m.write_settings({"claude"});
    std::vector<ManualRunner*> made;
    Session session(options_with_runner(m, made, false));  // the provider never gives a session
    std::string error;
    REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
    REQUIRE(wait_starts(session, m, made, 1));
    ManualRunner* runner = runner_with_calls(made);
    runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("First answer"));
    REQUIRE(run_to_end(session, m));
    CHECK(lead_of(session).session.empty());

    const Continuation continuation = session.continuation();
    CHECK(continuation.mode == ContinueMode::replay);
    CHECK(continuation.provider == "claude");
    CHECK(continuation.reason == nexus_test::kSessionNotSaved);

    m.now += 5000;
    SubmitRequest next = submit_request("Second prompt", utf8(m.other));
    next.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(next, error));
    REQUIRE(wait_starts(session, m, made, 2));
    ManualRunner* second_runner = runner_with_calls(made);
    const TurnRequest& request = second_runner->calls.back().request;
    CHECK(request.provider == "claude");
    CHECK(request.session.empty());
    CHECK(same_text(path_to_utf8(request.workspace), canonical_utf8(m.work)));
    CHECK(has(request.prompt, "User: First prompt"));
    CHECK(has(request.prompt, "Answer (done): First answer"));
    second_runner->finish(second_runner->calls.back().id, TurnOutcome::ok,
                          plan_reply("Second answer"));
    REQUIRE(run_to_end(session, m));
    CHECK(any_notice(session.run(), nexus_test::kSessionNotSaved));
  }

  SUBCASE("a cancelled run with a session resumes and gets the resume note") {
    Machine m;
    m.write_settings({"claude"});
    std::vector<ManualRunner*> made;
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
    REQUIRE(wait_starts(session, m, made, 1));
    REQUIRE(drive(session, m, [&] { return lead_of(session).session != ""; }));
    const std::string session_id = lead_of(session).session;
    session.cancel();
    REQUIRE(run_to_end(session, m));
    CHECK(session.run().status == RunStatus::cancelled);
    CHECK(session.continuation().mode == ContinueMode::resume);

    m.now += 5000;
    SubmitRequest next = submit_request("Second prompt", utf8(m.other));
    next.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(next, error));
    REQUIRE(wait_starts(session, m, made, 2));
    ManualRunner* second_runner = runner_with_calls(made);
    const TurnRequest& request = second_runner->calls.back().request;
    CHECK(request.session == session_id);
    CHECK(request.provider == "claude");
    CHECK(has(request.prompt, "The previous run ended as cancelled."));
    second_runner->finish(second_runner->calls.back().id, TurnOutcome::ok,
                          plan_reply("Second answer"));
    REQUIRE(run_to_end(session, m));
  }

  SUBCASE("an interrupted saved run resumes and gets the resume note") {
    Machine m;
    m.write_settings({"claude"});
    const std::string id = "20261224-010000-2101";
    write_saved_run(m.runs(), id, "", "Interrupted prompt", canonical_utf8(m.work), "s-int",
                    "", kStart, false);
    std::vector<ManualRunner*> made;
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.open_run(id, error));
    CHECK(session.run().status == RunStatus::cancelled);
    CHECK(session.continuation().mode == ContinueMode::resume);

    m.now += 5000;
    SubmitRequest next = submit_request("Second prompt", utf8(m.other));
    next.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(next, error));
    REQUIRE(drive(session, m, [&] { return runner_with_calls(made) != nullptr; }));
    ManualRunner* runner = runner_with_calls(made);
    const TurnRequest& request = runner->calls.back().request;
    CHECK(request.session == "s-int");
    CHECK(has(request.prompt, "The previous run ended as cancelled."));
    runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("Second answer"));
    REQUIRE(run_to_end(session, m));
  }
}

TEST_CASE("R9 a lost session retries once on a new session with context and a notice") {
  SUBCASE("lost once: one retry, new session, context, notice") {
    EngineRig rig;
    rig.scripts = {{finished_step(TurnOutcome::failed, "", "No such session", true)},
                   {finished_step(TurnOutcome::ok, plan_reply("Done"), "", false)}};
    std::string error;
    REQUIRE(rig.engine->start(rig.request, rig.providers, Limits{}, error));
    for (int i = 0; i < 400 && rig.engine->active(); ++i) rig.tick();
    CHECK_FALSE(rig.engine->active());
    CHECK(rig.seen.size() == 2);
    CHECK(rig.seen[0].session == "old-session");
    CHECK(rig.seen[1].session.empty());
    CHECK(has(rig.seen[1].prompt, "User: First prompt"));
    CHECK(has(rig.seen[1].prompt, "Answer (done): First answer"));
    CHECK(rig.state.status == RunStatus::done);
    bool notice = false;
    for (const Event& event : rig.events)
      if (event.kind == EventKind::notice && event.text == nexus_test::kFreshSessionNotice)
        notice = true;
    CHECK(notice);
  }
  SUBCASE("lost twice: the run fails and is not retried again") {
    EngineRig rig;
    rig.scripts = {{finished_step(TurnOutcome::failed, "", "No such session", true)},
                   {finished_step(TurnOutcome::failed, "", "No such session", true)}};
    std::string error;
    REQUIRE(rig.engine->start(rig.request, rig.providers, Limits{}, error));
    for (int i = 0; i < 400 && rig.engine->active(); ++i) rig.tick();
    CHECK_FALSE(rig.engine->active());
    CHECK(rig.seen.size() == 2);
    CHECK(rig.state.status == RunStatus::failed);
  }
  SUBCASE("another error is not retried") {
    EngineRig rig;
    rig.scripts = {{finished_step(TurnOutcome::failed, "", "A permission error", false)}};
    std::string error;
    REQUIRE(rig.engine->start(rig.request, rig.providers, Limits{}, error));
    for (int i = 0; i < 400 && rig.engine->active(); ++i) rig.tick();
    CHECK_FALSE(rig.engine->active());
    CHECK(rig.seen.size() == 1);
    CHECK(rig.state.status == RunStatus::failed);
  }
}

TEST_CASE("R10 context cuts each field to 8 KiB, the whole to 48 KiB, newest first, UTF-8 safe") {
  Machine m;
  m.write_settings({"claude"});
  const std::string ws = canonical_utf8(m.work);
  // Ten exchanges, newest last. Ten KiB prompts are cut to 8 KiB; five fit in 48 KiB.
  std::string c4;
  for (int k = 0; k < 5000; ++k) c4 += "\xC4\x8D";
  std::string previous;
  std::string head;
  for (int i = 0; i < 10; ++i) {
    const std::string id = "20261224-010000-" + std::to_string(3000 + i);
    std::string prompt = "P" + std::to_string(i) + " " + std::string(10'000, 'a');
    if (i == 9) prompt = "P9 " + c4;
    write_saved_run(m.runs(), id, previous, prompt, ws, "s-" + std::to_string(i),
                    "Answer " + std::to_string(i), kStart + i * 10);
    previous = id;
    head = id;
  }
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.open_run(head, error));
  REQUIRE(session.continuation().mode == ContinueMode::resume);

  m.now += 60000;
  SubmitRequest next = submit_request("Continue", utf8(m.other));
  next.continue_conversation = true;
  next.fresh_session = true;  // forces a new session, so the context is put in the prompt
  error.clear();
  REQUIRE(session.submit(next, error));
  REQUIRE(drive(session, m, [&] { return runner_with_calls(made) != nullptr; }));
  ManualRunner* runner = runner_with_calls(made);
  const std::string prompt = runner->calls.back().request.prompt;
  CHECK(valid_utf8(prompt));

  // Five of ten earlier exchanges fit; the first line says how many were left out.
  CHECK(has(prompt, "[5 earlier exchanges left out]"));
  // The newest five are kept, in newest-first order inside the context block.
  std::size_t last = std::string::npos;
  for (int i = 9; i >= 5; --i) {
    const std::string marker = "P" + std::to_string(i) + " ";
    const std::size_t at = prompt.find(marker);
    CAPTURE(i);
    REQUIRE(at != std::string::npos);
    if (last != std::string::npos) CHECK(at > last);
    last = at;
  }
  // The older five are left out.
  for (int i = 0; i < 5; ++i) {
    CAPTURE(i);
    CHECK_FALSE(has(prompt, "P" + std::to_string(i) + " "));
  }
  // A field is cut to 8 KiB, on a UTF-8 boundary.
  const std::string field = "P9 " + c4.substr(0, 4094 * 2);  // 3 + 8188 = 8191 bytes
  CHECK(has(prompt, field));
  CHECK_FALSE(has(prompt, "P9 " + c4.substr(0, 4095 * 2)));  // would be 8193 bytes
  const std::size_t p9 = prompt.find("P9 ");
  REQUIRE(p9 != std::string::npos);
  CHECK(prompt.substr(p9, field.size()) == field);

  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("Continued"));
  REQUIRE(run_to_end(session, m));
}

TEST_CASE("R11 new_chat gives an idle state, and a plain submit has no parent, context or resume") {
  Machine m;
  m.write_settings({"claude"});
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
  REQUIRE(wait_starts(session, m, made, 1));
  ManualRunner* runner = runner_with_calls(made);
  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("First answer"));
  REQUIRE(run_to_end(session, m));

  // new_chat while a run is active is refused.
  REQUIRE(session.submit(submit_request("Busy prompt", utf8(m.work)), error));
  REQUIRE(wait_starts(session, m, made, 2));
  error.clear();
  CHECK_FALSE(session.new_chat(error));
  CHECK(error == nexus_test::kRunActive);
  runner_with_calls(made)->finish(runner_with_calls(made)->calls.back().id, TurnOutcome::ok,
                                  plan_reply("Busy answer"));
  REQUIRE(run_to_end(session, m));

  error.clear();
  REQUIRE(session.new_chat(error));
  CHECK(session.run().status == RunStatus::idle);
  CHECK(session.earlier_runs().empty());
  CHECK(session.continuation().mode == ContinueMode::none);

  // A submit without continue_conversation starts a new chat: no parent, context or resume.
  m.now += 5000;
  error.clear();
  REQUIRE(session.submit(submit_request("Fresh prompt", utf8(m.other)), error));
  REQUIRE(wait_starts(session, m, made, 3));
  ManualRunner* fresh_runner = runner_with_calls(made);
  const TurnRequest& request = fresh_runner->calls.back().request;
  CHECK(request.session.empty());
  CHECK(has(request.prompt, "Fresh prompt"));
  CHECK_FALSE(has(request.prompt, "User: "));
  CHECK(session.earlier_runs().empty());
  const std::string new_id = session.history()[0].id;
  bool parent_present = true;
  for (const fs::path& path : files_below(m.runs() / new_id)) {
    std::ifstream in(path, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      const json parsed = json::parse(line, nullptr, false);
      if (parsed.is_object() && parsed.value("kind", "") == "run_started")
        parent_present = parsed.contains("parent");
    }
  }
  CHECK_FALSE(parent_present);
  fresh_runner->finish(fresh_runner->calls.back().id, TurnOutcome::ok, plan_reply("Fresh answer"));
  REQUIRE(run_to_end(session, m));

  // continue_conversation == false also starts a new chat while an older chat is shown.
  m.now += 5000;
  SubmitRequest plain = submit_request("Another fresh prompt", utf8(m.other));
  plain.continue_conversation = false;
  error.clear();
  REQUIRE(session.submit(plain, error));
  REQUIRE(wait_starts(session, m, made, 4));
  ManualRunner* another_runner = runner_with_calls(made);
  CHECK(another_runner->calls.back().request.session.empty());
  CHECK(has(another_runner->calls.back().request.prompt, "Another fresh prompt"));
  CHECK_FALSE(has(another_runner->calls.back().request.prompt, "User: "));
  another_runner->finish(another_runner->calls.back().id, TurnOutcome::ok, plan_reply("Another"));
  REQUIRE(run_to_end(session, m));
}

TEST_CASE("R12 turn 1 of both runs keeps its own tokens, model, prompt and transcript") {
  Machine m;
  m.write_settings({"claude"});
  std::vector<ManualRunner*> made;
  std::string first_run, second_run;
  {
    Session session(options_with_runner(m, made));
    std::string error;
    REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
    REQUIRE(wait_starts(session, m, made, 1));
    ManualRunner* runner = runner_with_calls(made);
    const std::uint64_t turn = runner->calls.back().id;
    runner->tokens(turn, 10, 1, true);
    runner->model(turn, "model-one", "high", true);
    runner->text(turn, "first transcript");
    runner->finish(turn, TurnOutcome::ok, plan_reply("First answer"));
    REQUIRE(run_to_end(session, m));
    first_run = session.history()[0].id;

    m.now += 5000;
    SubmitRequest next = submit_request("Second prompt", utf8(m.work));
    next.continue_conversation = true;
    error.clear();
    REQUIRE(session.submit(next, error));
    REQUIRE(wait_starts(session, m, made, 2));
    ManualRunner* second = runner_with_calls(made);
    const std::uint64_t turn2 = second->calls.back().id;
    second->tokens(turn2, 20, 2, true);
    second->model(turn2, "model-two", "low", true);
    second->text(turn2, "second transcript");
    REQUIRE(drive(session, m, [&] { return session.run().agent("lead") != nullptr &&
                                          !session.run().agent("lead")->transcript.empty(); }));
    // During the run, the first exchange keeps its own turn 1.
    const auto& earlier = session.earlier_runs();
    REQUIRE(earlier.size() == 1);
    CHECK(earlier[0]->id == first_run);
    const AgentState* first_lead = earlier[0]->agent("lead");
    REQUIRE(first_lead != nullptr);
    CHECK(first_lead->turn_tokens.at(1).input_tokens == std::optional<std::int64_t>(10));
    CHECK(first_lead->turn_models.at(1).model == "model-one");
    CHECK(earlier[0]->prompt == "First prompt");
    CHECK(first_lead->transcript[0].text == "first transcript");
    const AgentState* second_lead = session.run().agent("lead");
    REQUIRE(second_lead != nullptr);
    CHECK(second_lead->turn_tokens.at(1).input_tokens == std::optional<std::int64_t>(20));
    CHECK(second_lead->turn_models.at(1).model == "model-two");
    CHECK(session.run().prompt == "Second prompt");
    CHECK(second_lead->transcript[0].text == "second transcript");
    CHECK(session.run().id != earlier[0]->id);

    second->finish(turn2, TurnOutcome::ok, plan_reply("Second answer"));
    REQUIRE(run_to_end(session, m));
    second_run = session.history()[0].id;
  }
  CHECK(second_run != first_run);

  // After a restart the states are rebuilt separately, still with their own turn 1.
  Session restarted(m.options());
  std::string error;
  REQUIRE(restarted.open_run(first_run, error));
  CHECK(restarted.run().id == second_run);
  REQUIRE(restarted.earlier_runs().size() == 1);
  const RunState& one = *restarted.earlier_runs()[0];
  CHECK(one.id == first_run);
  REQUIRE(one.agent("lead") != nullptr);
  CHECK(one.agent("lead")->turn_tokens.at(1).input_tokens == std::optional<std::int64_t>(10));
  CHECK(one.agent("lead")->turn_models.at(1).model == "model-one");
  CHECK(one.prompt == "First prompt");
  CHECK(one.agents[0].transcript[0].text == "first transcript");
  const RunState& two = restarted.run();
  REQUIRE(two.agent("lead") != nullptr);
  CHECK(two.agent("lead")->turn_tokens.at(1).input_tokens == std::optional<std::int64_t>(20));
  CHECK(two.agent("lead")->turn_models.at(1).model == "model-two");
  CHECK(two.prompt == "Second prompt");
  CHECK(two.agents[0].transcript[0].text == "second transcript");
}

TEST_CASE("R13 fresh_session on a resumable chat uses its own provider without a resume id") {
  Machine m;
  m.write_settings({"claude", "codex"});
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  REQUIRE(session.submit(submit_request("First prompt", utf8(m.work)), error));
  REQUIRE(wait_starts(session, m, made, 1));
  ManualRunner* runner = runner_with_calls(made);
  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("First answer"));
  REQUIRE(run_to_end(session, m));
  CHECK(session.continuation().mode == ContinueMode::resume);

  m.now += 5000;
  SubmitRequest next = submit_request("Second prompt", utf8(m.other), "codex");
  next.continue_conversation = true;
  next.fresh_session = true;
  error.clear();
  REQUIRE(session.submit(next, error));
  REQUIRE(wait_starts(session, m, made, 2));
  ManualRunner* second = runner_with_calls(made);
  const TurnRequest& request = second->calls.back().request;
  CHECK(request.provider == "claude");
  CHECK(request.session.empty());
  CHECK(same_text(path_to_utf8(request.workspace), canonical_utf8(m.work)));
  CHECK(has(request.prompt, "User: First prompt"));
  second->finish(second->calls.back().id, TurnOutcome::ok, plan_reply("Second answer"));
  REQUIRE(run_to_end(session, m));
}

TEST_CASE("R14 a key in an earlier prompt is in no file and not in the context") {
  Machine m;
  const std::string key = "dsk-FAKE-0123456789abcdef";
  m.vars["DEEPSEEK_API_KEY"] = key;
  m.host.vars["DEEPSEEK_API_KEY"] = key;
  m.write_settings({"claude", "deepseek"});
  std::vector<ManualRunner*> made;
  Session session(options_with_runner(m, made));
  std::string error;
  const std::string prompt = "My key is " + key + ", keep it.";
  REQUIRE(session.submit(submit_request(prompt, utf8(m.work)), error));
  REQUIRE(wait_starts(session, m, made, 1));
  ManualRunner* runner = runner_with_calls(made);
  CHECK_FALSE(has(runner->calls.back().request.prompt, key));
  CHECK(has(runner->calls.back().request.prompt, "[redacted]"));
  runner->finish(runner->calls.back().id, TurnOutcome::ok, plan_reply("First answer"));
  REQUIRE(run_to_end(session, m));
  CHECK(has(session.run().prompt, "[redacted]"));

  m.now += 5000;
  SubmitRequest next = submit_request("Second prompt", utf8(m.other));
  next.continue_conversation = true;
  next.fresh_session = true;
  error.clear();
  REQUIRE(session.submit(next, error));
  REQUIRE(wait_starts(session, m, made, 2));
  const std::string sent = runner_with_calls(made)->calls.back().request.prompt;
  CHECK(has(sent, "User: My key is [redacted], keep it."));
  CHECK_FALSE(has(sent, key));
  runner_with_calls(made)->finish(runner_with_calls(made)->calls.back().id, TurnOutcome::ok,
                                  plan_reply("Second answer"));
  REQUIRE(run_to_end(session, m));
  for (const fs::path& path : files_below(m.data())) {
    CAPTURE(utf8(path));
    CHECK_FALSE(has(read_file(path), key));
  }
}

namespace {
struct MultiChat {
  Machine machine;
  const std::string id = "20261224-010000-6a00";
  const std::string old_session = "saved-multi-chat";
  const fs::path file = machine.root / "work.code-workspace";
  std::vector<ManualRunner*> runners;

  MultiChat() { machine.write_settings({"claude"}); }

  WorkspaceFolder a() const { return {"work", utf8(machine.work)}; }
  WorkspaceFolder b() const { return {"other", utf8(machine.other)}; }

  void record(bool multi) {
    write_saved_run(machine.runs(), id, "", "Original question", a().path,
                    old_session, "Original answer", kStart, true, false);
    if (!multi) return;

    write_file(file, R"({"folders":[{"path":"work"},{"path":"other"}]})");
    const auto path = machine.runs() / id / "events.jsonl";
    const auto bytes = read_file(path);
    const auto end = bytes.find('\n');
    REQUIRE(end != std::string::npos);
    auto start = json::parse(bytes.substr(0, end));
    start["folders"] = {{{"name", "work"}, {"path", a().path}},
                        {{"name", "other"}, {"path", b().path}}};
    start["workspace_file"] = utf8(file);
    write_file(path, start.dump() + bytes.substr(end));
  }

  SessionOptions options(const fs::path& selection) {
    auto options = options_with_runner(machine, runners);
    options.workspace = utf8(selection);
    return options;
  }

  void open(Session& session) const {
    std::string error;
    REQUIRE_MESSAGE(session.open_run(id, error), error);
  }

  TurnRequest follow(Session& session) {
    machine.now += 5000;
    auto submit = submit_request("Follow up", "");
    submit.continue_conversation = true;
    std::string error;
    REQUIRE_MESSAGE(session.submit(submit, error), error);
    REQUIRE(wait_starts(session, machine, runners, 1));
    auto* runner = runner_with_calls(runners);
    REQUIRE(runner != nullptr);
    const auto call = runner->calls.back();
    runner->finish(call.id, TurnOutcome::ok, plan_reply("Follow-up answer"));
    REQUIRE(run_to_end(session, machine));
    return call.request;
  }
};
}  // namespace

TEST_CASE("multi-root S13 a plain-folder chat resumes with a newly added workspace root") {
  MultiChat chat;
  chat.record(false);
  Session session(chat.options(chat.machine.work));
  chat.open(session);
  std::string error;
  REQUIRE_MESSAGE(session.add_folder(chat.b().path, error), error);
  const auto folders = std::vector<WorkspaceFolder>{chat.a(), chat.b()};
  CHECK(session.continuation().mode == ContinueMode::resume);
  CHECK(session.continuation().folders == folders);
  CHECK(session.target_folders() == folders);
  const auto turn = chat.follow(session);
  CHECK(turn.session == chat.old_session);
  CHECK(turn.folders == folders);
  CHECK(same_text(path_to_utf8(turn.workspace), chat.a().path));
}

TEST_CASE("multi-root S14 removing an extra root resumes but removing the old main root replays") {
  MultiChat chat;
  chat.record(true);
  Session session(chat.options(chat.file));
  chat.open(session);
  REQUIRE(session.run().folders.size() == 2);
  bool replay = false;
  SUBCASE("remove the old extra folder") {}
  SUBCASE("remove the old working directory") { replay = true; }
  const auto remaining = replay ? chat.b() : chat.a();
  std::string error;
  REQUIRE_MESSAGE(session.remove_folder(replay ? chat.a().path : chat.b().path, error), error);
  const auto continuation = session.continuation();
  CHECK(continuation.mode == (replay ? ContinueMode::replay : ContinueMode::resume));
  CHECK(same_text(continuation.workspace, remaining.path));
  CHECK((session.target_folders() == std::vector<WorkspaceFolder>{remaining}));
  if (replay) {
    CHECK(continuation.reason ==
          "The main folder of this chat is no longer in the workspace. The earlier messages are sent as text.");
  }
  const auto turn = chat.follow(session);
  CHECK(turn.session == (replay ? "" : chat.old_session));
  CHECK(turn.folders.empty());
  CHECK(same_text(path_to_utf8(turn.workspace), remaining.path));
  if (replay) CHECK(has(turn.prompt, "Original question"));
}

TEST_CASE("multi-root S15 history uses its recorded roots and handles each missing root") {
  MultiChat chat;
  chat.record(true);
  const auto third = chat.machine.root / "third";
  fs::create_directory(third);
  auto expected = std::vector<WorkspaceFolder>{chat.a(), chat.b()};
  std::string reason;
  ContinueMode mode = ContinueMode::resume;
  SUBCASE("both recorded folders still exist") {}
  SUBCASE("the extra recorded folder vanished") {
    REQUIRE(fs::remove(chat.machine.other));
    expected = {chat.a()};
    reason = "Folder not found, agents cannot use it: " + chat.b().path;
  }
  SUBCASE("the old main folder vanished") {
    REQUIRE(fs::remove(chat.machine.other));
    REQUIRE(fs::remove(chat.machine.work));
    mode = ContinueMode::none;
    reason = "The folder of this chat does not exist: " + chat.a().path;
  }
  Session session(chat.options(third));
  chat.open(session);
  CHECK(session.continuation().mode == mode);
  CHECK(session.continuation().reason == reason);
  CHECK(same_text(session.workspace(), utf8(third)));
  if (mode == ContinueMode::resume) {
    CHECK(session.target_folders() == expected);
    const auto turn = chat.follow(session);
    CHECK(turn.session == chat.old_session);
    CHECK(same_text(path_to_utf8(turn.workspace), chat.a().path));
    CHECK(turn.folders == (expected.size() == 2 ? expected : std::vector<WorkspaceFolder>{}));
    CHECK(same_text(session.workspace(), utf8(third)));
  } else {
    CHECK_FALSE(session.can_continue());
    CHECK(total_starts(chat.runners) == 0);
  }
}

TEST_CASE("multi-root S16 legacy history with neither workspace key still resumes as one folder") {
  MultiChat chat;
  chat.record(false);
  Session session(chat.options(chat.machine.other));
  const auto history = session.history();
  REQUIRE(history.size() == 1);
  CHECK(history.front().folders.empty());
  chat.open(session);
  CHECK(session.run().folders.empty());
  CHECK(session.run().workspace_file.empty());
  CHECK(session.continuation().mode == ContinueMode::resume);
  CHECK((session.target_folders() == std::vector<WorkspaceFolder>{chat.a()}));
  const auto turn = chat.follow(session);
  CHECK(turn.session == chat.old_session);
  CHECK(turn.folders.empty());
  CHECK(same_text(path_to_utf8(turn.workspace), chat.a().path));
}
