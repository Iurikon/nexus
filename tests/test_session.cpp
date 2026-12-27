// The session: the whole core as the app sees it, with saved runs, redaction and the demo.
// Spec: docs/design/nexus.md, section 4 (session.h, "Saved runs", "Demo mode", config.h) and
// checks S1 to S8. The settings file itself is covered by test_config.cpp.
//
// Runs use tests/fakes/fake_cli.cpp as Claude, Codex and DeepSeek. Lines of a prompt that start
// with "#fake " tell it what to answer. Everything is written below a temporary folder.
#include <doctest/doctest.h>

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
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/session.h>

namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;

namespace {

constexpr std::int64_t kStart = 1'798'081'445'000;  // 2026-12-24 03:04:05 UTC
const std::string kKey = "dsk-FAKE-0123456789abcdef";

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

std::string utf8(const fs::path& path) {
  const std::u8string text = path.generic_u8string();
  return {text.begin(), text.end()};
}

std::string read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out << text;
}

std::vector<fs::path> files_below(const fs::path& folder) {
  std::vector<fs::path> out;
  if (!fs::exists(folder)) return out;
  for (const auto& entry : fs::recursive_directory_iterator(folder))
    if (entry.is_regular_file()) out.push_back(entry.path());
  return out;
}

// A computer of its own below the temporary folder.
struct Machine {
  fs::path root, local, home, work, log;
  std::atomic<std::int64_t> now{kStart};
  std::atomic<int> registry_reads{0};
  std::map<std::string, std::string> vars;

  Machine() {
    static int count = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = fs::temp_directory_path() /
           ("nexus-test-session-" + std::to_string(stamp) + "-" + std::to_string(++count));
    local = root / "local";
    home = root / "home";
    work = root / u8"radna mapa č";
    log = root / "log";
    for (const fs::path& folder : {local, home, work, log}) fs::create_directories(folder);
    vars = {{"SystemRoot", "C:\\Windows"}, {"NEXUS_FAKE_LOG", utf8(log)}};
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }

  // Settings in the documented form, with the fake in place of the CLIs.
  void settings(const std::vector<std::string>& enabled) {
    json providers = json::array();
    for (const char* id : {"claude", "codex", "deepseek"})
      providers.push_back(
          json{{"id", id},
               {"enabled", std::find(enabled.begin(), enabled.end(), id) != enabled.end()},
               {"exe", nexus_test::fake_program("fake_cli").string()}});
    write(data() / "config.json", json{{"schema", 1}, {"providers", providers}}.dump());
  }

  SessionOptions options() {
    SessionOptions out;
    out.host.vars = vars;
    out.host.home = home;
    out.host.local_app_data = local;
    out.host.registry = [this](EnvScope, std::string_view) -> std::optional<std::string> {
      ++registry_reads;
      return std::nullopt;
    };
    out.now_ms = [this] { return now.load(); };
    return out;
  }

  // Saves an answer for the fake and gives the line of the prompt that asks for it.
  std::string answer(const std::string& name, const json& value) {
    const fs::path path = root / "answers" / (name + ".json");
    write(path, value.dump());
    return "#fake answer " + utf8(path);
  }

  SubmitRequest request(const std::string& prompt) const {
    SubmitRequest out;
    out.prompt = prompt;
    out.workspace = utf8(work);
    out.lead = "claude";
    return out;
  }

  // What the fakes were given, as fake_cli.cpp describes it. A poll can overlap a write,
  // so only complete JSON objects count.
  std::vector<json> calls() const {
    std::vector<json> out;
    for (const fs::path& path : files_below(log)) {
      if (path.extension() != ".json") continue;
      json parsed = json::parse(read(path), nullptr, false);
      if (parsed.is_object()) out.push_back(std::move(parsed));
    }
    return out;
  }
};

bool wait_until(Session& session, Machine& machine, const std::function<bool()>& reached) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!reached()) {
    if (std::chrono::steady_clock::now() > end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));  // real child processes
    machine.now += 5;
    session.update();
  }
  return true;
}

bool finish(Session& session, Machine& machine) {
  return wait_until(session, machine, [&] { return !session.busy(); });
}

json task(const std::string& id, const std::string& provider, const std::string& instructions,
          const json& changes = json::object()) {
  json out = {{"id", id},
              {"title", "Title of " + id},
              {"role", "general"},
              {"provider", provider},
              {"depends_on", json::array()},
              {"access", "read"},
              {"paths", json::array()},
              {"reviews", json::array()},
              {"instructions", instructions}};
  out.update(changes);
  return out;
}

