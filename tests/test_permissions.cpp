// Done checks PR1 to PR14 of docs/design/chat-markdown-chrome.md, section 6: permission
// checks, Claude host arguments, the host protocol, refusals and notices, Codex policy and
// malformed requests. Children are tests/fakes/fake_cli.exe and fake_codex_server.exe.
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
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/cli_runner.h>
#include <nexus/config.h>
#include <nexus/events.h>
#include <nexus/session.h>
#include <nexus/turn.h>

#include "nexus_spec_constants.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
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

std::string canonical_utf8(const fs::path& path) {
  std::error_code error;
  const fs::path resolved = fs::canonical(path, error);
  return utf8(error ? path : resolved);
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

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

bool make_junction(const fs::path& link, const fs::path& target) {
  return nexus_test::make_folder_link(link, target);
}

std::string upper(std::string text) {
  for (char& c : text)
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  return text;
}

struct Machine {
  fs::path root, local, home, log, work, outside;
  HostEnv host;
  std::map<std::string, std::string> user;

  Machine() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-permissions-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++count));
    fs::create_directories(root);
    root = fs::canonical(root);  // the temporary folder can be reached through a link
    local = root / "local";
    home = root / "home";
    log = root / "log";
    work = root / "work";
    outside = root / "outside";
    for (const fs::path& folder : {local, home, log, work, outside}) fs::create_directories(folder);
    fs::create_directories(work / "src");
    fs::create_directories(work / "docs");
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
    for (const auto& entry : fs::directory_iterator(work, ignored)) {
      if (entry.is_symlink()) fs::remove(entry.path(), ignored);
    }
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }

  SessionOptions options() const {
    SessionOptions out;
    out.host = host;
    return out;
  }
};

Config defaults_with_fakes() {
  Config config = Config::defaults();
  for (ProviderConfig& provider : config.providers) {
    provider.exe = utf8(nexus_test::fake_program("fake_cli"));
  }
  return config;
}

ProviderConfig& provider_with(Config& config, const std::string& id) {
  for (ProviderConfig& provider : config.providers)
    if (provider.id == id) return provider;
  throw std::runtime_error("no provider " + id);
}

TurnRequest request_for(const Machine& m, std::string provider, Access access,
                        std::string prompt, std::vector<std::string> paths = {}) {
  TurnRequest request;
  request.agent = "t1";
  request.purpose = TurnPurpose::work;
  request.provider = std::move(provider);
  request.prompt = std::move(prompt);
  request.schema = R"({"type":"object"})";
  request.workspace = m.work;
  request.access = access;
  request.paths = std::move(paths);
  return request;
}

// ---- fake logs --------------------------------------------------------------------------

std::vector<json> fake_logs(const Machine& m) {
  std::vector<json> out;
  for (const auto& entry : fs::directory_iterator(m.log)) {
    if (entry.path().extension() != ".json") continue;
    const json parsed = json::parse(read_file(entry.path()), nullptr, false);
    if (parsed.is_object()) out.push_back(parsed);
  }
  return out;
}

std::vector<json> server_log(const Machine& m) {
  std::vector<json> out;
  for (const auto& entry : fs::directory_iterator(m.log)) {
    if (entry.path().extension() != ".jsonl") continue;
    if (!utf8(entry.path().filename()).starts_with("appserver-")) continue;
    std::ifstream in(entry.path(), std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      const json parsed = json::parse(line, nullptr, false);
      if (parsed.is_object()) out.push_back(parsed);
    }
  }
  return out;
}

struct IoLine {
  fs::path file;
  std::string dir;
  std::string raw;
  json msg;
  bool parsed = false;
};

std::vector<IoLine> io_lines(const Machine& m) {
  std::vector<IoLine> out;
  for (const auto& entry : fs::directory_iterator(m.log)) {
    const std::string name = utf8(entry.path().filename());
    if (!name.starts_with("claude-io-") || entry.path().extension() != ".jsonl") continue;
    std::ifstream in(entry.path(), std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      const json outer = json::parse(line, nullptr, false);
      if (!outer.is_object()) continue;
      IoLine io;
      io.file = entry.path();
      io.dir = outer.value("dir", "");
      io.raw = outer.value("line", "");
      io.msg = json::parse(io.raw, nullptr, false);
      io.parsed = io.msg.is_object();
      out.push_back(std::move(io));
    }
  }
  return out;
}

// ---- runner events ----------------------------------------------------------------------

std::vector<TurnEvent> pump_until(
    TurnRunner& runner, const std::function<bool(const std::vector<TurnEvent>&)>& reached,
    std::chrono::milliseconds limit = 15s) {
  std::vector<TurnEvent> events;
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    for (TurnEvent& event : runner.poll()) events.push_back(std::move(event));
    if (reached(events)) return events;
    std::this_thread::sleep_for(5ms);
  }
  return events;
}

// Appends newly polled events to `events`, so checks that look back at earlier cards keep them.
void pump_more(TurnRunner& runner, std::vector<TurnEvent>& events,
               const std::function<bool(const std::vector<TurnEvent>&)>& reached,
               std::chrono::milliseconds limit = 15s) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    for (TurnEvent& event : runner.poll()) events.push_back(std::move(event));
    if (reached(events)) return;
    std::this_thread::sleep_for(5ms);
  }
}

struct OpenedPrompt {
  std::uint64_t turn = 0;
  std::string handle;
  UserPrompt prompt;
};

std::vector<OpenedPrompt> opened_prompts(const std::vector<TurnEvent>& events) {
  std::vector<OpenedPrompt> out;
  for (const TurnEvent& event : events) {
    if (event.kind != TurnEventKind::approval_opened || !event.prompt) continue;
    out.push_back({event.turn, event.ref, *event.prompt});
  }
  return out;
}

const TurnEvent* approval_closed_event(const std::vector<TurnEvent>& events, PromptState state) {
  for (auto it = events.rbegin(); it != events.rend(); ++it)
    if (it->kind == TurnEventKind::approval_closed && it->prompt && it->prompt->state == state)
      return &*it;
  return nullptr;
}

int count_kind(const std::vector<TurnEvent>& events, TurnEventKind kind) {
  return static_cast<int>(
      std::count_if(events.begin(), events.end(), [&](const TurnEvent& e) { return e.kind == kind; }));
}

