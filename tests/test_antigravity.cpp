// Gemini through the Antigravity CLI: discovery, environment, settings migration, permission
// rules, the ACP turn, refusals, sessions and usage. No real provider, account or network.
#include <doctest/doctest.h>

#include "platform_support.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/cli_runner.h>

#include "nexus_spec_constants.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace nexus;
using nlohmann::json;

namespace {

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_file(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

bool has(std::string_view text, std::string_view part) { return text.find(part) != text.npos; }

struct Rig {
  fs::path root, workspace, log;
  HostEnv host;
  Config config;
  std::vector<TurnEvent> events;

  Rig() {
    static int count = 0;
    root = fs::temp_directory_path() / ("nexus-antigravity-" + std::to_string(nexus_test::test_process_id()) +
                                        "-" + std::to_string(++count));
    fs::create_directories(root);
    root = fs::canonical(root);  // the temporary folder can be reached through a link
    workspace = root / u8"work \u010D";
    log = root / "log";
    for (const auto& folder : {workspace, log, root / "home", root / "local"})
      fs::create_directories(folder);
    host.home = root / "home";
    host.local_app_data = root / "local";
    nexus_test::add_base_env(host.vars);
    host.vars["NEXUS_FAKE_LOG"] = path_to_utf8(log);
    host.registry = [](EnvScope, std::string_view) { return std::optional<std::string>(); };
    for (auto& provider : Config::defaults().providers)
      if (provider.id == "gemini") config.providers.push_back(provider);
    config.lead = "gemini";
    config.providers.at(0).exe = path_to_utf8(nexus_test::fake_program("fake_agy"));
  }
  ~Rig() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;

  fs::path private_folder() const { return data_dir(host) / "providers" / "gemini"; }

  TurnRequest request(std::string prompt, Access access = Access::write) const {
    TurnRequest r;
    r.agent = "t1";
    r.provider = "gemini";
    r.prompt = std::move(prompt);
    r.schema = R"({"type":"object","title":"the schema"})";
    r.workspace = workspace;
    r.access = access;
    return r;
  }

  bool pump(TurnRunner& runner, TurnEventKind kind, std::chrono::milliseconds limit = 15s) {
    const auto until = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < until) {
      bool seen = false;
      for (auto& event : runner.poll()) {
        seen |= event.kind == kind;
        events.push_back(std::move(event));
      }
      if (seen) return true;
      std::this_thread::sleep_for(5ms);
    }
    return false;
  }

  TurnEvent run(const TurnRequest& turn) {
    CliTurnRunner runner(config, host);
    runner.start(1, turn);
    REQUIRE(pump(runner, TurnEventKind::finished));
    return events.back();
  }

  std::vector<const TurnEvent*> all(TurnEventKind kind) const {
    std::vector<const TurnEvent*> out;
    for (const auto& event : events)
      if (event.kind == kind) out.push_back(&event);
    return out;
  }

  // Messages Nexus sent, or the start entries.
  std::vector<json> logged(std::string_view dir, std::string_view method = {}) const {
    std::vector<json> out;
    for (const auto& file : fs::directory_iterator(log)) {
      std::ifstream in(file.path(), std::ios::binary);
      for (std::string line; std::getline(in, line);) {
        const auto entry = json::parse(line, nullptr, false);
        if (!entry.is_object() || entry.value("dir", "") != dir) continue;
        if (method.empty() || entry["msg"].value("method", "") == method) out.push_back(entry["msg"]);
      }
    }
    return out;
  }

  std::string prompt_text(std::size_t index = 0) const {
    const auto sent = logged("in", "session/prompt");
    REQUIRE(sent.size() > index);
    return sent[index]["params"]["prompt"][0]["text"];
  }

  std::vector<std::string> decisions() const {
    std::vector<std::string> out;
    for (const auto& message : logged("in")) {
      if (!message.contains("result")) continue;
      const auto& outcome = message["result"]["outcome"];
      out.push_back(outcome.value("optionId", outcome.value("outcome", "")));
    }
    return out;
  }
};

using Texts = std::vector<std::string>;

std::string ask(std::string_view tool, const json& input) {
  return "#fake ask " + std::string(tool) + " " + input.dump() + "\n";
}

const char* kUsage = R"({"status":"SUCCESS","command":{"name":"usage","data":{"groups":[
  {"name":"Other Models","buckets":[{"id":"x-weekly","window":"weekly","remaining_fraction":0}]},
  {"name":"Gemini Models","buckets":[{"id":"gemini-weekly","name":"Weekly Limit Remaining",
   "window":"weekly","remaining_fraction":0.75,"reset_time":"2027-01-01T23:02:27Z"}]}]}}})";
