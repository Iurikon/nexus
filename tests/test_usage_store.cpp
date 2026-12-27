// The last observed subscription windows, saved in <data_dir>/account-usage.json.
// Spec: docs/design/provider-usage-and-marks.md, section 3 (usage_store.h) and checks S1 to S6
// and S9. The session's use of it (S7, S8, demo) is in test_live_workspace.cpp.
// Everything is written below a temporary folder.
#include <doctest/doctest.h>

#ifdef _WIN32
#include <share.h>
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/config.h>
#include <nexus/provider_usage.h>
#include <nexus/usage_store.h>

namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;

namespace {

constexpr std::int64_t NOW = 1'800'000'000'000;
constexpr std::int64_t kWeekMs = 604'800'000;

struct Machine {
  fs::path root;
  HostEnv host;
  Config config = Config::defaults();

  Machine() {
    static int count = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = fs::temp_directory_path() /
           ("nexus-test-usage-" + std::to_string(stamp) + "-" + std::to_string(++count));
    fs::create_directories(root);
    host.local_app_data = root;
    host.home = root / "home";
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path file() const { return root / "Nexus" / "account-usage.json"; }

  void write(const std::string& text) const {
    fs::create_directories(file().parent_path());
    std::ofstream out(file(), std::ios::binary);
    out << text;
  }
  // The file with one account.
  void write(const std::string& provider, const json& windows) const {
    write(json{{"schema", 1},
               {"accounts", json::array({json{{"provider", provider}, {"windows", windows}}})}}
              .dump());
  }
  std::string read() const {
    std::ifstream in(file(), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }
  std::vector<AccountTelemetry> load(std::int64_t now_ms = NOW + 1000) const {
    return load_account_usage(host, config, now_ms);
  }
};

UsageWindow window(std::string id, std::optional<double> percent,
                   std::optional<std::int64_t> resets_ms, std::int64_t observed_ms = NOW) {
  UsageWindow out;
  out.id = std::move(id);
  out.label = "SENTINEL";
  out.used_percent = percent;
  out.resets_ms = resets_ms;
  out.observed_ms = observed_ms;
  out.state = MeterState::fresh;
  return out;
}

// The example of section 3.
AccountTelemetry claude_example() {
  AccountTelemetry out;
  out.provider = "claude";
  out.short_window = window("five_hour", 25.0, NOW + 3'600'000);
  out.weekly_window = window("seven_day", 60.0, std::nullopt);
  return out;
}

const json kExample = json::parse(R"({"schema":1,"accounts":[{"provider":"claude","windows":[
  {"id":"five_hour","used_percent":25.0,"resets_ms":1800003600000,"observed_ms":1800000000000},
  {"id":"seven_day","used_percent":60.0,"observed_ms":1800000000000}]}]})");

const AccountTelemetry* account(const std::vector<AccountTelemetry>& items,
                                const std::string& provider) {
  for (const AccountTelemetry& item : items)
    if (item.provider == provider) return &item;
  return nullptr;
}

// Accounts may be left out or be empty when nothing is known: both mean "no window".
std::optional<UsageWindow> short_of(const std::vector<AccountTelemetry>& items,
                                    const std::string& provider) {
  const AccountTelemetry* found = account(items, provider);
  return found ? found->short_window : std::nullopt;
}
std::optional<UsageWindow> weekly_of(const std::vector<AccountTelemetry>& items,
                                     const std::string& provider) {
  const AccountTelemetry* found = account(items, provider);
  return found ? found->weekly_window : std::nullopt;
}

void collect_keys(const json& value, std::set<std::string>& keys) {
  if (value.is_object())
    for (const auto& [key, member] : value.items()) keys.insert(key);
  if (value.is_structured())
    for (const json& member : value) collect_keys(member, keys);
}

}  // namespace