const TurnEvent* last_of(const std::vector<TurnEvent>& events, TurnEventKind kind) {
  for (auto it = events.rbegin(); it != events.rend(); ++it)
    if (it->kind == kind) return &*it;
  return nullptr;
}

std::vector<std::string> notices(const std::vector<TurnEvent>& events) {
  std::vector<std::string> out;
  for (const TurnEvent& event : events)
    if (event.kind == TurnEventKind::notice) out.push_back(event.text);
  return out;
}

// The control_request messages the child sent, and the responses it received.
std::vector<json> requests_sent(const Machine& m) {
  std::vector<json> out;
  for (const IoLine& io : io_lines(m)) {
    if (io.dir != "out" || !io.parsed) continue;
    if (io.msg.value("type", "") == "control_request") out.push_back(io.msg);
  }
  return out;
}

std::vector<json> responses_received(const Machine& m) {
  std::vector<json> out;
  for (const IoLine& io : io_lines(m)) {
    if (io.dir != "in" || !io.parsed) continue;
    if (io.msg.value("type", "") == "control_response") out.push_back(io.msg);
  }
  return out;
}

std::string behavior_of(const json& response) {
  if (!response.contains("response") || !response["response"].is_object()) return {};
  const json& inner = response["response"];
  if (!inner.contains("response") || !inner["response"].is_object()) return {};
  return inner["response"].value("behavior", "");
}

std::string message_of(const json& response) {
  if (!response.contains("response") || !response["response"].is_object()) return {};
  const json& inner = response["response"];
  if (!inner.contains("response") || !inner["response"].is_object()) return {};
  return inner["response"].value("message", "");
}

}  // namespace

// ---- PR1: check_permission ----------------------------------------------------------------