constexpr std::int64_t kNow = 1'798'000'000'000, kReset = 1'798'844'547'000;

}  // namespace

// ---- Discovery and environment -------------------------------------------------------------

TEST_CASE("G1 agy is found on PATH, then in its install folder") {
  Rig rig;
  rig.config.providers[0].exe.clear();
  auto status = discover_providers(rig.config, rig.host).at(0);
  CHECK_FALSE(status.available);
  CHECK(status.reason == "Antigravity CLI not found");

#ifdef _WIN32
  // Windows-only: %LOCALAPPDATA%\agy\bin\agy.exe fallback install location.
  const auto installed = rig.host.local_app_data / "agy" / "bin" / "agy.exe";
  write_file(installed, "x");
  status = discover_providers(rig.config, rig.host).at(0);
  CHECK(status.available);
  CHECK((status.exe == installed));
#endif

  const auto on_path = rig.root / "path" / nexus_test::program_filename("agy");
  write_file(on_path, "x");
  nexus_test::make_executable(on_path);
#ifdef _WIN32
  rig.host.vars["Path"] = path_to_utf8(rig.root / "path");
#else
  rig.host.vars["PATH"] = path_to_utf8(rig.root / "path");
#endif
  CHECK((discover_providers(rig.config, rig.host).at(0).exe == on_path));
}

TEST_CASE("G1 a key or an address is refused, because only the signed-in account is used") {
  for (const bool address : {true, false}) {
    Rig rig;
    (address ? rig.config.providers[0].base_url : rig.config.providers[0].api_key_env) = "X";
    const auto status = discover_providers(rig.config, rig.host).at(0);
    CHECK_FALSE(status.available);
    CHECK(has(status.reason, "remove base_url and api_key_env"));
    CHECK(account_meter(rig.config.providers[0]) == AccountMeter::none);
  }
}

TEST_CASE("G1 keys that would replace the Google account do not reach agy") {
  Rig rig;
  for (const char* name : {"GEMINI_API_KEY", "GOOGLE_API_KEY", "GOOGLE_CLOUD_PROJECT",
                           "ANTIGRAVITY_X", "ANTHROPIC_API_KEY", "CODEX_HOME", "HARMLESS"})
    rig.host.vars[name] = "value";
  const auto env = child_environment(rig.config, "gemini", rig.host);
  CHECK(env.contains("HARMLESS"));
  for (const char* name : {"GEMINI_API_KEY", "GOOGLE_API_KEY", "GOOGLE_CLOUD_PROJECT",
                           "ANTIGRAVITY_X", "ANTHROPIC_API_KEY", "CODEX_HOME"})
    CHECK_FALSE(env.contains(name));
  rig.config.providers.push_back(Config::defaults().providers.at(0));
  CHECK(child_environment(rig.config, "claude", rig.host).contains("GOOGLE_CLOUD_PROJECT"));
}

// ---- Permission rules ------------------------------------------------------------------------

