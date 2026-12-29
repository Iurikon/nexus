// Done checks S1 to S3 of docs/design/nexus.md. Expected values come from
// nexus/config.h and the text below it in section 4. S4 to S8 need a Session.
// The host is always made up here: no real registry, environment or profile.
#include <doctest/doctest.h>

#include "platform_support.h"

#ifdef _WIN32
#include <share.h>
#endif

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <nexus/cli_runner.h>
#include <nexus/config.h>
#include <nexus/session.h>

#include "nexus_spec_constants.h"

using namespace nexus;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

const std::string kKeyText = "enter the name of an environment variable, not a key";

// A made-up machine with an empty "local app data" folder of its own.
struct Machine {
  fs::path root;
  HostEnv host;

  Machine() {
    static std::atomic<int> next{0};
    static const unsigned run = std::random_device{}();
    root = fs::temp_directory_path() /
           ("nexus_test_config_" + std::to_string(run) + "_" + std::to_string(++next));
    fs::create_directories(root / "local");
    host.home = root / "home";
    host.local_app_data = root / "local";
    host.registry = [](EnvScope, std::string_view) { return std::optional<std::string>(); };
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  // Section 4: <local_app_data>/Nexus/config.json
  fs::path folder() const { return root / "local" / "Nexus"; }
  fs::path file() const { return folder() / "config.json"; }
  fs::path bad_file() const { return folder() / "config.json.bad"; }

  void write(const std::string& text) const {
    fs::create_directories(folder());
    std::ofstream(file(), std::ios::binary) << text;
  }
};

std::string read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string show(const std::vector<ProviderConfig>& providers) {
  std::string out;
  for (const auto& p : providers) {
    out += "\n" + p.id + "|" + p.label + "|" + (p.kind == CliKind::codex ? "codex" : p.kind == CliKind::antigravity ? "antigravity" : "claude") +
           "|" + (p.enabled ? "on" : "off") + "|exe=" + p.exe + "|model=" + p.model +
           "|effort=" + p.effort + "|key=" + p.api_key_env + "|url=" + p.base_url +
           "|auto=" + std::to_string(p.auto_compact_tokens);
  }
  return out;
}

std::string show(const Config& c) {
  std::string out = "revision=" + std::to_string(c.revision) + " lead=" + c.lead +
                    " last_workspace=" + c.last_workspace +
                    " allow_shell=" + (c.allow_shell ? "yes" : "no") + " limits=";
  for (const int limit : {c.limits.max_parallel, c.limits.max_tasks, c.limits.max_reviews,
                          c.limits.max_questions, c.limits.idle_minutes, c.limits.turn_minutes}) {
    out += std::to_string(limit) + ",";
  }
  return out + show(c.providers);
}

const std::string kClaudeRow = "\nclaude|Claude|claude|on|exe=|model=" +
                               std::string(nexus_test::kClaudeModel) + "|effort=" +
                               nexus_test::kClaudeEffort + "|key=|url=|auto=" +
                               std::to_string(nexus_test::kClaudeAutoCompact);
const std::string kCodexRow = "\ncodex|Codex|codex|on|exe=|model=" +
                              std::string(nexus_test::kCodexModel) + "|effort=" +
                              nexus_test::kCodexEffort + "|key=|url=|auto=" +
                              std::to_string(nexus_test::kCodexAutoCompact);
const std::string kGeminiRow = "\ngemini|Gemini|antigravity|on|exe=|model=" +
                               std::string(nexus_test::kGeminiModel) + "|effort=" +
                               nexus_test::kGeminiEffort + "|key=|url=|auto=0";
const std::string kDeepSeekRow =
    "\ndeepseek|DeepSeek|claude|on|exe=|model=" + std::string(nexus_test::kDeepSeekModel) +
    "|effort=" + nexus_test::kDeepSeekEffort + "|key=DEEPSEEK_API_KEY"
    "|url=https://api.deepseek.com/anthropic|auto=" +
    std::to_string(nexus_test::kDeepSeekAutoCompact);
const std::string kDefaults =
    "revision=2 lead=claude last_workspace= allow_shell=no limits=4,8,3,3,15,60," + kClaudeRow +
    kCodexRow + kGeminiRow + kDeepSeekRow;

Config load_clean(const Machine& machine) {
  std::string error;
  const Config config = load_config(machine.host, error);
  CHECK(error == "");
  return config;
}

void save_clean(const Machine& machine, const Config& config) {
  std::string error;
  CHECK(save_config(machine.host, config, error));
  CHECK(error == "");
}

// The providers read from a file whose "providers" key holds this text.
std::string loaded_providers(const std::string& providers) {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"lead":"codex","providers":)" + providers + "}");
  const Config config = load_clean(machine);
  CHECK(config.lead == "codex");  // the file was read, these are not just the defaults
  return show(config.providers);
}

// The default settings with one other key variable for DeepSeek.
Config with_key_env(const std::string& name) {
  Config config = Config::defaults();
  REQUIRE(config.providers.size() == 4);
  config.providers[3].api_key_env = name;
  return config;
}

int files_holding(const fs::path& folder, const std::string& text) {
  int found = 0;
  for (const auto& entry : fs::recursive_directory_iterator(folder)) {
    if (entry.is_regular_file() && read(entry.path()).find(text) != std::string::npos) ++found;
  }
  return found;
}

}  // namespace

// ---- Paths ----------------------------------------------------------------------

TEST_CASE("S1 UTF-8 becomes a path and back") {
  const fs::path path = path_from_utf8("C:/rad/\xC4\x8D\xC5\xA1/\xF0\x9F\x99\x82.txt");
#ifdef _WIN32
  CHECK((path == fs::path(L"C:/rad/\x010D\x0161/\xD83D\xDE42.txt")));
  CHECK(path_to_utf8(fs::path(L"\x010D\x0161")) == "\xC4\x8D\xC5\xA1");
#else
  CHECK((path == fs::path(u8"C:/rad/\u010D\u0161/\U0001F642.txt")));
  CHECK(path_to_utf8(fs::path(u8"\u010D\u0161")) == "\xC4\x8D\xC5\xA1");
#endif
}

