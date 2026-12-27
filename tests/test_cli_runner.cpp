// Done checks C1 to C15 of docs/design/nexus.md, and the rules under `nexus/cli_runner.h`.
// No real provider, registry or network: a fake program, recorded streams and a made-up key.
#include "platform_support.h"

#include <doctest/doctest.h>
#include <nexus/cli_runner.h>

#include "nexus_spec_constants.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <nlohmann/json.hpp>
#include <thread>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using nlohmann::json;
using namespace nexus;
using Clock = std::chrono::steady_clock;
using Lines = std::vector<std::string>;
using Env = std::map<std::string, std::string>;

namespace doctest {
template <>
struct StringMaker<TurnOutcome> {
  static String convert(TurnOutcome o) {
    switch (o) {
      case TurnOutcome::ok: return "ok";
      case TurnOutcome::failed: return "failed";
      case TurnOutcome::cancelled: return "cancelled";
      case TurnOutcome::timed_out: return "timed_out";
      case TurnOutcome::unavailable: return "unavailable";
      case TurnOutcome::limited: return "limited";
    }
    return "?";
  }
};
}  // namespace doctest

namespace {

const std::string kKey = "made-up-key-0123456789";
const std::string kSchema = R"({"type":"object","title":"a \"schema\""})";

std::string utf8(const fs::path& p) {
  const auto s = p.u8string();
  return {s.begin(), s.end()};
}
fs::path from_utf8(std::string_view s) { return fs::path(std::u8string(s.begin(), s.end())); }
fs::path fixture(std::string_view name) {
  return fs::path(NEXUS_FIXTURES) / (std::string(name) + ".jsonl");
}
void write_file(const fs::path& p, std::string_view text = "") {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << text;
}
bool contains(std::string_view text, std::string_view part) {
  return text.find(part) != std::string_view::npos;
}
long long ms_since(Clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}
std::string system_root() { return nexus_test::variable("SystemRoot"); }

// A machine of its own in a temporary folder.
struct Machine {
  fs::path root;
  HostEnv host;
  Env user, machine;                     // the made-up registry

  Machine() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-cli-" + std::to_string(nexus_test::test_process_id()) + "-" + std::to_string(++count));
    fs::create_directories(root / "home");
    fs::create_directories(root / "local");
    host.home = root / "home";
    host.local_app_data = root / "local";
    nexus_test::add_base_env(host.vars);
    host.registry = [this](EnvScope scope, std::string_view name) -> std::optional<std::string> {
      const Env& from = scope == EnvScope::user ? user : machine;
      const auto it = from.find(std::string(name));
      return it == from.end() ? std::nullopt : std::optional(it->second);
    };
  }
  Machine(const Machine&) = delete;
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  fs::path data() const { return host.local_app_data / "Nexus"; }
};

ProviderConfig claude() {
  ProviderConfig p;
  p.id = "claude";
  p.label = "Claude";
  p.model = nexus_test::kClaudeModel;
  p.effort = nexus_test::kClaudeEffort;
  p.auto_compact_tokens = nexus_test::kClaudeAutoCompact;
  return p;
}
ProviderConfig codex() {
  ProviderConfig p;
  p.id = "codex";
  p.label = "Codex";
  p.kind = CliKind::codex;
  p.model = nexus_test::kCodexModel;
  p.effort = nexus_test::kCodexEffort;
  p.auto_compact_tokens = nexus_test::kCodexAutoCompact;
  return p;
}
ProviderConfig deepseek() {
  ProviderConfig p;
  p.id = "deepseek";
  p.label = "DeepSeek";
  p.model = nexus_test::kDeepSeekModel;
  p.effort = nexus_test::kDeepSeekEffort;
  p.api_key_env = "DEEPSEEK_API_KEY";
  p.base_url = "https://api.deepseek.com/anthropic";
  p.auto_compact_tokens = nexus_test::kDeepSeekAutoCompact;
  return p;
}
Config with(std::vector<ProviderConfig> providers) {
  Config c;
  c.providers = std::move(providers);
  return c;
}
Config all_three() { return with({claude(), codex(), deepseek()}); }

ProviderStatus status_of(const Config& config, const Machine& m, std::string_view id) {
  for (auto& s : discover_providers(config, m.host))
    if (s.id == id) return s;
  FAIL("no status for ", std::string(id));
  return {};
}

// ---- parser ----

const char* outcome_name(TurnOutcome o) {
  switch (o) {
    case TurnOutcome::ok: return "ok";
    case TurnOutcome::failed: return "failed";
    case TurnOutcome::cancelled: return "cancelled";
    case TurnOutcome::timed_out: return "timed_out";
    case TurnOutcome::unavailable: return "unavailable";
    case TurnOutcome::limited: return "limited";
  }
  return "?";
}

// One line per event, so that a whole stream can be compared at a glance.
std::string describe(const TurnEvent& e) {
  std::string text = e.text;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
  switch (e.kind) {
    case TurnEventKind::session: return "session " + e.ref;
    case TurnEventKind::text: return "text " + text;
    case TurnEventKind::tool_started: return "start " + e.ref + " " + text;
    case TurnEventKind::tool_finished:
      return "finish " + e.ref + (e.error ? " error " : " ok ") + text;
    case TurnEventKind::usage:
      return "usage " + std::to_string(e.usage.input_tokens) + " " +
             std::to_string(e.usage.output_tokens);
    case TurnEventKind::tokens: {
      const auto count = [](const std::optional<std::int64_t>& value) {
        return value ? std::to_string(*value) : std::string("?");
      };
      return "tokens " + count(e.tokens.input_tokens) + " " + count(e.tokens.output_tokens) +
             (e.tokens.final ? " final" : "");
    }
    case TurnEventKind::text_delta: return "delta " + e.ref + " " + text;
    case TurnEventKind::steer_accepted: return "accepted " + e.ref;
    case TurnEventKind::steer_retry: return "retry " + e.ref;
    case TurnEventKind::steer_uncertain: return "uncertain " + e.ref;
    case TurnEventKind::notice: return "notice " + text;
    case TurnEventKind::finished: return std::string("finished ") + outcome_name(e.outcome);
  }
  return "?";
}
Lines describe(const std::vector<TurnEvent>& events) {
  Lines out;
  for (const auto& e : events) out.push_back(describe(e));
  return out;
}

struct Parsed {
  std::vector<TurnEvent> events;
  TurnEvent end;
};
// Model events are left out here and in collect. They are checked in test_provider_live, M2 to
// M5 of docs/design/provider-usage-and-marks.md.
Parsed parse(CliKind kind, const Lines& lines, const ProcessExit& exit = {}) {
  Parsed p;
  StreamParser parser(kind);
  for (const auto& line : lines)
    for (auto& e : parser.feed(line))
      if (e.kind != TurnEventKind::model) p.events.push_back(std::move(e));
  p.end = parser.finish(exit);
  CHECK((p.end.kind == TurnEventKind::finished));
  return p;
}
Lines fixture_lines(std::string_view name) {
  Lines out;
  std::ifstream f(fixture(name), std::ios::binary);
  for (std::string line; std::getline(f, line);) out.push_back(line);
  REQUIRE_FALSE(out.empty());
  return out;
}
Parsed parse_fixture(CliKind kind, std::string_view name, const ProcessExit& exit = {}) {
  return parse(kind, fixture_lines(name), exit);
}
const TurnEvent* first(const std::vector<TurnEvent>& events, TurnEventKind kind) {
  for (const auto& e : events)
    if (e.kind == kind) return &e;
  return nullptr;
}

ProcessExit exited(int code, std::string stderr_tail = {}) {
  ProcessExit e;
  e.code = code;
  e.stderr_tail = std::move(stderr_tail);
  return e;
}
ProcessExit ended(ProcessExit::Reason reason) {
  ProcessExit e;
  e.reason = reason;
  return e;
}