TEST_CASE("G2 agy's tools follow the task's folders and access") {
  Rig rig;
  fs::create_directories(rig.workspace / "src");
  auto turn = rig.request("");
  turn.paths = {"src"};
  const auto check = [&](std::string_view tool, const json& input) {
    return check_permission(rig.config, turn, tool, input.dump(), {"topsecretvalue"});
  };
  const auto inside = path_to_utf8(rig.workspace / "src" / "a.txt");
  const auto beside = path_to_utf8(rig.workspace / "other.txt");
  const auto outside = path_to_utf8(rig.root / "outside.txt");
  using enum PermissionVerdict;

  for (const char* tool : {"write_file", "edit_file"}) {
    CAPTURE(tool);
    CHECK(check(tool, {{"Path", inside}}).verdict == allow);
#ifdef _WIN32
    // Windows-only: leading slash before drive letter (e.g. /C:/...) from URI-style paths.
    CHECK(check(tool, {{"Path", "/" + inside}}).verdict == allow);
#endif
    CHECK(check(tool, {{"Path", beside}}).verdict == deny);
    CHECK(check(tool, {{"Path", outside}}).verdict == deny);
    CHECK(check(tool, {{"Path", path_to_utf8(rig.workspace / "src" / ".." / "other.txt")}}).verdict == deny);
    CHECK(check(tool, json::object()).verdict == deny);
    CHECK(check(tool, {{"Path", inside}, {"Content", "topsecretvalue"}}).verdict == deny);
  }
  CHECK(check("edit_file", {{"Path", inside}, {"Edits", {{{"Path", outside}}}}}).verdict == deny);

  CHECK(check("read_file", {{"Path", beside}}).verdict == allow);
  const auto read = check("read_file", {{"Path", outside}});
  CHECK(read.verdict == PermissionVerdict::ask);
  CHECK(has(read.operation.text, outside));

  const auto command = check("run_command", {{"CommandLine", "git status"}, {"toolSummary", "x"}});
  CHECK(command.verdict == PermissionVerdict::ask);
  CHECK(command.operation.text == "git status");
  const std::string cwd =
#ifdef _WIN32
      "C:\\Windows";
#else
      "/tmp";
#endif
  CHECK(check("run_command", {{"CommandLine", "dir"}, {"Cwd", cwd}}).operation.cwd == cwd);
  CHECK(check("run_command", {{"CommandLine", ""}}).verdict == deny);
  for (const char* tool : {"run_workflow", "call_mcp_tool", "read_url", "Write", ""})
    CHECK(check(tool, {{"Path", inside}}).verdict == deny);

  turn.access = Access::read;
  CHECK(check("write_file", {{"Path", inside}}).verdict == deny);
  CHECK(check("run_command", {{"CommandLine", "git status"}}).verdict == deny);
  CHECK(check("read_file", {{"Path", inside}}).verdict == allow);

  turn.access = Access::write;
  rig.config.allow_shell = true;
  CHECK(check("run_command", {{"CommandLine", "git status"}}).verdict == allow);
}

// ---- Turns -----------------------------------------------------------------------------------