TEST_CASE("S1 the data folder is Nexus under the local app data") {
  Machine machine;
  CHECK((data_dir(machine.host) == machine.folder()));
}

// ---- S1 -------------------------------------------------------------------------

TEST_CASE("S1 the default settings") { CHECK(show(Config::defaults()) == kDefaults); }

TEST_CASE("S1 no file gives the defaults without an error") {
  Machine machine;
  CHECK(show(load_clean(machine)) == kDefaults);
}

TEST_CASE("S1 a broken file gives the defaults and an error, and is kept by the first save") {
  Machine machine;
  const std::string broken = "{\"schema\":1,\"lead\":\"codex\",";
  machine.write(broken);

  std::string error;
  Config config = load_config(machine.host, error);
  CHECK(show(config) == kDefaults);
  const std::string start = "Settings could not be read: ";
  CHECK(error.substr(0, start.size()) == start);
  CHECK(error.size() > start.size());
  CHECK(read(machine.file()) == broken);

  config.lead = "codex";
  save_clean(machine, config);
  CHECK(read(machine.bad_file()) == broken);
  CHECK(load_clean(machine).lead == "codex");

  config.lead = "deepseek";
  save_clean(machine, config);
  CHECK(read(machine.bad_file()) == broken);
  CHECK(load_clean(machine).lead == "deepseek");
}

TEST_CASE("S1 saved settings load equal, all fields changed") {
  Machine machine;
  Config config;
  config.lead = "two";
  config.last_workspace = "C:/rad/\xC4\x8D\xC5\xA1";
  config.allow_shell = true;
  config.limits = Limits{1, 16, 5, 0, 120, 480};
  ProviderConfig one;
  one.id = "one";
  one.label = "Prvi \xC5\xA1";
  one.enabled = false;
  one.exe = "C:/tools/claude.exe";
  one.model = "m-1";
  one.effort = "high";
  one.api_key_env = "_Key_1";
  one.base_url = "https://example.invalid/x";
  one.auto_compact_tokens = 100000;
  ProviderConfig two;
  two.id = "two";
  two.label = "Two";
  two.kind = CliKind::codex;
  config.providers = {one, two};

  save_clean(machine, config);
  CHECK(show(load_clean(machine)) ==
        "revision=2 lead=two last_workspace=C:/rad/\xC4\x8D\xC5\xA1 allow_shell=yes "
        "limits=1,16,5,0,120,480,"
        "\none|Prvi \xC5\xA1|claude|off|exe=C:/tools/claude.exe|model=m-1|effort=high|key=_Key_1"
        "|url=https://example.invalid/x|auto=100000"
        "\ntwo|Two|codex|on|exe=|model=|effort=|key=|url=|auto=0");
}

TEST_CASE("S1 a value emptied by the user stays empty after saving") {
  // Missing keys of a known id come from the table, so an empty one must be written.
  Machine machine;
  Config config = Config::defaults();
  REQUIRE(config.providers.size() == 4);
  config.providers[3].model = "";
  save_clean(machine, config);
  const Config loaded = load_clean(machine);
  REQUIRE(loaded.providers.size() == 4);
  CHECK(loaded.providers[3].model == "");
  CHECK(loaded.providers[3].api_key_env == "DEEPSEEK_API_KEY");
  CHECK(loaded.providers[3].auto_compact_tokens == nexus_test::kDeepSeekAutoCompact);
}

TEST_CASE("S1 the file has the documented form, and no temporary file stays") {
  Machine machine;
  save_clean(machine, Config::defaults());
  const json doc = json::parse(read(machine.file()), nullptr, false);
  REQUIRE(doc.is_object());
  CHECK(doc.value("schema", 0) == 1);
  CHECK(doc.value("revision", 0) == 2);
  CHECK(doc.value("lead", "") == "claude");
  CHECK(doc.value("last_workspace", "none") == "");
  CHECK(doc.value("allow_shell", json()) == json(false));
  CHECK(doc.value("setup_done", json()) == json(false));
  CHECK(doc.value("limits", json()) == json{{"max_parallel", 4},
                                            {"max_tasks", 8},
                                            {"max_reviews", 3},
                                            {"max_questions", 3},
                                            {"idle_minutes", 15},
                                            {"turn_minutes", 60}});
  REQUIRE(doc.value("providers", json()).size() == 4);
  CHECK(doc["providers"][0].value("auto_compact_tokens", 0) == nexus_test::kClaudeAutoCompact);
  CHECK(doc["providers"][0].value("model", "") == nexus_test::kClaudeModel);
  CHECK(doc["providers"][0].value("effort", "") == nexus_test::kClaudeEffort);
  CHECK(doc["providers"][1].value("kind", "") == "codex");
  CHECK(doc["providers"][1].value("auto_compact_tokens", 0) == nexus_test::kCodexAutoCompact);
  CHECK(doc["providers"][2].value("kind", "") == "antigravity");
  CHECK(doc["providers"][3] ==
        json{{"id", "deepseek"},
             {"label", "DeepSeek"},
             {"kind", "claude"},
             {"enabled", true},
             {"exe", ""},
             {"model", nexus_test::kDeepSeekModel},
             {"effort", nexus_test::kDeepSeekEffort},
             {"api_key_env", "DEEPSEEK_API_KEY"},
             {"base_url", "https://api.deepseek.com/anthropic"},
             {"auto_compact_tokens", nexus_test::kDeepSeekAutoCompact}});

  std::string names;
  for (const auto& entry : fs::directory_iterator(machine.folder())) {
    names += "<" + entry.path().filename().string() + ">";
  }
  CHECK(names == "<config.json>");
}

TEST_CASE("S1 missing keys take the defaults") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"lead":"codex","limits":{"max_tasks":5}})");
  CHECK(show(load_clean(machine)) ==
        "revision=2 lead=codex last_workspace= allow_shell=no limits=4,5,3,3,15,60," + kClaudeRow +
            kCodexRow + kGeminiRow + kDeepSeekRow);
}