std::string claude_blocks(json blocks, std::string_view role = "assistant") {
  return json{{"type", role},
              {"message", {{"role", role}, {"content", std::move(blocks)}}},
              {"parent_tool_use_id", nullptr}}.dump();
}
std::string claude_tool(std::string_view id, std::string_view name, json input) {
  return claude_blocks({{{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", input}}});
}
std::string claude_result(bool is_error, json status, std::string_view text) {
  return json{{"type", "result"}, {"subtype", "success"}, {"is_error", is_error},
              {"api_error_status", status}, {"result", text}, {"total_cost_usd", 0},
              {"usage", {{"input_tokens", 1}, {"output_tokens", 1}}}}.dump();
}
std::string codex_item(std::string_view when, json item) {
  return json{{"type", "item." + std::string(when)}, {"item", std::move(item)}}.dump();
}
std::string codex_failed(std::string_view message) {
  return json{{"type", "turn.failed"}, {"error", {{"message", message}}}}.dump();
}
const std::string kCodexComplete =
    R"({"type":"turn.completed","usage":{"input_tokens":1,"output_tokens":1}})";

// ---- runner ----

// Waits are long because Windows here now and then stalls for 5 s when programs start at the
// same moment. After one wait was in vain the others are short, so that a broken build is soon
// reported.
bool out_of_patience = false;
std::chrono::milliseconds patience(std::chrono::milliseconds limit) {
  return out_of_patience ? std::min(limit, std::chrono::milliseconds(2s)) : limit;
}

// A machine on which every provider's program is fake_cli.
struct Bench : Machine {
  fs::path log = root / "log";
  fs::path workspace = root / u8"work \u010D \u0161";
  Config config = all_three();

  Bench() {
    fs::create_directories(log);
    fs::create_directories(workspace);
    host.vars["NEXUS_FAKE_LOG"] = utf8(log);
    host.vars["DEEPSEEK_API_KEY"] = kKey;
    use_fake(config);
  }
  static void use_fake(Config& c) {
    for (auto& p : c.providers) p.exe = utf8(nexus_test::fake_program("fake_cli"));
  }
  TurnRequest request(std::string provider, std::string prompt) const {
    TurnRequest r;
    r.agent = "t1";
    r.purpose = TurnPurpose::plan;
    r.provider = std::move(provider);
    r.prompt = std::move(prompt);
    r.schema = kSchema;
    r.workspace = workspace;
    return r;
  }
  // What the fakes were given, once `count` of them have started.
  std::vector<json> logs(std::size_t count, std::chrono::milliseconds limit = 12s) const {
    std::vector<json> out;
    limit = patience(limit);
    for (const auto end = Clock::now() + limit;; std::this_thread::sleep_for(10ms)) {
      out.clear();
      bool pending = false;
      for (const auto& entry : fs::directory_iterator(log)) {
        if (entry.path().extension() != ".json") continue;
        std::ifstream input(entry.path(), std::ios::binary);
        if (!input.is_open()) {
          // A rename can make the file visible before Windows allows readers to open it.
          pending = true;
          continue;
        }
        out.push_back(json::parse(input));
      }
      if (!pending && out.size() >= count) return out;
      if (Clock::now() > end) {
        out_of_patience = true;
        return out;
      }
    }
  }
  std::size_t files_in_tmp() const {
    std::error_code none;
    std::size_t n = 0;
    for (const auto& entry : fs::directory_iterator(data() / "tmp", none)) n += entry.exists();
    return n;
  }
};

// Polls until `turns` turns have finished, then a little longer to catch events after the end.
std::map<std::uint64_t, std::vector<TurnEvent>> collect(TurnRunner& runner, int turns,
                                                        std::chrono::milliseconds limit = 12s) {
  std::map<std::uint64_t, std::vector<TurnEvent>> by_turn;
  auto end = Clock::now() + patience(limit);
  int finished = 0;
  for (; Clock::now() < end; std::this_thread::sleep_for(5ms)) {
    for (auto& e : runner.poll()) {
      if (e.kind == TurnEventKind::model) continue;
      if (e.kind == TurnEventKind::finished && ++finished == turns)
        end = std::min(end, Clock::now() + 200ms);
      by_turn[e.turn].push_back(std::move(e));
    }
  }
  if (finished < turns) out_of_patience = true;
  return by_turn;
}

// The end of a turn. Checks that there is exactly one, and that it is last.
TurnEvent end_of(const std::vector<TurnEvent>& events) {
  const auto n = std::count_if(events.begin(), events.end(),
                               [](auto& e) { return e.kind == TurnEventKind::finished; });
  REQUIRE(n == 1);
  REQUIRE((events.back().kind == TurnEventKind::finished));
  return events.back();
}

std::string everything(const std::vector<TurnEvent>& events) {
  std::string all;
  for (const auto& e : events) all += e.text + "\n" + e.ref + "\n" + e.result + "\n";
  return all;
}

}  // namespace

// ---- finding the CLI ----

TEST_CASE("C1 the newest complete VS Code extension wins, by number") {
  Machine m;
  const auto extensions = m.host.home / ".vscode" / "extensions";
#ifdef _WIN32
  const std::string plat = "-win32-x64";
  const std::string other_plat = "-linux-x64";
  const fs::path claude_exe = "resources/native-binary/claude.exe";
  const fs::path codex_exe = "bin/windows-x86_64/codex.exe";
#elif defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
  const std::string plat = "-darwin-arm64";
  const fs::path codex_exe = "bin/macos-aarch64/codex";
#else
  const std::string plat = "-darwin-x64";
  const fs::path codex_exe = "bin/macos-x86_64/codex";
#endif
  const std::string other_plat = "-linux-x64";
  const fs::path claude_exe = "resources/native-binary/claude";
#else
  const std::string plat = "-linux-x64";
  const std::string other_plat = "-win32-x64";
  const fs::path claude_exe = "resources/native-binary/claude";
  const fs::path codex_exe = "bin/linux-x86_64/codex";
#endif
  auto make_prog = [](const fs::path& p) {
    write_file(p, "x");
    nexus_test::make_executable(p);
  };
  for (const char* version : {"2.1.99", "2.1.357"})
    make_prog(extensions / ("anthropic.claude-code-" + std::string(version) + plat) / claude_exe);
  make_prog(extensions / (".anthropic.claude-code-2.9.9" + plat) / claude_exe);
  make_prog(extensions / ("anthropic.claude-code-.2.9.9" + plat) / claude_exe);
  make_prog(extensions / ("anthropic.claude-code-9.0.0" + other_plat) / claude_exe);
  fs::create_directories(extensions / ("anthropic.claude-code-3.0.0" + plat));
  make_prog(extensions / ("openai.chatgpt-26.9.51550" + plat) / codex_exe);
  make_prog(extensions / ("openai.chatgpt-26.1218.3" + plat) / codex_exe);

  const auto c = status_of(all_three(), m, "claude");
  CHECK(c.available);
  CHECK(c.reason == "");
  CHECK(c.label == "Claude");
  CHECK((c.exe == extensions / ("anthropic.claude-code-2.1.357" + plat) / claude_exe));
  const auto x = status_of(all_three(), m, "codex");
  CHECK(x.available);
  CHECK((x.exe == extensions / ("openai.chatgpt-26.1218.3" + plat) / codex_exe));
}

TEST_CASE("C2 the path from the settings wins, and is not replaced when missing") {
  Machine m;
  const fs::path on_path = m.root / "bin" / nexus_test::program_filename("claude");
  write_file(on_path, "x");
  nexus_test::make_executable(on_path);
#ifdef _WIN32
  m.host.vars["Path"] = utf8(m.root / "bin");
#else
  m.host.vars["PATH"] = utf8(m.root / "bin");
#endif
  Config config = all_three();

  const fs::path mine = m.root / "mine" / nexus_test::program_filename("tool");
  config.providers[0].exe = utf8(mine);
  auto s = status_of(config, m, "claude");
  CHECK_FALSE(s.available);
  CHECK(s.reason == "Executable not found: " + config.providers[0].exe);

  write_file(mine, "x");
  nexus_test::make_executable(mine);
  s = status_of(config, m, "claude");
  CHECK(s.available);
  CHECK((s.exe == mine));
}

TEST_CASE("C2/C13 PATH: only runnable programs count, and PATH comes before extensions") {
  Machine m;
#ifdef _WIN32
  write_file(m.root / "scripts" / "claude.cmd");
  write_file(m.root / "scripts" / "claude");
  write_file(m.root / "bin" / "claude.exe");
  write_file(m.host.home / ".vscode/extensions/anthropic.claude-code-2.1.357-win32-x64" /
             "resources/native-binary/claude.exe");
  // Windows itself spells the variable "Path".
  m.host.vars["Path"] = utf8(m.root / "scripts") + ";" + utf8(m.root / "bin");
  const auto s = status_of(all_three(), m, "claude");
  CHECK(s.available);
  CHECK((s.exe == m.root / "bin" / "claude.exe"));
#else
  // C13: non-executable file in first PATH entry is skipped; executable in second wins.
  const fs::path non_exec = m.root / "a" / "claude";
  const fs::path exec_bin = m.root / "b" / "claude";
  write_file(non_exec, "not executable");
  nexus_test::set_file_mode(non_exec, 0644);
  write_file(exec_bin, "executable");
  nexus_test::make_executable(exec_bin);
  m.host.vars["PATH"] = utf8(m.root / "a") + ":" + utf8(m.root / "b");
  const auto s = status_of(all_three(), m, "claude");
  CHECK(s.available);
  CHECK((s.exe == exec_bin));
#endif
}

#ifdef _WIN32
// Windows-only: %LOCALAPPDATA%/OpenAI/Codex/bin install location.
TEST_CASE("C2 Codex under local app data, newest file") {
  Machine m;
  const auto bin = m.host.local_app_data / "OpenAI" / "Codex" / "bin";
  write_file(bin / "zz" / "codex.exe");
  write_file(bin / "aa" / "codex.exe");
  fs::last_write_time(bin / "zz" / "codex.exe", fs::file_time_type::clock::now() - 48h);
  const auto s = status_of(all_three(), m, "codex");
  CHECK(s.available);
  CHECK((s.exe == bin / "aa" / "codex.exe"));
}
#endif

TEST_CASE("C2 the other reasons, in order") {
  Machine m;
  CHECK(status_of(all_three(), m, "claude").reason == "Claude CLI not found");
  CHECK(status_of(all_three(), m, "codex").reason == "Codex CLI not found");
  // Neither program nor key: the program comes first.
  CHECK(status_of(all_three(), m, "deepseek").reason == "Claude CLI not found");
  Config off = all_three();
  off.providers[0].enabled = false;
  off.providers[0].exe = "C:/no/such.exe";
  const auto s = status_of(off, m, "claude");
  CHECK(s.reason == "Disabled in settings");
  CHECK_FALSE(s.available);
}

// ---- keys ----

TEST_CASE("C3 where the key is found") {
  struct Case { const char *process, *user, *machine, *source, *value; };
  const Case cases[] = {
      {"process-key", nullptr, nullptr, "process", "process-key"},
      {nullptr, "user-key", nullptr, "user", "user-key"},
      {nullptr, nullptr, "machine-key", "machine", "machine-key"},
      {"process-key", "user-key", "machine-key", "process", "process-key"},
      {nullptr, nullptr, nullptr, "", ""},
      {"", "user-key", nullptr, "user", "user-key"},
      {"", "", "", "", ""},
  };
  for (const auto& c : cases) {
    Machine m;
    const fs::path claude_bin = m.root / "bin" / nexus_test::program_filename("claude");
    write_file(claude_bin, "x");
    nexus_test::make_executable(claude_bin);
#ifdef _WIN32
    m.host.vars["Path"] = utf8(m.root / "bin");
#else
    m.host.vars["PATH"] = utf8(m.root / "bin");
#endif
    if (c.process) m.host.vars["DEEPSEEK_API_KEY"] = c.process;
    if (c.user) m.user["DEEPSEEK_API_KEY"] = c.user;
    if (c.machine) m.machine["DEEPSEEK_API_KEY"] = c.machine;
    const std::string source = c.source;
    CAPTURE(source);
    const auto s = status_of(all_three(), m, "deepseek");
    CHECK(s.key_source == source);
    CHECK(s.available == !source.empty());
    CHECK(s.reason == (source.empty() ? "No API key: set DEEPSEEK_API_KEY" : ""));
    const auto secret = find_secret(m.host, "DEEPSEEK_API_KEY");
    CHECK(secret.has_value() == !source.empty());
    if (secret) {
      CHECK(secret->source == source);
      CHECK(secret->value == c.value);
    }
  }
}

TEST_CASE("find_secret respects platform variable case rules and allows no registry") {
  HostEnv host;
  CHECK_FALSE(find_secret(host, "DEEPSEEK_API_KEY").has_value());
#ifdef _WIN32
  host.vars["deepseek_api_key"] = kKey;
  const auto secret = find_secret(host, "DEEPSEEK_API_KEY");
  REQUIRE(secret.has_value());
  CHECK(secret->value == kKey);
#else
  host.vars["deepseek_api_key"] = kKey;
  CHECK_FALSE(find_secret(host, "DEEPSEEK_API_KEY").has_value());
  host.vars["DEEPSEEK_API_KEY"] = kKey;
  const auto secret = find_secret(host, "DEEPSEEK_API_KEY");
  REQUIRE(secret.has_value());
  CHECK(secret->value == kKey);
#endif
}

TEST_CASE("redact replaces every secret of 8 characters or more") {
  CHECK(redact("a 12345678 b 12345678 c abcdefghi", {"12345678", "abcdefghi"}) ==
        "a [redacted] b [redacted] c [redacted]");
  CHECK(redact("a 1234567 b", {"1234567", ""}) == "a 1234567 b");
}

// ---- child environment ----

namespace {
void set_everything(Machine& m) {
  for (const char* name :
       {"ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "ANTHROPIC_BASE_URL", "ANTHROPIC_MODEL",
        "Anthropic_Custom_Headers", "ANTHROPIC_DEFAULT_OPUS_MODEL", "CLAUDE_CODE_SUBAGENT_MODEL",
        "CLAUDE_CODE_ENTRYPOINT", "CLAUDECODE", "CODEX_SANDBOX", "CODEX_API_KEY",
        "OPENAI_API_KEY", "OTHER_KEY", nexus_test::kAutoCompactWindowVar,
        nexus_test::kMaxContextTokensVar})
    m.host.vars[name] = "drop";
  m.host.vars["CLAUDE_CONFIG_DIR"] = "C:/user/claude";
  m.host.vars["CLAUDE_CODE_OAUTH_TOKEN"] = "user-login";
  m.host.vars["CLAUDE_CODE_GIT_BASH_PATH"] = "C:/git/bash.exe";
  m.host.vars["CODEX_HOME"] = "C:/user/codex";
  m.host.vars["Path"] = "C:/bin";
}
Config four() {
  Config c = all_three();
  c.providers.push_back({.id = "other", .label = "Other", .api_key_env = "OTHER_KEY",
                         .base_url = "https://other.invalid"});
  return c;
}
}  // namespace

TEST_CASE("C4 environment of claude keeps its login and drops every key") {
  Machine m;
  set_everything(m);
  m.host.vars["DEEPSEEK_API_KEY"] = kKey;
  Env expected{{"Path", "C:/bin"},
               {"CLAUDE_CONFIG_DIR", "C:/user/claude"},
               {"CLAUDE_CODE_OAUTH_TOKEN", "user-login"},
               {"CLAUDE_CODE_GIT_BASH_PATH", "C:/git/bash.exe"},
               {nexus_test::kAutoCompactWindowVar,
                std::to_string(nexus_test::kClaudeAutoCompact)}};
  nexus_test::add_base_env(expected);
  CHECK(child_environment(four(), "claude", m.host) == expected);
}

TEST_CASE("C5 environment of deepseek has its service, key and own config folder") {
  Machine m;
  set_everything(m);
  m.host.vars["DEEPSEEK_API_KEY"] = kKey;
  Env env = child_environment(four(), "deepseek", m.host);
  CHECK((from_utf8(env["CLAUDE_CONFIG_DIR"]) == m.data() / "providers" / "deepseek"));
  env.erase("CLAUDE_CONFIG_DIR");
  Env expected{{"Path", "C:/bin"},
               {"CLAUDE_CODE_GIT_BASH_PATH", "C:/git/bash.exe"},
               {"ANTHROPIC_BASE_URL", "https://api.deepseek.com/anthropic"},
               {"ANTHROPIC_AUTH_TOKEN", kKey},
               {"ANTHROPIC_MODEL", "deepseek-flash"},
               {"ANTHROPIC_DEFAULT_OPUS_MODEL", "deepseek-flash"},
               {"ANTHROPIC_DEFAULT_SONNET_MODEL", "deepseek-flash"},
               {"ANTHROPIC_DEFAULT_HAIKU_MODEL", "deepseek-flash"},
               {"CLAUDE_CODE_SUBAGENT_MODEL", "deepseek-flash"},
               {nexus_test::kAutoCompactWindowVar,
                std::to_string(nexus_test::kDeepSeekAutoCompact)},
               {nexus_test::kMaxContextTokensVar,
                std::to_string(nexus_test::kDeepSeekAutoCompact)}};
  nexus_test::add_base_env(expected);
  CHECK(env == expected);
}

TEST_CASE("C5 without a model no model variable is set") {
  Machine m;
  set_everything(m);
  m.host.vars["OTHER_KEY"] = kKey;
  Env env = child_environment(four(), "other", m.host);
  CHECK((from_utf8(env["CLAUDE_CONFIG_DIR"]) == m.data() / "providers" / "other"));
  env.erase("CLAUDE_CONFIG_DIR");
  Env expected{{"Path", "C:/bin"},
               {"CLAUDE_CODE_GIT_BASH_PATH", "C:/git/bash.exe"},
               {"ANTHROPIC_BASE_URL", "https://other.invalid"},
               {"ANTHROPIC_AUTH_TOKEN", kKey}};
  nexus_test::add_base_env(expected);
  CHECK(env == expected);
}

TEST_CASE("C6 environment of codex drops provider keys") {
  Machine m;
  set_everything(m);
#ifdef _WIN32
  m.host.vars["deepseek_api_key"] = kKey;
#else
  m.host.vars["DEEPSEEK_API_KEY"] = kKey;
#endif
  Env expected{{"Path", "C:/bin"}, {"CODEX_HOME", "C:/user/codex"}};
  nexus_test::add_base_env(expected);
  CHECK(child_environment(four(), "codex", m.host) == expected);
}

// ---- arguments ----

TEST_CASE("C7 the exact arguments") {
  Config config = all_three();
  TurnRequest r;
  r.prompt = "the prompt";
  r.schema = kSchema;
  r.workspace = "C:/work/demo";
  const fs::path schema_file = "C:/data/tmp/1-2.json";
  const auto clean = [](Lines a) {
    for (auto& s : a)                    // the way folders are written is not laid down
      if (s.starts_with("C:")) std::replace(s.begin(), s.end(), '\\', '/');
    return a;
  };
  std::vector<Lines> host_seen;
  const auto host = [&] {
    Lines a = clean(cli_arguments(config, r, schema_file, PermissionChannel::host));
    host_seen.push_back(a);
    return a;
  };
  const auto refuse = [&] {
    return clean(cli_arguments(config, r, schema_file, PermissionChannel::refuse));
  };
  const Lines host_head = {"-p", "--output-format", "stream-json",
                           nexus_test::kInputFormatFlag, nexus_test::kInputFormatValue,
                           "--verbose", "--strict-mcp-config",
                           nexus_test::kPermissionPromptsFlag,
                           nexus_test::kPermissionPromptsHost,
                           nexus_test::kPermissionPromptToolFlag,
                           nexus_test::kPermissionPromptToolValue,
                           nexus_test::kPermissionModeFlag, nexus_test::kPermissionModeHost};
  const Lines refuse_head = {"-p", "--output-format", "stream-json", "--verbose",
                             "--strict-mcp-config", nexus_test::kPermissionPromptsFlag,
                             nexus_test::kPermissionPromptsNone};
  const auto claude_list = [&](const Lines& head, const Lines& middle, const Lines& tail) {
    Lines out = head;
    out.insert(out.end(), middle.begin(), middle.end());
    out.insert(out.end(), {"--json-schema", kSchema});
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  };
  const Lines read_host = {"--tools", "Read,Glob,Grep"};
  const Lines write_host = {"--tools", "Read,Glob,Grep,Edit,Write,Bash"};
  const Lines shell_host = {"--tools", "Read,Glob,Grep,Edit,Write,Bash", "--allowedTools", "Bash"};
  const Lines read_refuse = {"--permission-mode", "dontAsk", "--tools", "Read,Glob,Grep"};
  const Lines write_refuse = {"--permission-mode", "acceptEdits", "--tools",
                              "Read,Glob,Grep,Edit,Write"};
  const Lines shell_refuse = {"--permission-mode", "acceptEdits", "--tools",
                              "Read,Glob,Grep,Edit,Write,Bash", "--allowedTools", "Bash"};
  const Lines claude_tail = {"--model", nexus_test::kClaudeModel, "--effort",
                             nexus_test::kClaudeEffort};

  r.provider = "claude";
  CHECK(host() == claude_list(host_head, read_host, claude_tail));
  r.access = Access::write;
  CHECK(host() == claude_list(host_head, write_host, claude_tail));
  config.allow_shell = true;
  CHECK(host() == claude_list(host_head, shell_host, claude_tail));
  r.access = Access::read;               // the switch is for writers only
  CHECK(host() == claude_list(host_head, read_host, claude_tail));
  r.session = "s-1";
  CHECK(host() == claude_list(host_head, read_host,
                              {"--model", nexus_test::kClaudeModel, "--effort",
                               nexus_test::kClaudeEffort, "--resume", "s-1"}));
  config.providers[0].model = "some-model";
  config.providers[0].effort = "high";
  CHECK(host() == claude_list(host_head, read_host,
                              {"--model", "some-model", "--effort", "high", "--resume",
                               "s-1"}));
  r.provider = "deepseek";
  r.session = "";
  CHECK(host() == claude_list(host_head, read_host,
                              {"--model", nexus_test::kDeepSeekModel, "--effort",
                               nexus_test::kDeepSeekEffort}));

  // Refuse keeps exactly the old lists.
  r.provider = "claude";
  r.session = "";
  r.access = Access::read;
  config.allow_shell = false;
  config.providers[0].model = nexus_test::kClaudeModel;
  config.providers[0].effort = nexus_test::kClaudeEffort;
  const Lines old_tail = {"--model", nexus_test::kClaudeModel, "--effort",
                          nexus_test::kClaudeEffort};
  CHECK(refuse() == claude_list(refuse_head, read_refuse, old_tail));
  r.access = Access::write;
  CHECK(refuse() == claude_list(refuse_head, write_refuse, old_tail));
  config.allow_shell = true;
  CHECK(refuse() == claude_list(refuse_head, shell_refuse, old_tail));
  r.access = Access::read;
  r.session = "s-1";
  CHECK(refuse() == claude_list(refuse_head, read_refuse,
                                {"--model", nexus_test::kClaudeModel, "--effort",
                                 nexus_test::kClaudeEffort, "--resume", "s-1"}));

  // Codex exec: the auto-compact setting after --disable apps, model and effort as before.
  r.provider = "codex";
  r.session = "";
  r.access = Access::read;
  config.allow_shell = false;
  const std::string file = "C:/data/tmp/1-2.json";
  const Lines codex_model = {"-m", nexus_test::kCodexModel, "--effort",
                             nexus_test::kCodexEffort};
  const auto codex_list = [&](const std::string& sandbox, const Lines& tail, bool fresh) {
    Lines out = {"exec", "--json", "--skip-git-repo-check", "-s", sandbox, "-C",
                 "C:/work/demo", "--disable", "multi_agent_v2", "--disable", "apps", "-c",
                 std::string(nexus_test::kCodexCompactConfig) + "=" +
                     std::to_string(nexus_test::kCodexAutoCompact)};
    if (fresh) out.push_back("--no-subagents");
    out.insert(out.end(), tail.begin(), tail.end());
    out.insert(out.end(), {"--output-schema", file});
    if (!fresh) out.insert(out.end(), {"resume", "s-2"});
    out.push_back("-");
    return out;
  };
  Lines codex_args = clean(cli_arguments(config, r, schema_file));
  host_seen.push_back(codex_args);
  CHECK(codex_args == codex_list("read-only", codex_model, true));
  r.access = Access::write;              // allow_shell is on and changes nothing here
  codex_args = clean(cli_arguments(config, r, schema_file));
  host_seen.push_back(codex_args);
  CHECK(codex_args == codex_list("workspace-write", codex_model, true));
  r.session = "s-2";
  codex_args = clean(cli_arguments(config, r, schema_file));
  host_seen.push_back(codex_args);
  CHECK(codex_args == codex_list("workspace-write", codex_model, false));
  r.access = Access::read;
  config.providers[1].model = "some-model";
  config.providers[1].effort = "low";
  codex_args = clean(cli_arguments(config, r, schema_file));
  host_seen.push_back(codex_args);
  CHECK(codex_args == codex_list("read-only", {"-m", "some-model", "--effort", "low"}, false));
  // A configured 0 leaves the Codex setting out.
  config.providers[1].auto_compact_tokens = 0;
  const Lines no_compact = clean(cli_arguments(config, r, schema_file));
  CHECK(std::find(no_compact.begin(), no_compact.end(), "-c") == no_compact.end());

  for (const auto& list : host_seen) {
    for (const auto& a : list) {
      CHECK_FALSE(contains(a, "bypass"));
      CHECK_FALSE(contains(a, "danger"));
      CHECK_FALSE(contains(a, "dontAsk"));
      CHECK_FALSE(contains(a, "acceptEdits"));
    }
  }
}

// ---- streams ----

TEST_CASE("C8 recorded Claude stream") {
  const auto p = parse_fixture(CliKind::claude, "claude_plain");
  CHECK(describe(p.events) == Lines{"session 00000000-0000-4000-8000-000000000001", "text READY",
                                    "usage 4312 4"});
  const auto* usage = first(p.events, TurnEventKind::usage);
  REQUIRE(usage);
  CHECK(usage->usage.cost_usd == doctest::Approx(0.00074089));
  CHECK(p.end.outcome == TurnOutcome::ok);
  CHECK(p.end.result == "READY");
}

TEST_CASE("C8 recorded DeepSeek stream, with a thinking block") {
  const auto p = parse_fixture(CliKind::claude, "deepseek_plain");
  CHECK(describe(p.events) == Lines{"session 00000000-0000-4000-8000-000000000009", "text READY",
                                    "usage 1965 3"});
  CHECK(p.end.outcome == TurnOutcome::ok);
  CHECK(p.end.result == "READY");
}

TEST_CASE("C8 recorded Claude stream with tools, a denied command and structured output") {
  // What the recording holds for one tool result, and the answer.
  std::map<std::string, std::string> results;
  json answer;
  for (const auto& line : fixture_lines("claude_tools")) {
    const auto j = json::parse(line);
    if (j["type"] == "user")
      for (const auto& block : j["message"]["content"])
        results[block["tool_use_id"]] = block["content"];
    if (j["type"] == "result") answer = j["structured_output"];
  }
  REQUIRE(answer["summary"].is_string());

  const auto p = parse_fixture(CliKind::claude, "claude_tools");
  CHECK(describe(p.events) ==
        Lines{"session 00000000-0000-4000-8000-000000000015",
              "start toolu_fixture0025 Write C:\\work\\demo\\a.txt",
              "finish toolu_fixture0025 ok " + results["toolu_fixture0025"],
              "start toolu_fixture0028 Bash git --version",
              "finish toolu_fixture0028 error " + results["toolu_fixture0028"],
              "usage 71604 1255"});
  CHECK(p.end.outcome == TurnOutcome::ok);
  CHECK(json::parse(p.end.result, nullptr, false) == answer);
}

TEST_CASE("C8 recorded Codex streams") {
  const auto plain = parse_fixture(CliKind::codex, "codex_plain");
  CHECK(describe(plain.events) ==
        Lines{"session 00000000-0000-4000-8000-000000000008", "usage 17479 5"});
  CHECK(plain.end.outcome == TurnOutcome::ok);
  CHECK(plain.end.result == "READY");

  const auto tools = parse_fixture(CliKind::codex, "codex_tools");
  CHECK(describe(tools.events) ==
        Lines{"session 00000000-0000-4000-8000-000000000040",
              "text I\xE2\x80\x99ll create the file and verify its contents with the requested "
              "command.",
              "start item_2 Edit C:\\work\\demo\\a.txt", "finish item_2 ok ",
              "start item_3 Shell \"C:\\\\Program Files\\\\PowerShell\\\\7\\\\pwsh.exe\" -Command "
              "'type a.txt'",
              "finish item_3 ok one", "usage 31106 138"});
  CHECK(tools.end.outcome == TurnOutcome::ok);
  const auto answer = json::parse(tools.end.result, nullptr, false);
  REQUIRE(answer.is_object());
  CHECK(answer["summary"] == "Created a.txt containing one.");
}

TEST_CASE("C9 recorded failures") {
  const auto api = parse_fixture(CliKind::claude, "claude_api_error", exited(1));
  CHECK(api.end.outcome == TurnOutcome::failed);
  CHECK(api.end.text == "API Error: 400 fake server");

  const auto session = parse_fixture(
      CliKind::claude, "claude_unknown_session",
      exited(1, "No conversation found with session ID: 11111111-2222-4333-8444-000000000000\n"));
  CHECK(session.end.outcome == TurnOutcome::failed);
  CHECK(session.end.text ==
        "No conversation found with session ID: 11111111-2222-4333-8444-000000000000");

  const auto turn = parse_fixture(CliKind::codex, "codex_turn_failed", exited(1));
  CHECK(describe(turn.events) ==
        Lines{"session 00000000-0000-4000-8000-000000000041", "notice fake server"});
  CHECK(turn.end.outcome == TurnOutcome::failed);
  CHECK(turn.end.text == "fake server");
}

TEST_CASE("C9a the process result decides before the stream") {
  using Reason = ProcessExit::Reason;
  const Lines good = {claude_result(false, nullptr, "READY")};
  auto p = parse(CliKind::claude, good, ended(Reason::idle_timeout));
  CHECK(p.end.outcome == TurnOutcome::timed_out);
  CHECK(p.end.text == "No output");
  p = parse(CliKind::codex, {}, ended(Reason::total_timeout));
  CHECK(p.end.outcome == TurnOutcome::timed_out);
  CHECK(p.end.text == "Stopped");
  p = parse(CliKind::claude, good, ended(Reason::cancelled));
  CHECK(p.end.outcome == TurnOutcome::cancelled);
  p = parse(CliKind::codex, {}, ended(Reason::start_failed));
  CHECK(p.end.outcome == TurnOutcome::unavailable);
}

TEST_CASE("C10 limits and missing logins, Claude") {
  const auto end = [](const Lines& lines) { return parse(CliKind::claude, lines, exited(1)).end; };
  auto e = end({claude_result(true, 429, "too many")});
  CHECK(e.outcome == TurnOutcome::limited);
  CHECK(e.text == "too many");
  CHECK(end({claude_result(true, 401, "no login")}).outcome == TurnOutcome::unavailable);
  CHECK(end({claude_result(true, 403, "forbidden")}).outcome == TurnOutcome::unavailable);
  CHECK(end({claude_result(true, 500, "broken")}).outcome == TurnOutcome::failed);

  const auto limit = [](std::string_view status, std::string_view overage) {
    return json{{"type", "rate_limit_event"},
                {"rate_limit_info", {{"status", status}, {"overageStatus", overage}}}}.dump();
  };
  CHECK(end({limit("rejected", "allowed"), claude_result(true, nullptr, "x")}).outcome ==
        TurnOutcome::limited);
  CHECK(end({limit("allowed", "rejected"), claude_result(true, nullptr, "x")}).outcome ==
        TurnOutcome::failed);
  CHECK(end({limit("rejected", "rejected"), claude_result(false, nullptr, "fine")}).outcome ==
        TurnOutcome::ok);
}

TEST_CASE("C10 limits and missing logins, Codex") {
  const auto end = [](const Lines& lines) { return parse(CliKind::codex, lines, exited(1)).end; };
  const auto e = end({codex_failed("You've hit your usage limit")});
  CHECK(e.outcome == TurnOutcome::limited);
  CHECK(e.text == "You've hit your usage limit");
  CHECK(end({codex_failed("Rate Limit reached")}).outcome == TurnOutcome::limited);
  CHECK(end({codex_failed("http 429")}).outcome == TurnOutcome::limited);
  CHECK(end({codex_failed("http 401")}).outcome == TurnOutcome::unavailable);
  CHECK(end({codex_failed("Not logged in")}).outcome == TurnOutcome::unavailable);
  CHECK(end({codex_failed("UNAUTHORIZED")}).outcome == TurnOutcome::unavailable);
  CHECK(end({codex_failed("disk full")}).outcome == TurnOutcome::failed);
}

TEST_CASE("a stream that ends without a result") {
  auto e = parse(CliKind::claude, {}, exited(3, "first\nlast words\n")).end;
  CHECK(e.outcome == TurnOutcome::failed);
  CHECK(e.text == "Exited with code 3: last words");
  e = parse(CliKind::claude, {}, exited(3)).end;
  CHECK(e.text == "Exited with code 3");
  // An answer without turn.completed is not an answer.
  e = parse(CliKind::codex,
            {codex_item("completed", {{"id", "i"}, {"type", "agent_message"}, {"text", "half"}})},
            exited(0)).end;
  CHECK(e.outcome == TurnOutcome::failed);
  CHECK(e.text == "Exited with code 0");
  // The last `error` line is the reason if there is no turn.failed.
  e = parse(CliKind::codex, {R"({"type":"error","message":"one"})",
                             R"({"type":"error","message":"two"})"}, exited(1)).end;
  CHECK(e.outcome == TurnOutcome::failed);
  CHECK(e.text == "two");
}

TEST_CASE("an answer that arrived counts, whatever the exit code") {
  CHECK(parse_fixture(CliKind::claude, "claude_plain", exited(1, "warning")).end.outcome ==
        TurnOutcome::ok);
  const auto p = parse(
      CliKind::codex,
      {R"({"type":"error","message":"retrying"})",
       codex_item("completed", {{"id", "a"}, {"type", "agent_message"}, {"text", "early"}}),
       codex_item("completed", {{"id", "b"}, {"type", "agent_message"}, {"text", "final"}}),
       kCodexComplete},
      exited(1));
  CHECK(describe(p.events) == Lines{"notice retrying", "text early", "usage 1 1"});
  CHECK(p.end.outcome == TurnOutcome::ok);
  CHECK(p.end.result == "final");
}

TEST_CASE("C11 broken and unknown lines give nothing and do no harm") {
  const Lines bad = {
      "", "not json", "{", "null", "42", "[]", "\"text\"", "{}", "\xFF\xFE",
      R"({"type":7})", R"({"type":"new_thing","message":{"content":[]}})",
      R"({"type":"system","subtype":"other"})", R"({"type":"assistant"})",
      R"({"type":"assistant","message":5})",
      R"({"type":"assistant","message":{"content":[5,{"type":"text"},{"type":"text","text":""},{"type":"tool_use"}]}})",
      R"({"type":"rate_limit_event"})", R"({"type":"item.completed"})",
      R"({"type":"item.completed","item":{"id":"i","type":"tool_call","tool":"exec"}})",
      R"({"type":"item.completed","item":{"id":"i","type":"todo_list"}})",
      R"({"type":"item.started","item":[]})", R"({"type":"turn.started"})",
      claude_blocks({{{"type", "tool_result"}, {"tool_use_id", "nobody"}, {"content", "x"}}},
                    "user"),
      R"({"type":"assistant","parent_tool_use_id":"toolu_1","message":{"content":[{"type":"text","text":"from a subagent"}]}})",
  };
  Lines claude_lines = bad, codex_lines = bad;
  claude_lines.push_back(claude_blocks({{{"type", "text"}, {"text", "still here"}}}));
  codex_lines.push_back(codex_item(
      "completed",
      {{"id", "z"}, {"type", "agent_message"}, {"phase", "commentary"}, {"text", "still here"}}));
  CHECK(describe(parse(CliKind::claude, claude_lines).events) == Lines{"text still here"});
  CHECK(describe(parse(CliKind::codex, codex_lines).events) == Lines{"text still here"});
}

TEST_CASE("Claude tool labels and results") {
  const auto p = parse(
      CliKind::claude,
      {claude_tool("1", "Grep", {{"pattern", "a+b"}, {"path", "src"}}),
       claude_tool("2", "Glob", {{"pattern", "**/*.h"}}),
       claude_tool("3", "Bash", {{"command", "one\ntwo"}, {"description", "not this"}}),
       claude_tool("4", "Edit", {{"command", "no"}, {"pattern", "no"}, {"file_path", "a.txt"}}),
       claude_tool("5", "StructuredOutput", {{"path", "no"}}),
       claude_blocks({{{"type", "tool_result"},
                       {"tool_use_id", "2"},
                       {"content", {{{"type", "text"}, {"text", "found"}}}}}},
                     "user"),
       claude_blocks({{{"type", "tool_result"}, {"tool_use_id", "5"}, {"content", "no"}}},
                     "user")});
  CHECK(describe(p.events) == Lines{"start 1 Grep src", "start 2 Glob **/*.h", "start 3 Bash one",
                                    "start 4 Edit a.txt", "finish 2 ok found"});
}

TEST_CASE("Codex tool labels, one start for each item, and errors") {
  const auto p = parse(
      CliKind::codex,
      {codex_item("started", {{"id", "1"}, {"type", "command_execution"}, {"command", "build\nx"}}),
       codex_item("completed", {{"id", "1"}, {"type", "command_execution"}, {"command", "build\nx"},
                                {"aggregated_output", "bad"}, {"exit_code", 2},
                                {"status", "completed"}}),
       codex_item("completed", {{"id", "2"}, {"type", "file_change"}, {"status", "failed"},
                                {"changes", {{{"path", "a"}}, {{"path", "b"}}, {{"path", "c"}}}}}),
       codex_item("started", {{"id", "3"}, {"type", "web_search"}, {"query", "weather"}}),
       codex_item("started", {{"id", "4"}, {"type", "mcp_tool_call"}, {"tool", "lookup"}})});
  CHECK(describe(p.events) ==
        Lines{"start 1 Shell build", "finish 1 error bad", "start 2 Edit a +2 more",
              "finish 2 error ", "start 3 Search weather", "start 4 Tool lookup"});
}

TEST_CASE("a long label is cut between characters") {
  std::string command;
  for (int i = 0; i < 200; ++i) command += "\xC4\x8D";
  const auto p = parse(CliKind::claude, {claude_tool("1", "Bash", {{"command", command}})});
  REQUIRE(p.events.size() == 1);
  const std::string& label = p.events[0].text;
  CHECK(label.starts_with("Bash \xC4\x8D"));
  CHECK(label.ends_with("..."));
  CHECK(label.size() <= 160);            // the dots included
  CHECK(label.size() >= 156);
  CHECK(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, label.data(),
                            static_cast<int>(label.size()), nullptr, 0) > 0);
}

// ---- whole turns with a fake program ----

TEST_CASE("a turn: folder, prompt, schema, events in order") {
  Bench b;
  CliTurnRunner runner(b.config, b.host);
  runner.start(7, b.request("claude", "hello \xC4\x8D\n#fake say working"));
  runner.start(8, b.request("codex", "hi\n#fake say working"));
  auto turns = collect(runner, 2);

  for (const std::uint64_t id : {7u, 8u}) {
    CAPTURE(id);
    const auto end = end_of(turns[id]);
    CHECK(end.outcome == TurnOutcome::ok);
    const auto answer = json::parse(end.result, nullptr, false);
    REQUIRE(answer.is_object());
    CHECK(answer["summary"] == "fake summary");
    const auto list = describe(turns[id]);
    REQUIRE(list.size() == 5);
    CHECK(list[0].starts_with("session session-"));
    CHECK(list[1] == "text working");
    CHECK(list[2] == "tokens 100 10 final");
    CHECK(list[3] == "usage 100 10");
    CHECK(list[4] == "finished ok");
  }
  const auto logs = b.logs(2);
  REQUIRE(logs.size() == 2);
  for (const auto& log : logs) {
    const bool is_codex = log["cli"] == "codex";
    CHECK(fs::equivalent(from_utf8(log["cwd"].get<std::string>()), b.workspace));
    CHECK(log["stdin"] == (is_codex ? "hi\n#fake say working" : "hello \xC4\x8D\n#fake say working"));
    CHECK(log["schema_text"] == kSchema);
  }
}

TEST_CASE("only the first turn of a Claude-kind writer without shell access is told so") {
  struct Case {
    const char* provider;
    TurnPurpose purpose;
    Access access;
    bool allow_shell, told;
  };
  const Case cases[] = {
      {"claude", TurnPurpose::work, Access::write, false, true},
      {"deepseek", TurnPurpose::work, Access::write, false, true},
      {"claude", TurnPurpose::continue_, Access::write, false, false},
      {"claude", TurnPurpose::fix, Access::write, false, false},
      {"claude", TurnPurpose::work, Access::read, false, false},
      {"claude", TurnPurpose::reply, Access::read, false, false},
      {"claude", TurnPurpose::review, Access::read, false, false},
      {"codex", TurnPurpose::work, Access::write, false, false},
      {"claude", TurnPurpose::work, Access::write, true, false},
  };
  Bench b;
  const auto prompt_of = [&](const Case& c) {
    return "case " + std::to_string(&c - cases) + ": write a.txt";
  };
  Config with_shell = b.config;
  with_shell.allow_shell = true;
  CliTurnRunner plain(b.config, b.host), shell(with_shell, b.host);
  for (const auto& c : cases) {
    auto r = b.request(c.provider, prompt_of(c));
    r.purpose = c.purpose;
    r.access = c.access;
    if (c.purpose != TurnPurpose::work) r.session = "s-1";
    (c.allow_shell ? shell : plain).start(static_cast<std::uint64_t>(&c - cases) + 1, r);
  }
  const auto logs = b.logs(std::size(cases));
  REQUIRE(logs.size() == std::size(cases));
  for (const auto& c : cases) {
    const std::string prompt = prompt_of(c);
    CAPTURE(prompt);
    std::string got;
    for (const auto& log : logs)
      if (contains(log["stdin"].get<std::string>(), prompt)) got = log["stdin"];
    if (c.told) {
      CHECK(contains(got, prompt));
      CHECK(contains(got, "command"));   // the rest of the wording is free
    } else {
      CHECK(got == prompt);
    }
  }
}

TEST_CASE("cost counts for Claude and is 0 for another service") {
  Bench b;
  CliTurnRunner runner(b.config, b.host);
  runner.start(1, b.request("claude", "#fake replay " + utf8(fixture("claude_plain"))));
  runner.start(2, b.request("deepseek", "#fake replay " + utf8(fixture("deepseek_plain"))));
  auto turns = collect(runner, 2);
  const auto* first_usage = first(turns[1], TurnEventKind::usage);
  const auto* other_usage = first(turns[2], TurnEventKind::usage);
  REQUIRE(first_usage);
  REQUIRE(other_usage);
  CHECK(first_usage->usage.cost_usd == doctest::Approx(0.00074089));
  CHECK(other_usage->usage.input_tokens == 1965);
  CHECK(other_usage->usage.cost_usd == 0);
}

TEST_CASE("C9c a key or program that goes missing between discovery and start") {
  Bench b;
  b.host.vars.erase("DEEPSEEK_API_KEY");
  b.user["DEEPSEEK_API_KEY"] = kKey;     // the registry can change while a runner lives
  const auto program = b.root / "own" / nexus_test::program_filename("claude");
  fs::create_directories(program.parent_path());
  fs::copy_file(nexus_test::fake_program("fake_cli"), program);
  nexus_test::make_executable(program);
  b.config.providers[0].exe = utf8(program);
  CHECK(status_of(b.config, b, "deepseek").available);
  CHECK(status_of(b.config, b, "claude").available);
  {
    CliTurnRunner runner(b.config, b.host);
    b.user.clear();
    fs::remove(program);
    runner.start(1, b.request("deepseek", "hello"));
    runner.start(2, b.request("claude", "hello"));
    auto turns = collect(runner, 2);
    for (const std::uint64_t id : {1u, 2u}) {
      CAPTURE(id);
      CHECK(turns[id].size() == 1);
      const auto end = turns[id].empty() ? TurnEvent{} : turns[id].back();
      CHECK((end.kind == TurnEventKind::finished));
      CHECK(end.outcome == TurnOutcome::unavailable);
      CHECK(end.text == (id == 1 ? "No API key: set DEEPSEEK_API_KEY"
                                 : "Executable not found: " + utf8(program)));
    }
    std::this_thread::sleep_for(500ms);  // time for a wrongly started child to write its file
  }
  CHECK(b.logs(0).empty());

  // With the key back the same turn runs and writes its file.
  b.user["DEEPSEEK_API_KEY"] = kKey;
  CliTurnRunner runner(b.config, b.host);
  runner.start(1, b.request("deepseek", "hello"));
  auto turns = collect(runner, 1);
  CHECK(end_of(turns[1]).outcome == TurnOutcome::ok);
  CHECK(b.logs(1).size() == 1);
}

TEST_CASE("C9b only `claude` with neither address nor key variable may use the user's login") {
  const std::string no_address = "No service address: set base_url in config.json";
  const std::string no_variable = "No key variable: set api_key_env in the settings";
  const std::string not_codex = "Codex providers cannot use base_url or api_key_env";
  struct Case {
    ProviderConfig provider;
    std::string reason;
  };
  std::vector<Case> cases;
  const auto add = [&](ProviderConfig p, std::string url, std::string key, const std::string& why) {
    p.base_url = std::move(url);
    p.api_key_env = std::move(key);
    cases.push_back({std::move(p), why});
  };
  const ProviderConfig other = {.id = "other", .label = "Other"};
  add(deepseek(), "", "DEEPSEEK_API_KEY", no_address);
  add(other, "", "", no_address);
  add(other, "https://other.invalid", "", no_variable);
  add(claude(), "", "DEEPSEEK_API_KEY", no_address);
  add(codex(), "https://other.invalid", "", not_codex);
  // The same rule from its other sides.
  add(claude(), "https://other.invalid", "", no_variable);
  add(other, "", "DEEPSEEK_API_KEY", no_address);
  add(deepseek(), "https://api.deepseek.com/anthropic", "", no_variable);
  add(codex(), "", "DEEPSEEK_API_KEY", not_codex);
  add(codex(), "https://other.invalid", "DEEPSEEK_API_KEY", not_codex);

  Bench b;                               // the program is there, and so is the key
  b.host.vars["CLAUDE_CONFIG_DIR"] = "C:/user/claude";
  b.host.vars["CLAUDE_CODE_OAUTH_TOKEN"] = "user-login";
  b.host.vars["ANTHROPIC_API_KEY"] = "user-api-key";
  for (const auto& c : cases) {
    CAPTURE(c.provider.id);
    CAPTURE(c.provider.base_url);
    CAPTURE(c.provider.api_key_env);
    Config config = with({c.provider});
    Bench::use_fake(config);

    const auto s = status_of(config, b, c.provider.id);
    CHECK_FALSE(s.available);
    CHECK(s.reason == c.reason);

    {
      CliTurnRunner runner(config, b.host);
      runner.start(1, b.request(c.provider.id, "hello"));
      auto turns = collect(runner, 1, 3s);
      CHECK(turns[1].size() == 1);
      const auto end = turns[1].empty() ? TurnEvent{} : turns[1].back();
      CHECK((end.kind == TurnEventKind::finished));
      CHECK(end.outcome == TurnOutcome::unavailable);
      CHECK(end.text == c.reason);
    }                                    // the runner is gone, so a child would have written by now
    CHECK(b.logs(0).empty());

    if (c.provider.kind == CliKind::claude) {
      Env env = child_environment(config, c.provider.id, b.host);
      CHECK((from_utf8(env["CLAUDE_CONFIG_DIR"]) == b.data() / "providers" / c.provider.id));
      CHECK(env.count("CLAUDE_CODE_OAUTH_TOKEN") == 0);
      CHECK(env.count("ANTHROPIC_API_KEY") == 0);
    }
  }

  // Without this, "never started" could be true because nothing ever writes the file.
  CliTurnRunner runner(b.config, b.host);
  runner.start(1, b.request("claude", "hello"));
  auto turns = collect(runner, 1);
  CHECK(end_of(turns[1]).outcome == TurnOutcome::ok);
  const auto logs = b.logs(1);
  REQUIRE(logs.size() == 1);
  CHECK(logs[0]["env"]["CLAUDE_CONFIG_DIR"] == "C:/user/claude");
}

TEST_CASE("C9b place of the login rule among the reasons") {
  Machine m;
  Config config = with({{.id = "other", .label = "Other", .exe = "C:/no/such.exe"}});
  CHECK(status_of(config, m, "other").reason == "No service address: set base_url in config.json");
  config.providers[0].enabled = false;
  CHECK(status_of(config, m, "other").reason == "Disabled in settings");
}

TEST_CASE("C9b unsafe Claude service ids are refused before env or process setup") {
  Bench b;
  const fs::path outside = b.root / "outside";
  Config config;
  for (const auto& id : Lines{".", "..", "a/b", "a\\b", "trailing.", "trailing ", utf8(outside)}) {
    auto provider = deepseek();
    provider.id = id;
    config.providers.push_back(provider);
  }
  Bench::use_fake(config);

  CliTurnRunner runner(config, b.host);
  std::uint64_t turn = 0;
  for (const auto& provider : config.providers) {
    CAPTURE(provider.id);
    const auto status = status_of(config, b, provider.id);
    CHECK_FALSE(status.available);
    CHECK(status.reason == "Invalid Claude provider id");
    const auto env = child_environment(config, provider.id, b.host);
    CHECK(env.count("CLAUDE_CONFIG_DIR") == 0);
    CHECK(env.count("ANTHROPIC_AUTH_TOKEN") == 0);
    runner.start(++turn, b.request(provider.id, "hello"));
  }
  auto turns = collect(runner, static_cast<int>(turn), 3s);
  for (std::uint64_t id = 1; id <= turn; ++id) {
    CAPTURE(id);
    REQUIRE(turns[id].size() == 1);
    const auto end = end_of(turns[id]);
    CHECK(end.outcome == TurnOutcome::unavailable);
    CHECK(end.text == "Invalid Claude provider id");
  }
  CHECK(b.logs(0).empty());
  CHECK_FALSE(fs::exists(outside));
  CHECK_FALSE(fs::exists(b.data() / "providers"));
}

TEST_CASE("C9c an explicit non-runnable override is unavailable in discovery and start") {
  Bench b;
  const fs::path script = b.root / "claude.cmd";
  write_file(script, "@exit /b 0\n");
  nexus_test::set_file_mode(script, 0644);
  b.config.providers[0].exe = utf8(script);
  const auto status = status_of(b.config, b, "claude");
  CHECK_FALSE(status.available);
#ifdef _WIN32
  CHECK(status.reason == "Only .exe files can be started");
#else
  CHECK(status.reason == "This file cannot be started: " + utf8(script));
#endif

  CliTurnRunner runner(b.config, b.host);
  runner.start(1, b.request("claude", "hello"));
  auto turns = collect(runner, 1, 3s);
  REQUIRE(turns[1].size() == 1);
  const auto end = end_of(turns[1]);
  CHECK(end.outcome == TurnOutcome::unavailable);
  CHECK(end.text == status.reason);
  CHECK(b.logs(0).empty());
}

TEST_CASE("C9a slow: the limits are named in minutes" * doctest::skip()) {
  // Takes one minute, because limits are whole minutes. Run it with --no-skip.
  Bench b;
  b.config.limits.idle_minutes = 1;
  b.config.limits.turn_minutes = 480;
  Config total = b.config;
  total.limits.idle_minutes = 120;
  total.limits.turn_minutes = 1;
  CliTurnRunner idle_runner(b.config, b.host), total_runner(total, b.host);
  idle_runner.start(1, b.request("claude", "#fake hang 80"));
  total_runner.start(2, b.request("codex", "#fake hang 80"));
  auto idle_turns = collect(idle_runner, 1, 70s);
  auto total_turns = collect(total_runner, 1, 10s);
  const auto idle_end = end_of(idle_turns[1]);
  CHECK(idle_end.outcome == TurnOutcome::timed_out);
  CHECK(idle_end.text == "No output for 1 minutes");
  const auto total_end = end_of(total_turns[2]);
  CHECK(total_end.outcome == TurnOutcome::timed_out);
  CHECK(total_end.text == "Stopped after 1 minutes");
}

TEST_CASE("C12 a key that a child prints is in no event") {
  Bench b;
  // The key as Claude and Codex could print it: they never get it in their environment.
  const auto claude_file = b.root / "claude.jsonl", codex_file = b.root / "codex.jsonl";
  write_file(claude_file, claude_blocks({{{"type", "text"}, {"text", "key " + kKey}}}) + "\n" +
                              claude_result(false, nullptr, "answer " + kKey) + "\n");
  write_file(codex_file,
             codex_item("completed", {{"id", "1"}, {"type", "command_execution"},
                                      {"command", "echo " + kKey}, {"aggregated_output", kKey},
                                      {"exit_code", 0}, {"status", "completed"}}) +
                 "\n" + codex_failed("bad " + kKey) + "\n");
  CliTurnRunner runner(b.config, b.host);
  runner.start(1, b.request("deepseek", "#fake leak"));
  runner.start(2, b.request("claude", "#fake replay " + utf8(claude_file)));
  runner.start(3, b.request("codex", "#fake replay " + utf8(codex_file)));
  auto turns = collect(runner, 3);

  for (const auto& [id, events] : turns) {
    CAPTURE(id);
    CHECK_FALSE(contains(everything(events), kKey));
  }
  const auto leak = end_of(turns[1]);
  CHECK(leak.outcome == TurnOutcome::failed);
  CHECK(leak.text == "Exited with code 1: cannot use token [redacted]");
  const auto* text = first(turns[1], TurnEventKind::text);
  REQUIRE(text);
  CHECK(text->text == "my token is [redacted]");
  CHECK(end_of(turns[2]).result == "answer [redacted]");
  CHECK(end_of(turns[3]).text == "bad [redacted]");
  const auto* tool = first(turns[3], TurnEventKind::tool_started);
  REQUIRE(tool);
  CHECK(tool->text == "Shell echo [redacted]");
}

TEST_CASE("C12 the key reaches only the environment of its own provider's child") {
  Bench b;
  b.host.vars.erase("DEEPSEEK_API_KEY");
  CliTurnRunner runner(b.config, b.host);
  b.user["DEEPSEEK_API_KEY"] = kKey;     // set by the user while the Nexus already runs
  runner.start(1, b.request("claude", "hello"));
  runner.start(2, b.request("codex", "hello"));
  runner.start(3, b.request("deepseek", "hello"));
  auto turns = collect(runner, 3);
  CHECK(end_of(turns[3]).outcome == TurnOutcome::ok);

  int with_key = 0;
  const auto logs = b.logs(3);
  REQUIRE(logs.size() == 3);
  for (auto log : logs) {
    if (log["env"].contains("ANTHROPIC_AUTH_TOKEN")) {
      ++with_key;
      CHECK(log["env"]["ANTHROPIC_AUTH_TOKEN"] == kKey);
      CHECK(log["env"]["ANTHROPIC_BASE_URL"] == "https://api.deepseek.com/anthropic");
      log["env"].erase("ANTHROPIC_AUTH_TOKEN");
    }
    CHECK_FALSE(contains(log.dump(), kKey));     // arguments, stdin and the other variables
  }
  CHECK(with_key == 1);
}

TEST_CASE("C13 warnings on stderr do not spoil a good result") {
  Bench b;
  CliTurnRunner runner(b.config, b.host);
  runner.start(1, b.request("claude", "#fake stderr ERROR: something looks bad"));
  runner.start(2, b.request("codex", "#fake stderr ERROR: something looks bad"));
  auto turns = collect(runner, 2);
  CHECK(end_of(turns[1]).outcome == TurnOutcome::ok);
  CHECK(end_of(turns[2]).outcome == TurnOutcome::ok);
}

TEST_CASE("C14 destroying the runner ends running turns") {
  Bench b;
  std::vector<unsigned long> children;
  long long start_ms = 0, destroy_ms = 0;
  {
    CliTurnRunner runner(b.config, b.host);
    const auto began = Clock::now();
    runner.start(1, b.request("claude", "#fake hang"));
    runner.start(2, b.request("codex", "#fake hang"));
    start_ms = ms_since(began);
    for (const auto& log : b.logs(2)) children.push_back(log["pid"].get<unsigned long>());
    const auto leaving = Clock::now();
    // The runner ends here.
    destroy_ms = -std::chrono::duration_cast<std::chrono::milliseconds>(leaving.time_since_epoch())
                      .count();
  }
  destroy_ms += std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now().time_since_epoch()).count();
  int alive = 0;
  for (const unsigned long pid : children) {
    if (!nexus_test::wait_process_gone(pid, 500ms)) {
      ++alive;
      nexus_test::kill_process(pid);
    }
  }
  REQUIRE(children.size() == 2);
  CHECK(start_ms < 500);                 // start returns at once
  CHECK(destroy_ms < 3000);
  CHECK(alive == 0);
}

TEST_CASE("C15 one end for each turn, and no schema file is left") {
  Bench b;
  CliTurnRunner runner(b.config, b.host);
  runner.cancel(99);                     // unknown: nothing happens
  runner.start(1, b.request("codex", "hello"));
  runner.start(2, b.request("codex", "#fake hang"));
  const auto logs = b.logs(2);
  REQUIRE(logs.size() == 2);
  for (const auto& log : logs) {
    const auto file = from_utf8(log["schema_file"].get<std::string>());
    CHECK((file.parent_path() == b.data() / "tmp"));
    CHECK(file.filename().string().starts_with(std::to_string(nexus_test::test_process_id()) + "-"));
    CHECK(log["schema_text"] == kSchema);
  }
  runner.cancel(2);
  auto turns = collect(runner, 2);
  CHECK(end_of(turns[1]).outcome == TurnOutcome::ok);
  CHECK(end_of(turns[2]).outcome == TurnOutcome::cancelled);
  CHECK(b.files_in_tmp() == 0);
  runner.cancel(1);                      // ended: nothing happens
  std::this_thread::sleep_for(100ms);
  CHECK(runner.poll().empty());
}

// ---- K6 and R9 of docs/design/chat-markdown-chrome.md ------------------------------------

TEST_CASE("K6 compaction environment of native Claude, a Claude-kind service and deepseek") {
  Machine m;
  set_everything(m);

  // Native Claude: the setting applies after inherited values are stripped and before the
  // early return for the native login.
  const Env native = child_environment(four(), "claude", m.host);
  CHECK(native.at(nexus_test::kAutoCompactWindowVar) ==
        std::to_string(nexus_test::kClaudeAutoCompact));
  CHECK_FALSE(native.contains(nexus_test::kMaxContextTokensVar));

  Config zero = four();
  zero.providers[0].auto_compact_tokens = 0;
  const Env none = child_environment(zero, "claude", m.host);
  CHECK_FALSE(none.contains(nexus_test::kAutoCompactWindowVar));

  // A Claude-kind service (not the built-in claude login) gets its own value.
  Config service = four();
  for (ProviderConfig& provider : service.providers)
    if (provider.id == "other") provider.auto_compact_tokens = 400000;
  const Env other = child_environment(service, "other", m.host);
  CHECK(other.at(nexus_test::kAutoCompactWindowVar) == "400000");
  CHECK_FALSE(other.contains(nexus_test::kMaxContextTokensVar));

  // DeepSeek always uses the fixed context window, even when 300000 is saved.
  Config ds = four();
  for (ProviderConfig& provider : ds.providers)
    if (provider.id == "deepseek") provider.auto_compact_tokens = 300000;
  const Env deep = child_environment(ds, "deepseek", m.host);
  CHECK(deep.at(nexus_test::kAutoCompactWindowVar) ==
        std::to_string(nexus_test::kDeepSeekAutoCompact));
  CHECK(deep.at(nexus_test::kMaxContextTokensVar) ==
        std::to_string(nexus_test::kDeepSeekAutoCompact));

  for (const Env* env : {&native, &none, &other, &deep}) {
    const auto it = env->find(nexus_test::kAutoCompactWindowVar);
    if (it != env->end()) CHECK(it->second != "drop");
    const auto max = env->find(nexus_test::kMaxContextTokensVar);
    if (max != env->end()) CHECK(max->second != "drop");
  }
}

TEST_CASE("R9 the runner marks a lost Claude session only when a resume was requested and named") {
  SUBCASE("No conversation found on a resumed session") {
    Bench b;
    CliTurnRunner runner(b.config, b.host);
    TurnRequest r = b.request("claude", "#fake lost");
    r.session = "old-session";
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    const TurnEvent end = end_of(turns.at(1));
    CHECK(end.outcome == TurnOutcome::failed);
    CHECK(end.session_lost);
  }
  SUBCASE("another failure is not session_lost") {
    Bench b;
    const fs::path stream = b.root / "denied.jsonl";
    write_file(stream,
               R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"Permission denied","total_cost_usd":0,"usage":{"input_tokens":0,"output_tokens":0}})"
               "\n");
    CliTurnRunner runner(b.config, b.host);
    TurnRequest r = b.request("claude", "#fake replay " + utf8(stream) + "\n#fake exit 1");
    r.session = "old-session";
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    const TurnEvent end = end_of(turns.at(1));
    CHECK(end.outcome == TurnOutcome::failed);
    CHECK_FALSE(end.session_lost);
  }
  SUBCASE("a new session with the same message is not session_lost") {
    Bench b;
    CliTurnRunner runner(b.config, b.host);
    runner.start(1, b.request("claude", "#fake lost"));
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    const TurnEvent end = end_of(turns.at(1));
    CHECK_FALSE(end.session_lost);
  }
  SUBCASE("text before the same message is not session_lost") {
    Bench b;
    const fs::path stream = b.root / "spoke-then-lost.jsonl";
    write_file(stream,
               R"({"type":"assistant","message":{"role":"assistant","content":[{"type":"text","text":"Working"}]},"parent_tool_use_id":null})"
               "\n"
               R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"No conversation found with session ID: old-session","total_cost_usd":0,"usage":{"input_tokens":0,"output_tokens":0}})"
               "\n");
    CliTurnRunner runner(b.config, b.host);
    TurnRequest r = b.request("claude", "#fake replay " + utf8(stream) + "\n#fake exit 1");
    r.session = "old-session";
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    const TurnEvent end = end_of(turns.at(1));
    CHECK(end.outcome == TurnOutcome::failed);
    CHECK_FALSE(end.session_lost);
  }
}