TEST_CASE("PR1 check_permission follows the table of 6.1 with canonical paths") {
  Machine m;
  write_file(m.work / "src" / "a.txt", "x");
  write_file(m.work / "docs" / "b.txt", "x");
  write_file(m.outside / "a.txt", "secret");
  write_file(m.root / "work2" / "a.txt", "sibling");
  const fs::path link_target = m.outside;
  REQUIRE(make_junction(m.work / "link", link_target));
  Config config = Config::defaults();

  const auto check = [&](const Config& cfg, const TurnRequest& request, std::string_view tool,
                         const std::string& input) {
    return check_permission(cfg, request, tool, input, {});
  };
  const std::string inside = utf8(m.work / "src" / "a.txt");
  const std::string docs_file = utf8(m.work / "docs" / "b.txt");
  const std::string outside = utf8(m.outside / "a.txt");

  SUBCASE("a Claude-kind read task: reads in the workspace are allowed, outside they ask") {
    TurnRequest read = request_for(m, "claude", Access::read, "go");
    for (const std::string& tool : {"Read", "Glob", "Grep"}) {
      CAPTURE(tool);
      const std::string input =
          tool == "Read" ? json{{"file_path", inside}}.dump()
                         : json{{"pattern", "*.txt"}, {"path", utf8(m.work / "src")}}.dump();
      const PermissionCheck inside_check = check(config, read, tool, input);
      CHECK(inside_check.verdict == PermissionVerdict::allow);
    }
    // A missing path for Glob or Grep means the workspace.
    for (const std::string& tool : {"Glob", "Grep"}) {
      CAPTURE(tool);
      const PermissionCheck missing = check(config, read, tool, json{{"pattern", "*.txt"}}.dump());
      CHECK(missing.verdict == PermissionVerdict::allow);
    }
    // Reads outside ask, with the tool and the path in the prompt.
    for (const std::string& tool : {"Read", "Glob", "Grep"}) {
      CAPTURE(tool);
      const std::string input =
          tool == "Read" ? json{{"file_path", outside}}.dump()
                         : json{{"pattern", "*.txt"}, {"path", utf8(m.outside)}}.dump();
      const PermissionCheck ask = check(config, read, tool, input);
      CHECK(ask.verdict == PermissionVerdict::ask);
      CHECK(ask.operation.kind == PromptKind::read);
      CHECK(has(ask.operation.text, tool));
      CHECK((tool == "Read" ? has(ask.operation.text, outside)
                             : (has(ask.operation.text, "*.txt") ||
                                has(ask.operation.text, utf8(m.outside)))));
    }
    // Every other tool is denied, even with allow_shell.
    Config shell = config;
    shell.allow_shell = true;
    for (const std::string& tool : {"Edit", "Write", "Bash", "WebFetch", "Frobnicate"}) {
      CAPTURE(tool);
      const std::string input =
          tool == "Bash" ? json{{"command", "echo hi"}}.dump()
                         : json{{"file_path", inside}}.dump();
      const PermissionCheck deny = check(shell, read, tool, input);
      CHECK(deny.verdict == PermissionVerdict::deny);
      CHECK_FALSE(deny.reason.empty());
    }
    // Unknown tool and broken input are denied.
    CHECK(check(config, read, "Frobnicate", "{}").verdict == PermissionVerdict::deny);
    CHECK(check(config, read, "Read", "{").verdict == PermissionVerdict::deny);
    CHECK(check(config, read, "Read", "[]").verdict == PermissionVerdict::deny);
    CHECK(check(config, read, "Read", "{}").verdict == PermissionVerdict::deny);
  }

  SUBCASE("a Claude-kind write task allows in-scope edits, asks for reads and Bash, denies the rest") {
    TurnRequest write = request_for(m, "claude", Access::write, "go", {"src"});
    CHECK(check(config, write, "Read", json{{"file_path", inside}}.dump()).verdict ==
          PermissionVerdict::allow);
    CHECK(check(config, write, "Edit",
                json{{"file_path", inside}, {"old_string", "a"}, {"new_string", "b"}}.dump())
              .verdict == PermissionVerdict::allow);
    CHECK(check(config, write, "Write", json{{"file_path", inside}, {"content", "x"}}.dump())
              .verdict == PermissionVerdict::allow);

    // A read outside asks.
    CHECK(check(config, write, "Read", json{{"file_path", outside}}.dump()).verdict ==
          PermissionVerdict::ask);
    // Edits and writes outside the task's paths or outside the workspace are denied.
    for (const std::string& path : {docs_file, outside}) {
      CAPTURE(path);
      CHECK(check(config, write, "Edit",
                  json{{"file_path", path}, {"old_string", "a"}, {"new_string", "b"}}.dump())
                .verdict == PermissionVerdict::deny);
      CHECK(check(config, write, "Write", json{{"file_path", path}, {"content", "x"}}.dump())
                .verdict == PermissionVerdict::deny);
    }
    // Bash with allow_shell off asks with the exact command and the workspace as cwd.
    const PermissionCheck ask_bash =
        check(config, write, "Bash", json{{"command", "echo hi && cd .."}}.dump());
    CHECK(ask_bash.verdict == PermissionVerdict::ask);
    CHECK(ask_bash.operation.kind == PromptKind::command);
    CHECK(ask_bash.operation.text == "echo hi && cd ..");
    const bool ask_cwd_matches = same_text(ask_bash.operation.cwd, utf8(m.work)) ||
                                 same_text(ask_bash.operation.cwd, canonical_utf8(m.work));
    CHECK(ask_cwd_matches);
    // With allow_shell on it is allowed.
    Config shell = config;
    shell.allow_shell = true;
    CHECK(check(shell, write, "Bash", json{{"command", "echo hi"}}.dump()).verdict ==
          PermissionVerdict::allow);
    // Other tools are denied.
    CHECK(check(shell, write, "WebFetch", "{}").verdict == PermissionVerdict::deny);
  }

  SUBCASE("path edge cases: .., another drive, a junction, case, UNC, device and a sibling prefix") {
    TurnRequest read = request_for(m, "claude", Access::read, "go");
    TurnRequest write = request_for(m, "claude", Access::write, "go", {"src"});
    const std::string dotdot = utf8(m.work / "src" / ".." / ".." / "outside" / "a.txt");
    const std::string sibling = utf8(m.root / "work2" / "a.txt");
    const std::string junction = utf8(m.work / "link" / "a.txt");

    // Escaping with .., another root, a link and a sibling prefix are outside the workspace.
    const std::string other_root =
#ifdef _WIN32
        "D:/elsewhere/a.txt";
#else
        "/etc/passwd";
#endif
    for (const std::string& path : {dotdot, other_root, junction, sibling}) {
      CAPTURE(path);
      CHECK(check(config, read, "Read", json{{"file_path", path}}.dump()).verdict ==
            PermissionVerdict::ask);
      CHECK(check(config, write, "Edit",
                  json{{"file_path", path}, {"old_string", "a"}, {"new_string", "b"}}.dump())
                .verdict == PermissionVerdict::deny);
    }
#ifdef _WIN32
    // Windows-only: case-insensitive file systems map upper-case to the same workspace.
    const PermissionCheck upper_case = check(config, read, "Read",
                                             json{{"file_path", upper(inside)}}.dump());
    CHECK(upper_case.verdict == PermissionVerdict::allow);
    // Windows-only: UNC network and device paths are denied without asking.
    for (const std::string& path : {std::string("\\\\server\\share\\a.txt"),
                                    std::string("\\\\.\\C:\\a.txt")}) {
      CAPTURE(path);
      CHECK(check(config, read, "Read", json{{"file_path", path}}.dump()).verdict ==
            PermissionVerdict::deny);
      CHECK(check(config, write, "Edit",
                  json{{"file_path", path}, {"old_string", "a"}, {"new_string", "b"}}.dump())
                .verdict == PermissionVerdict::deny);
    }
#else
    // POSIX counterparts (C8, C9, C10): case mismatch and backslash are refused; absolute POSIX path accepted.
    const std::string wrong_case = utf8(m.work / "Src" / "a.txt");
    CHECK(check(config, write, "Edit",
                json{{"file_path", wrong_case}, {"old_string", "a"}, {"new_string", "b"}}.dump())
              .verdict == PermissionVerdict::deny);
    const std::string backslash = utf8(m.work) + "/src\\a.txt";
    CHECK(check(config, read, "Read", json{{"file_path", backslash}}.dump()).verdict ==
          PermissionVerdict::deny);
    CHECK(check(config, write, "Edit",
                json{{"file_path", backslash}, {"old_string", "a"}, {"new_string", "b"}}.dump())
              .verdict == PermissionVerdict::deny);
    CHECK(check(config, write, "Edit",
                json{{"file_path", inside}, {"old_string", "a"}, {"new_string", "b"}}.dump())
              .verdict == PermissionVerdict::allow);
#endif
  }

  SUBCASE("a known key in the input is denied") {
    TurnRequest write = request_for(m, "claude", Access::write, "go", {"src"});
    Config shell = config;
    shell.allow_shell = true;
    const std::string key = "sk-key-0123456789";
    const PermissionCheck deny =
        check_permission(shell, write, "Bash", json{{"command", "echo " + key}}.dump(), {key});
    CHECK(deny.verdict == PermissionVerdict::deny);
    CHECK_FALSE(deny.reason.empty());
    CHECK_FALSE(has(deny.reason, key));
  }
}

// ---- PR2: arguments -----------------------------------------------------------------------