TEST_CASE("G3 a turn sets model, mode and medium effort, streams the answer and counts tokens") {
  Rig rig;
  write_file(rig.workspace / "src" / "main.cpp", "x");
  write_file(rig.workspace / "node_modules" / "hidden.js", "x");
  const auto end = rig.run(rig.request("Do it\n#fake tokens 100 40 7\n#fake say Working on it", Access::read));
  CHECK(end.outcome == TurnOutcome::ok);
  CHECK(end.result == R"({"ok":true})");

  const auto started = rig.logged("start");
  REQUIRE(started.size() == 1);
  CHECK(started[0]["args"] == json{"acp", "--gemini-dir", path_to_utf8(rig.private_folder()),
                                   "--cli_dir_name", "read"});
  CHECK(started[0]["cwd"] == path_to_utf8(rig.workspace));

  json chosen;
  for (const auto& message : rig.logged("in", "session/set_config_option"))
    chosen[message["params"]["configId"].get<std::string>()] = message["params"]["value"];
  CHECK(chosen == json{{"model", nexus_test::kGeminiModel}, {"thought_level", nexus_test::kGeminiEffort}});

  const auto models = rig.all(TurnEventKind::model);
  REQUIRE_FALSE(models.empty());
  CHECK(models.back()->model.model == nexus_test::kGeminiModel);
  CHECK(models.back()->model.effort == nexus_test::kGeminiEffort);
  CHECK(models.back()->model.effort_reported);
  REQUIRE(rig.all(TurnEventKind::session).size() == 1);
  CHECK(rig.all(TurnEventKind::session)[0]->ref == "gemini-session");

  const auto texts = rig.all(TurnEventKind::text);
  REQUIRE(texts.size() == 2);
  CHECK(texts[0]->text == "Working on it");
  std::string streamed;
  for (const auto* delta : rig.all(TurnEventKind::text_delta))
    if (delta->ref == texts[0]->ref) streamed += delta->text;
  CHECK(streamed == "Working on it");

  REQUIRE(rig.all(TurnEventKind::usage).size() == 1);
  CHECK(rig.all(TurnEventKind::usage)[0]->usage.input_tokens == 140);
  CHECK(rig.all(TurnEventKind::usage)[0]->usage.output_tokens == 7);
  CHECK(rig.all(TurnEventKind::tokens).back()->tokens.final);

  const auto prompt = rig.prompt_text();
  CHECK(prompt.starts_with("Do it"));
  CHECK(has(prompt, "src/: main.cpp"));
  CHECK_FALSE(has(prompt, "hidden.js"));
  CHECK(has(prompt, "the schema"));
  CHECK(has(prompt, "read-only"));
}

TEST_CASE("G3 agy gets rules that refuse writes in read turns and ask about everything else") {
  Rig rig;
  const auto rules = [&](const char* name) {
    return json::parse(read_file(rig.private_folder() / "antigravity-cli" / name / "settings.json"),
                       nullptr, false).value("permissions", json::object());
  };
  const auto lists = [](const json& list, const char* rule) {
    return std::ranges::find(list, json(rule)) != list.end();
  };
  CHECK(rig.run(rig.request("x", Access::read)).outcome == TurnOutcome::ok);
  auto read = rules("read");
  for (const char* rule : {"write_file(*)", "command(*)", "read_url(*)", "execute_url(*)", "mcp(*)"})
    CHECK(lists(read["deny"], rule));
  CHECK(lists(read["ask"], "read_file(*)"));

  // A changed file is put right before the next turn.
  write_file(rig.private_folder() / "antigravity-cli" / "read" / "settings.json", "{}");
  CHECK(rig.run(rig.request("x", Access::read)).outcome == TurnOutcome::ok);
  CHECK(rules("read") == read);

  CHECK(rig.run(rig.request("x")).outcome == TurnOutcome::ok);
  auto write = rules("write");
  for (const char* rule : {"write_file(*)", "command(*)", "read_file(*)"}) CHECK(lists(write["ask"], rule));
  CHECK_FALSE(write.contains("allow"));
}

TEST_CASE("G3 writes in the task's folders are allowed without a card") {
  Rig rig;
  const auto end = rig.run(rig.request(ask("write_file", {{"Path", path_to_utf8(rig.workspace / "a.txt")}})));
  CHECK(end.outcome == TurnOutcome::ok);
  CHECK(rig.decisions() == Texts{"allow"});
  CHECK(rig.all(TurnEventKind::approval_opened).empty());
  REQUIRE(rig.all(TurnEventKind::tool_started).size() == 1);
  CHECK(has(rig.all(TurnEventKind::tool_started)[0]->text, "Write "));
  REQUIRE(rig.all(TurnEventKind::tool_finished).size() == 1);
  CHECK_FALSE(rig.all(TurnEventKind::tool_finished)[0]->error);
}

