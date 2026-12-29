// First-time setup core contract tests.
// Spec: docs/design/first-run-setup.md, section 2.
// No real provider, network or user folders: fake executables and temporary machines only.
#include "platform_support.h"

#include <doctest/doctest.h>

#include <nexus/cli_runner.h>
#include <nexus/config.h>
#include <nexus/process.h>
#include <nexus/setup.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace nexus;
using nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace doctest {

template <>
struct StringMaker<ProviderProblem> {
  static String convert(ProviderProblem p) {
    switch (p) {
      case ProviderProblem::none: return "none";
      case ProviderProblem::off: return "off";
      case ProviderProblem::settings: return "settings";
      case ProviderProblem::program_missing: return "program_missing";
      case ProviderProblem::key_missing: return "key_missing";
    }
    return "?";
  }
};

template <>
struct StringMaker<SignIn> {
  static String convert(SignIn s) {
    switch (s) {
      case SignIn::unknown: return "unknown";
      case SignIn::checking: return "checking";
      case SignIn::yes: return "yes";
      case SignIn::no: return "no";
    }
    return "?";
  }
};

template <>
struct StringMaker<SetupState> {
  static String convert(SetupState s) {
    switch (s) {
      case SetupState::ready: return "ready";
      case SetupState::checking: return "checking";
      case SetupState::not_installed: return "not_installed";
      case SetupState::signed_out: return "signed_out";
      case SetupState::no_key: return "no_key";
      case SetupState::off: return "off";
      case SetupState::problem: return "problem";
    }
    return "?";
  }
};

template <>
struct StringMaker<SetupSystem> {
  static String convert(SetupSystem s) {
    switch (s) {
      case SetupSystem::windows: return "windows";
      case SetupSystem::macos: return "macos";
      case SetupSystem::linux: return "linux";
    }
    return "?";
  }
};

}  // namespace doctest