TEST_CASE("PR2 exact Claude host and refuse arguments, and no permission-skipping flag") {
  Config config = Config::defaults();
  TurnRequest request;
  request.agent = "t1";
  request.purpose = TurnPurpose::plan;
  request.provider = "claude";
  request.prompt = "the prompt";
  request.schema = R"({"type":"object"})";
  request.workspace = "C:/work";
  const fs::path schema_file = "C:/data/tmp/1-2.json";

  const std::vector<std::string> host_head = {
      "-p", "--output-format", "stream-json", nexus_test::kInputFormatFlag,
      nexus_test::kInputFormatValue, "--verbose", "--strict-mcp-config",
      nexus_test::kPermissionPromptsFlag, nexus_test::kPermissionPromptsHost,
      nexus_test::kPermissionPromptToolFlag, nexus_test::kPermissionPromptToolValue,
      nexus_test::kPermissionModeFlag, nexus_test::kPermissionModeHost};
  const std::vector<std::string> refuse_head = {"-p",
                                                "--output-format",
                                                "stream-json",
                                                "--verbose",
                                                "--strict-mcp-config",
                                                nexus_test::kPermissionPromptsFlag,
                                                nexus_test::kPermissionPromptsNone};
  const auto host_list = [&](const std::vector<std::string>& middle,
                             const std::vector<std::string>& tail = {}) {
    std::vector<std::string> out = host_head;
    out.insert(out.end(), middle.begin(), middle.end());
    out.insert(out.end(), {"--json-schema", request.schema});
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  };
  const auto refuse_list = [&](const std::vector<std::string>& middle,
                               const std::vector<std::string>& tail = {}) {
    std::vector<std::string> out = refuse_head;
    out.insert(out.end(), middle.begin(), middle.end());
    out.insert(out.end(), {"--json-schema", request.schema});
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  };

  const std::vector<std::string> read_host = {"--tools", "Read,Glob,Grep"};
  const std::vector<std::string> write_host = {"--tools", "Read,Glob,Grep,Edit,Write,Bash"};
  const std::vector<std::string> read_refuse = {"--permission-mode", "dontAsk", "--tools",
                                                "Read,Glob,Grep"};
  const std::vector<std::string> write_refuse = {"--permission-mode", "acceptEdits", "--tools",
                                                 "Read,Glob,Grep,Edit,Write"};

  request.access = Access::read;
  CHECK(cli_arguments(config, request, schema_file, PermissionChannel::host) ==
        host_list(read_host, {"--model", nexus_test::kClaudeModel, "--effort",
                              nexus_test::kClaudeEffort}));
  CHECK(cli_arguments(config, request, schema_file, PermissionChannel::refuse) ==
        refuse_list(read_refuse, {"--model", nexus_test::kClaudeModel, "--effort",
                                  nexus_test::kClaudeEffort}));

  request.access = Access::write;
  request.prompt = "write";
  CHECK(cli_arguments(config, request, schema_file, PermissionChannel::host) ==
        host_list(write_host, {"--model", nexus_test::kClaudeModel, "--effort",
                               nexus_test::kClaudeEffort}));

  config.allow_shell = true;
  request.prompt = "write shell";
  CHECK(cli_arguments(config, request, schema_file, PermissionChannel::host) ==
        host_list({"--tools", "Read,Glob,Grep,Edit,Write,Bash", "--allowedTools", "Bash"},
                  {"--model", nexus_test::kClaudeModel, "--effort", nexus_test::kClaudeEffort}));
  CHECK(cli_arguments(config, request, schema_file, PermissionChannel::refuse) ==
        refuse_list({"--permission-mode", "acceptEdits", "--tools",
                     "Read,Glob,Grep,Edit,Write,Bash", "--allowedTools", "Bash"},
                    {"--model", nexus_test::kClaudeModel, "--effort",
                     nexus_test::kClaudeEffort}));

  request.session = "s-1";
  request.access = Access::read;
  CHECK(cli_arguments(config, request, schema_file, PermissionChannel::host) ==
        host_list(read_host, {"--model", nexus_test::kClaudeModel, "--effort",
                              nexus_test::kClaudeEffort, "--resume", "s-1"}));

  // No permission-skipping flag is ever produced.
  for (const PermissionChannel channel : {PermissionChannel::host, PermissionChannel::refuse}) {
    for (const std::string& argument :
         cli_arguments(config, request, schema_file, channel)) {
      CAPTURE(channel);
      CAPTURE(argument);
      CHECK_FALSE(has(argument, "bypass"));
      CHECK_FALSE(has(argument, "danger"));
      if (channel == PermissionChannel::host) {
        CHECK_FALSE(has(argument, "dontAsk"));
        CHECK_FALSE(has(argument, "acceptEdits"));
      }
    }
  }
}

// ---- PR3 to PR12: the host protocol ---------------------------------------------------------

TEST_CASE("PR3 a Claude request outside asks, waits, and returns the same input on Allow") {
  Machine m;
  Config config = defaults_with_fakes();
  const std::string path = utf8(m.outside / "a.txt");

  SUBCASE("Allow returns the same input and the turn goes on") {
    CliTurnRunner runner(config, m.host);
    runner.start(1, request_for(m, "claude", Access::read,
                                "#fake ask Read " + path));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(opened[0].prompt.kind == PromptKind::read);
    CHECK(has(opened[0].prompt.text, "Read"));
    CHECK(has(opened[0].prompt.text, path));
    CHECK(opened[0].prompt.deadline_ms > 0);

    // The child waits until someone answers.
    std::this_thread::sleep_for(150ms);
    for (TurnEvent& event : runner.poll()) events.push_back(std::move(event));
    CHECK(count_kind(events, TurnEventKind::finished) == 0);
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                     ApprovalDecision::approve_once));
    pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);

    const auto sent = requests_sent(m);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0]["request"].value("subtype", "") == "can_use_tool");
    CHECK(sent[0]["request"].value("tool_name", "") == "Read");
    const auto received = responses_received(m);
    REQUIRE(received.size() == 1);
    CHECK(behavior_of(received[0]) == "allow");
    CHECK(received[0]["response"]["response"].value("updatedInput", json()) ==
          sent[0]["request"]["input"]);
  }

  SUBCASE("Deny returns a message and the turn goes on") {
    CliTurnRunner runner(config, m.host);
    runner.start(1, request_for(m, "claude", Access::read, "#fake ask Read " + path));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle, ApprovalDecision::deny));
    pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
    const auto received = responses_received(m);
    REQUIRE(received.size() == 1);
    CHECK(behavior_of(received[0]) == "deny");
    CHECK_FALSE(message_of(received[0]).empty());
  }
}