TEST_CASE("G4 a command waits for the user") {
  Rig rig;
  CliTurnRunner runner(rig.config, rig.host);
  runner.start(1, rig.request(ask("run_command", {{"CommandLine", "git status"}})));
  REQUIRE(rig.pump(runner, TurnEventKind::approval_opened));
  const auto card = *rig.all(TurnEventKind::approval_opened)[0];
  REQUIRE(card.prompt);
  CHECK(card.prompt->kind == PromptKind::command);
  CHECK(card.prompt->text == "git status");
  CHECK(rig.decisions().empty());

  SUBCASE("approved") {
    CHECK(runner.respond_to_approval(1, card.ref, ApprovalDecision::approve_once));
    REQUIRE(rig.pump(runner, TurnEventKind::finished));
    CHECK(rig.decisions() == Texts{"allow"});
    REQUIRE(rig.all(TurnEventKind::approval_closed).size() == 1);
    CHECK(rig.all(TurnEventKind::approval_closed)[0]->prompt->state == PromptState::approved);
    CHECK(rig.logged("in", "session/prompt").size() == 1);
  }
  SUBCASE("refused: the turn goes on in the same session and still gives its answer") {
    CHECK(runner.respond_to_approval(1, card.ref, ApprovalDecision::deny));
    REQUIRE(rig.pump(runner, TurnEventKind::finished));
    CHECK(rig.decisions() == Texts{"deny"});
    CHECK(rig.all(TurnEventKind::approval_closed).at(0)->prompt->state == PromptState::denied);
    REQUIRE(rig.logged("in", "session/prompt").size() == 2);
    CHECK(has(rig.prompt_text(1), "The user refused the request"));
    // Two prompts of 15 in and 3 out.
    CHECK(rig.all(TurnEventKind::usage).at(0)->usage.input_tokens == 30);
    CHECK(rig.all(TurnEventKind::usage).at(0)->usage.output_tokens == 6);
  }
  SUBCASE("cancelled with an open card") {
    runner.cancel(1);
    REQUIRE(rig.pump(runner, TurnEventKind::finished));
    CHECK(rig.events.back().outcome == TurnOutcome::cancelled);
    CHECK(rig.decisions() == Texts{"cancelled"});
    CHECK(rig.all(TurnEventKind::approval_closed).at(0)->prompt->state == PromptState::cancelled);
    return;
  }
  CHECK(rig.events.back().outcome == TurnOutcome::ok);
  CHECK(rig.events.back().result == R"({"ok":true})");
}

TEST_CASE("G4 requests outside the task's rights are refused without a card") {
  Rig rig;
  const auto outside = path_to_utf8(rig.root / "outside.txt");
  const auto inside = path_to_utf8(rig.workspace / "a.txt");
  auto access = Access::write;
  std::string prompt;
  SUBCASE("a write outside the workspace") { prompt = ask("write_file", {{"Path", outside}}); }
  SUBCASE("a write whose location is another file") {
    prompt = "#fake at write_file /" + outside + " " + json{{"Path", inside}}.dump();
  }
  SUBCASE("a write in a read turn") {
    access = Access::read;
    prompt = ask("write_file", {{"Path", inside}});
  }
  SUBCASE("an unknown tool") { prompt = ask("run_workflow", {{"Script", "x"}}); }
  const auto end = rig.run(rig.request(prompt, access));
  CHECK(end.outcome == TurnOutcome::ok);
  CHECK(rig.decisions() == Texts{"deny"});
  CHECK(rig.all(TurnEventKind::approval_opened).empty());
  REQUIRE_FALSE(rig.all(TurnEventKind::notice).empty());
  CHECK(rig.all(TurnEventKind::notice)[0]->text.starts_with(nexus_test::kRefusedPrefix));
  CHECK(has(rig.prompt_text(1), "Refused: "));
}

TEST_CASE("G4 a repeated request id is refused") {
  Rig rig;
  const json input{{"Path", path_to_utf8(rig.workspace / "a.txt")}};
  rig.run(rig.request("#fake dup write_file " + input.dump()));
  CHECK(rig.decisions() == Texts{"allow", "deny"});
}