// docs/design/parallel-offices.md §4.4 and H16.
TEST_CASE("H16 concurrent Codex runners with turn 1 get separate schema files") {
  Bench b;
  auto first = b.request("codex", "#fake hang\nfirst office");
  auto second = b.request("codex", "#fake hang\nsecond office");
  second.schema = R"({"type":"object","title":"second office schema"})";
  std::vector<fs::path> paths;
  {
    CliTurnRunner a(b.config, b.host), other(b.config, b.host);
    a.start(1, first);
    // Let the first fake read its file before starting the second. Its hang
    // keeps the file live and makes a reuse of its name observable.
    REQUIRE(b.logs(1, 2s).size() == 1);
    other.start(1, second);
    const auto logs = b.logs(2, 2s);
    REQUIRE(logs.size() == 2);
    for (const auto& log : logs) {
      const auto prompt = log.at("stdin").get<std::string>();
      CAPTURE(prompt);
      REQUIRE((prompt == first.prompt || prompt == second.prompt));
      const auto& expected = prompt == first.prompt ? first.schema : second.schema;
      const auto path = from_utf8(log.at("schema_file").get<std::string>());
      CHECK(path.parent_path() == b.data() / "tmp");
      CHECK(path.filename().string().starts_with(std::to_string(nexus_test::test_process_id()) + "-1-"));
      CHECK(path.extension() == ".json");
      CHECK(fs::is_regular_file(path));
      CHECK(log.at("schema_text") == expected);
      paths.push_back(path);
    }
    CHECK(paths[0] != paths[1]);
  }
  CHECK_FALSE(fs::exists(paths[0]));
  CHECK_FALSE(fs::exists(paths[1]));
  CHECK(b.files_in_tmp() == 0);
}