namespace {

void write_file(const fs::path& path, std::string_view text = "x") {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void write_program(const fs::path& path) {
  write_file(path, "x");
  nexus_test::make_executable(path);
}

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string to_lower(std::string_view text) {
  std::string out(text);
  for (char& c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool contains(std::string_view haystack, std::string_view needle) {
  return haystack.find(needle) != std::string_view::npos;
}

bool contains_icase(std::string_view haystack, std::string_view needle) {
  return contains(to_lower(haystack), to_lower(needle));
}

long long ms_since(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

void set_path_env(HostEnv& host, const fs::path& dir) {
#ifdef _WIN32
  host.vars["Path"] = path_to_utf8(dir);
#else
  host.vars["PATH"] = path_to_utf8(dir);
#endif
}

struct Machine {
  fs::path root;
  fs::path log;
  HostEnv host;
  std::map<std::string, std::string> user_reg, machine_reg;

  Machine() {
    static std::atomic<int> next{0};
    root = fs::temp_directory_path() /
           ("nexus-setup-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++next));
    fs::create_directories(root / "home");
    fs::create_directories(root / "local");
    log = root / "log";
    fs::create_directories(log);
    host.home = root / "home";
    host.local_app_data = root / "local";
    nexus_test::add_base_env(host.vars);
    host.registry = [this](EnvScope scope, std::string_view name) -> std::optional<std::string> {
      const auto& from = scope == EnvScope::user ? user_reg : machine_reg;
      const auto it = from.find(std::string(name));
      return it == from.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;
};

ProviderConfig default_provider(std::string_view id) {
  for (const auto& p : Config::defaults().providers)
    if (p.id == id) return p;
  FAIL("missing default provider: ", std::string(id));
  return {};
}

ProviderStatus status_of(const Config& config, const HostEnv& host, std::string_view id) {
  for (const auto& s : discover_providers(config, host))
    if (s.id == id) return s;
  FAIL("missing provider status: ", std::string(id));
  return {};
}

ProviderStatus make_status(const ProviderConfig& p, ProviderProblem problem,
                           std::string reason = {}, fs::path exe = {}) {
  ProviderStatus s;
  s.id = p.id;
  s.label = p.label;
  s.available = (problem == ProviderProblem::none);
  s.problem = problem;
  s.reason = std::move(reason);
  s.exe = std::move(exe);
  return s;
}

bool wait_done(SetupCheck& check, std::chrono::milliseconds limit = 15s) {
  const auto end = Clock::now() + limit;
  while (Clock::now() < end) {
    check.poll();
    if (!check.running()) return true;
    std::this_thread::sleep_for(5ms);
  }
  check.poll();
  return !check.running();
}

std::vector<json> read_logs(const fs::path& dir, std::size_t wanted,
                            std::chrono::milliseconds limit = 10s) {
  std::vector<json> out;
  const auto end = Clock::now() + limit;
  for (;; std::this_thread::sleep_for(10ms)) {
    out.clear();
    bool pending = false;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
      if (entry.path().extension() != ".json") continue;
      std::ifstream in(entry.path(), std::ios::binary);
      if (!in.is_open()) {
        pending = true;
        continue;
      }
      const json doc = json::parse(in, nullptr, false);
      if (!doc.is_object()) {
        pending = true;
        continue;
      }
      out.push_back(doc);
    }
    if (!pending && out.size() >= wanted) return out;
    if (Clock::now() >= end) return out;
  }
}

bool item_contains(const SetupItem& item, std::string_view needle) {
  if (contains(item.id, needle) || contains(item.label, needle) ||
      contains(item.detail, needle) || contains(item.url, needle)) {
    return true;
  }
  for (const auto& step : item.steps) {
    if (contains(step.text, needle) || contains(step.command, needle)) return true;
  }
  return false;
}

// Ensures no spawned fake survives if a test assertion fails early.
struct PidGuard {
  std::vector<unsigned long> pids;
  ~PidGuard() {
    for (const unsigned long pid : pids) {
      if (nexus_test::process_alive(pid)) nexus_test::kill_process(pid);
    }
  }
};

}  // namespace

// ---- Platform detection --------------------------------------------------------------

TEST_CASE("this_system matches the compiled platform") {
#ifdef _WIN32
  CHECK(this_system() == SetupSystem::windows);
#elif defined(__APPLE__)
  CHECK(this_system() == SetupSystem::macos);
#else
  CHECK(this_system() == SetupSystem::linux);
#endif
}

// ---- ProviderProblem -----------------------------------------------------------------

TEST_CASE("discover_providers sets ProviderProblem for every reason") {
  CHECK(ProviderStatus{}.problem == ProviderProblem::none);

  SUBCASE("off when disabled, even when exe or settings are also broken") {
    Machine m;
    Config cfg = Config::defaults();
    cfg.providers[0].enabled = false;
    cfg.providers[0].exe = nexus_test::absolute_text("no/such/claude");
    const auto s = status_of(cfg, m.host, "claude");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::off);
    CHECK(s.reason == "Disabled in settings");
  }

  SUBCASE("program_missing when auto-discovery finds nothing") {
    Machine m;
    const Config cfg = Config::defaults();
    for (const char* id : {"claude", "codex", "gemini", "deepseek"}) {
      CAPTURE(id);
      const auto s = status_of(cfg, m.host, id);
      CHECK_FALSE(s.available);
      CHECK(s.problem == ProviderProblem::program_missing);
      CHECK_FALSE(s.reason.empty());
    }
  }

  SUBCASE("program_missing when configured exe does not exist or cannot be started") {
    Machine m;
    Config cfg;
    ProviderConfig missing = default_provider("claude");
    missing.exe = path_to_utf8(m.root / "nope" / nexus_test::program_filename("claude"));
    cfg.providers = {missing};
    auto s = status_of(cfg, m.host, "claude");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::program_missing);
    CHECK(s.reason == "Executable not found: " + missing.exe);

    const fs::path bad = m.root / "claude.cmd";
    write_file(bad, "@exit /b 0\n");
    nexus_test::set_file_mode(bad, 0644);
    cfg.providers[0].exe = path_to_utf8(bad);
    s = status_of(cfg, m.host, "claude");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::program_missing);
#ifdef _WIN32
    CHECK(s.reason == "Only .exe files can be started");
#else
    CHECK(s.reason == "This file cannot be started: " + cfg.providers[0].exe);
#endif
  }

  SUBCASE("key_missing when program is found but key variable has no value") {
    Machine m;
    const fs::path bin = m.root / "bin";
    write_program(bin / nexus_test::program_filename("claude"));
    set_path_env(m.host, bin);

    const Config cfg = Config::defaults();
    auto s = status_of(cfg, m.host, "deepseek");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::key_missing);
    CHECK(s.reason == "No API key: set DEEPSEEK_API_KEY");

    m.host.vars["DEEPSEEK_API_KEY"] = "";
    s = status_of(cfg, m.host, "deepseek");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::key_missing);
    CHECK(s.reason == "No API key: set DEEPSEEK_API_KEY");
  }

  SUBCASE("settings for every configuration error") {
    Machine m;
    const fs::path bin = m.root / "bin";
    for (const char* name : {"claude", "codex", "agy"})
      write_program(bin / nexus_test::program_filename(name));
    set_path_env(m.host, bin);
    m.host.vars["DEEPSEEK_API_KEY"] = "key-value-1234";

    ProviderConfig no_url;
    no_url.id = "custom_no_url";
    no_url.label = "Custom";

    ProviderConfig no_key_var = default_provider("deepseek");
    no_key_var.id = "custom_no_key";
    no_key_var.api_key_env.clear();

    ProviderConfig codex_with_url = default_provider("codex");
    codex_with_url.base_url = "https://example.invalid";

    ProviderConfig gemini_with_key = default_provider("gemini");
    gemini_with_key.api_key_env = "DEEPSEEK_API_KEY";

    ProviderConfig bad_id = default_provider("deepseek");
    bad_id.id = "a/b";

    Config cfg;
    cfg.providers = {no_url, no_key_var, codex_with_url, gemini_with_key, bad_id};
    const auto statuses = discover_providers(cfg, m.host);
    REQUIRE(statuses.size() == cfg.providers.size());
    for (const auto& s : statuses) {
      CAPTURE(s.id);
      CAPTURE(s.reason);
      CHECK_FALSE(s.available);
      CHECK(s.problem == ProviderProblem::settings);
      CHECK_FALSE(s.reason.empty());
    }
  }

  SUBCASE("none when available") {
    Machine m;
    const fs::path bin = m.root / "bin";
    for (const char* name : {"claude", "codex", "agy"})
      write_program(bin / nexus_test::program_filename(name));
    set_path_env(m.host, bin);
    m.host.vars["DEEPSEEK_API_KEY"] = "key-value-1234";

    const Config cfg = Config::defaults();
    for (const auto& s : discover_providers(cfg, m.host)) {
      CAPTURE(s.id);
      CHECK(s.available);
      CHECK(s.problem == ProviderProblem::none);
      CHECK(s.reason.empty());
    }
  }
}

// ---- New Windows discovery places ----------------------------------------------------

#ifdef _WIN32
// Windows-only: <home>/.local/bin/claude.exe and <local_app_data>/Programs/OpenAI/Codex/bin/codex.exe.
TEST_CASE("Windows discovery finds the two new places, and every present place still wins") {
  SUBCASE("Claude in <home>/.local/bin/claude.exe") {
    Machine m;
    m.host.vars["DEEPSEEK_API_KEY"] = "key-value-1234";
    Config cfg = Config::defaults();

    const fs::path local_bin = m.host.home / ".local" / "bin" / "claude.exe";
    write_program(local_bin);

    auto s = status_of(cfg, m.host, "claude");
    CHECK(s.available);
    CHECK(s.problem == ProviderProblem::none);
    CHECK((s.exe == local_bin));

    // DeepSeek shares Claude CLI discovery.
    const auto ds = status_of(cfg, m.host, "deepseek");
    CHECK(ds.available);
    CHECK(ds.problem == ProviderProblem::none);
    CHECK((ds.exe == local_bin));

    // VS Code extension beats <home>/.local/bin/claude.exe.
    const fs::path ext = m.host.home / ".vscode" / "extensions" /
                         "anthropic.claude-code-2.1.10-win32-x64" / "resources" /
                         "native-binary" / "claude.exe";
    write_program(ext);
    s = status_of(cfg, m.host, "claude");
    CHECK(s.available);
    CHECK((s.exe == ext));

    // PATH beats VS Code extension and .local/bin.
    const fs::path on_path = m.root / "pathbin" / "claude.exe";
    write_program(on_path);
    set_path_env(m.host, m.root / "pathbin");
    s = status_of(cfg, m.host, "claude");
    CHECK(s.available);
    CHECK((s.exe == on_path));

    // Configured exe beats everything.
    const fs::path explicit_exe = m.root / "explicit" / "claude.exe";
    write_program(explicit_exe);
    cfg.providers[0].exe = path_to_utf8(explicit_exe);
    s = status_of(cfg, m.host, "claude");
    CHECK(s.available);
    CHECK((s.exe == explicit_exe));

    // A missing configured exe does not fall back to .local/bin.
    cfg.providers[0].exe = path_to_utf8(m.root / "explicit" / "missing.exe");
    s = status_of(cfg, m.host, "claude");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::program_missing);
  }