TEST_CASE("S1 settings that cannot be written are reported") {
  Machine machine;
  std::ofstream(machine.root / "a_file") << "x";
  machine.host.local_app_data = machine.root / "a_file";  // no folder can be made in a file
  std::string error;
  CHECK_FALSE(save_config(machine.host, Config::defaults(), error));
  CHECK(error != "");
}

// ---- S1a: provider entries --------------------------------------------------------

TEST_CASE("S1a a known id takes missing keys from the table") {
  CHECK(loaded_providers(R"([{"id":"deepseek"}])") == kDeepSeekRow);
  CHECK(loaded_providers(R"([{"id":"codex","model":"m-3"}])") ==
        "\ncodex|Codex|codex|on|exe=|model=m-3|effort=" + std::string(nexus_test::kCodexEffort) +
            "|key=|url=|auto=" + std::to_string(nexus_test::kCodexAutoCompact));
}

TEST_CASE("S1a without the key there are all four, with an empty list none") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"lead":"codex"})");
  const Config config = load_clean(machine);
  CHECK(config.lead == "codex");
  CHECK(show(config.providers) == kClaudeRow + kCodexRow + kGeminiRow + kDeepSeekRow);
  CHECK(loaded_providers("[]") == "");
}

TEST_CASE("S1a an unknown id takes the defaults of the struct, and is unavailable") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"providers":[{"id":"other"}]})");
  const Config config = load_clean(machine);
  CHECK(show(config.providers) == "\nother||claude|on|exe=|model=|effort=|key=|url=|auto=0");

  const auto found = discover_providers(config, machine.host);
  REQUIRE(found.size() == 1);
  CHECK(found[0].id == "other");
  CHECK_FALSE(found[0].available);
  CHECK(found[0].reason == "No service address: set base_url in config.json");
}

TEST_CASE("S1a an entry without id, or with an id seen before, is ignored") {
  CHECK(loaded_providers(R"([{"label":"Nameless","kind":"codex"},{"id":"codex"},
                             {"id":"codex","label":"Again","enabled":false},{"id":"claude"}])") ==
        kCodexRow + kClaudeRow);
}

// ---- S1b: files with wrong values -------------------------------------------------

TEST_CASE("S1b an enabled that is not true or false means disabled, a wrong allow_shell no") {
  Machine machine;
  machine.write(
      R"({"schema":1,"revision":1,"providers":[{"id":"codex","enabled":"no"}],"allow_shell":"yes"})");
  const Config config = load_clean(machine);
  CHECK(show(config.providers) ==
        "\ncodex|Codex|codex|off|exe=|model=" + std::string(nexus_test::kCodexModel) +
            "|effort=" + nexus_test::kCodexEffort + "|key=|url=|auto=" +
            std::to_string(nexus_test::kCodexAutoCompact));
  CHECK_FALSE(config.allow_shell);
  for (const std::string value : {"\"true\"", "1", "null", "[]"}) {
    CAPTURE(value);
    CHECK(loaded_providers(R"([{"id":"codex","enabled":)" + value + "}]") ==
          "\ncodex|Codex|codex|off|exe=|model=" + std::string(nexus_test::kCodexModel) +
              "|effort=" + nexus_test::kCodexEffort + "|key=|url=|auto=" +
              std::to_string(nexus_test::kCodexAutoCompact));
  }
}

TEST_CASE("S1b other values of the wrong type count as missing") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"lead":7,"last_workspace":[],"limits":{"max_parallel":"x",
    "max_tasks":5},"providers":[3,{"id":"deepseek","label":1,"kind":2,"exe":3,"model":false,
    "effort":{},"api_key_env":4,"base_url":null}]})");
  CHECK(show(load_clean(machine)) ==
        "revision=2 lead=claude last_workspace= allow_shell=no limits=4,5,3,3,15,60," + kDeepSeekRow);
}

TEST_CASE("S1b a file that cannot be used: the exact error, never a part of the file") {
  struct Case {
    std::string text, error;
  };
  const std::string invalid = "Settings could not be read: not valid JSON";
  const std::vector<Case> cases = {
      {"[]", invalid},
      {R"({"x": "sk-abc-123)", invalid},
      {R"(sk-abc-123)", invalid},
      {R"(["sk-abc-123"])", invalid},
      {R"({"schema":2})", "Settings could not be read: unsupported schema"},
      {R"({"schema":"sk-abc-123"})", "Settings could not be read: unsupported schema"},
  };
  for (const Case& c : cases) {
    CAPTURE(c.text);
    Machine machine;
    machine.write(c.text);
    std::string error;
    const Config config = load_config(machine.host, error);
    CHECK(error == c.error);
    CHECK(error.find("sk-abc") == std::string::npos);
    CHECK(show(config) == kDefaults);
    save_clean(machine, config);
    CHECK(read(machine.bad_file()) == c.text);
    CHECK(show(load_clean(machine)) == kDefaults);
  }
}

TEST_CASE("S1c a folder in place of the file: defaults, the exact error, and it stays") {
  for (const bool empty : {false, true}) {
    CAPTURE(empty);
    Machine machine;
    fs::create_directories(machine.file());
    if (!empty) std::ofstream(machine.file() / "inside.txt") << "x";

    std::string error;
    const Config config = load_config(machine.host, error);
    CHECK(error == "Settings could not be read: the file cannot be opened");
    CHECK(show(config) == kDefaults);

    error.clear();
    CHECK_FALSE(save_config(machine.host, config, error));
    CHECK(error != "");
    CHECK_FALSE(fs::exists(machine.bad_file()));
    CHECK(fs::is_directory(machine.file()));
    CHECK(fs::exists(machine.file() / "inside.txt") == !empty);
  }
}