TEST_CASE("PR4 timeout deadline, cancel, destroyed runner and an ended child never allow") {
  Machine m;
  Config config = defaults_with_fakes();
  const std::string path = utf8(m.outside / "a.txt");

  SUBCASE("the deadline is five minutes") {
    const auto wall_now = [] {
      return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::system_clock::now().time_since_epoch())
          .count();
    };
    CliTurnRunner runner(config, m.host);
    const std::int64_t before = wall_now();
    runner.start(1, request_for(m, "claude", Access::read, "#fake ask Read " + path));
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    const std::int64_t delta = opened[0].prompt.deadline_ms - before;
    CHECK(delta >= 295'000);
    CHECK(delta <= 310'000);
    runner.cancel(1);
    pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
  }

  SUBCASE("the Codex deadline is the same five minutes") {
    const auto wall_now = [] {
      return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::system_clock::now().time_since_epoch())
          .count();
    };
    Config codex_config = Config::defaults();
    provider_with(codex_config, "codex").exe =
        utf8(nexus_test::fake_program("fake_codex_server"));
    NativeApprovalPolicy allow = [](const TurnRequest&, const NativeApprovalOperation*) {
      return true;
    };
    CliTurnRunner runner(codex_config, m.host, {}, allow);
    const std::int64_t before = wall_now();
    runner.start(1, request_for(m, "codex", Access::write, "#fake consent-command"));
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    const std::int64_t delta = opened[0].prompt.deadline_ms - before;
    CHECK(delta >= 295'000);
    CHECK(delta <= 310'000);
    runner.cancel(1);
    pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
  }

  SUBCASE("cancel ends the wait as cancelled without an allow") {
    CliTurnRunner runner(config, m.host);
    runner.start(1, request_for(m, "claude", Access::read, "#fake ask Read " + path));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    REQUIRE(opened_prompts(events).size() == 1);
    runner.cancel(1);
    pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::cancelled) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::cancelled) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    for (const json& response : responses_received(m))
      CHECK(behavior_of(response) != "allow");
  }

  SUBCASE("an ended child closes the card as withdrawn without an allow") {
    CliTurnRunner runner(config, m.host);
    runner.start(1, request_for(m, "claude", Access::read, "#fake ask Read " + path + " | exit"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    REQUIRE(opened_prompts(events).size() == 1);
    pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::withdrawn) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::withdrawn) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    for (const json& response : responses_received(m))
      CHECK(behavior_of(response) != "allow");
  }

  SUBCASE("a destroyed runner leaves no allow behind") {
    {
      CliTurnRunner runner(config, m.host);
      runner.start(1, request_for(m, "claude", Access::read, "#fake ask Read " + path));
      const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
        return !opened_prompts(es).empty();
      });
      REQUIRE(opened_prompts(events).size() == 1);
    }
    std::this_thread::sleep_for(200ms);
    for (const json& response : responses_received(m))
      CHECK(behavior_of(response) != "allow");
  }
}

TEST_CASE("PR7 two agents ask at once with the same request_id and answers reach the right child") {
  Machine m;
  Config config = defaults_with_fakes();
  CliTurnRunner runner(config, m.host);
  runner.start(1, request_for(m, "claude", Access::write, "#fake ask Bash echo one"));
  runner.start(2, request_for(m, "claude", Access::write, "#fake ask Bash echo two"));
  auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    int opened = 0;
    for (const TurnEvent& e : es)
      if (e.kind == TurnEventKind::approval_opened) ++opened;
    return opened == 2;
  });
  const auto opened = opened_prompts(events);
  REQUIRE(opened.size() == 2);
  const OpenedPrompt* first = nullptr;
  const OpenedPrompt* second = nullptr;
  for (const OpenedPrompt& item : opened) {
    if (item.prompt.text == "echo one") first = &item;
    if (item.prompt.text == "echo two") second = &item;
  }
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK(first->turn != second->turn);
  CHECK(first->handle != second->handle);
  // Both children used the same request_id.
  const auto sent = requests_sent(m);
  REQUIRE(sent.size() == 2);
  CHECK(sent[0].value("request_id", "") == sent[1].value("request_id", ""));

  // Answer in reverse order.
  CHECK(runner.respond_to_approval(second->turn, second->handle, ApprovalDecision::deny));
  CHECK(runner.respond_to_approval(first->turn, first->handle, ApprovalDecision::approve_once));
  pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 2;
  });
  CHECK(count_kind(events, TurnEventKind::finished) == 2);

  // Pair each child's request with the response in its own log file.
  std::map<fs::path, std::string> command_of_file;
  std::map<fs::path, std::string> behavior_of_file;
  for (const IoLine& io : io_lines(m)) {
    if (!io.parsed) continue;
    if (io.dir == "out" && io.msg.value("type", "") == "control_request")
      command_of_file[io.file] = io.msg["request"]["input"].value("command", "");
    if (io.dir == "in" && io.msg.value("type", "") == "control_response")
      behavior_of_file[io.file] = behavior_of(io.msg);
  }
  REQUIRE(command_of_file.size() == 2);
  for (const auto& [file, command] : command_of_file) {
    CAPTURE(command);
    if (command == "echo one") CHECK(behavior_of_file[file] == "allow");
    if (command == "echo two") CHECK(behavior_of_file[file] == "deny");
  }
}

TEST_CASE("PR8 a read task is refused Edit, Write and Bash without a card") {
  Machine m;
  Config config = defaults_with_fakes();
  config.allow_shell = true;  // even so, a read task never gets a shell
  const std::string file = utf8(m.work / "src" / "a.txt");
  CliTurnRunner runner(config, m.host);
  runner.start(1, request_for(m, "claude", Access::read,
                              "#fake ask Edit " + file + "\n#fake ask Write " + file +
                                  "\n#fake ask Bash echo hi"));
  const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  CHECK(opened_prompts(events).empty());
  REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
  CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  const auto received = responses_received(m);
  REQUIRE(received.size() == 3);
  for (const json& response : received) {
    CHECK(behavior_of(response) == "deny");
    CHECK_FALSE(message_of(response).empty());
  }
  const std::vector<std::string> refusal = notices(events);
  int refused = 0;
  bool saw_edit = false, saw_write = false, saw_bash = false;
  for (const std::string& text : refusal) {
    if (!text.starts_with(nexus_test::kRefusedPrefix)) continue;
    ++refused;
    if (has(text, "Edit")) saw_edit = true;
    if (has(text, "Write")) saw_write = true;
    if (has(text, "Bash")) saw_bash = true;
  }
  CHECK(refused == 3);
  CHECK(saw_edit);
  CHECK(saw_write);
  CHECK(saw_bash);
}