TEST_CASE("S1 saved windows load as stale with their label and observation time") {
  Machine machine;
  REQUIRE(save_account_usage(machine.host, machine.config, {claude_example()}));
  CHECK(json::parse(machine.read(), nullptr, false) == kExample);
  int files = 0;
  for (const auto& entry : fs::directory_iterator(machine.file().parent_path())) {
    CAPTURE(entry.path().string());
    ++files;
  }
  CHECK(files == 1);  // no temporary file stays

  const auto loaded = machine.load(NOW + 1000);
  REQUIRE(loaded.size() == 1);
  CHECK(loaded[0].provider == "claude");
  REQUIRE(loaded[0].short_window.has_value());
  REQUIRE(loaded[0].weekly_window.has_value());
  const UsageWindow& hours = *loaded[0].short_window;
  const UsageWindow& week = *loaded[0].weekly_window;
  CHECK(hours.id == "five_hour");
  CHECK(hours.label == "5-hour limit");
  CHECK(hours.used_percent.value_or(-1) == doctest::Approx(25.0));
  CHECK(hours.resets_ms == NOW + 3'600'000);
  CHECK(hours.observed_ms == NOW);
  CHECK(hours.state == MeterState::stale);
  CHECK(week.id == "seven_day");
  CHECK(week.label == "Weekly limit");
  CHECK(week.used_percent.value_or(-1) == doctest::Approx(60.0));
  CHECK_FALSE(week.resets_ms.has_value());
  CHECK(week.observed_ms == NOW);
  CHECK(week.state == MeterState::stale);
}

TEST_CASE("S1 a later save replaces the file, also for a second Codex provider") {
  Machine machine;
  ProviderConfig second = machine.config.providers[1];
  second.id = "codex-2";
  machine.config.providers.push_back(second);
  REQUIRE(save_account_usage(machine.host, machine.config, {claude_example()}));

  AccountTelemetry codex;
  codex.provider = "codex-2";
  codex.short_window = window("300m", 30.0, std::nullopt);
  codex.weekly_window = window("10080m", 70.0, std::nullopt);
  REQUIRE(save_account_usage(machine.host, machine.config, {codex}));
  const auto loaded = machine.load();
  CHECK_FALSE(short_of(loaded, "claude").has_value());
  REQUIRE(short_of(loaded, "codex-2").has_value());
  CHECK(short_of(loaded, "codex-2")->label == "5h limit");
  CHECK(short_of(loaded, "codex-2")->used_percent.value_or(-1) == doctest::Approx(30.0));
  REQUIRE(weekly_of(loaded, "codex-2").has_value());
  CHECK(weekly_of(loaded, "codex-2")->used_percent.value_or(-1) == doctest::Approx(70.0));
}

TEST_CASE("S1 the Gemini limit is kept, with the ids of that provider only") {
  Machine machine;
  for (const auto& row : Config::defaults().providers)
    if (row.id == "gemini") machine.config.providers.push_back(row);
  AccountTelemetry gemini;
  gemini.provider = "gemini";
  gemini.short_window = window("five_hour", 30.0, std::nullopt);
  gemini.weekly_window = window("10080m", 70.0, std::nullopt);
  REQUIRE(save_account_usage(machine.host, machine.config, {gemini}));
  const auto loaded = machine.load();
  CHECK_FALSE(short_of(loaded, "gemini").has_value());
  REQUIRE(weekly_of(loaded, "gemini").has_value());
  CHECK(weekly_of(loaded, "gemini")->label == "Weekly limit");
}

TEST_CASE("S2 windows are kept for seven days and never come from the future") {
  Machine machine;
  REQUIRE(save_account_usage(machine.host, machine.config, {claude_example()}));
  CHECK(short_of(machine.load(NOW), "claude").has_value());
  CHECK(short_of(machine.load(NOW + kWeekMs), "claude").has_value());
  CHECK_FALSE(short_of(machine.load(NOW + kWeekMs + 1), "claude").has_value());
  CHECK_FALSE(weekly_of(machine.load(NOW + kWeekMs + 1), "claude").has_value());
  CHECK_FALSE(short_of(machine.load(NOW - 1), "claude").has_value());

  for (const json& observed : {json(0), json(-5), json(nullptr), json("1800000000000")}) {
    CAPTURE(observed.dump());
    machine.write("claude", json::array({json{{"id", "five_hour"},
                                              {"used_percent", 25.0},
                                              {"observed_ms", observed}}}));
    CHECK_FALSE(short_of(machine.load(), "claude").has_value());
  }
  machine.write("claude", json::array({json{{"id", "five_hour"}, {"used_percent", 25.0}}}));
  CHECK_FALSE(short_of(machine.load(), "claude").has_value());
}