TEST_CASE("G5 a change that Nexus did not permit stops the turn") {
  for (const char* tool : {"write_file", "edit_file", "run_command", "call_mcp_tool"}) {
    CAPTURE(tool);
    Rig rig;
    const auto end = rig.run(rig.request("#fake unasked " + std::string(tool) + " {}\n#fake hang"));
    CHECK(end.outcome == TurnOutcome::failed);
    CHECK(has(end.text, "without permission"));
  }
  Rig rig;
  CHECK(rig.run(rig.request("#fake unasked update_steps {}")).outcome == TurnOutcome::ok);
}

TEST_CASE("G6 a saved session is resumed, and a missing one is reported as lost") {
  Rig rig;
  auto turn = rig.request("go on");
  turn.session = "saved-session";
  SUBCASE("resumed") {
    CHECK(rig.run(turn).outcome == TurnOutcome::ok);
    CHECK(rig.logged("in", "session/new").empty());
    REQUIRE(rig.logged("in", "session/resume").size() == 1);
    CHECK(rig.logged("in", "session/resume")[0]["params"]["sessionId"] == "saved-session");
    CHECK(rig.all(TurnEventKind::session).at(0)->ref == "saved-session");
    CHECK_FALSE(has(rig.prompt_text(), "files of the workspace"));
  }
  SUBCASE("lost") {
    rig.host.vars["NEXUS_FAKE_AGY"] = "lost";
    const auto end = rig.run(turn);
    CHECK(end.outcome == TurnOutcome::failed);
    CHECK(end.session_lost);
    CHECK(rig.logged("in", "session/prompt").empty());
  }
}

TEST_CASE("G7 failures have the outcome the engine acts on") {
  Rig rig;
  TurnOutcome outcome = TurnOutcome::failed;
  std::string prompt = "x", text;
  SUBCASE("signed out") {
    rig.host.vars["NEXUS_FAKE_AGY"] = "signed-out";
    outcome = TurnOutcome::unavailable;
    text = "run agy in a terminal";
  }
  SUBCASE("quota") {
    prompt = "#fake error -32603 RESOURCE_EXHAUSTED: quota exceeded";
    outcome = TurnOutcome::limited;
    text = "quota exceeded";
  }
  SUBCASE("other error") {
    prompt = "#fake error -32603 it failed";
    text = "it failed";
  }
  SUBCASE("unknown model") {
    rig.config.providers[0].model = "nope";
    text = "did not accept the model \"nope\"";
  }
  SUBCASE("effort kept by agy") {
    rig.host.vars["NEXUS_FAKE_AGY"] = "stubborn";
    text = "did not accept the effort";
  }
  SUBCASE("stopped early") {
    prompt = "#fake stop max_tokens";
    text = "max_tokens";
  }
  SUBCASE("crash") {
    prompt = "#fake crash";
    text = "it broke";
  }
  const auto end = rig.run(rig.request(prompt));
  CHECK(end.outcome == outcome);
  CHECK(has(end.text, text));
  CHECK_FALSE(end.session_lost);
}

TEST_CASE("G7 a turn without a message is asked for its answer once more") {
  Rig rig;
  CHECK(rig.run(rig.request("#fake empty")).outcome == TurnOutcome::ok);
  CHECK(rig.logged("in", "session/prompt").size() == 2);
}

TEST_CASE("G8 cancelling tells agy and ends the turn soon") {
  Rig rig;
  CliTurnRunner runner(rig.config, rig.host);
  runner.start(1, rig.request("#fake say Started\n#fake hang"));
  REQUIRE(rig.pump(runner, TurnEventKind::text_delta));
  runner.cancel(1);
  REQUIRE(rig.pump(runner, TurnEventKind::finished, 5s));
  CHECK(rig.events.back().outcome == TurnOutcome::cancelled);
  CHECK(rig.logged("in", "session/cancel").size() == 1);
}