TEST_CASE("PR9 an Edit inside paths is allowed without a card, outside is denied with a notice") {
  Machine m;
  Config config = defaults_with_fakes();
  const std::string inside = utf8(m.work / "src" / "a.txt");
  const std::string outside = utf8(m.work / "docs" / "b.txt");
  CliTurnRunner runner(config, m.host);
  runner.start(1, request_for(m, "claude", Access::write,
                              "#fake ask Edit " + inside + "\n#fake ask Edit " + outside,
                              {"src"}));
  const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  CHECK(opened_prompts(events).empty());
  REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
  CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  const auto sent = requests_sent(m);
  const auto received = responses_received(m);
  REQUIRE(sent.size() == 2);
  REQUIRE(received.size() == 2);
  CHECK(behavior_of(received[0]) == "allow");
  CHECK(received[0]["response"]["response"].value("updatedInput", json()) ==
        sent[0]["request"]["input"]);
  CHECK(behavior_of(received[1]) == "deny");
  bool notice = false;
  for (const std::string& text : notices(events))
    if (text.starts_with(nexus_test::kRefusedPrefix) && has(text, "Edit")) notice = true;
  CHECK(notice);
}

TEST_CASE("PR3b the CLI's own StructuredOutput tool is allowed without a card") {
  Machine m;
  CliTurnRunner runner(defaults_with_fakes(), m.host);
  runner.start(1, request_for(m, "claude", Access::read, "#fake ask StructuredOutput"));
  const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  CHECK(opened_prompts(events).empty());
  REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
  CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  const auto sent = requests_sent(m);
  REQUIRE(sent.size() == 1);
  CHECK(sent[0]["request"].value("tool_name", "") == "StructuredOutput");
  const auto received = responses_received(m);
  REQUIRE(received.size() == 1);
  CHECK(behavior_of(received[0]) == "allow");
  CHECK(received[0]["response"]["response"].value("updatedInput", json()) ==
        sent[0]["request"]["input"]);
}

TEST_CASE("PR10 Bash with allow_shell off asks every time, even for the same command") {
  Machine m;
  Config config = defaults_with_fakes();
  config.allow_shell = false;
  CliTurnRunner runner(config, m.host);
  runner.start(1, request_for(m, "claude", Access::write,
                              "#fake ask Bash echo hi\n#fake ask Bash echo hi", {"src"}));
  auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return opened_prompts(es).size() == 1;
  });
  auto opened = opened_prompts(events);
  REQUIRE(opened.size() == 1);
  CHECK(opened[0].prompt.kind == PromptKind::command);
  CHECK(opened[0].prompt.text == "echo hi");
  const bool cwd_matches = same_text(opened[0].prompt.cwd, utf8(m.work)) ||
                           same_text(opened[0].prompt.cwd, canonical_utf8(m.work));
  CHECK(cwd_matches);
  CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                   ApprovalDecision::approve_once));
  pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
    return opened_prompts(es).size() == 2;
  });
  opened = opened_prompts(events);
  REQUIRE(opened.size() == 2);
  CHECK(opened[1].handle != opened[0].handle);
  CHECK(opened[1].prompt.text == "echo hi");
  CHECK(runner.respond_to_approval(opened[1].turn, opened[1].handle, ApprovalDecision::deny));
  pump_more(runner, events, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
  CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  const auto received = responses_received(m);
  REQUIRE(received.size() == 2);
  CHECK(behavior_of(received[0]) == "allow");
  CHECK(behavior_of(received[1]) == "deny");
}

TEST_CASE("PR11 a key in a request is denied, noticed, and appears in no event, file or reply") {
  Machine m;
  const std::string key = "dsk-FAKE-0123456789abcdef";
  m.host.vars["DEEPSEEK_API_KEY"] = key;
  Config config = defaults_with_fakes();
  for (ProviderConfig& provider : config.providers) provider.enabled = provider.id == "deepseek";
  CliTurnRunner runner(config, m.host);
  runner.start(1, request_for(m, "deepseek", Access::write,
                              "#fake ask Bash echo $SECRET | secret", {"src"}));
  const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  CHECK(opened_prompts(events).empty());
  REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
  CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  const auto received = responses_received(m);
  REQUIRE(received.size() == 1);
  CHECK(behavior_of(received[0]) == "deny");
  CHECK_FALSE(has(message_of(received[0]), key));
  bool noticed = false;
  for (const std::string& text : notices(events)) {
    CHECK_FALSE(has(text, key));
    if (text.starts_with(nexus_test::kRefusedPrefix)) noticed = true;
  }
  CHECK(noticed);
  for (const TurnEvent& event : events) {
    CHECK_FALSE(has(event.text, key));
    CHECK_FALSE(has(event.ref, key));
    CHECK_FALSE(has(event.result, key));
  }
  for (const IoLine& io : io_lines(m)) {
    if (io.dir != "in") continue;
    CHECK_FALSE(has(io.raw, key));
  }
  std::error_code ignored;
  for (const auto& entry : fs::recursive_directory_iterator(m.data(), ignored)) {
    if (!entry.is_regular_file()) continue;
    CHECK_FALSE(has(read_file(entry.path()), key));
  }
}