  SUBCASE("Codex in <local_app_data>/Programs/OpenAI/Codex/bin/codex.exe") {
    Machine m;
    Config cfg = Config::defaults();

    const fs::path programs_bin =
        m.host.local_app_data / "Programs" / "OpenAI" / "Codex" / "bin" / "codex.exe";
    write_program(programs_bin);

    auto s = status_of(cfg, m.host, "codex");
    CHECK(s.available);
    CHECK(s.problem == ProviderProblem::none);
    CHECK((s.exe == programs_bin));

    // Present <local_app_data>/OpenAI/Codex/bin/*/codex.exe beats Programs/OpenAI/Codex/bin.
    const fs::path old_local =
        m.host.local_app_data / "OpenAI" / "Codex" / "bin" / "v1" / "codex.exe";
    write_program(old_local);
    s = status_of(cfg, m.host, "codex");
    CHECK(s.available);
    CHECK((s.exe == old_local));

    // VS Code extension beats both local app data places.
    const fs::path ext = m.host.home / ".vscode" / "extensions" /
                         "openai.chatgpt-26.1.1-win32-x64" / "bin" / "windows-x86_64" /
                         "codex.exe";
    write_program(ext);
    s = status_of(cfg, m.host, "codex");
    CHECK(s.available);
    CHECK((s.exe == ext));

    // PATH beats VS Code extension and local app data places.
    const fs::path on_path = m.root / "pathbin" / "codex.exe";
    write_program(on_path);
    set_path_env(m.host, m.root / "pathbin");
    s = status_of(cfg, m.host, "codex");
    CHECK(s.available);
    CHECK((s.exe == on_path));

    // Configured exe beats everything.
    const fs::path explicit_exe = m.root / "explicit" / "codex.exe";
    write_program(explicit_exe);
    cfg.providers[1].exe = path_to_utf8(explicit_exe);
    s = status_of(cfg, m.host, "codex");
    CHECK(s.available);
    CHECK((s.exe == explicit_exe));

    // A missing configured exe does not fall back.
    cfg.providers[1].exe = path_to_utf8(m.root / "explicit" / "missing.exe");
    s = status_of(cfg, m.host, "codex");
    CHECK_FALSE(s.available);
    CHECK(s.problem == ProviderProblem::program_missing);
  }
}
#endif

// ---- sign_in_arguments ---------------------------------------------------------------

TEST_CASE("sign_in_arguments returns each CLI's status command and empty for key providers") {
  using Args = std::vector<std::string>;

  CHECK(sign_in_arguments(default_provider("claude")) == Args{"auth", "status"});
  CHECK(sign_in_arguments(default_provider("codex")) == Args{"login", "status"});
  CHECK(sign_in_arguments(default_provider("gemini")) == Args{"login", "--status"});
  CHECK(sign_in_arguments(default_provider("deepseek")).empty());

  ProviderConfig custom;
  custom.id = "custom";
  custom.label = "Custom";
  custom.kind = CliKind::claude;
  custom.api_key_env = "CUSTOM_API_KEY";
  custom.base_url = "https://api.example.invalid";
  CHECK(sign_in_arguments(custom).empty());

  ProviderConfig claude_with_key = default_provider("claude");
  claude_with_key.api_key_env = "SOME_KEY";
  CHECK(sign_in_arguments(claude_with_key).empty());
}

// ---- read_sign_in --------------------------------------------------------------------

TEST_CASE("read_sign_in maps exited 0/1/2 and every other exit reason") {
  using Reason = ProcessExit::Reason;
  auto make_exit = [](Reason reason, int code) {
    ProcessExit e;
    e.reason = reason;
    e.code = code;
    return e;
  };

  CHECK(read_sign_in(make_exit(Reason::exited, 0)) == SignIn::yes);
  CHECK(read_sign_in(make_exit(Reason::exited, 1)) == SignIn::no);
  CHECK(read_sign_in(make_exit(Reason::exited, 2)) == SignIn::unknown);
  CHECK(read_sign_in(make_exit(Reason::exited, -1)) == SignIn::unknown);
  CHECK(read_sign_in(make_exit(Reason::exited, 127)) == SignIn::unknown);

  for (const Reason reason : {Reason::start_failed, Reason::cancelled, Reason::idle_timeout,
                              Reason::total_timeout}) {
    for (const int code : {0, 1, 2}) {
      CAPTURE(code);
      CHECK(read_sign_in(make_exit(reason, code)) == SignIn::unknown);
    }
  }
}