#ifdef _WIN32
// Windows-only: mandatory deny-write lock via _SH_DENYWR (POSIX has no mandatory lock, and CI runs as root).
TEST_CASE("S1e a readable file locked against replacement stays intact") {
  for (const std::string text : {R"({"schema":1,"lead":"codex"})", "{"}) {
    CAPTURE(text);
    Machine machine;
    machine.write(text);
    std::FILE* lock = _wfsopen(machine.file().c_str(), L"rb", _SH_DENYWR);
    REQUIRE(lock != nullptr);
    CHECK(read(machine.file()) == text);

    std::string error;
    const bool saved = save_config(machine.host, Config::defaults(), error);
    std::fclose(lock);
    CHECK_FALSE(saved);
    CHECK_FALSE(error.empty());
    CHECK(read(machine.file()) == text);
    for (const auto& entry : fs::directory_iterator(machine.folder())) {
      CHECK(entry.path().extension() != ".tmp");
    }
  }
}
#endif

TEST_CASE("S1f a broken file survives a failed backup") {
  Machine machine;
  machine.write("{");
  fs::create_directory(machine.bad_file());
  std::ofstream(machine.bad_file() / "keep.txt") << "backup folder";

  std::string error;
  CHECK_FALSE(save_config(machine.host, Config::defaults(), error));
  CHECK_FALSE(error.empty());
  CHECK(read(machine.file()) == "{");
  CHECK(read(machine.bad_file() / "keep.txt") == "backup folder");
  for (const auto& entry : fs::directory_iterator(machine.folder())) {
    CHECK(entry.path().extension() != ".tmp");
  }
}

// ---- S2 -------------------------------------------------------------------------

TEST_CASE("S2 a key in place of a variable name is not saved") {
  Machine machine;
  save_clean(machine, Config::defaults());
  const std::string before = read(machine.file());

  std::string error;
  CHECK_FALSE(save_config(machine.host, with_key_env("sk-abc-123"), error));
  CHECK(error == "DeepSeek: " + kKeyText);  // so the value is not in it
  CHECK(files_holding(machine.root, "sk-abc-123") == 0);
  CHECK(read(machine.file()) == before);
}

TEST_CASE("S2 which names are allowed") {
  for (const std::string name : {"", "A", "_", "_x9", "deepseek_API_key2"}) {
    CAPTURE(name);
    Machine machine;
    save_clean(machine, with_key_env(name));
  }
  for (const std::string name : {"9A", "A B", "A-B", "A.B", " A", "A\n", "\xC4\x8D"}) {
    CAPTURE(name);
    Machine machine;
    std::string error;
    CHECK_FALSE(save_config(machine.host, with_key_env(name), error));
    CHECK(error == "DeepSeek: " + kKeyText);
  }
}

TEST_CASE("S2 a key found in the file is blanked, with the same error") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"lead":"codex","providers":[
    {"id":"claude"},
    {"id":"deepseek","label":"My DeepSeek","model":"m-2","api_key_env":"sk-abc-123"}]})");
  std::string error;
  const Config config = load_config(machine.host, error);
  CHECK(error == "My DeepSeek: " + kKeyText);
  CHECK(config.lead == "codex");
  REQUIRE(config.providers.size() == 2);
  CHECK(config.providers[1].api_key_env == "");
  CHECK(config.providers[1].model == "m-2");
  CHECK(config.providers[1].auto_compact_tokens == nexus_test::kDeepSeekAutoCompact);

  save_clean(machine, config);
  CHECK(files_holding(machine.root, "sk-abc-123") == 0);
}

TEST_CASE("S2 several keys in the file are all blanked, the first is reported") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"providers":[
    {"id":"one","label":"One","api_key_env":"sk-abc-123"},
    {"id":"two","label":"Two","api_key_env":"sk-def-456"}]})");
  std::string error;
  const Config config = load_config(machine.host, error);
  CHECK(error == "One: " + kKeyText);
  CHECK(show(config.providers) == "\none|One|claude|on|exe=|model=|effort=|key=|url=|auto=0"
                                  "\ntwo|Two|claude|on|exe=|model=|effort=|key=|url=|auto=0");
}

// ---- S3 -------------------------------------------------------------------------

TEST_CASE("S3a JSON numbers clamp before truncating, and a string uses the default") {
  struct Case {
    std::string value;
    int expected;
  };
  for (const Case& test : std::vector<Case>{{"8.0", 8}, {"2.9", 2}, {"1e10", 8},
                                            {"99999999999999999999999", 8}, {"-1e10", 1},
                                            {"\"3\"", 4}}) {
    CAPTURE(test.value);
    Machine machine;
    machine.write(R"({"schema":1,"limits":{"max_parallel":)" + test.value + "}}");
    CHECK(load_clean(machine).limits.max_parallel == test.expected);
  }
}