TEST_CASE("PR12 a CLI that rejects the options retries once with refuse and remembers it") {
  Machine m;
  m.host.vars[nexus_test::kFakeRejectHostEnv] = "1";
  Config config = defaults_with_fakes();
  CliTurnRunner runner(config, m.host);

  runner.start(1, request_for(m, "claude", Access::read, "hello"));
  auto first = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  REQUIRE(last_of(first, TurnEventKind::finished) != nullptr);
  CHECK(last_of(first, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  std::vector<std::string> notices_first = notices(first);
  REQUIRE(notices_first.size() == 1);
  CHECK(notices_first[0] == nexus_test::kClaudeCannotAsk);

  // Turn 2 starts with refuse directly: no second host attempt.
  runner.start(2, request_for(m, "claude", Access::read, "again"));
  auto second = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  REQUIRE(last_of(second, TurnEventKind::finished) != nullptr);
  CHECK(last_of(second, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  CHECK(notices(second).empty());

  int host_attempts = 0, refuse_runs = 0;
  bool retried = false;
  for (const json& log : fake_logs(m)) {
    const std::vector<std::string> args = log.value("args", std::vector<std::string>{});
    const auto value = [&](const std::string& flag) {
      for (std::size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == flag) return args[i + 1];
      return std::string();
    };
    const std::string mode =
        value(nexus_test::kPermissionPromptsFlag);
    if (mode == nexus_test::kPermissionPromptsHost) ++host_attempts;
    if (mode == nexus_test::kPermissionPromptsNone) {
      ++refuse_runs;
      if (log.value("stdin", "") == "hello") retried = true;
    }
  }
  CHECK(host_attempts == 1);
  CHECK(refuse_runs == 2);
  CHECK(retried);
}

TEST_CASE("PR13 Session sends on-request for Codex write turns and never for read turns; exec notices") {
  SUBCASE("the Session's own Codex runner") {
    Machine m;
    const fs::path plan_file = m.root / "plan.json";
    write_file(plan_file,
               json{{"reply", ""},
                    {"tasks", json::array({json{{"id", "w1"},
                                                {"title", "Write"},
                                                {"role", "general"},
                                                {"provider", "codex"},
                                                {"depends_on", json::array()},
                                                {"access", "write"},
                                                {"paths", json::array({"src"})},
                                                {"reviews", json::array()},
                                                {"instructions", "Write it."}}})}}
                   .dump());
    const fs::path config_file = m.data() / "config.json";
    write_file(config_file,
               json{{"schema", 1},
                    {"revision", 1},
                    {"lead", "codex"},
                    {"providers",
                     json::array({json{{"id", "codex"},
                                       {"enabled", true},
                                       {"exe", utf8(nexus_test::fake_program("fake_codex_server"))}},
                                  json{{"id", "claude"}, {"enabled", false}},
                                  json{{"id", "deepseek"}, {"enabled", false}}})}}
                   .dump());
    Session session(m.options());
    std::string error;
    REQUIRE(session.submit(
        [&] {
          SubmitRequest r;
          r.prompt = "Do it\n#fake answer " + utf8(plan_file);
          r.workspace = utf8(m.work);
          return r;
        }(),
        error));
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (session.busy() && std::chrono::steady_clock::now() < deadline) {
      session.update();
      std::this_thread::sleep_for(5ms);
    }
    REQUIRE_FALSE(session.busy());

    int read_turns = 0, write_turns = 0;
    for (const json& entry : server_log(m)) {
      if (entry.value("dir", "") != "in") continue;
      const json& msg = entry["msg"];
      if (msg.value("method", "") != "thread/start") continue;
      const json params = msg.value("params", json::object());
      const std::string sandbox = params.value("sandbox", "");
      CAPTURE(sandbox);
      if (sandbox == "read-only") {
        CHECK(params.value("approvalPolicy", "") == "never");
        ++read_turns;
      } else {
        CHECK(sandbox == "workspace-write");
        CHECK(params.value("approvalPolicy", "") == "on-request");
        CHECK(params.value("approvalsReviewer", "") == "user");
        ++write_turns;
      }
    }
    CHECK(read_turns >= 1);
    CHECK(write_turns >= 1);
  }

  SUBCASE("exec gives the notice") {
    Machine m;
    Config config = defaults_with_fakes();
    provider_with(config, "codex").exe =
        utf8(nexus_test::fake_program("fake_codex_server"));
    m.host.vars["NEXUS_FAKE_CODEX_APPSERVER_MODE"] = "unsupported";
    CliTurnRunner runner(config, m.host);
    runner.start(1, request_for(m, "codex", Access::write, "write it", {"src"}));
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    bool noticed = false;
    for (const std::string& text : notices(events))
      if (text == nexus_test::kCodexCannotAsk) noticed = true;
    CHECK(noticed);
  }
}

TEST_CASE("PR14 malformed, repeated and unknown control requests open no second card and never hang") {
  SUBCASE("a malformed control request is ignored") {
    Machine m;
    CliTurnRunner runner(defaults_with_fakes(), m.host);
    runner.start(1, request_for(m, "claude", Access::read, "#fake ask-malformed"));
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    CHECK(opened_prompts(events).empty());
    REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
  }
  SUBCASE("an unknown control_request subtype gets an error response and no card") {
    Machine m;
    CliTurnRunner runner(defaults_with_fakes(), m.host);
    runner.start(1, request_for(m, "claude", Access::read, "#fake ask-unknown other_subtype"));
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    CHECK(opened_prompts(events).empty());
    REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
    const auto received = responses_received(m);
    REQUIRE(received.size() == 1);
    const json& inner = received[0]["response"];
    const std::string subtype = inner.value("subtype", "");
    const bool error_reply = subtype == "error" || inner.contains("error");
    CHECK(error_reply);
  }
  SUBCASE("a repeated request_id withdraws the card and denies both") {
    Machine m;
    CliTurnRunner runner(defaults_with_fakes(), m.host);
    runner.start(1, request_for(m, "claude", Access::write,
                                "#fake ask Bash echo hi | repeat", {"src"}));
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(last_of(events, TurnEventKind::finished) != nullptr);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::ok);
    CHECK(opened_prompts(events).size() == 1);
    CHECK(approval_closed_event(events, PromptState::withdrawn) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    const auto received = responses_received(m);
    REQUIRE(received.size() == 2);
    for (const json& response : received) {
      CHECK(behavior_of(response) == "deny");
      CHECK_FALSE(message_of(response).empty());
    }
    bool noticed = false;
    for (const std::string& text : notices(events))
      if (text.starts_with(nexus_test::kRefusedPrefix)) noticed = true;
    CHECK(noticed);
  }
}

// Multi-root R1 to R4 of docs/design/multi-root-workspaces.md §5.8.
TEST_CASE("multi-root R1-R2 check_permission scopes writes and reads across folders") {
  Machine m;
  const fs::path server = m.root / "server";
  const fs::path docs = m.root / "docs";
  write_file(m.work / "src" / "a", "app");
  write_file(server / "src" / "a", "server-src");
  write_file(server / "b", "server-b");
  write_file(docs / "d", "docs");
  Config config = Config::defaults();

  TurnRequest write = request_for(m, "claude", Access::write, "go", {"server/src"});
  write.folders = {{"app", canonical_utf8(m.work)}, {"server", canonical_utf8(server)}};

  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", utf8(server / "src" / "a")},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::allow);
  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", utf8(server / "b")},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::deny);
  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", utf8(m.work / "src" / "a")},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::deny);
  CHECK(check_permission(config, write, "Read",
                         json{{"file_path", utf8(m.work / "src" / "a")}}.dump(), {})
            .verdict == PermissionVerdict::allow);
  CHECK(check_permission(config, write, "Read",
                         json{{"file_path", utf8(server / "b")}}.dump(), {})
            .verdict == PermissionVerdict::allow);
  CHECK(check_permission(config, write, "Read",
                         json{{"file_path", utf8(docs / "d")}}.dump(), {})
            .verdict == PermissionVerdict::ask);
  // Leaving a root with ".." is refused, also when the text begins with a named root.
  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", utf8(server / "src" / ".." / ".." / "docs" / "d")},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::deny);

  TurnRequest read = write;
  read.access = Access::read;
  for (const auto& [tool, input] : {
           std::pair{"Edit", json{{"file_path", utf8(server / "src" / "a")},
                                  {"old_string", "a"}, {"new_string", "b"}}.dump()},
           std::pair{"Write", json{{"file_path", utf8(server / "src" / "a")},
                                   {"content", "x"}}.dump()},
           std::pair{"Bash", json{{"command", "echo hi"}}.dump()}}) {
    const auto res = check_permission(config, read, tool, input, {});
    CHECK(res.verdict == PermissionVerdict::deny);
    CHECK(has(res.reason, "the task is read-only"));
  }
}

TEST_CASE("multi-root R3 refuses a link escape and resolves relative tools from the main root") {
  Machine m;
  const fs::path server = m.root / "server";
  const fs::path docs = m.root / "docs";
  write_file(m.work / "src" / "a", "app");
  write_file(docs / "d", "docs");
  fs::create_directories(server);
  const fs::path link = server / "escape";
  REQUIRE(make_junction(link, docs));

  Config config = Config::defaults();
  TurnRequest write = request_for(m, "claude", Access::write, "go", {"app/src", "server"});
  write.folders = {{"app", canonical_utf8(m.work)}, {"server", canonical_utf8(server)}};

  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", utf8(link / "d")},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::deny);
  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", "src/a"},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::allow);
  // The name of a folder is not part of a tool path: this is <app>/app/src/a.
  CHECK(check_permission(config, write, "Edit",
                         json{{"file_path", "app/src/a"},
                              {"old_string", "a"}, {"new_string", "b"}}.dump(), {})
            .verdict == PermissionVerdict::deny);
  nexus_test::remove_folder_link(link);
}

TEST_CASE("multi-root R4 cli_arguments adds --add-dir for additional folders") {
  Machine m;
  const fs::path server = m.root / "server";
  const fs::path docs = m.root / "docs";
  fs::create_directories(server);
  fs::create_directories(docs);
  const std::string app_p = canonical_utf8(m.work);
  const std::string server_p = canonical_utf8(server);
  const std::string docs_p = canonical_utf8(docs);
  Config config = Config::defaults();

  // The arguments of the same request with one folder, and `extra` put in before `next`.
  const auto with_extra = [&](TurnRequest r, const std::string& next,
                              const std::vector<std::string>& extra, PermissionChannel channel) {
    r.folders.clear();
    auto args = cli_arguments(config, r, m.root / "schema.json", channel);
    CHECK(std::count(args.begin(), args.end(), "--add-dir") == 0);
    const auto at = std::find(args.begin(), args.end(), next);
    REQUIRE(at != args.end());
    args.insert(at, extra.begin(), extra.end());
    return args;
  };

  for (const char* provider : {"claude", "deepseek"})
    for (const Access access : {Access::read, Access::write})
      for (const PermissionChannel channel : {PermissionChannel::host, PermissionChannel::refuse})
        for (const char* session : {"", "saved"}) {
          CAPTURE(provider);
          CAPTURE(session);
          TurnRequest r = request_for(m, provider, access, "go");
          r.session = session;
          r.folders = {{"app", app_p}, {"server", server_p}, {"docs", docs_p}};
          CHECK(cli_arguments(config, r, m.root / "schema.json", channel) ==
                with_extra(r, "--json-schema", {"--add-dir", server_p, docs_p}, channel));
        }

  {
    // A resumed Codex turn: the option stands before `resume`.
    TurnRequest r = request_for(m, "codex", Access::write, "go", {"server"});
    r.session = "saved";
    r.folders = {{"app", app_p}, {"server", server_p}, {"docs", docs_p}};
    CHECK(cli_arguments(config, r, m.root / "schema.json", PermissionChannel::refuse) ==
          with_extra(r, "--disable", {"--add-dir", server_p}, PermissionChannel::refuse));
  }

  {
    TurnRequest r = request_for(m, "codex", Access::write, "go", {"server"});
    r.folders = {{"app", app_p}, {"server", server_p}, {"docs", docs_p}};
    const auto args = cli_arguments(config, r, m.root / "schema.json");
    const auto c_flag = std::find(args.begin(), args.end(), "-C");
    REQUIRE(c_flag != args.end());
    REQUIRE(c_flag + 3 < args.end());
    CHECK(*(c_flag + 2) == "--add-dir");
    CHECK(*(c_flag + 3) == server_p);
    CHECK(std::count(args.begin(), args.end(), "--add-dir") == 1);
  }
  {
    TurnRequest r = request_for(m, "codex", Access::write, "go", {"app/x"});
    r.folders = {{"app", app_p}, {"server", server_p}};
    const auto args = cli_arguments(config, r, m.root / "schema.json");
    CHECK(std::count(args.begin(), args.end(), "--add-dir") == 0);
  }
  {
    TurnRequest r = request_for(m, "codex", Access::write, "go");
    r.folders = {{"app", app_p}, {"server", server_p}, {"docs", docs_p}};
    const auto args = cli_arguments(config, r, m.root / "schema.json");
    CHECK(std::count(args.begin(), args.end(), "--add-dir") == 2);
  }
  {
    TurnRequest r = request_for(m, "codex", Access::read, "go");
    r.folders = {{"app", app_p}, {"server", server_p}};
    const auto args = cli_arguments(config, r, m.root / "schema.json");
    CHECK(std::count(args.begin(), args.end(), "--add-dir") == 0);
  }
}