TEST_CASE("S3 a file that cannot be used gives an empty list") {
  Machine machine;
  CHECK(machine.load().empty());
  json other_schema = kExample;
  other_schema["schema"] = 2;
  for (const std::string& text :
       {std::string("{"), std::string(), other_schema.dump(), std::string("[]"),
        json::array({kExample}).dump(), std::string(R"({"schema":1,"accounts":5})")}) {
    CAPTURE(text);
    machine.write(text);
    CHECK(machine.load().empty());
  }

  // 64 KiB is the largest file that is read. Spaces after the document keep it valid.
  std::string text = kExample.dump();
  text.resize(65'536, ' ');
  machine.write(text);
  CHECK(short_of(machine.load(), "claude").has_value());
  machine.write(text + " ");
  REQUIRE(fs::file_size(machine.file()) == 65'537);
  CHECK(machine.load().empty());
}

TEST_CASE("S4 bad fields are dropped one by one, and unknown windows are skipped") {
  Machine machine;
  const std::int64_t reset = NOW + 3'600'000;
  for (const json& percent : {json(-1), json("25"), json(1000.5), json(nullptr)}) {
    CAPTURE(percent.dump());
    machine.write("claude", json::array({json{{"id", "five_hour"}, {"used_percent", percent},
                                              {"resets_ms", reset}, {"observed_ms", NOW}}}));
    const auto found = short_of(machine.load(), "claude");
    REQUIRE(found.has_value());
    CHECK_FALSE(found->used_percent.has_value());
    CHECK(found->resets_ms == reset);
  }
  for (const json& bad_reset : {json(0), json(-1), json(253'402'300'800'000), json("5")}) {
    CAPTURE(bad_reset.dump());
    machine.write("claude", json::array({json{{"id", "five_hour"}, {"used_percent", 1000},
                                              {"resets_ms", bad_reset}, {"observed_ms", NOW}}}));
    const auto found = short_of(machine.load(), "claude");
    REQUIRE(found.has_value());
    CHECK(found->used_percent.value_or(-1) == doctest::Approx(1000.0));
    CHECK_FALSE(found->resets_ms.has_value());
  }
  machine.write("claude", json::array({json{{"id", "five_hour"}, {"used_percent", -1},
                                            {"resets_ms", 0}, {"observed_ms", NOW}}}));
  CHECK_FALSE(short_of(machine.load(), "claude").has_value());

  // An id must belong to the kind of account.
  const auto entry = [](const std::string& id, double percent) {
    return json{{"id", id}, {"used_percent", percent}, {"observed_ms", NOW}};
  };
  machine.write("claude", json::array({entry("<b>key</b>", 1), entry("300m", 2),
                                       entry("10080m", 3), entry("seven_day", 4)}));
  auto loaded = machine.load();
  CHECK_FALSE(short_of(loaded, "claude").has_value());
  REQUIRE(weekly_of(loaded, "claude").has_value());
  CHECK(weekly_of(loaded, "claude")->id == "seven_day");

  // The first window for a slot wins.
  machine.write("codex", json::array({entry("five_hour", 1), entry("015m", 2), entry("300m", 3),
                                      entry("15m", 4), entry("seven_day", 5),
                                      entry("10080m", 6)}));
  loaded = machine.load();
  REQUIRE(short_of(loaded, "codex").has_value());
  CHECK(short_of(loaded, "codex")->id == "300m");
  REQUIRE(weekly_of(loaded, "codex").has_value());
  CHECK(weekly_of(loaded, "codex")->id == "10080m");
}

TEST_CASE("S5 only the documented values are saved") {
  Machine machine;
  AccountTelemetry claude = claude_example();
  AccountTelemetry codex;
  codex.provider = "codex";
  codex.short_window = window("SENTINEL", 5.0, std::nullopt);
  codex.weekly_window = window("10080m", 70.0, std::nullopt);
  AccountTelemetry deepseek;
  deepseek.provider = "deepseek";
  AccountTelemetry stranger = claude_example();
  stranger.provider = "SENTINEL";
  for (AccountTelemetry* item : {&claude, &codex, &deepseek, &stranger}) {
    item->note = "SENTINEL";
    item->problem = "SENTINEL";
    item->balances = {{"USD", "SENTINEL"}};
    item->balance_available = true;
    item->balance_observed_ms = NOW;
    item->balance_state = MeterState::fresh;
  }
  REQUIRE(save_account_usage(machine.host, machine.config, {claude, codex, deepseek, stranger}));

  const std::string text = machine.read();
  CHECK(text.find("SENTINEL") == std::string::npos);
  CHECK(text.find("deepseek") == std::string::npos);
  const json saved = json::parse(text, nullptr, false);
  REQUIRE(saved.is_object());
  std::set<std::string> keys;
  collect_keys(saved, keys);
  CHECK(keys == std::set<std::string>{"schema", "accounts", "provider", "windows", "id",
                                      "used_percent", "resets_ms", "observed_ms"});

  const auto loaded = machine.load();
  CHECK(short_of(loaded, "claude").has_value());
  CHECK_FALSE(short_of(loaded, "codex").has_value());
  CHECK(weekly_of(loaded, "codex").has_value());
  for (const AccountTelemetry& item : loaded) {
    CHECK(item.note.empty());
    CHECK(item.problem.empty());
    CHECK(item.balances.empty());
  }
}

TEST_CASE("S6 usage of a provider without a subscription meter is neither loaded nor saved") {
  for (const bool disabled : {true, false}) {
    CAPTURE(disabled);
    Machine machine;
    REQUIRE(save_account_usage(machine.host, machine.config, {claude_example()}));
    REQUIRE(short_of(machine.load(), "claude").has_value());
    if (disabled) machine.config.providers[0].enabled = false;
    else machine.config.providers[0].api_key_env = "CLAUDE_KEY";
    CHECK_FALSE(short_of(machine.load(), "claude").has_value());

    save_account_usage(machine.host, machine.config, {claude_example()});
    CHECK(machine.read().find("five_hour") == std::string::npos);
  }
}

TEST_CASE("S9 without a data folder nothing is saved") {
  Machine machine;
  HostEnv nowhere;
  // A path that is wrongly built from the empty folder would be relative to this one.
  const fs::path before = fs::current_path();
  fs::current_path(machine.root);
  const bool saved = save_account_usage(nowhere, machine.config, {claude_example()});
  const bool empty = fs::is_empty(machine.root);
  const auto loaded = load_account_usage(nowhere, machine.config, NOW);
  fs::current_path(before);
  CHECK_FALSE(saved);
  CHECK(empty);
  CHECK(loaded.empty());
}

#ifdef _WIN32
// Windows-only: mandatory deny-write lock via _SH_DENYWR (POSIX has no mandatory lock, and CI runs as root).
TEST_CASE("A save that fails leaves the existing file whole") {
  Machine machine;
  REQUIRE(save_account_usage(machine.host, machine.config, {claude_example()}));
  const std::string before = machine.read();
  std::FILE* lock = _wfsopen(machine.file().c_str(), L"rb", _SH_DENYWR);
  REQUIRE(lock != nullptr);
  AccountTelemetry changed = claude_example();
  changed.short_window->used_percent = 99.0;
  const bool saved = save_account_usage(machine.host, machine.config, {changed});
  std::fclose(lock);
  CHECK_FALSE(saved);
  CHECK(machine.read() == before);
}
#endif