TEST_CASE("S3 numbers out of range are clamped") {
  struct Case {
    const char* key;
    int Limits::*field;
    int low, high;
  };
  const std::vector<Case> cases = {
      {"max_parallel", &Limits::max_parallel, 1, 8},
      {"max_tasks", &Limits::max_tasks, 1, 16},
      {"max_reviews", &Limits::max_reviews, 1, 5},
      {"max_questions", &Limits::max_questions, 0, 5},
      {"idle_minutes", &Limits::idle_minutes, 1, 120},
      {"turn_minutes", &Limits::turn_minutes, 1, 480},
  };
  const auto loaded = [](const std::string& key, long long value) {
    Machine machine;
    machine.write(R"({"schema":1,"limits":{")" + key + "\":" + std::to_string(value) + "}}");
    return load_clean(machine).limits;
  };
  CHECK(loaded("max_parallel", 99).max_parallel == 8);
  for (const Case& c : cases) {
    CAPTURE(c.key);
    CHECK(loaded(c.key, c.low - 1).*c.field == c.low);
    CHECK(loaded(c.key, c.low).*c.field == c.low);
    CHECK(loaded(c.key, c.high).*c.field == c.high);
    CHECK(loaded(c.key, c.high + 1).*c.field == c.high);
    CHECK(loaded(c.key, 5'000'000'000).*c.field == c.high);  // more than an int holds
  }
}

TEST_CASE("S3 saving clamps like loading") {
  const auto saved = [](const Limits& limits) {
    Machine machine;
    Config config = Config::defaults();
    config.limits = limits;
    save_clean(machine, config);
    const json doc = json::parse(read(machine.file()), nullptr, false);
    REQUIRE(doc.is_object());
    return doc.value("limits", json());
  };
  CHECK(saved(Limits{99, 99, 99, 99, 999, 999}) == json{{"max_parallel", 8},
                                                       {"max_tasks", 16},
                                                       {"max_reviews", 5},
                                                       {"max_questions", 5},
                                                       {"idle_minutes", 120},
                                                       {"turn_minutes", 480}});
  CHECK(saved(Limits{0, 0, 0, -1, 0, 0}) == json{{"max_parallel", 1},
                                                 {"max_tasks", 1},
                                                 {"max_reviews", 1},
                                                 {"max_questions", 0},
                                                 {"idle_minutes", 1},
                                                 {"turn_minutes", 1}});
}

// ---- K1 to K5: model settings, migration and auto-compact range --------------------------

TEST_CASE("K1 the default settings equal the section 5 table") {
  const Config config = Config::defaults();
  CHECK(config.revision == kConfigRevision);
  CHECK(kConfigRevision == 2);
  CHECK(kMinAutoCompact == 100'000);
  CHECK(kMaxAutoCompact == 1'000'000);
  REQUIRE(config.providers.size() == 4);
  const auto& claude = config.providers[0];
  const auto& codex = config.providers[1];
  const auto& gemini = config.providers[2];
  const auto& deepseek = config.providers[3];
  CHECK(claude.id == "claude");
  CHECK(claude.model == nexus_test::kClaudeModel);
  CHECK(claude.effort == nexus_test::kClaudeEffort);
  CHECK(claude.auto_compact_tokens == nexus_test::kClaudeAutoCompact);
  CHECK(codex.id == "codex");
  CHECK(codex.model == nexus_test::kCodexModel);
  CHECK(codex.effort == nexus_test::kCodexEffort);
  CHECK(codex.auto_compact_tokens == nexus_test::kCodexAutoCompact);
  CHECK(gemini.id == "gemini");
  CHECK(gemini.kind == CliKind::antigravity);
  CHECK(gemini.model == nexus_test::kGeminiModel);
  CHECK(gemini.effort == nexus_test::kGeminiEffort);
  CHECK(deepseek.id == "deepseek");
  CHECK(deepseek.model == nexus_test::kDeepSeekModel);
  CHECK(deepseek.effort == nexus_test::kDeepSeekEffort);
  CHECK(deepseek.auto_compact_tokens == nexus_test::kDeepSeekAutoCompact);

  ProviderConfig one;
  one.id = "claude";
  one.auto_compact_tokens = 0;
  CHECK(effective_auto_compact(one) == 0);
  one.auto_compact_tokens = 300000;
  CHECK(effective_auto_compact(one) == 300000);
  ProviderConfig ds = deepseek;
  ds.auto_compact_tokens = 300000;  // saved value does not matter for the fixed deepseek rule
  CHECK(effective_auto_compact(ds) == 1'000'000);
}

TEST_CASE("K2 a file without revision migrates only the built-in entries and nothing else") {
  SUBCASE("the built-in claude, codex and deepseek change; other fields and order stay") {
    Machine machine;
    machine.write(R"({"schema":1,"lead":"codex","last_workspace":"C:/keep","allow_shell":true,
      "limits":{"max_parallel":2,"max_tasks":9,"max_reviews":2,"max_questions":4,
                "idle_minutes":30,"turn_minutes":90},
      "providers":[
        {"id":"claude","label":"My Claude","enabled":false,"exe":"C:/x/claude.exe",
         "model":"old-model","effort":"low","api_key_env":"MY_KEY","base_url":"https://x",
         "auto_compact_tokens":123456},
        {"id":"codex","model":"old-codex","effort":"low","auto_compact_tokens":111},
        {"id":"deepseek","label":"My DS","model":"old-ds","effort":"low",
         "auto_compact_tokens":222}]})");
    const Config config = load_clean(machine);
    CHECK(config.revision == kConfigRevision);
    CHECK(config.lead == "codex");
    CHECK(config.last_workspace == "C:/keep");
    CHECK(config.allow_shell);
    CHECK(config.limits.max_parallel == 2);
    CHECK(config.limits.max_tasks == 9);
    CHECK(config.limits.max_reviews == 2);
    CHECK(config.limits.max_questions == 4);
    CHECK(config.limits.idle_minutes == 30);
    CHECK(config.limits.turn_minutes == 90);
    REQUIRE(config.providers.size() == 4);
    const auto& claude = config.providers[0];
    CHECK(claude.id == "claude");
    CHECK(claude.label == "My Claude");
    CHECK_FALSE(claude.enabled);
    CHECK(claude.exe == "C:/x/claude.exe");
    CHECK(claude.api_key_env == "MY_KEY");
    CHECK(claude.base_url == "https://x");
    CHECK(claude.model == nexus_test::kClaudeModel);
    CHECK(claude.effort == nexus_test::kClaudeEffort);
    CHECK(claude.auto_compact_tokens == nexus_test::kClaudeAutoCompact);
    const auto& codex = config.providers[1];
    CHECK(codex.model == nexus_test::kCodexModel);
    CHECK(codex.effort == nexus_test::kCodexEffort);
    CHECK(codex.auto_compact_tokens == nexus_test::kCodexAutoCompact);
    const auto& ds = config.providers[3];
    CHECK(ds.label == "My DS");
    CHECK(ds.model == nexus_test::kDeepSeekModel);
    CHECK(ds.effort == nexus_test::kDeepSeekEffort);
    CHECK(ds.auto_compact_tokens == nexus_test::kDeepSeekAutoCompact);
  }
  SUBCASE("a removed provider stays removed and another kind is untouched") {
    Machine machine;
    machine.write(R"({"schema":1,"providers":[
      {"id":"claude","kind":"codex","model":"kept","effort":"kept-e",
       "auto_compact_tokens":111000},
      {"id":"codex","kind":"claude","model":"kept2","effort":"kept2-e",
       "auto_compact_tokens":222000},
      {"id":"other","model":"other-m","effort":"other-e","auto_compact_tokens":333000}]})");
    const Config config = load_clean(machine);
    CHECK(config.revision == kConfigRevision);
    REQUIRE(config.providers.size() == 3);
    CHECK(config.providers[0].id == "claude");
    CHECK(config.providers[0].kind == CliKind::codex);
    CHECK(config.providers[0].model == "kept");
    CHECK(config.providers[0].effort == "kept-e");
    CHECK(config.providers[0].auto_compact_tokens == 111000);
    CHECK(config.providers[1].id == "codex");
    CHECK(config.providers[1].kind == CliKind::claude);
    CHECK(config.providers[1].model == "kept2");
    CHECK(config.providers[1].effort == "kept2-e");
    CHECK(config.providers[1].auto_compact_tokens == 222000);
    CHECK(config.providers[2].id == "other");
    CHECK(config.providers[2].model == "other-m");
    CHECK(config.providers[2].effort == "other-e");
    CHECK(config.providers[2].auto_compact_tokens == 333000);
    for (const auto& provider : config.providers) CHECK(provider.id != "deepseek");
  }
  SUBCASE("a file already at revision 1 or higher is taken as it is") {
    for (const int revision : {1, 2, 99}) {
      CAPTURE(revision);
      Machine machine;
      machine.write(R"({"schema":1,"revision":)" + std::to_string(revision) +
                    R"(,"providers":[{"id":"claude","model":"","effort":"",
                       "auto_compact_tokens":0}]})");
      const Config config = load_clean(machine);
      CHECK(config.revision == std::max(revision, kConfigRevision));
      REQUIRE(config.providers.size() == 1);
      CHECK(config.providers[0].model == "");
      CHECK(config.providers[0].effort == "");
      CHECK(config.providers[0].auto_compact_tokens == 0);
    }
  }
}