TEST_CASE("G8 messages cannot be added to a running Gemini turn") {
  Rig rig;
  CliTurnRunner runner(rig.config, rig.host);
  auto turn = rig.request("#fake say Started\n#fake hang");
  turn.agent = "lead";
  turn.live_lead = true;
  runner.start(1, turn);
  REQUIRE(rig.pump(runner, TurnEventKind::text_delta));
  CHECK(runner.steer(1, "s1", "more") == SteerOffer::unsupported);
}

// ---- Usage --------------------------------------------------------------------------------

TEST_CASE("G9 the weekly limit of the Gemini models is read from agy usage") {
  const auto reply = parse_antigravity_account(kUsage, kNow);
  CHECK(reply.complete);
  CHECK(reply.problem.empty());
  REQUIRE(reply.windows.size() == 1);
  const auto& week = reply.windows[0];
  CHECK(is_weekly_window(week.id));
  CHECK(week.label == "Weekly limit");
  CHECK(week.used_percent == doctest::Approx(25));
  CHECK(week.resets_ms == kReset);
  CHECK(week.state == MeterState::fresh);

  auto both = json::parse(kUsage);
  both["command"]["data"]["groups"][1]["buckets"].push_back(
      {{"id", "gemini-5h"}, {"window", "5h"}, {"remaining_fraction", 1},
       {"reset_time", "2027-01-02T01:02:27.5+02:00"}});
  const auto two = parse_antigravity_account("\n" + both.dump(2), kNow);
  REQUIRE(two.windows.size() == 2);
  CHECK(two.windows[0].label == "5h limit");
  CHECK(two.windows[0].used_percent == doctest::Approx(0));
  CHECK(two.windows[0].resets_ms == kReset);
}

TEST_CASE("G9 usage that cannot be read is explained") {
  const auto problem = [](std::string_view text) {
    const auto reply = parse_antigravity_account(text, kNow);
    CHECK(reply.windows.empty());
    return reply.problem;
  };
  CHECK(has(problem(R"({"status":"ERROR","error":"Authentication required"})"), "Sign in"));
  CHECK(has(problem(R"({"status":"ERROR","error":"boom"})"), "could not read"));
  CHECK(has(problem(R"({"status":"SUCCESS","command":{"data":{"groups":[]}}})"), "No usage limits"));
  for (const char* text : {"", "no", "[]", R"({"status":"SUCCESS"})"})
    CHECK(has(problem(text), "unknown format"));
  auto bad = json::parse(kUsage);
  auto& bucket = bad["command"]["data"]["groups"][1]["buckets"][0];
  for (const json& value : {json(-0.1), json(1.5), json("1"), json()}) {
    bucket["remaining_fraction"] = value;
    CHECK(has(problem(bad.dump()), "unknown format"));
  }
  bucket["remaining_fraction"] = 0.5;
  for (const char* time : {"", "tomorrow", "2027-13-01T00:00:00Z", "2027-01-01T23:02:27", "2027-01-01T23:02:27.Q"}) {
    bucket["reset_time"] = time;
    const auto reply = parse_antigravity_account(bad.dump(), kNow);
    REQUIRE(reply.windows.size() == 1);
    CHECK_FALSE(reply.windows[0].resets_ms);
  }
}