// ---- provider_setup ------------------------------------------------------------------

TEST_CASE("provider_setup state precedence, details, empty steps and urls") {
  const ProviderConfig claude = default_provider("claude");
  const ProviderConfig codex = default_provider("codex");
  const ProviderConfig gemini = default_provider("gemini");
  const ProviderConfig deepseek = default_provider("deepseek");

  ProviderConfig custom_key = deepseek;
  custom_key.id = "custom_key";
  custom_key.label = "Custom Key";
  custom_key.api_key_env = "CUSTOM_API_KEY";

  SUBCASE("state order: problem beats sign-in, then no, checking, unknown, yes") {
    const auto off = provider_setup(
        claude, make_status(claude, ProviderProblem::off, "Disabled in settings"), SignIn::no,
        true, SetupSystem::windows);
    CHECK(off.id == "claude");
    CHECK(off.label == "Claude");
    CHECK(off.state == SetupState::off);
    CHECK(off.detail == "Turned off");
    CHECK(off.steps.empty());

    const auto missing = provider_setup(
        claude, make_status(claude, ProviderProblem::program_missing, "Claude CLI not found"),
        SignIn::no, true, SetupSystem::windows);
    CHECK(missing.state == SetupState::not_installed);
    CHECK(missing.detail == "Claude CLI not found");
    CHECK(missing.steps.size() == 2);

    const auto no_key = provider_setup(
        deepseek,
        make_status(deepseek, ProviderProblem::key_missing, "No API key: set DEEPSEEK_API_KEY"),
        SignIn::no, true, SetupSystem::windows);
    CHECK(no_key.state == SetupState::no_key);
    CHECK(no_key.detail == "No API key: set DEEPSEEK_API_KEY");
    CHECK(no_key.steps.size() == 1);

    const auto bad = provider_setup(
        codex,
        make_status(codex, ProviderProblem::settings,
                    "Codex providers cannot use base_url or api_key_env"),
        SignIn::checking, true, SetupSystem::windows);
    CHECK(bad.state == SetupState::problem);
    CHECK(bad.detail == "Codex providers cannot use base_url or api_key_env");
    REQUIRE(bad.steps.size() == 1);
    CHECK(bad.steps[0].text == "Open Settings and correct this provider.");
    CHECK(bad.steps[0].command.empty());

    const ProviderStatus ok_claude =
        make_status(claude, ProviderProblem::none, "", path_from_utf8("/usr/bin/claude"));

    const auto signed_out =
        provider_setup(claude, ok_claude, SignIn::no, true, SetupSystem::linux);
    CHECK(signed_out.state == SetupState::signed_out);
    CHECK(signed_out.detail == "Installed, but not signed in");
    CHECK(signed_out.steps.size() == 1);

    const auto checking =
        provider_setup(claude, ok_claude, SignIn::checking, true, SetupSystem::linux);
    CHECK(checking.state == SetupState::checking);
    CHECK_FALSE(contains(checking.detail, "\n"));
    CHECK(checking.steps.empty());

    const auto ready = provider_setup(claude, ok_claude, SignIn::yes, true, SetupSystem::linux);
    CHECK(ready.state == SetupState::ready);
    CHECK(ready.detail == "Ready");
    CHECK(ready.steps.empty());

    const auto unknown =
        provider_setup(claude, ok_claude, SignIn::unknown, true, SetupSystem::linux);
    CHECK(unknown.state == SetupState::ready);
    CHECK(unknown.detail == "Found. Could not check the sign-in.");
    CHECK(unknown.steps.empty());
  }

  SUBCASE("official help urls per provider") {
    const auto url_of = [](const ProviderConfig& p) {
      return provider_setup(p, make_status(p, ProviderProblem::program_missing, "missing"),
                            SignIn::unknown, true, SetupSystem::windows)
          .url;
    };
    CHECK(url_of(claude) == "https://code.claude.com/docs/en/setup");
    CHECK(url_of(codex) == "https://developers.openai.com/codex/cli");
    CHECK(url_of(gemini) == "https://antigravity.google/docs");
    CHECK(url_of(deepseek) == "https://platform.deepseek.com/api_keys");
    CHECK(url_of(custom_key).empty());
  }
}