TEST_CASE("K3 Session saves the migration once and later edits, also to empty, survive") {
  Machine machine;
  machine.write(R"({"schema":1,"providers":[
    {"id":"claude","label":"My Claude","model":"old"},
    {"id":"codex"},
    {"id":"deepseek"}]})");
  SessionOptions options;
  options.host = machine.host;
  options.now_ms = [] { return std::int64_t{1'000'000}; };
  {
    Session session(options);
    const Config loaded = session.config();
    CHECK(loaded.revision == kConfigRevision);
    REQUIRE(loaded.providers.size() == 4);
    CHECK(loaded.providers[0].model == nexus_test::kClaudeModel);
    CHECK(loaded.providers[0].label == "My Claude");
    // The migration was saved once at start.
    const json doc = json::parse(read(machine.file()), nullptr, false);
    REQUIRE(doc.is_object());
    CHECK(doc.value("revision", 0) == kConfigRevision);
    CHECK(doc["providers"][0].value("model", "") == nexus_test::kClaudeModel);

    // Later edits, including two emptied fields, must survive.
    Config edited = session.config();
    edited.providers[0].model = "";
    edited.providers[1].effort = "";
    std::string error;
    REQUIRE(session.save_config(edited, error));
    CHECK(error.empty());
  }
  for (int restart = 0; restart < 2; ++restart) {
    CAPTURE(restart);
    Session session(options);
    const Config loaded = session.config();
    REQUIRE(loaded.providers.size() == 4);
    CHECK(loaded.providers[0].model == "");
    CHECK(loaded.providers[1].effort == "");
    CHECK(loaded.revision == kConfigRevision);
  }
  const json doc = json::parse(read(machine.file()), nullptr, false);
  CHECK(doc.value("revision", 0) == kConfigRevision);
  CHECK(doc["providers"][0].value("model", "x") == "");
  CHECK(doc["providers"][1].value("effort", "x") == "");
}

TEST_CASE("K3a revision 2 puts Gemini between Codex and DeepSeek and changes nothing else") {
  const auto ids = [](const std::string& revision, const std::string& providers) {
    Machine machine;
    machine.write(R"({"schema":1,"revision":)" + revision + R"(,"providers":)" + providers + "}");
    std::string error, out;
    bool migrated = false;
    for (const auto& row : load_config(machine.host, error, &migrated).providers)
      out += row.id + ":" + row.model + " ";
    CHECK(migrated == (revision == "1"));
    return out;
  };
  const std::string all =
      R"([{"id":"claude","model":"mine"},{"id":"codex","model":""},{"id":"deepseek","model":"d"}])";
  CHECK(ids("1", all) == "claude:mine codex: gemini:gemini-helium deepseek:d ");
  CHECK(ids("2", all) == "claude:mine codex: deepseek:d ");  // removed by the user since
  CHECK(ids("1", "[]").empty());
  CHECK(ids("1", R"([{"id":"claude","model":"c"},{"id":"codex","model":"x"}])") == "claude:c codex:x ");
  CHECK(ids("1", R"([{"id":"gemini","model":"g"},{"id":"claude","model":"c"},
                     {"id":"codex","model":"x"},{"id":"deepseek","model":"d"}])") ==
        "gemini:g claude:c codex:x deepseek:d ");
}