json report(const std::string& summary, const std::string& text) {
  return {{"status", "done"},
          {"summary", summary},
          {"report", text},
          {"files_changed", json::array()},
          {"messages", json::array()},
          {"verdict", "none"},
          {"findings", json::array()}};
}

const AgentState& agent(const Session& session, const std::string& id) {
  const AgentState* found = session.run().agent(id);
  REQUIRE_MESSAGE(found != nullptr, "no agent ", id);
  return *found;
}

// Every field of a state, since the types have no operator==.
json to_json(const RunState& s) {
  const auto usage = [](const Usage& u) {
    return json{{"in", u.input_tokens}, {"out", u.output_tokens}, {"cost", u.cost_usd}};
  };
  json out = {{"status", static_cast<int>(s.status)},
              {"started", s.started_ms},
              {"finished", s.finished_ms},
              {"prompt", s.prompt},
              {"workspace", s.workspace},
              {"summary", s.summary},
              {"notices", s.notices},
              {"usage", usage(s.usage)},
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
                                 {"usage", usage(a.usage)},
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

}  // namespace

// --- settings ---------------------------------------------------------------------------------

TEST_CASE("S1, S2, S3: the session gives and saves the settings") {
  Machine machine;

  SUBCASE("a broken file") {
    write(machine.data() / "config.json", "{ this is not JSON");
    Session session(machine.options());
    CHECK(session.config_error() == "Settings could not be read: not valid JSON");
    CHECK(session.config().lead == "claude");
    CHECK(session.config().providers.size() == 4);
    std::string error;
    CHECK(session.save_config(session.config(), error));
    CHECK(read(machine.data() / "config.json.bad") == "{ this is not JSON");
  }
  SUBCASE("saved settings hold at once, clamped, and in the next session") {
    {
      Session session(machine.options());
      CHECK(session.config_error() == "");
      Config config = session.config();
      config.lead = "codex";
      config.limits.max_parallel = 99;
      std::string error;
      CHECK(session.save_config(config, error));
      CHECK(error == "");
      CHECK(session.config().lead == "codex");
      CHECK(session.config().limits.max_parallel == 8);
    }
    Session session(machine.options());
    CHECK(session.config().lead == "codex");
    CHECK(session.config().limits.max_parallel == 8);
  }
  SUBCASE("a key in place of a variable name is refused and the settings stay") {
    Session session(machine.options());
    Config config = session.config();
    REQUIRE(config.providers.size() == 4);
    config.providers[3].api_key_env = "sk-abc-123";
    std::string error;
    CHECK_FALSE(session.save_config(config, error));
    CHECK(error == "DeepSeek: enter the name of an environment variable, not a key");
    CHECK(session.config().providers[3].api_key_env == "DEEPSEEK_API_KEY");
    for (const fs::path& path : files_below(machine.root)) CHECK_FALSE(has(read(path), "sk-abc"));
  }
}

#ifdef _WIN32
// Windows-only: mandatory deny-rw lock via _SH_DENYRW (POSIX has no mandatory lock, and CI runs as root).
TEST_CASE("S1c: settings that were locked at the start are not replaced by a run") {
  Machine machine;
  // The defaults have no `exe`, so this Claude is found in PATH.
  fs::create_directories(machine.root / "bin");
  fs::copy_file(nexus_test::fake_program("fake_cli"), machine.root / "bin" / "claude.exe");
  machine.vars["PATH"] = utf8(machine.root / "bin");
  const fs::path file = machine.data() / "config.json";
  const std::string good = R"({"schema":1,"lead":"codex","last_workspace":"C:/mine"})";
  write(file, good);

  std::FILE* lock = _wfsopen(file.c_str(), L"rb", _SH_DENYRW);
  REQUIRE(lock != nullptr);
  Session session(machine.options());
  std::fclose(lock);
  CHECK(session.config_error() == "Settings could not be read: the file cannot be opened");
  CHECK(session.config().lead == "claude");

  std::string error;
  REQUIRE(session.submit(machine.request("Hello"), error));
  CHECK(read(file) == good);
  REQUIRE(finish(session, machine));
  CHECK(session.run().status == RunStatus::done);
  CHECK(read(file) == good);
  CHECK_FALSE(fs::exists(machine.data() / "config.json.bad"));

  Config config = session.config();
  config.lead = "deepseek";
  REQUIRE(session.save_config(config, error));
  CHECK(json::parse(read(file)).at("lead") == "deepseek");
  CHECK(read(machine.data() / "config.json.bad") == good);
}

// Windows-only: mandatory deny-rw lock via _SH_DENYRW.
TEST_CASE("S1d: a manual save backs up settings that the session could not open") {
  Machine machine;
  const fs::path file = machine.data() / "config.json";
  const std::string good = R"({"schema":1,"lead":"codex","last_workspace":"C:/mine"})";
  write(file, good);

  std::FILE* lock = _wfsopen(file.c_str(), L"rb", _SH_DENYRW);
  REQUIRE(lock != nullptr);
  Session session(machine.options());
  std::fclose(lock);
  REQUIRE(session.config_error() == "Settings could not be read: the file cannot be opened");

  write(machine.data() / "config.json.bad", "older backup");
  std::string error;
  REQUIRE(session.save_config(session.config(), error));
  CHECK(error.empty());
  CHECK(read(machine.data() / "config.json.bad") == good);
}
#endif

// --- submit ---------------------------------------------------------------------------------------

TEST_CASE("submit: the first error in the order of section 4 wins, and nothing starts") {
  Machine machine;
  machine.settings({});  // no provider at all
  Session session(machine.options());
  std::string error;

  SubmitRequest request = machine.request("");
  request.continue_conversation = true;
  request.workspace = utf8(machine.root / "missing");
  CHECK_FALSE(session.submit(request, error));
  CHECK(error == "The prompt is empty");

  request.prompt = "Hello";
  CHECK_FALSE(session.submit(request, error));
  CHECK(error == "This conversation cannot be continued");

  request.continue_conversation = false;
  CHECK_FALSE(session.submit(request, error));
  CHECK(error == "Choose a workspace folder");

  request.workspace = utf8(machine.work);
  CHECK_FALSE(session.submit(request, error));
  CHECK(error == "No provider is available");

  CHECK_FALSE(session.busy());
  CHECK(machine.calls().empty());
}

TEST_CASE("submit: one run at a time, and it can be cancelled") {
  Machine machine;
  machine.settings({"claude"});
  Session session(machine.options());
  std::string error;
  REQUIRE(session.submit(machine.request("Wait for me.\n#fake hang"), error));
  CHECK(session.busy());
  CHECK_FALSE(session.can_continue());

  CHECK_FALSE(session.submit(machine.request("Another one"), error));
  CHECK(error == "A run is already active");
  CHECK_FALSE(session.open_run("20261224-030405-0000", error));
  CHECK(error == "A run is active");

  REQUIRE(wait_until(session, machine, [&] { return !machine.calls().empty(); }));
  CHECK(session.busy());
  session.cancel();
  REQUIRE(finish(session, machine));
  CHECK(session.run().status == RunStatus::cancelled);
  CHECK(machine.calls().size() == 1);
}

// --- a whole run -------------------------------------------------------------------------------------

TEST_CASE("S4: a full run with Claude and Codex, opened again from history") {
  Machine machine;
  machine.settings({"claude", "codex"});
  const std::string t1 = machine.answer("t1", report("Table is ready", "Seven rows, č included."));
  const std::string t2 = machine.answer("t2", report("Table is right", "No remarks."));
  const std::string plan = machine.answer(
      "plan", {{"reply", ""},
               {"tasks", json::array({task("t1", "claude", "Make it.\n#fake say Čitam\n" + t1,
                                           {{"access", "write"}, {"paths", json::array({"src"})}}),
                                      task("t2", "codex", "Check it.\n#fake say Looking\n" + t2,
                                           {{"depends_on", json::array({"t1"})}})})}});

  json live;
  std::string id;
  {
    Session session(machine.options());
    CHECK(session.history().empty());
    std::string error;
    REQUIRE(session.submit(machine.request("Make a table.\n" + plan + "\nThank you."), error));
    REQUIRE(finish(session, machine));

    const RunState& run = session.run();
    CHECK(run.status == RunStatus::done);
    CHECK(run.summary == "fake report");  // the default answer of the fake to the summary turn
    CHECK(run.agents.size() == 3);
    CHECK(agent(session, "t1").status == TaskStatus::done);
    CHECK(agent(session, "t1").provider == "claude");
    CHECK(agent(session, "t1").summary == "Table is ready");
    CHECK(agent(session, "t2").status == TaskStatus::done);
    CHECK(agent(session, "t2").provider == "codex");
    CHECK(agent(session, "t2").summary == "Table is right");
    CHECK(run.usage.input_tokens == 400);  // four turns of 100
    CHECK(run.usage.output_tokens == 40);

    std::vector<std::string> clis;
    for (const json& call : machine.calls()) clis.push_back(call.at("cli"));
    CHECK(std::count(clis.begin(), clis.end(), "claude") == 3);  // plan, t1, summary
    CHECK(std::count(clis.begin(), clis.end(), "codex") == 1);

    const std::vector<RunInfo> history = session.history();
    REQUIRE(history.size() == 1);
    id = history[0].id;
    live = to_json(run);
  }
  CHECK(fs::is_empty(machine.work));  // the agents wrote nothing, so there is nothing

  CHECK(std::regex_match(id, std::regex("20261224-030405-[0-9a-fA-F]{4}")));
  CHECK(fs::exists(machine.data() / "runs" / id / "events.jsonl"));

  Session session(machine.options());
  CHECK(session.run().status == RunStatus::idle);
  CHECK(fs::equivalent(fs::path(std::u8string(session.config().last_workspace.begin(),
                                              session.config().last_workspace.end())),
                       machine.work));
  const std::vector<RunInfo> history = session.history();
  REQUIRE(history.size() == 1);
  CHECK(history[0].id == id);
  CHECK(history[0].prompt == "Make a table.");
  CHECK(history[0].started_ms >= kStart);
  CHECK(history[0].started_ms < kStart + 1000);
  CHECK(history[0].status == RunStatus::done);

  std::string error;
  REQUIRE(session.open_run(id, error));
  CHECK_FALSE(session.busy());
  CHECK(to_json(session.run()).dump(1) == live.dump(1));

  CHECK_FALSE(session.open_run("20261224-030405-zzzz", error));
  CHECK(error == "Run not found");
}

TEST_CASE("S4: a run goes on when it cannot be saved, with one notice") {
  Machine machine;
  machine.settings({"claude"});
  write(machine.data() / "runs", "a file where the folder should be");
  Session session(machine.options());
  std::string error;
  REQUIRE(session.submit(machine.request("Hello"), error));
  REQUIRE(finish(session, machine));
  CHECK(session.run().status == RunStatus::done);
  CHECK(session.run().summary == "fake reply");
  CHECK(session.run().notices.size() == 1);
}

TEST_CASE("S5: a key that is printed and typed is in no file") {
  Machine machine;
  machine.settings({"claude", "deepseek"});
  machine.vars["DEEPSEEK_API_KEY"] = kKey;
  const std::string t2 =
      machine.answer("t2", report("Summary with " + kKey, "Report with " + kKey));
  json second = task("t2", "deepseek", "Say it.\n#fake say Token " + kKey + "\n" + t2);
  second["title"] = "Title with " + kKey;
  const std::string plan = machine.answer(
      "plan",
      {{"reply", ""}, {"tasks", json::array({task("t1", "deepseek", "Print it.\n#fake leak"), second})}});

  Session session(machine.options());
  std::string error;
  REQUIRE(session.submit(machine.request("My key is " + kKey + ", keep it.\n" + plan), error));
  REQUIRE(finish(session, machine));

  // The key did reach the children of DeepSeek, and only those.
  int given = 0;
  for (const json& call : machine.calls()) {
    const std::string token = call.at("env").value("ANTHROPIC_AUTH_TOKEN", "");
    CHECK((token.empty() || token == kKey));
    if (token == kKey) ++given;
    CHECK_FALSE(has(call.at("stdin"), kKey));
  }
  CHECK(given == 2);

  // It came back from them and was replaced on its way in.
  const std::string state = to_json(session.run()).dump();
  CHECK_FALSE(has(state, kKey));
  CHECK(has(session.run().prompt, "My key is [redacted], keep it."));
  CHECK(has(state, "my token is [redacted]"));
  CHECK(agent(session, "t1").status == TaskStatus::failed);
  CHECK(agent(session, "t2").summary == "Summary with [redacted]");

  const std::vector<RunInfo> history = session.history();
  REQUIRE(history.size() == 1);
  CHECK(history[0].prompt == "My key is [redacted], keep it.");
  CHECK(has(read(machine.data() / "runs" / history[0].id / "events.jsonl"), "[redacted]"));
  for (const fs::path& path : files_below(machine.data())) {
    CAPTURE(utf8(path));
    CHECK_FALSE(has(read(path), kKey));
  }
}

TEST_CASE("S5a: a persisted key is redacted before a nonempty prompt starts") {
  Machine machine;
  machine.settings({"deepseek"});
  SessionOptions options = machine.options();
  options.host.registry = [](EnvScope scope, std::string_view name) -> std::optional<std::string> {
    if (scope == EnvScope::user && name == "DEEPSEEK_API_KEY") return kKey;
    return std::nullopt;
  };
  Session session(std::move(options));
  auto request = machine.request("Print a reply. This key is " + kKey);
  request.lead = "deepseek";

  std::string error;
  REQUIRE_MESSAGE(session.submit(request, error), error);
  REQUIRE(finish(session, machine));
  CHECK(session.run().status == RunStatus::done);
  CHECK(session.run().prompt == "Print a reply. This key is [redacted]");
  const auto calls = machine.calls();
  REQUIRE(calls.size() == 1);
  CHECK(calls[0].at("env").value("ANTHROPIC_AUTH_TOKEN", "") == kKey);
  CHECK_FALSE(has(calls[0].at("stdin"), kKey));
  for (const fs::path& path : files_below(machine.data())) {
    CAPTURE(utf8(path));
    CHECK_FALSE(has(read(path), kKey));
  }
}

// --- history -------------------------------------------------------------------------------------------

TEST_CASE("S6: events without an end and with a broken line") {
  Machine machine;
  const std::string id = "20261224-020000-00ab";
  auto line = [seq = 0](const json& fields) mutable {
    json out = {{"seq", ++seq}, {"time_ms", 1'000'000 + seq}};
    out.update(fields);
    return out.dump() + "\n";
  };
  json planned = json::array();
  for (const char* task_id : {"t1", "t2", "t3"}) planned.push_back(task(task_id, "claude", "Go."));
  std::string text;
  text += line({{"kind", "run_started"},
                {"text", "An old prompt\nwith two lines"},
                {"ref", "C:/old"},
                {"provider", "claude"}});
  text += line({{"kind", "plan_ready"}, {"plan", {{"reply", ""}, {"tasks", planned}}}});
  text += line({{"kind", "run_status"}, {"run_status", "running"}});
  text += line({{"kind", "task_status"}, {"agent", "t1"}, {"status", "done"}, {"text", "Fine"}});
  text += "{\"seq\":5,\"time_ms\":\n";
  text += line({{"kind", "task_status"}, {"agent", "t2"}, {"status", "running"}});
  text += line({{"kind", "text"}, {"agent", "t2"}, {"text", "After the broken line"}});
  text += "{\"seq\":8,\"ti";  // the program was killed here
  write(machine.data() / "runs" / id / "events.jsonl", text);

  Session session(machine.options());
  const std::vector<RunInfo> history = session.history();
  REQUIRE(history.size() == 1);
  CHECK(history[0].id == id);
  CHECK(history[0].prompt == "An old prompt");
  CHECK(history[0].workspace == "C:/old");
  CHECK(history[0].started_ms == 1'000'001);
  CHECK(history[0].status == RunStatus::cancelled);

  std::string error;
  REQUIRE(session.open_run(id, error));
  CHECK(session.run().status == RunStatus::cancelled);
  CHECK(session.run().prompt == "An old prompt\nwith two lines");
  CHECK(agent(session, "lead").status == TaskStatus::cancelled);
  CHECK(agent(session, "t1").status == TaskStatus::done);
  CHECK(agent(session, "t2").status == TaskStatus::cancelled);
  CHECK(agent(session, "t3").status == TaskStatus::cancelled);
  REQUIRE(agent(session, "t2").transcript.size() == 1);
  CHECK(agent(session, "t2").transcript[0].text == "After the broken line");
}

TEST_CASE("S8: a conversation goes on in the session of its lead, and only there") {
  Machine machine;
  machine.settings({"claude", "codex"});
  const fs::path elsewhere = machine.root / "elsewhere";
  fs::create_directories(elsewhere);
  std::string lead_session, error;
  {
    Session session(machine.options());
    CHECK_FALSE(session.can_continue());
    REQUIRE(session.submit(machine.request("The first question"), error));
    REQUIRE(finish(session, machine));
    CHECK(session.run().status == RunStatus::done);
    lead_session = agent(session, "lead").session;
    REQUIRE(has(lead_session, "session-"));
    CHECK(session.can_continue());

    // Provider and folder of the request do not count.
    machine.now += 3000;
    SubmitRequest next = machine.request("The second question");
    next.lead = "codex";
    next.workspace = utf8(elsewhere);
    next.continue_conversation = true;
    REQUIRE(session.submit(next, error));
    REQUIRE(finish(session, machine));
    CHECK(session.run().status == RunStatus::done);
    CHECK(agent(session, "lead").session == lead_session);
    CHECK(agent(session, "lead").provider == "claude");

    const std::vector<RunInfo> history = session.history();
    REQUIRE(history.size() == 1);
    CHECK(history[0].prompt == "The first question");
    CHECK(history[0].latest_prompt == "The second question");
    CHECK(history[0].runs == 2);
  }

  const std::vector<json> calls = machine.calls();
  REQUIRE(calls.size() == 2);
  const json& second = has(calls[0].at("stdin"), "The second question") ? calls[0] : calls[1];
  const json& first = &second == &calls[0] ? calls[1] : calls[0];
  CHECK(second.at("cli") == "claude");
  const std::vector<std::string> args = second.at("args");
  const auto resume = std::find(args.begin(), args.end(), "--resume");
  REQUIRE(resume != args.end());
  REQUIRE(resume + 1 != args.end());
  CHECK(*(resume + 1) == lead_session);
  CHECK(second.at("cwd") == first.at("cwd"));
  const std::vector<std::string> first_args = first.at("args");
  CHECK(std::count(first_args.begin(), first_args.end(), "--resume") == 0);

  // A new session does not know the conversation and must not start another in its place.
  Session session(machine.options());
  CHECK_FALSE(session.can_continue());
  SubmitRequest request = machine.request("The third question");
  request.continue_conversation = true;
  CHECK_FALSE(session.submit(request, error));
  CHECK(error == "This conversation cannot be continued");
  CHECK_FALSE(session.busy());
  CHECK(session.history().size() == 1);
  CHECK(machine.calls().size() == 2);
}

TEST_CASE("S8: a conversation goes on in the new session of a lead that moved") {
  Machine machine;
  machine.settings({"claude", "codex"});
  // Both CLIs print the same file, and each parser skips the lines of the other: Claude is at
  // its limit, Codex answers.
  const json usage = {{"input_tokens", 100}, {"output_tokens", 10}};
  const json answer = {{"id", "item_1"},
                       {"type", "agent_message"},
                       {"text", json{{"reply", "Hello from Codex"}, {"tasks", json::array()}}.dump()}};
  std::string lines;
  for (const json& line :
       {json{{"type", "system"}, {"subtype", "init"}, {"session_id", "session-old"}},
        json{{"type", "result"},
             {"subtype", "success"},
             {"is_error", true},
             {"api_error_status", 429},
             {"result", "Usage limit reached"},
             {"total_cost_usd", 0},
             {"usage", usage}},
        json{{"type", "thread.started"}, {"thread_id", "session-new"}},
        json{{"type", "turn.started"}}, json{{"type", "item.completed"}, {"item", answer}},
        json{{"type", "turn.completed"}, {"usage", usage}}})
    lines += line.dump() + "\n";
  const fs::path both = machine.root / "answers" / "both.jsonl";
  write(both, lines);

  Session session(machine.options());
  std::string error;
  REQUIRE(session.submit(machine.request("The first question\n#fake replay " + utf8(both)), error));
  REQUIRE(finish(session, machine));
  CHECK(session.run().status == RunStatus::done);
  CHECK(session.run().summary == "Hello from Codex");
  CHECK(agent(session, "lead").provider == "codex");
  CHECK(agent(session, "lead").session == "session-new");
  CHECK(session.can_continue());

  machine.now += 3000;
  SubmitRequest next = machine.request("The second question");  // its lead is Claude
  next.continue_conversation = true;
  REQUIRE(session.submit(next, error));
  REQUIRE(finish(session, machine));
  CHECK(session.run().status == RunStatus::done);
  CHECK(agent(session, "lead").provider == "codex");
  CHECK(agent(session, "lead").session == "session-new");

  const std::vector<json> calls = machine.calls();
  REQUIRE(calls.size() == 3);
  const auto second = std::find_if(calls.begin(), calls.end(), [](const json& call) {
    return has(call.at("stdin"), "The second question");
  });
  REQUIRE(second != calls.end());
  CHECK(second->at("cli") == "codex");
  const std::vector<std::string> args = second->at("args");
  const auto resume = std::find(args.begin(), args.end(), "resume");
  REQUIRE(resume != args.end());
  REQUIRE(resume + 1 != args.end());
  CHECK(*(resume + 1) == "session-new");
}

// --- demo ------------------------------------------------------------------------------------------------

TEST_CASE("S7: the demo keeps its marks and touches nothing") {
  Machine machine;
  const std::vector<fs::path> before = files_below(machine.root);
  const bool folder_before = fs::exists("C:/Demo");
  SessionOptions options = machine.options();
  options.demo = true;
  {
    Session session(options);
    CHECK(session.history().empty());
    CHECK_FALSE(session.can_continue());
    REQUIRE(session.providers().size() == 4);
    for (const ProviderStatus& provider : session.providers()) CHECK(provider.available);

    // Plays one run in steps of 100 ms and checks the marks of section 4.
    const auto play = [&] {
      const std::int64_t zero = machine.now;
      const auto active = [&] {
        const std::vector<AgentState>& agents = session.run().agents;
        return std::count_if(agents.begin(), agents.end(),
                             [](const AgentState& a) { return a.turn_active; });
      };
      bool ended = false;
      for (int ms = 0; ms <= 60'000 && !ended; ms += 100) {
        machine.now = zero + ms;
        session.update();
        if (ms == 0) {
          CHECK(session.busy());
        }
        if (ms == 100) {
          CHECK(session.run().prompt != "");
          CHECK(session.run().workspace == "C:/Demo/aurora");
        }
        if (ms == 6'000) CHECK_FALSE(session.run().plan.tasks.empty());
        if (ms == 12'000 || ms == 20'000) CHECK(active() >= 2);
        ended = ms > 0 && !session.busy();
      }
      REQUIRE(ended);

      const RunState& run = session.run();
      CHECK(run.status == RunStatus::done);
      CHECK(run.finished_ms - zero >= 40'000);
      CHECK(run.finished_ms - zero <= 55'000);

      std::set<Archetype> archetypes;
      std::set<std::string> providers;
      for (const AgentState& a : run.agents) {
        archetypes.insert(archetype_for(a.role));
        providers.insert(a.provider);
        CHECK(a.status == TaskStatus::done);
      }
      CHECK(archetypes.size() == 6);
      CHECK(providers == std::set<std::string>{"claude", "codex", "deepseek"});

      bool beam = false, answered = false, reviewed = false;
      for (const MessageState& m : run.messages) {
        beam = beam || (m.sent_ms - zero >= 24'400 && m.sent_ms - zero <= 24'800);
        if (m.message.kind == MessageKind::question)
          for (const MessageState& a : run.messages)
            answered = answered || (a.message.kind == MessageKind::answer &&
                                    a.message.from == m.message.to &&
                                    a.message.to == m.message.from && a.sent_ms >= m.sent_ms);
        if (m.message.kind == MessageKind::findings) {
          const AgentState* reviewer = run.agent(m.message.from);
          const AgentState* author = run.agent(m.message.to);
          // Work and fix; work and the review that approves.
          reviewed = reviewed || (reviewer && author && reviewer->turns >= 2 && author->turns >= 2);
        }
      }
      CHECK(beam);
      CHECK(answered);
      CHECK(reviewed);
    };
    play();

    CHECK(session.history().empty());
    CHECK_FALSE(session.can_continue());
    std::string error;
    CHECK_FALSE(session.save_config(session.config(), error));
    CHECK(error == "Not available in demo mode");

    // Another submit plays it again; continue_conversation is ignored.
    machine.now += 1000;
    SubmitRequest again;
    again.prompt = "Once more";
    again.workspace = "C:/Demo/aurora";
    again.continue_conversation = true;
    REQUIRE(session.submit(again, error));
    CHECK(session.busy());
    play();
  }
  CHECK(files_below(machine.root) == before);
  CHECK(fs::is_empty(machine.local));
  CHECK(fs::is_empty(machine.home));
  CHECK(fs::exists("C:/Demo") == folder_before);
  CHECK(machine.registry_reads == 0);
  CHECK(machine.calls().empty());
}