TEST_CASE("provider_setup install and key steps per system") {
  const ProviderConfig claude = default_provider("claude");
  const ProviderConfig codex = default_provider("codex");
  const ProviderConfig gemini = default_provider("gemini");
  const ProviderConfig deepseek = default_provider("deepseek");

  ProviderConfig custom = deepseek;
  custom.id = "my_service";
  custom.label = "My Service";
  custom.api_key_env = "MY_SERVICE_KEY";

  const auto missing = [](const ProviderConfig& p, SetupSystem sys) {
    return provider_setup(p, make_status(p, ProviderProblem::program_missing, "not found"),
                          SignIn::unknown, false, sys);
  };
  const auto no_key = [](const ProviderConfig& p, SetupSystem sys) {
    return provider_setup(
        p, make_status(p, ProviderProblem::key_missing, "No API key: set " + p.api_key_env),
        SignIn::unknown, true, sys);
  };

  SUBCASE("Windows PowerShell commands and npm note") {
    const auto c = missing(claude, SetupSystem::windows);
    REQUIRE(c.steps.size() == 2);
    CHECK(c.steps[0].command == "irm https://claude.ai/install.ps1 | iex");
    CHECK(contains_icase(c.steps[0].text, "npm"));
    CHECK(c.steps[1].command == "claude auth login");
    CHECK_FALSE(c.steps[1].text.empty());

    const auto x = missing(codex, SetupSystem::windows);
    REQUIRE(x.steps.size() == 2);
    CHECK(x.steps[0].command == "irm https://chatgpt.com/codex/install.ps1 | iex");
    CHECK(contains_icase(x.steps[0].text, "npm"));
    CHECK(x.steps[1].command == "codex login");

    const auto g = missing(gemini, SetupSystem::windows);
    REQUIRE(g.steps.size() == 2);
    CHECK(g.steps[0].command == "irm https://antigravity.google/cli/install.ps1 | iex");
    CHECK_FALSE(contains_icase(g.steps[0].text, "npm"));
    CHECK(g.steps[1].command == "agy login");

    const auto d = missing(deepseek, SetupSystem::windows);
    REQUIRE(d.steps.size() == 2);
    CHECK(d.steps[0].command == "irm https://claude.ai/install.ps1 | iex");
    CHECK(contains_icase(d.steps[0].text, "npm"));
    CHECK(d.steps[1].command == R"(setx DEEPSEEK_API_KEY "paste-your-key-here")");
    CHECK_FALSE(d.steps[1].text.empty());

    const auto dk = no_key(deepseek, SetupSystem::windows);
    REQUIRE(dk.steps.size() == 1);
    CHECK(dk.steps[0].command == R"(setx DEEPSEEK_API_KEY "paste-your-key-here")");
    CHECK_FALSE(dk.steps[0].text.empty());

    const auto ck = no_key(custom, SetupSystem::windows);
    REQUIRE(ck.steps.size() == 1);
    CHECK(ck.steps[0].command == R"(setx MY_SERVICE_KEY "paste-your-key-here")");
  }

  SUBCASE("macOS and Linux install commands and key steps") {
    for (const SetupSystem sys : {SetupSystem::macos, SetupSystem::linux}) {
      CAPTURE(sys);
      const auto c = missing(claude, sys);
      REQUIRE(c.steps.size() == 2);
      CHECK(c.steps[0].command == "curl -fsSL https://claude.ai/install.sh | bash");
      CHECK_FALSE(contains_icase(c.steps[0].text, "npm"));
      CHECK(c.steps[1].command == "claude auth login");

      const auto x = missing(codex, sys);
      REQUIRE(x.steps.size() == 2);
      CHECK(x.steps[0].command == "curl -fsSL https://chatgpt.com/codex/install.sh | sh");
      CHECK_FALSE(contains_icase(x.steps[0].text, "npm"));
      CHECK(x.steps[1].command == "codex login");

      const auto g = missing(gemini, sys);
      REQUIRE(g.steps.size() == 2);
      CHECK(g.steps[0].command == "curl -fsSL https://antigravity.google/cli/install.sh | bash");
      CHECK(g.steps[1].command == "agy login");
    }

    const auto d_mac = missing(deepseek, SetupSystem::macos);
    REQUIRE(d_mac.steps.size() == 2);
    CHECK(d_mac.steps[0].command == "curl -fsSL https://claude.ai/install.sh | bash");
    CHECK(d_mac.steps[1].command == R"(launchctl setenv DEEPSEEK_API_KEY "paste-your-key-here")");

    const auto dk_mac = no_key(custom, SetupSystem::macos);
    REQUIRE(dk_mac.steps.size() == 1);
    CHECK(dk_mac.steps[0].command == R"(launchctl setenv MY_SERVICE_KEY "paste-your-key-here")");
    CHECK(contains_icase(dk_mac.steps[0].text, "restart"));

    const auto d_linux = missing(deepseek, SetupSystem::linux);
    REQUIRE(d_linux.steps.size() == 2);
    CHECK(d_linux.steps[0].command == "curl -fsSL https://claude.ai/install.sh | bash");
    CHECK(d_linux.steps[1].command == "DEEPSEEK_API_KEY=paste-your-key-here");
    CHECK(contains(d_linux.steps[1].text, "~/.config/environment.d/nexus.conf"));

    const auto dk_linux = no_key(custom, SetupSystem::linux);
    REQUIRE(dk_linux.steps.size() == 1);
    CHECK(dk_linux.steps[0].command == "MY_SERVICE_KEY=paste-your-key-here");
    CHECK(contains(dk_linux.steps[0].text, "~/.config/environment.d/nexus.conf"));
  }
}