#ifdef _WIN32
// Windows-only: mandatory deny-write lock via _SH_DENYWR (POSIX has no mandatory lock, and CI runs as root).
TEST_CASE("K4 a locked file keeps the migrated values in memory and is retried at the next start") {
  Machine machine;
  const std::string original = R"({"schema":1,"providers":[
    {"id":"claude","label":"My Claude","model":"old"},
    {"id":"codex"},
    {"id":"deepseek"}]})";
  machine.write(original);
  SessionOptions options;
  options.host = machine.host;
  options.now_ms = [] { return std::int64_t{1'000'000}; };
  {
    std::FILE* lock = _wfsopen(machine.file().c_str(), L"rb", _SH_DENYWR);
    REQUIRE(lock != nullptr);
    Session session(options);
    const Config loaded = session.config();
    CHECK(loaded.revision == kConfigRevision);
    CHECK(loaded.providers[0].model == nexus_test::kClaudeModel);
    CHECK(loaded.providers[0].label == "My Claude");
    std::fclose(lock);
    CHECK(read(machine.file()) == original);
  }
  {
    Session session(options);
    const Config loaded = session.config();
    CHECK(loaded.revision == kConfigRevision);
    CHECK(loaded.providers[0].model == nexus_test::kClaudeModel);
    const json doc = json::parse(read(machine.file()), nullptr, false);
    CHECK(doc.value("revision", 0) == kConfigRevision);
    CHECK(doc["providers"][0].value("model", "") == nexus_test::kClaudeModel);
  }
}
#endif

TEST_CASE("K5 auto_compact_tokens accepts 0 and 100000 to 1000000; other values take the default") {
  const auto loaded_auto = [](const std::string& id, const std::string& value) {
    Machine machine;
    machine.write(R"({"schema":1,"revision":1,"providers":[{"id":")" + id +
                  R"(","auto_compact_tokens":)" + value + "}]}");
    const Config config = load_clean(machine);
    REQUIRE(config.providers.size() == 1);
    return config.providers[0].auto_compact_tokens;
  };
  for (const int good : {0, 100'000, 100'001, 999'999, 1'000'000}) {
    CAPTURE(good);
    CHECK(loaded_auto("claude", std::to_string(good)) == good);
  }
  for (const std::string bad : {"1", "99999", "1000001", "5000000", "-1", "\"100000\"", "null"}) {
    CAPTURE(bad);
    CHECK(loaded_auto("claude", bad) == nexus_test::kClaudeAutoCompact);
    CHECK(loaded_auto("codex", bad) == nexus_test::kCodexAutoCompact);
    CHECK(loaded_auto("deepseek", bad) == nexus_test::kDeepSeekAutoCompact);
    CHECK(loaded_auto("other", bad) == 0);
  }
  CHECK(loaded_auto("other", "100000") == 100000);
  // A missing key takes the table default for a known id and 0 for an unknown one.
  Machine machine;
  machine.write(R"({"schema":1,"revision":1,"providers":[{"id":"claude"},{"id":"other"}]})");
  const Config config = load_clean(machine);
  REQUIRE(config.providers.size() == 2);
  CHECK(config.providers[0].auto_compact_tokens == nexus_test::kClaudeAutoCompact);
  CHECK(config.providers[1].auto_compact_tokens == 0);

  // Saving writes both the revision and the provider key.
  Config saved = Config::defaults();
  saved.providers[0].auto_compact_tokens = 500000;
  Machine out;
  save_clean(out, saved);
  const json doc = json::parse(read(out.file()), nullptr, false);
  REQUIRE(doc.is_object());
  CHECK(doc.value("revision", 0) == kConfigRevision);
  CHECK(doc["providers"][0].value("auto_compact_tokens", 0) == 500000);
}

// ---- C5 of docs/design/themes.md, section 7.1 -----------------------------------------------

TEST_CASE("C5 the theme is nexus unless the file holds a string") {
  CHECK(Config{}.theme == "nexus");
  CHECK(Config::defaults().theme == "nexus");
  {
    Machine machine;
    CHECK(load_clean(machine).theme == "nexus");  // no file
  }
  const auto loaded = [](const std::string& text) {
    Machine machine;
    machine.write(text);
    return load_clean(machine).theme;
  };
  CHECK(loaded(R"({"schema":1})") == "nexus");
  CHECK(loaded(R"({"schema":1,"theme":"taldarim"})") == "taldarim");
  CHECK(loaded(R"({"schema":1,"theme":"nerazim"})") == "nerazim");
  for (const std::string value : {"7", "1.5", "null", "true", "[]", "[\"nerazim\"]", "{}"}) {
    CAPTURE(value);
    CHECK(loaded(R"({"schema":1,"theme":)" + value + "}") == "nexus");
  }
}

TEST_CASE("C5 the theme is saved as it is, also one that this version does not know") {
  for (const std::string theme : {"nexus", "nerazim", "taldarim", "future", "NEXUS", ""}) {
    CAPTURE(theme);
    Machine machine;
    machine.write(R"({"schema":1,"revision":2,"theme":")" + theme + "\"}");
    for (int round = 0; round < 2; ++round) {
      const Config config = load_clean(machine);
      CHECK(config.theme == theme);
      save_clean(machine, config);
      const json doc = json::parse(read(machine.file()), nullptr, false);
      REQUIRE(doc.is_object());
      CHECK(doc.value("theme", json()) == json(theme));
      CHECK(doc.value("schema", 0) == 1);
      CHECK(doc.value("revision", 0) == 2);
    }
  }
}

TEST_CASE("C5 a file without a theme, or with a wrong one, loses no other setting") {
  const std::string rest = R"("schema":1,"revision":2,"lead":"codex","last_workspace":"C:/w",
    "allow_shell":true,"limits":{"max_parallel":2,"max_tasks":5,"max_reviews":1,"max_questions":0,
    "idle_minutes":7,"turn_minutes":9},"providers":[{"id":"codex","label":"Mine","model":"m-3"}])";
  const std::string expected =
      "revision=2 lead=codex last_workspace=C:/w allow_shell=yes limits=2,5,1,0,7,9,"
      "\ncodex|Mine|codex|on|exe=|model=m-3|effort=" + std::string(nexus_test::kCodexEffort) +
      "|key=|url=|auto=" + std::to_string(nexus_test::kCodexAutoCompact);
  for (const std::string theme : {"", R"(,"theme":7)", R"(,"theme":{})", R"(,"theme":"future")"}) {
    CAPTURE(theme);
    Machine machine;
    machine.write("{" + rest + theme + "}");
    std::string error;
    bool migrated = true;
    Config config = load_config(machine.host, error, &migrated);
    CHECK(error == "");
    CHECK_FALSE(migrated);  // the revision does not change for the theme
    CHECK(show(config) == expected);

    config.theme = "taldarim";
    save_clean(machine, config);
    const Config again = load_clean(machine);
    CHECK(show(again) == expected);
    CHECK(again.theme == "taldarim");
  }
}