TEST_CASE("G9 a refresh runs agy usage and publishes the meter") {
  Rig rig;
  CHECK(account_meter(rig.config.providers[0]) == AccountMeter::antigravity_limits);
  CHECK(reads_usage(AccountMeter::antigravity_limits));
  std::string usage = kUsage;
  std::erase(usage, '\n');
  bool works = true;
  SUBCASE("answers") {}
  SUBCASE("prints nothing") {
    usage = "close";
    works = false;
  }
  rig.host.vars["NEXUS_FAKE_AGY_USAGE"] = usage;
  CliTurnRunner runner(rig.config, rig.host);
  runner.refresh_account("gemini");
  std::vector<AccountTelemetry> updates;
  const auto until = std::chrono::steady_clock::now() + 10s;
  while (updates.empty() && std::chrono::steady_clock::now() < until) {
    updates = runner.poll_account();
    std::this_thread::sleep_for(5ms);
  }
  REQUIRE(updates.size() == 1);
  CHECK(updates[0].provider == "gemini");
  CHECK(updates[0].weekly_window.has_value() == works);
  CHECK(updates[0].probe_failed != works);
  CHECK(updates[0].problem.empty() == works);
  CHECK(rig.logged("start").at(0)["args"] == json{"usage", "--json"});
}

TEST_CASE("multi-root R6 Gemini negotiates new and resumed sessions with extra directories") {
  const std::string notice = "Gemini was not told about the other folders of this workspace";
  for (const std::string mode : {"folders", "", "folders-refused"}) {
    for (const std::string session : {"", "saved-session"}) {
      CAPTURE(mode);
      CAPTURE(session);
      Rig rig;
      rig.host.vars["NEXUS_FAKE_AGY"] = mode;
      fs::create_directory(rig.root / "server");
      fs::create_directory(rig.root / "docs");
      const auto server = path_to_utf8(fs::canonical(rig.root / "server"));
      const auto docs = path_to_utf8(fs::canonical(rig.root / "docs"));
      auto turn = rig.request("Go", Access::read);
      turn.session = session;
      turn.folders = {{"app", path_to_utf8(fs::canonical(rig.workspace))},
                      {"server", server}, {"docs", docs}};
      CHECK(rig.run(turn).outcome == TurnOutcome::ok);

      const char* method = session.empty() ? "session/new" : "session/resume";
      const auto calls = rig.logged("in", method);
      REQUIRE(calls.size() == (mode == "folders-refused" ? 2 : 1));
      CHECK(rig.logged("in", session.empty() ? "session/resume" : "session/new").empty());
      if (mode.empty()) {
        CHECK_FALSE(calls.front().at("params").contains("additionalDirectories"));
      } else {
        CHECK(calls.front().at("params").at("additionalDirectories") == json::array({server, docs}));
      }
      if (!session.empty()) {
        for (const auto& call : calls) CHECK(call.at("params").at("sessionId") == session);
      }
      if (mode == "folders-refused") {
        auto expected_retry = calls.front().at("params");
        expected_retry.erase("additionalDirectories");
        CHECK(calls.back().at("params") == expected_retry);
      }
      int notices = 0;
      for (const auto* event : rig.all(TurnEventKind::notice))
        if (event->text == notice) ++notices;
      CHECK(notices == (mode == "folders" ? 0 : 1));
    }
  }
}

TEST_CASE("multi-root R7 Gemini still lists the second root when the first overruns its budget") {
  Rig rig;
  const auto server = rig.root / "server";
  write_file(server / "src/api.cpp", "api");
  write_file(rig.workspace / "local.txt", "app");
  SUBCASE("small roots") {}
  SUBCASE("the first root has over 32 KiB of filenames") {
    for (int i = 0; i < 250; ++i) {
      write_file(rig.workspace / ("z" + std::to_string(i) + std::string(145, 'x') + ".txt"), "");
    }
  }
  auto turn = rig.request("Go", Access::read);
  turn.folders = {{"app", path_to_utf8(fs::canonical(rig.workspace))},
                  {"server", path_to_utf8(fs::canonical(server))}};
  CHECK(rig.run(turn).outcome == TurnOutcome::ok);
  const auto prompt = rig.prompt_text();
  CHECK(has(prompt, "These are the files of the workspace folders, without build and dependency folders"));
  CHECK(has(prompt, "app/: "));
  CHECK(has(prompt, "local.txt"));
  CHECK(has(prompt, "server/src/: api.cpp"));
}