TEST_CASE("provider_setup signed_out commands and quoting of awkward paths") {
  const ProviderConfig claude = default_provider("claude");
  const ProviderConfig codex = default_provider("codex");
  const ProviderConfig gemini = default_provider("gemini");

  const auto command_for = [](const ProviderConfig& p, const std::string& exe, bool on_path,
                              SetupSystem sys) {
    const auto item = provider_setup(
        p, make_status(p, ProviderProblem::none, "", path_from_utf8(exe)), SignIn::no, on_path,
        sys);
    CHECK(item.state == SetupState::signed_out);
    CHECK(item.detail == "Installed, but not signed in");
    REQUIRE(item.steps.size() == 1);
    CHECK_FALSE(item.steps[0].text.empty());
    return item.steps[0].command;
  };

  SUBCASE("on_path uses bare commands on every system") {
    for (const SetupSystem sys : {SetupSystem::windows, SetupSystem::macos, SetupSystem::linux}) {
      CAPTURE(sys);
      CHECK(command_for(claude, "/any/claude", true, sys) == "claude auth login");
      CHECK(command_for(codex, "/any/codex", true, sys) == "codex login");
      CHECK(command_for(gemini, "/any/agy", true, sys) == "agy login");
    }
  }

  SUBCASE("Windows PowerShell quoting escapes backtick, dollar and double quote") {
    CHECK(command_for(claude, R"(C:\Users\me\.local\bin\claude.exe)", false,
                      SetupSystem::windows) ==
          R"(& "C:\Users\me\.local\bin\claude.exe" auth login)");
    CHECK(command_for(codex, R"(C:\Program Files\OpenAI\codex.exe)", false,
                      SetupSystem::windows) ==
          R"(& "C:\Program Files\OpenAI\codex.exe" login)");
    CHECK(command_for(gemini, R"(C:\Tools\agy.exe)", false, SetupSystem::windows) ==
          R"(& "C:\Tools\agy.exe" login)");

    CHECK(command_for(codex, R"(C:\Users\$user\codex.exe)", false, SetupSystem::windows) ==
          R"(& "C:\Users\`$user\codex.exe" login)");
    CHECK(command_for(claude, "C:\\a`b\\claude.exe", false, SetupSystem::windows) ==
          "& \"C:\\a``b\\claude.exe\" auth login");
    CHECK(command_for(gemini, R"(C:\a"b\agy.exe)", false, SetupSystem::windows) ==
          R"(& "C:\a`"b\agy.exe" login)");
    CHECK(command_for(codex, "C:\\$`\"\\codex.exe", false, SetupSystem::windows) ==
          "& \"C:\\`$```\"\\codex.exe\" login");
    // Single quotes need no escaping inside PowerShell double quotes.
    CHECK(command_for(codex, R"(C:\Users\O'Brien\codex.exe)", false, SetupSystem::windows) ==
          R"(& "C:\Users\O'Brien\codex.exe" login)");
  }

  SUBCASE("POSIX quoting uses double quotes for safe paths and single quotes for awkward ones") {
    for (const SetupSystem sys : {SetupSystem::macos, SetupSystem::linux}) {
      CAPTURE(sys);
      // Safe characters: letters, digits, space, /, ., _, -
      CHECK(command_for(codex, "/usr/local/bin/codex", false, sys) ==
            R"("/usr/local/bin/codex" login)");
      CHECK(command_for(claude, "/Users/Jane Doe/.local/bin/claude_2-beta.1", false, sys) ==
            R"("/Users/Jane Doe/.local/bin/claude_2-beta.1" auth login)");
      CHECK(command_for(gemini, "/opt/agy/bin/agy", false, sys) == R"("/opt/agy/bin/agy" login)");

      // Awkward characters switch to single quotes, with ' written as '\''.
      CHECK(command_for(codex, "/home/$USER/codex", false, sys) == "'/home/$USER/codex' login");
      CHECK(command_for(claude, "/home/`id`/claude", false, sys) ==
            "'/home/`id`/claude' auth login");
      CHECK(command_for(gemini, R"(/home/a"b/agy)", false, sys) == R"('/home/a"b/agy' login)");
      CHECK(command_for(codex, R"(/home/a\b/codex)", false, sys) == R"('/home/a\b/codex' login)");
      CHECK(command_for(codex, "/home/tools (1)/codex", false, sys) ==
            "'/home/tools (1)/codex' login");
      CHECK(command_for(codex, "/home/a;b/codex", false, sys) == "'/home/a;b/codex' login");
      CHECK(command_for(codex, "/Users/O'Brien/bin/codex", false, sys) ==
            R"('/Users/O'\''Brien/bin/codex' login)");
      CHECK(command_for(claude, "/Users/O'Brien/$bin/claude", false, sys) ==
            R"('/Users/O'\''Brien/$bin/claude' auth login)");
    }
  }
}

// ---- git_setup -----------------------------------------------------------------------

TEST_CASE("git_setup covers found and missing on every system") {
  for (const SetupSystem sys : {SetupSystem::windows, SetupSystem::macos, SetupSystem::linux}) {
    CAPTURE(sys);
    const SetupItem found = git_setup(true, sys);
    CHECK(found.id == "git");
    CHECK(found.label == "Git");
    CHECK(found.state == SetupState::ready);
    CHECK(found.detail == "Ready");
    CHECK(found.steps.empty());
    CHECK(found.url == "https://git-scm.com/downloads");

    const SetupItem missing = git_setup(false, sys);
    CHECK(missing.id == "git");
    CHECK(missing.label == "Git");
    CHECK(missing.state == SetupState::not_installed);
    CHECK(missing.detail == "Optional. Needed for the Source Control panel.");
    CHECK(missing.url == "https://git-scm.com/downloads");
    REQUIRE(missing.steps.size() == 1);
    CHECK_FALSE(missing.steps[0].text.empty());
    if (sys == SetupSystem::windows) {
      CHECK(missing.steps[0].command == "winget install --id Git.Git -e");
    } else if (sys == SetupSystem::macos) {
      CHECK(missing.steps[0].command == "xcode-select --install");
    } else {
      CHECK(missing.steps[0].command.empty());
    }
  }
}

// ---- setup_lead ----------------------------------------------------------------------

TEST_CASE("setup_lead picks wanted if ready, else first ready without key, else first ready, else wanted") {
  const std::vector<ProviderConfig> providers = Config::defaults().providers;
  const auto item = [](std::string id, SetupState state) {
    SetupItem out;
    out.id = std::move(id);
    out.label = out.id;
    out.state = state;
    return out;
  };

  SUBCASE("wanted is ready, even when it uses a key") {
    const std::vector<SetupItem> items = {
        item("claude", SetupState::ready),
        item("codex", SetupState::ready),
        item("gemini", SetupState::not_installed),
        item("deepseek", SetupState::ready),
    };
    CHECK(setup_lead(items, providers, "claude") == "claude");
    CHECK(setup_lead(items, providers, "codex") == "codex");
    CHECK(setup_lead(items, providers, "deepseek") == "deepseek");
  }

  SUBCASE("wanted is not ready: prefers first ready provider without a key over an earlier ready key provider") {
    const std::vector<SetupItem> items = {
        item("deepseek", SetupState::ready),
        item("claude", SetupState::signed_out),
        item("codex", SetupState::ready),
        item("gemini", SetupState::ready),
    };
    CHECK(setup_lead(items, providers, "claude") == "codex");
    CHECK(setup_lead(items, providers, "unknown") == "codex");
  }

  SUBCASE("only key providers are ready: picks the first ready one") {
    std::vector<ProviderConfig> custom_providers = providers;
    ProviderConfig other_key = default_provider("deepseek");
    other_key.id = "other_key";
    other_key.api_key_env = "OTHER_KEY";
    custom_providers.push_back(other_key);

    const std::vector<SetupItem> items = {
        item("claude", SetupState::not_installed),
        item("codex", SetupState::off),
        item("gemini", SetupState::problem),
        item("deepseek", SetupState::ready),
        item("other_key", SetupState::ready),
    };
    CHECK(setup_lead(items, custom_providers, "claude") == "deepseek");
  }

  SUBCASE("nothing is ready or lists are empty: keeps wanted") {
    const std::vector<SetupItem> items = {
        item("claude", SetupState::checking),
        item("codex", SetupState::signed_out),
        item("gemini", SetupState::not_installed),
        item("deepseek", SetupState::no_key),
    };
    CHECK(setup_lead(items, providers, "claude") == "claude");
    CHECK(setup_lead({}, providers, "codex") == "codex");
    CHECK(setup_lead({}, {}, "gemini") == "gemini");
  }
}

// ---- SetupCheck ----------------------------------------------------------------------

TEST_CASE("SetupCheck runs fakes for signed in, signed out, odd exit, keeps order and hides output") {
  SetupCheck fresh;
  CHECK_FALSE(fresh.running());
  CHECK(fresh.providers().empty());
  fresh.poll();

  Machine m;
  const std::string fake_exe = path_to_utf8(nexus_test::fake_program("fake_setup_cli"));
  const std::string secret_email = "alice.private.7391@example.invalid";

  m.host.vars["NEXUS_FAKE_SETUP_LOG"] = path_to_utf8(m.log);
  m.host.vars["NEXUS_FAKE_SETUP_EMAIL"] = secret_email;
  m.host.vars["NEXUS_FAKE_SETUP_CLAUDE"] = "yes";
  m.host.vars["NEXUS_FAKE_SETUP_CODEX"] = "no";
  m.host.vars["NEXUS_FAKE_SETUP_AGY"] = "odd";
  m.host.vars["DEEPSEEK_API_KEY"] = "fake-deepseek-key";

  // Custom order: deepseek, gemini, codex, claude, plus a disabled provider.
  ProviderConfig ds = default_provider("deepseek");
  ds.exe = fake_exe;
  ProviderConfig gemini = default_provider("gemini");
  gemini.exe = fake_exe;
  ProviderConfig codex = default_provider("codex");
  codex.exe = fake_exe;
  ProviderConfig claude = default_provider("claude");
  claude.exe = fake_exe;
  ProviderConfig off = default_provider("claude");
  off.id = "disabled_one";
  off.label = "Disabled One";
  off.enabled = false;
  off.exe = fake_exe;

  Config cfg;
  cfg.providers = {ds, gemini, codex, claude, off};

  SetupCheck check;
  check.start(cfg, m.host);
  REQUIRE(wait_done(check));

  const auto& items = check.providers();
  REQUIRE(items.size() == 5);
  CHECK(items[0].id == "deepseek");
  CHECK(items[1].id == "gemini");
  CHECK(items[2].id == "codex");
  CHECK(items[3].id == "claude");
  CHECK(items[4].id == "disabled_one");

  CHECK(items[0].state == SetupState::ready);
  CHECK(items[0].detail == "Ready");
  CHECK(items[0].steps.empty());

  CHECK(items[1].state == SetupState::ready);
  CHECK(items[1].detail == "Found. Could not check the sign-in.");
  CHECK(items[1].steps.empty());

  CHECK(items[2].state == SetupState::signed_out);
  CHECK(items[2].detail == "Installed, but not signed in");
  REQUIRE(items[2].steps.size() == 1);
  CHECK_FALSE(items[2].steps[0].command.empty());

  CHECK(items[3].state == SetupState::ready);
  CHECK(items[3].detail == "Ready");
  CHECK(items[3].steps.empty());

  CHECK(items[4].state == SetupState::off);
  CHECK(items[4].detail == "Turned off");
  CHECK(items[4].steps.empty());

  // No git on PATH -> missing.
  CHECK(check.git().id == "git");
  CHECK(check.git().state == SetupState::not_installed);
  CHECK(check.git().detail == "Optional. Needed for the Source Control panel.");

  // Exactly the three sign-in checks ran, each with a valid cwd and expected args.
  const auto logs = read_logs(m.log, 3, 2s);
  REQUIRE(logs.size() == 3);
  std::vector<std::vector<std::string>> seen_args;
  for (const auto& entry : logs) {
    const fs::path cwd = path_from_utf8(entry.at("cwd").get<std::string>());
    std::error_code ec;
    CHECK(fs::is_directory(cwd, ec));
    seen_args.push_back(entry.at("args").get<std::vector<std::string>>());
  }
  std::sort(seen_args.begin(), seen_args.end());
  const std::vector<std::vector<std::string>> expected_args = {
      {"auth", "status"}, {"login", "--status"}, {"login", "status"}};
  CHECK(seen_args == expected_args);

  // Email printed by the fake must not appear in any item or under the data folder.
  for (const auto& item : items) {
    CAPTURE(item.id);
    CHECK_FALSE(item_contains(item, secret_email));
    CHECK_FALSE(item_contains(item, "alice.private.7391"));
  }
  CHECK_FALSE(item_contains(check.git(), secret_email));
  CHECK_FALSE(item_contains(check.git(), "alice.private.7391"));
  std::error_code ec;
  if (fs::exists(data_dir(m.host), ec)) {
    for (const auto& entry : fs::recursive_directory_iterator(data_dir(m.host), ec)) {
      if (!entry.is_regular_file(ec)) continue;
      CHECK_FALSE(contains(read_file(entry.path()), "alice.private.7391"));
    }
  }
}

TEST_CASE("SetupCheck start() returns at once with checking items and uses HostEnv::reload") {
  Machine m;
  const fs::path git_bin = m.root / "gitbin";
  write_program(git_bin / nexus_test::program_filename("git"));

  HostEnv reloaded = m.host;
  set_path_env(reloaded, git_bin);
  reloaded.vars["DEEPSEEK_API_KEY"] = "reloaded-key";
  reloaded.vars["NEXUS_FAKE_SETUP_CLAUDE"] = "yes";

  std::atomic<bool> allow_reload{false};
  std::atomic<int> reload_calls{0};
  m.host.reload = [&] {
    reload_calls.fetch_add(1);
    const auto limit = Clock::now() + 5s;
    while (!allow_reload.load() && Clock::now() < limit) std::this_thread::sleep_for(5ms);
    return reloaded;
  };

  const std::string fake_exe = path_to_utf8(nexus_test::fake_program("fake_setup_cli"));
  ProviderConfig claude = default_provider("claude");
  claude.exe = fake_exe;
  ProviderConfig ds = default_provider("deepseek");
  ds.exe = fake_exe;

  Config cfg;
  cfg.providers = {claude, ds};

  SetupCheck check;
  struct GateRelease {
    std::atomic<bool>& flag;
    ~GateRelease() { flag.store(true); }
  } release{allow_reload};
  const auto t0 = Clock::now();
  check.start(cfg, m.host);
  const auto start_ms = ms_since(t0);

  // start() must not block on discovery/reload.
  CHECK(start_ms < 1000);
  CHECK(check.running());
  REQUIRE(check.providers().size() == 2);
  CHECK(check.providers()[0].id == "claude");
  CHECK(check.providers()[0].label == "Claude");
  CHECK(check.providers()[0].state == SetupState::checking);
  CHECK(check.providers()[0].steps.empty());
  CHECK(check.providers()[1].id == "deepseek");
  CHECK(check.providers()[1].label == "DeepSeek");
  CHECK(check.providers()[1].state == SetupState::checking);
  CHECK(check.providers()[1].steps.empty());
  CHECK(check.git().state == SetupState::checking);
  CHECK(check.git().steps.empty());

  allow_reload.store(true);
  REQUIRE(wait_done(check));

  CHECK(reload_calls.load() == 1);
  REQUIRE(check.providers().size() == 2);
  CHECK(check.providers()[0].state == SetupState::ready);
  CHECK(check.providers()[1].state == SetupState::ready);
  CHECK(check.git().state == SetupState::ready);
  CHECK(check.git().detail == "Ready");
}

TEST_CASE("SetupCheck second start() cancels an older hanging check and delivers the new result") {
  Machine m;
  const fs::path log1 = m.root / "log1";
  const fs::path log2 = m.root / "log2";
  fs::create_directories(log1);
  fs::create_directories(log2);
  const std::string fake_exe = path_to_utf8(nexus_test::fake_program("fake_setup_cli"));

  HostEnv host1 = m.host;
  host1.vars["NEXUS_FAKE_SETUP_LOG"] = path_to_utf8(log1);
  host1.vars["NEXUS_FAKE_SETUP_CLAUDE"] = "hang";

  ProviderConfig claude = default_provider("claude");
  claude.exe = fake_exe;
  ProviderConfig codex = default_provider("codex");
  codex.exe = fake_exe;

  Config cfg1;
  cfg1.providers = {claude};

  PidGuard guard;
  SetupCheck check;
  check.start(cfg1, host1);

  const auto first_logs = read_logs(log1, 1, 10s);
  REQUIRE(first_logs.size() == 1);
  const unsigned long old_pid = first_logs[0].at("pid").get<unsigned long>();
  guard.pids.push_back(old_pid);
  CHECK(check.running());
  CHECK(nexus_test::process_alive(old_pid));

  // Second start with a different provider list and fast outcomes.
  HostEnv host2 = m.host;
  host2.vars["NEXUS_FAKE_SETUP_LOG"] = path_to_utf8(log2);
  host2.vars["NEXUS_FAKE_SETUP_CODEX"] = "no";
  host2.vars["NEXUS_FAKE_SETUP_CLAUDE"] = "yes";

  Config cfg2;
  cfg2.providers = {codex, claude};

  const auto t0 = Clock::now();
  check.start(cfg2, host2);
  CHECK(ms_since(t0) < 5000);

  REQUIRE(wait_done(check));
  CHECK(nexus_test::wait_process_gone(old_pid, 3s));

  REQUIRE(check.providers().size() == 2);
  CHECK(check.providers()[0].id == "codex");
  CHECK(check.providers()[0].state == SetupState::signed_out);
  CHECK(check.providers()[1].id == "claude");
  CHECK(check.providers()[1].state == SetupState::ready);
}

TEST_CASE("SetupCheck destruction during a hanging check cancels promptly and leaves no child") {
  Machine m;
  const std::string fake_exe = path_to_utf8(nexus_test::fake_program("fake_setup_cli"));
  m.host.vars["NEXUS_FAKE_SETUP_LOG"] = path_to_utf8(m.log);
  m.host.vars["NEXUS_FAKE_SETUP_CLAUDE"] = "hang";
  m.host.vars["NEXUS_FAKE_SETUP_CODEX"] = "hang";

  ProviderConfig claude = default_provider("claude");
  claude.exe = fake_exe;
  ProviderConfig codex = default_provider("codex");
  codex.exe = fake_exe;

  Config cfg;
  cfg.providers = {claude, codex};

  PidGuard guard;
  Clock::time_point destroyed_at;
  {
    SetupCheck check;
    check.start(cfg, m.host);

    const auto logs = read_logs(m.log, 2, 10s);
    REQUIRE(logs.size() == 2);
    for (const auto& entry : logs) {
      const unsigned long pid = entry.at("pid").get<unsigned long>();
      guard.pids.push_back(pid);
      CHECK(nexus_test::process_alive(pid));
    }
    CHECK(check.running());
    destroyed_at = Clock::now();
  }
  const long long destroy_ms = ms_since(destroyed_at);
  CHECK(destroy_ms < 5000);
  for (const unsigned long pid : guard.pids) {
    CAPTURE(pid);
    CHECK(nexus_test::wait_process_gone(pid, 500ms));
  }
  CHECK(nexus_test::child_pids_named("fake_setup_cli").empty());
}