TEST_CASE("C5 the migration of an old file keeps the theme") {
  Machine machine;
  machine.write(R"({"schema":1,"theme":"nerazim","providers":[{"id":"claude"}]})");
  std::string error;
  bool migrated = false;
  const Config config = load_config(machine.host, error, &migrated);
  CHECK(error == "");
  CHECK(migrated);
  CHECK(config.theme == "nerazim");
}

// Section 7.7: a click in Settings saves a copy of the session's config with another theme.
TEST_CASE("C5 a theme saved through the session is there after a restart") {
  Machine machine;
  machine.write(R"({"schema":1,"revision":2,"lead":"codex","limits":{"max_parallel":2}})");
  SessionOptions options;
  options.host = machine.host;
  options.now_ms = [] { return std::int64_t{1'000'000}; };
  {
    Session session(options);
    CHECK(session.config().theme == "nexus");
    Config copy = session.config();
    copy.theme = "taldarim";
    std::string error;
    REQUIRE(session.save_config(copy, error));
    CHECK(error == "");
    CHECK(session.config().theme == "taldarim");
  }
  Session session(options);
  CHECK(session.config().theme == "taldarim");
  CHECK(session.config().lead == "codex");
  CHECK(session.config().limits.max_parallel == 2);
}

TEST_CASE("multi-root S2 settings keep ten text recents and omit an empty list") {
  Machine machine;
  SUBCASE("only the newest ten survive") {
    std::vector<std::string> paths;
    for (int i = 0; i < 12; ++i) paths.push_back("C:/w" + std::to_string(i));
    machine.write(json{{"recent_workspaces", paths}}.dump());
    const Config config = load_clean(machine);
    paths.resize(10);
    CHECK(config.recent_workspaces == paths);
    save_clean(machine, config);
    CHECK(json::parse(read(machine.file())).at("recent_workspaces") == paths);
  }
  SUBCASE("non-text entries are ignored") {
    machine.write(R"({"recent_workspaces":[1,"C:/a"]})");
    CHECK((load_clean(machine).recent_workspaces == std::vector<std::string>{"C:/a"}));
  }
  SUBCASE("missing or wrongly typed key is omitted on save") {
    for (const auto* text : {"{}", R"({"recent_workspaces":7})"}) {
      machine.write(text);
      const Config config = load_clean(machine);
      CHECK(config.recent_workspaces.empty());
      save_clean(machine, config);
      CHECK_FALSE(json::parse(read(machine.file())).contains("recent_workspaces"));
    }
  }
}

// ---- First-time setup: setup_done (docs/design/first-run-setup.md, section 1) --------

TEST_CASE("setup_done load rules: defaults, missing file, missing/wrong key, true, false, broken") {
  CHECK_FALSE(Config{}.setup_done);
  CHECK_FALSE(Config::defaults().setup_done);

  SUBCASE("no settings file loads false without error") {
    Machine machine;
    std::string error;
    bool migrated = true;
    const Config config = load_config(machine.host, error, &migrated);
    CHECK(error.empty());
    CHECK_FALSE(migrated);
    CHECK_FALSE(config.setup_done);
    CHECK(config.revision == kConfigRevision);
  }

  SUBCASE("missing key loads true without changing revision") {
    Machine machine;
    machine.write(R"({"schema":1,"revision":2,"lead":"codex"})");
    std::string error;
    bool migrated = true;
    const Config config = load_config(machine.host, error, &migrated);
    CHECK(error.empty());
    CHECK_FALSE(migrated);
    CHECK(config.setup_done);
    CHECK(config.lead == "codex");
    CHECK(config.revision == kConfigRevision);
  }

  SUBCASE("non-boolean values load true without error") {
    for (const std::string value : {"\"false\"", "\"true\"", "0", "1", "null", "[]", "{}"}) {
      CAPTURE(value);
      Machine machine;
      machine.write(R"({"schema":1,"revision":2,"setup_done":)" + value + "}");
      const Config config = load_clean(machine);
      CHECK(config.setup_done);
    }
  }

  SUBCASE("explicit true and false are respected") {
    Machine machine;
    machine.write(R"({"schema":1,"revision":2,"setup_done":true})");
    CHECK(load_clean(machine).setup_done);

    machine.write(R"({"schema":1,"revision":2,"setup_done":false})");
    CHECK_FALSE(load_clean(machine).setup_done);
  }

  SUBCASE("unreadable or broken files load true alongside the error") {
    for (const std::string broken : {"{", "[]", R"({"schema":2,"setup_done":false})"}) {
      CAPTURE(broken);
      Machine machine;
      machine.write(broken);
      std::string error;
      const Config config = load_config(machine.host, error);
      CHECK_FALSE(error.empty());
      CHECK(config.setup_done);
    }

    Machine dir_machine;
    fs::create_directories(dir_machine.file());
    std::string error;
    const Config config = load_config(dir_machine.host, error);
    CHECK_FALSE(error.empty());
    CHECK(config.setup_done);
  }
}

TEST_CASE("setup_done always writes the key and round-trips both false and true") {
  for (const bool value : {false, true}) {
    CAPTURE(value);
    Machine machine;
    Config config = Config::defaults();
    config.setup_done = value;
    save_clean(machine, config);

    const json doc = json::parse(read(machine.file()), nullptr, false);
    REQUIRE(doc.is_object());
    REQUIRE(doc.contains("setup_done"));
    CHECK(doc.at("setup_done").is_boolean());
    CHECK(doc.at("setup_done").get<bool>() == value);
    CHECK(doc.value("revision", 0) == kConfigRevision);

    const Config loaded = load_clean(machine);
    CHECK(loaded.setup_done == value);
    CHECK(loaded.revision == kConfigRevision);
  }
}
