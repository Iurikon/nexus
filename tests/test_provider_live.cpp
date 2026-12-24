// Providers: live steering offers, partial streams, token snapshots and account telemetry.
// Spec: docs/design/nexus-live-workspace.md, Shared contracts and "providers" done checks.
// No real provider, account or network: fake processes, recorded streams and an in-memory
// account HTTP adapter.
#include <doctest/doctest.h>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/cli_runner.h>
#include <nexus/events.h>
#include <nexus/turn.h>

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

fs::path fixture(std::string_view name) {
  return fs::path(NEXUS_FIXTURES) / (std::string(name) + ".jsonl");
}

bool wait_until(const std::function<bool()>& reached, std::chrono::milliseconds limit = 10s) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    if (reached()) return true;
    std::this_thread::sleep_for(5ms);
  }
  return reached();
}

struct Machine {
  fs::path root, local, home, log, workspace;
  HostEnv host;
  std::map<std::string, std::string> user;

  Machine() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-provider-live-" + std::to_string(GetCurrentProcessId()) + "-" +
            std::to_string(++count));
    local = root / "local";
    home = root / "home";
    log = root / "log";
    workspace = root / u8"work \u010D";
    for (const fs::path& folder : {local, home, log, workspace}) fs::create_directories(folder);
    host.home = home;
    host.local_app_data = local;
    host.vars["SystemRoot"] = "C:\\Windows";
    host.vars["NEXUS_FAKE_LOG"] = utf8(log);
    host.registry = [this](EnvScope, std::string_view name) -> std::optional<std::string> {
      const auto it = user.find(std::string(name));
      return it == user.end() ? std::nullopt : std::optional(it->second);
    };
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }
};

ProviderConfig claude_provider() {
  ProviderConfig p;
  p.id = "claude";
  p.label = "Claude";
  p.kind = CliKind::claude;
  p.exe = (fs::path(NEXUS_FAKES) / "fake_cli.exe").string();
  return p;
}

ProviderConfig deepseek_provider() {
  ProviderConfig p;
  p.id = "deepseek";
  p.label = "DeepSeek";
  p.kind = CliKind::claude;
  p.exe = (fs::path(NEXUS_FAKES) / "fake_cli.exe").string();
  p.api_key_env = "DEEPSEEK_API_KEY";
  p.base_url = "https://api.deepseek.com/anthropic";
  return p;
}

ProviderConfig codex_provider() {
  ProviderConfig p;
  p.id = "codex";
  p.label = "Codex";
  p.kind = CliKind::codex;
  p.exe = (fs::path(NEXUS_FAKES) / "fake_codex_server.exe").string();
  return p;
}

Config with(std::vector<ProviderConfig> providers) {
  Config config;
  config.lead = "claude";
  config.providers = std::move(providers);
  return config;
}

TurnRequest request(const Machine& m, std::string provider, std::string prompt) {
  TurnRequest r;
  r.agent = "lead";
  r.purpose = TurnPurpose::plan;
  r.provider = std::move(provider);
  r.prompt = std::move(prompt);
  r.schema = R"({"type":"object"})";
  r.workspace = m.workspace;
  r.access = Access::read;
  return r;
}

std::map<std::uint64_t, std::vector<TurnEvent>> collect(TurnRunner& runner, int turns,
                                                        std::chrono::milliseconds limit = 15s) {
  std::map<std::uint64_t, std::vector<TurnEvent>> by_turn;
  const auto end = std::chrono::steady_clock::now() + limit;
  int finished = 0;
  while (std::chrono::steady_clock::now() < end && finished < turns) {
    for (TurnEvent& event : runner.poll()) {
      if (event.kind == TurnEventKind::finished) ++finished;
      by_turn[event.turn].push_back(std::move(event));
    }
    std::this_thread::sleep_for(5ms);
  }
  return by_turn;
}

const TurnEvent* last_of(const std::vector<TurnEvent>& events, TurnEventKind kind) {
  for (auto it = events.rbegin(); it != events.rend(); ++it)
    if (it->kind == kind) return &*it;
  return nullptr;
}

std::vector<const TurnEvent*> all_of(const std::vector<TurnEvent>& events, TurnEventKind kind) {
  std::vector<const TurnEvent*> out;
  for (const TurnEvent& event : events)
    if (event.kind == kind) out.push_back(&event);
  return out;
}

std::string label_of(const UsageWindow& window) { return window.label; }

std::optional<UsageWindow> window_with_label(const std::vector<UsageWindow>& windows,
                                             std::string_view label) {
  for (const UsageWindow& window : windows)
    if (window.label == label) return window;
  return std::nullopt;
}

// Reads every line written by fake_codex_server in a log folder.
std::vector<json> server_log(const fs::path& folder) {
  std::vector<json> out;
  std::error_code error;
  for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    if (it->path().extension() != ".jsonl") continue;
    std::ifstream in(it->path(), std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      if (line.empty()) continue;
      json parsed = json::parse(line, nullptr, false);
      if (parsed.is_object()) out.push_back(std::move(parsed));
    }
  }
  return out;
}

bool has_exec_log(const fs::path& folder) {
  std::error_code error;
  for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    const std::string name = utf8(it->path().filename());
    if (name.starts_with("exec-") && it->path().extension() == ".json") return true;
  }
  return false;
}

bool has_appserver_log(const fs::path& folder) {
  std::error_code error;
  for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    const std::string name = utf8(it->path().filename());
    if (name.starts_with("appserver-") && it->path().extension() == ".jsonl") return true;
  }
  return false;
}

}  // namespace

// ---- account window parsers ----------------------------------------------------------

TEST_CASE("Claude windows: unified buckets, flat fallback and independent rejects") {
  const std::string line =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":0.9,"resetsAt":999,"unifiedWindows":{"five_hour":{"utilization":0.25,"resetsAt":18000},"seven_day":{"utilization":0.60,"resetsAt":604800}}}})";
  const auto windows = parse_claude_windows(line, 1234);
  REQUIRE(windows.size() == 2);
  const auto short_window = window_with_label(windows, "5-hour limit");
  const auto weekly = window_with_label(windows, "Weekly limit");
  REQUIRE(short_window.has_value());
  REQUIRE(weekly.has_value());
  CHECK(short_window->used_percent.has_value());
  CHECK(*short_window->used_percent == doctest::Approx(25.0));
  CHECK(short_window->resets_ms == 18'000'000);
  CHECK(short_window->observed_ms == 1234);
  CHECK(short_window->state == MeterState::fresh);
  CHECK(*weekly->used_percent == doctest::Approx(60.0));
  CHECK(weekly->resets_ms == 604'800'000);
  CHECK(weekly->observed_ms == 1234);
  CHECK(weekly->state == MeterState::fresh);

  // Flat events only fill their own bucket, and take a fraction as percent.
  const std::string flat =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":0.4,"resetsAt":100}})";
  const auto one = parse_claude_windows(flat, 50);
  REQUIRE(one.size() == 1);
  CHECK(label_of(one[0]) == "5-hour limit");
  REQUIRE(one[0].used_percent.has_value());
  CHECK(*one[0].used_percent == doctest::Approx(40.0));
  CHECK(one[0].resets_ms == 100'000);

  // Flat without utilization has no percent.
  const std::string no_util =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","resetsAt":100}})";
  const auto no_percent = parse_claude_windows(no_util, 50);
  REQUIRE(no_percent.size() == 1);
  CHECK(label_of(no_percent[0]) == "5-hour limit");
  CHECK_FALSE(no_percent[0].used_percent.has_value());

  // Zero is a real value; out of range and bad timestamps are rejected field by field.
  const std::string zero =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":0,"resetsAt":10}})";
  const auto zero_window = parse_claude_windows(zero, 1);
  REQUIRE(zero_window.size() == 1);
  REQUIRE(zero_window[0].used_percent.has_value());
  CHECK(*zero_window[0].used_percent == doctest::Approx(0.0));

  const std::string bad_util =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":2.5,"resetsAt":10}})";
  const auto bad_u = parse_claude_windows(bad_util, 1);
  if (!bad_u.empty()) {
    CHECK_FALSE(bad_u[0].used_percent.has_value());
  }
  const std::string bad_reset =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":0.5,"resetsAt":-5}})";
  const auto bad_r = parse_claude_windows(bad_reset, 1);
  if (!bad_r.empty()) {
    REQUIRE(bad_r[0].used_percent.has_value());
    CHECK(*bad_r[0].used_percent == doctest::Approx(50.0));
    CHECK_FALSE(bad_r[0].resets_ms.has_value());
  }

  CHECK(parse_claude_windows(R"({"type":"text"})", 1).empty());
  CHECK(parse_claude_windows("broken", 1).empty());

  // At or past the reported reset is stale; just before it is fresh.
  const std::string reset_at_ten =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":0.5,"resetsAt":10}})";
  const auto at_reset = parse_claude_windows(reset_at_ten, 10'000);
  REQUIRE(at_reset.size() == 1);
  CHECK(at_reset[0].state == MeterState::stale);
  const auto before_reset = parse_claude_windows(reset_at_ten, 9'999);
  REQUIRE(before_reset.size() == 1);
  CHECK(before_reset[0].state == MeterState::fresh);
}

TEST_CASE("Codex windows: response and notification envelopes, classification and labels") {
  const std::string response =
      R"({"id":1,"result":{"rateLimits":{"limitId":"other","primary":{"usedPercent":99,"windowDurationMins":300}},"rateLimitsByLimitId":{"codex":{"limitId":"codex","primary":{"usedPercent":25,"windowDurationMins":300,"resetsAt":18000},"secondary":{"usedPercent":60,"windowDurationMins":10080,"resetsAt":604800}}}}})";
  const auto parsed = parse_codex_windows(response, 777);
  REQUIRE(parsed.size() == 2);
  const auto short_window = [&]() -> std::optional<UsageWindow> {
    for (const UsageWindow& w : parsed)
      if (w.label == "5h limit") return w;
    return std::nullopt;
  }();
  const auto weekly = [&]() -> std::optional<UsageWindow> {
    for (const UsageWindow& w : parsed)
      if (w.label == "Weekly limit") return w;
    return std::nullopt;
  }();
  REQUIRE(short_window.has_value());
  REQUIRE(weekly.has_value());
  REQUIRE(short_window->used_percent.has_value());
  CHECK(*short_window->used_percent == doctest::Approx(25.0));
  CHECK(short_window->resets_ms == 18'000'000);
  CHECK(short_window->observed_ms == 777);
  CHECK(short_window->state == MeterState::fresh);
  REQUIRE(weekly->used_percent.has_value());
  CHECK(*weekly->used_percent == doctest::Approx(60.0));
  CHECK(weekly->resets_ms == 604'800'000);

  // Swapping primary and secondary gives the same classification.
  const std::string swapped =
      R"({"id":2,"result":{"rateLimitsByLimitId":{"codex":{"limitId":"codex","primary":{"usedPercent":60,"windowDurationMins":10080,"resetsAt":604800},"secondary":{"usedPercent":25,"windowDurationMins":300,"resetsAt":18000}}}}})";
  const auto swapped_windows = parse_codex_windows(swapped, 10);
  const auto swapped_short = std::find_if(swapped_windows.begin(), swapped_windows.end(),
                                          [](const UsageWindow& w) { return w.label == "5h limit"; });
  const auto swapped_weekly = std::find_if(swapped_windows.begin(), swapped_windows.end(),
                                           [](const UsageWindow& w) {
                                             return w.label == "Weekly limit";
                                           });
  REQUIRE(swapped_short != swapped_windows.end());
  REQUIRE(swapped_weekly != swapped_windows.end());
  CHECK(swapped_short->used_percent.value_or(-1) == doctest::Approx(25.0));
  CHECK(swapped_weekly->used_percent.value_or(-1) == doctest::Approx(60.0));

  // Other durations take the provider's duration label; two short windows use the shorter.
  const std::string fifteen =
      R"({"id":3,"result":{"rateLimitsByLimitId":{"codex":{"primary":{"usedPercent":10,"windowDurationMins":300},"secondary":{"usedPercent":20,"windowDurationMins":15}}}}})";
  const auto fifteen_windows = parse_codex_windows(fifteen, 5);
  const auto fifteen_window = std::find_if(fifteen_windows.begin(), fifteen_windows.end(),
                                           [](const UsageWindow& w) { return w.label == "15m limit"; });
  REQUIRE(fifteen_window != fifteen_windows.end());
  CHECK(fifteen_window->used_percent.value_or(-1) == doctest::Approx(20.0));
  for (const UsageWindow& w : fifteen_windows) CHECK(w.label != "5h limit");

  // A full probe fallback uses result.rateLimits only for limitId codex.
  const std::string fallback =
      R"({"id":4,"result":{"rateLimits":{"limitId":"codex","primary":{"usedPercent":30,"windowDurationMins":300},"secondary":{"usedPercent":70,"windowDurationMins":10080}}}})";
  const auto fallback_windows = parse_codex_windows(fallback, 5);
  CHECK(!fallback_windows.empty());
  CHECK(std::any_of(fallback_windows.begin(), fallback_windows.end(), [](const UsageWindow& w) {
    return w.label == "5h limit" && w.used_percent.value_or(-1) == doctest::Approx(30.0);
  }));

  // Notifications carry the snapshot under params.
  const std::string notification =
      R"({"method":"account/rateLimits/updated","params":{"rateLimits":{"limitId":"codex","primary":{"usedPercent":40,"windowDurationMins":300},"secondary":{"usedPercent":80,"windowDurationMins":10080}}}})";
  const auto notified = parse_codex_windows(notification, 5);
  CHECK(std::any_of(notified.begin(), notified.end(), [](const UsageWindow& w) {
    return w.label == "5h limit" && w.used_percent.value_or(-1) == doctest::Approx(40.0);
  }));

  // A bucket with no known duration is not assigned to either window.
  const std::string unknown_duration =
      R"({"id":5,"result":{"rateLimitsByLimitId":{"codex":{"primary":{"usedPercent":10},"secondary":{"usedPercent":20,"windowDurationMins":0}}}}})";
  CHECK(parse_codex_windows(unknown_duration, 5).empty());
  CHECK(parse_codex_windows("broken", 5).empty());
  CHECK(parse_codex_windows(
            R"({"id":6,"result":{"rateLimits":{"limitId":"other","primary":{"usedPercent":30,"windowDurationMins":300}}}})",
            5)
            .empty());
}

TEST_CASE("DeepSeek balance keeps decimal strings, order and the insufficient note") {
  const std::string body =
      R"({"is_available":false,"balance_infos":[{"currency":"CNY","total_balance":"0.00"},{"currency":"USD","total_balance":"12.34"}]})";
  const auto parsed = parse_deepseek_balance(body, 4321);
  REQUIRE(parsed.has_value());
  CHECK(parsed->provider == "deepseek");
  CHECK(parsed->balance_state == MeterState::fresh);
  CHECK(parsed->balance_observed_ms == 4321);
  REQUIRE(parsed->balance_available.has_value());
  CHECK_FALSE(*parsed->balance_available);
  CHECK(parsed->note == "Balance insufficient for API calls");
  REQUIRE(parsed->balances.size() == 2);
  CHECK(parsed->balances[0].currency == "CNY");
  CHECK(parsed->balances[0].total == "0.00");
  CHECK(parsed->balances[1].currency == "USD");
  CHECK(parsed->balances[1].total == "12.34");

  const auto available = parse_deepseek_balance(
      R"({"is_available":true,"balance_infos":[{"currency":"USD","total_balance":"1.50"}]})", 10);
  REQUIRE(available.has_value());
  CHECK(available->balance_available.value_or(false));
  CHECK(available->note.empty());
  CHECK(available->balances.size() == 1);
  CHECK(available->balances[0].total == "1.50");

  CHECK_FALSE(parse_deepseek_balance("not json", 1).has_value());
}

// ---- DeepSeek account adapter --------------------------------------------------------

namespace {

struct FakeHttp {
  std::mutex mutex;
  std::vector<std::pair<std::string, std::string>> calls;
  int status = 200;
  std::string body =
      R"({"is_available":false,"balance_infos":[{"currency":"CNY","total_balance":"0.00"}]})";

  AccountHttpGet handler() {
    return [this](std::string_view url, std::string_view bearer, std::stop_token) {
      const std::lock_guard lock(mutex);
      calls.emplace_back(std::string(url), std::string(bearer));
      HttpReply reply;
      reply.status = status;
      reply.body = body;
      return reply;
    };
  }
  std::size_t call_count() {
    const std::lock_guard lock(mutex);
    return calls.size();
  }
  std::pair<std::string, std::string> call(std::size_t index) {
    const std::lock_guard lock(mutex);
    return calls.at(index);
  }
};

AccountTelemetry latest_telemetry(TurnRunner& runner, std::string_view provider,
                                  std::chrono::milliseconds limit = 5s) {
  AccountTelemetry out;
  bool seen = false;
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    for (const AccountTelemetry& item : runner.poll_account()) {
      if (item.provider == provider) {
        out = item;
        seen = true;
      }
    }
    if (seen) return out;
    std::this_thread::sleep_for(10ms);
  }
  return out;
}

}  // namespace

TEST_CASE("DeepSeek balance: exact URL and bearer, stale after 401, unavailable on a fresh 401") {
  Machine m;
  m.user["DEEPSEEK_API_KEY"] = "registry-only-deepseek-key-0123456789";
  const std::string key = m.user["DEEPSEEK_API_KEY"];
  Config config = with({deepseek_provider()});
  FakeHttp http;

  {
    CliTurnRunner runner(config, m.host, http.handler());
    runner.refresh_account("deepseek");
    const AccountTelemetry fresh = latest_telemetry(runner, "deepseek");
    REQUIRE(http.call_count() >= 1);
    const auto [url, bearer] = http.call(0);
    CHECK(url == "https://api.deepseek.com/user/balance");
    CHECK(bearer == key);
    CHECK(fresh.provider == "deepseek");
    CHECK(fresh.balance_state == MeterState::fresh);
    REQUIRE(fresh.balance_available.has_value());
    CHECK_FALSE(*fresh.balance_available);
    REQUIRE(fresh.balances.size() == 1);
    CHECK(fresh.balances[0].currency == "CNY");
    CHECK(fresh.balances[0].total == "0.00");
    CHECK(fresh.note == "Balance insufficient for API calls");
    CHECK(fresh.balance_observed_ms > 0);
    // Account data carries no secret strings.
    CHECK(fresh.note.find(key) == std::string::npos);
    for (const BalanceAmount& amount : fresh.balances) {
      CHECK(amount.currency.find(key) == std::string::npos);
      CHECK(amount.total.find(key) == std::string::npos);
    }

    // A later 401 keeps the value and marks it stale with its observation time.
    {
      const std::lock_guard lock(http.mutex);
      http.status = 401;
      http.body.clear();
    }
    runner.refresh_account("deepseek");
    AccountTelemetry stale;
    bool got_stale = false;
    const auto end = std::chrono::steady_clock::now() + 12s;
    while (std::chrono::steady_clock::now() < end && !got_stale) {
      for (const AccountTelemetry& item : runner.poll_account()) {
        if (item.provider == "deepseek" && item.balance_state == MeterState::stale) {
          stale = item;
          got_stale = true;
        }
      }
      if (!got_stale) std::this_thread::sleep_for(20ms);
    }
    REQUIRE(got_stale);
    REQUIRE(stale.balances.size() == 1);
    CHECK(stale.balances[0].total == "0.00");
    CHECK(stale.balance_observed_ms == fresh.balance_observed_ms);
  }

  {
    FakeHttp unauthorized;
    unauthorized.status = 401;
    CliTurnRunner runner(config, m.host, unauthorized.handler());
    runner.refresh_account("deepseek");
    const AccountTelemetry unavailable = latest_telemetry(runner, "deepseek");
    CHECK(unavailable.provider == "deepseek");
    CHECK(unavailable.balance_state == MeterState::unavailable);
    CHECK(unavailable.balances.empty());
  }
}

TEST_CASE("DeepSeek probe is enabled only for deepseek on the official HTTPS origin") {
  struct Case {
    ProviderConfig provider;
    bool probes;
  };
  const auto with_base = [](ProviderConfig p, std::string base_url) {
    p.base_url = std::move(base_url);
    return p;
  };
  const ProviderConfig other = {.id = "other",
                                .label = "Other",
                                .kind = CliKind::claude,
                                .exe = (fs::path(NEXUS_FAKES) / "fake_cli.exe").string(),
                                .api_key_env = "DEEPSEEK_API_KEY",
                                .base_url = "https://api.deepseek.com/anthropic"};
  std::vector<Case> cases = {
      {deepseek_provider(), true},
      {with_base(deepseek_provider(), "http://api.deepseek.com/anthropic"), false},
      {with_base(deepseek_provider(), "https://api.deepseek.com:444/anthropic"), false},
      {with_base(deepseek_provider(), "https://api.deepseek.com.evil.test/anthropic"), false},
      {with_base(deepseek_provider(), "https://other.test/anthropic"), false},
      {other, false},
  };
  for (const Case& c : cases) {
    CAPTURE(c.provider.id, c.provider.base_url);
    Machine m;
    m.user["DEEPSEEK_API_KEY"] = "registry-only-key-0123456789";
    FakeHttp http;
    CliTurnRunner runner(with({c.provider}), m.host, http.handler());
    runner.refresh_account("deepseek");
    if (c.provider.id == "deepseek" && c.provider.base_url == "https://api.deepseek.com/anthropic") {
      REQUIRE(wait_until([&] { return http.call_count() >= 1; }, 3s));
    } else {
      std::this_thread::sleep_for(250ms);
      CHECK(http.call_count() == 0);
    }
    for (int i = 0; i < 10; ++i) runner.poll_account();
  }
}

TEST_CASE("Account refreshes are throttled and collapse to one trailing read") {
  Machine m;
  m.user["DEEPSEEK_API_KEY"] = "registry-only-key-0123456789";
  Config config = with({deepseek_provider()});
  FakeHttp http;
  CliTurnRunner runner(config, m.host, http.handler());

  runner.refresh_account("deepseek");
  REQUIRE(wait_until([&] { return http.call_count() >= 1; }, 5s));
  CHECK(http.call_count() == 1);

  // Completions and Refresh during the interval schedule no immediate read; one trailing read.
  runner.refresh_account("deepseek");
  runner.refresh_account("deepseek");
  std::this_thread::sleep_for(300ms);
  for (int i = 0; i < 5; ++i) runner.poll_account();
  CHECK(http.call_count() == 1);

  const auto trailing_end = std::chrono::steady_clock::now() + 13s;
  while (std::chrono::steady_clock::now() < trailing_end && http.call_count() < 2) {
    runner.poll_account();
    std::this_thread::sleep_for(20ms);
  }
  CHECK(http.call_count() == 2);
  std::this_thread::sleep_for(300ms);
  runner.poll_account();
  CHECK(http.call_count() == 2);
}

// ---- partial streams and tokens -----------------------------------------------------

TEST_CASE("Claude partial stream: one hello text entry and one final 10/4 token snapshot") {
  Machine m;
  Config config = with({claude_provider()});
  CliTurnRunner runner(config, m.host);
  TurnRequest req = request(m, "claude", "#fake replay " + utf8(fixture("claude_partial_stream")));
  req.purpose = TurnPurpose::work;
  req.access = Access::read;
  runner.start(1, req);
  const auto turns = collect(runner, 1);
  REQUIRE(turns.count(1) == 1);
  const auto& events = turns.at(1);

  const auto token_events = all_of(events, TurnEventKind::tokens);
  REQUIRE_FALSE(token_events.empty());
  int final_tokens = 0;
  for (const TurnEvent* event : token_events) {
    CAPTURE(event->tokens.input_tokens, event->tokens.output_tokens, event->tokens.final);
    if (event->tokens.input_tokens) CHECK(*event->tokens.input_tokens <= 10);
    if (event->tokens.final) {
      ++final_tokens;
      CHECK(event->tokens.input_tokens == std::optional<std::int64_t>(10));
      CHECK(event->tokens.output_tokens == std::optional<std::int64_t>(4));
    }
  }
  CHECK(final_tokens == 1);
  const TurnEvent* last_tokens = last_of(events, TurnEventKind::tokens);
  REQUIRE(last_tokens != nullptr);
  CHECK(last_tokens->tokens.final);
  CHECK(last_tokens->tokens.input_tokens == std::optional<std::int64_t>(10));
  CHECK(last_tokens->tokens.output_tokens == std::optional<std::int64_t>(4));

  // Text deltas share one item-level ref and the canonical text replaces them.
  const auto deltas = all_of(events, TurnEventKind::text_delta);
  REQUIRE(deltas.size() >= 2);
  const std::string ref = deltas.front()->ref;
  REQUIRE_FALSE(ref.empty());
  std::string streamed;
  for (const TurnEvent* delta : deltas) {
    CHECK(delta->ref == ref);
    streamed += delta->text;
    CHECK(delta->text.find("secret reasoning") == std::string::npos);
  }
  CHECK(streamed == "hello");
  int canonical = 0;
  for (const TurnEvent* event : all_of(events, TurnEventKind::text)) {
    CHECK(event->text.find("secret reasoning") == std::string::npos);
    if (event->text == "hello" && event->ref == ref) ++canonical;
  }
  CHECK(canonical == 1);
}

TEST_CASE("Codex app server token usage diffs a resumed thread and keeps unknown/zero explicit") {
  Machine m;
  Config config = with({codex_provider()});
  CliTurnRunner runner(config, m.host);

  TurnRequest first = request(m, "codex", "#fake tokens 100/10");
  runner.start(1, first);
  const auto turn_one = collect(runner, 1);
  REQUIRE(turn_one.count(1) == 1);
  std::string thread;
  for (const TurnEvent& event : turn_one.at(1))
    if (event.kind == TurnEventKind::session) thread = event.ref;
  REQUIRE_FALSE(thread.empty());
  const TurnEvent* first_tokens = last_of(turn_one.at(1), TurnEventKind::tokens);
  REQUIRE(first_tokens != nullptr);
  CHECK(first_tokens->tokens.final);
  CHECK(first_tokens->tokens.input_tokens == std::optional<std::int64_t>(100));
  CHECK(first_tokens->tokens.output_tokens == std::optional<std::int64_t>(10));

  TurnRequest second = request(m, "codex", "#fake tokens 110/12,122/17");
  second.session = thread;
  runner.start(2, second);
  const auto turn_two = collect(runner, 1);
  REQUIRE(turn_two.count(2) == 1);
  const auto& events = turn_two.at(2);
  bool saw_ten_two = false;
  for (const TurnEvent* event : all_of(events, TurnEventKind::tokens)) {
    if (event->tokens.input_tokens == std::optional<std::int64_t>(10) &&
        event->tokens.output_tokens == std::optional<std::int64_t>(2))
      saw_ten_two = true;
    if (event->tokens.input_tokens)
      CHECK(*event->tokens.input_tokens != 110);
    if (event->tokens.input_tokens)
      CHECK(*event->tokens.input_tokens != 122);
  }
  CHECK(saw_ten_two);
  const TurnEvent* final_tokens = last_of(events, TurnEventKind::tokens);
  REQUIRE(final_tokens != nullptr);
  CHECK(final_tokens->tokens.final);
  CHECK(final_tokens->tokens.input_tokens == std::optional<std::int64_t>(22));
  CHECK(final_tokens->tokens.output_tokens == std::optional<std::int64_t>(7));

  // On a fresh thread, missing input is unknown and explicit output 0 is measured.
  TurnRequest bad = request(m, "codex", "#fake tokens-bad");
  runner.start(3, bad);
  const auto turn_three = collect(runner, 1);
  REQUIRE(turn_three.count(3) == 1);
  const TurnEvent* bad_tokens = last_of(turn_three.at(3), TurnEventKind::tokens);
  REQUIRE(bad_tokens != nullptr);
  CHECK_FALSE(bad_tokens->tokens.input_tokens.has_value());
  REQUIRE(bad_tokens->tokens.output_tokens.has_value());
  CHECK(*bad_tokens->tokens.output_tokens == 0);
}

// ---- Codex App Server steering and requests ------------------------------------------

TEST_CASE("Fake v2 server: matching steer is accepted before finished, without interrupt or exec") {
  Machine m;
  Config config = with({codex_provider()});
  CliTurnRunner runner(config, m.host);
  TurnRequest req = request(m, "codex", "#fake hold\n#fake steer accept");
  req.live_lead = true;
  runner.start(41, req);

  REQUIRE(wait_until([&] {
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "out") continue;
      const json& msg = entry["msg"];
      if (msg.contains("result") && msg["result"].contains("turn") &&
          msg["result"]["turn"].value("id", "") == "7")
        return true;
    }
    return false;
  }));

  const SteerOffer offer = runner.steer(41, "s1", "[Nexus steering s1]\nhello");
  CHECK(offer == SteerOffer::submitted);

  const auto turns = collect(runner, 1);
  REQUIRE(turns.count(41) == 1);
  const auto& events = turns.at(41);
  int accepted_index = -1, finished_index = -1;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind == TurnEventKind::steer_accepted && events[i].ref == "s1")
      accepted_index = static_cast<int>(i);
    if (events[i].kind == TurnEventKind::finished) finished_index = static_cast<int>(i);
  }
  CHECK(accepted_index >= 0);
  CHECK(finished_index == static_cast<int>(events.size()) - 1);
  CHECK(accepted_index < finished_index);

  std::this_thread::sleep_for(200ms);
  const auto log = server_log(m.log);
  int steer_requests = 0;
  for (const json& entry : log) {
    if (entry.value("dir", "") != "in") continue;
    const json& msg = entry["msg"];
    CHECK_FALSE(msg.contains("jsonrpc"));
    const std::string method = msg.value("method", "");
    CHECK(method != "turn/interrupt");
    if (method == "turn/start") CHECK(msg["params"].value("threadId", "") == "T");
    if (method == "turn/steer") {
      ++steer_requests;
      const json& params = msg["params"];
      CHECK(params.value("threadId", "") == "T");
      CHECK(params.value("expectedTurnId", "") == "7");
      REQUIRE(params.contains("input"));
      REQUIRE(params["input"].is_array());
      REQUIRE(params["input"].size() == 1);
      CHECK(params["input"][0].value("type", "") == "text");
      CHECK(params["input"][0].value("text", "") == "[Nexus steering s1]\nhello");
    }
  }
  CHECK(steer_requests == 1);
  int turn_starts = 0;
  for (const json& entry : log) {
    if (entry.value("dir", "") == "in" && entry["msg"].value("method", "") == "turn/start")
      ++turn_starts;
  }
  CHECK(turn_starts == 1);
  CHECK_FALSE(has_exec_log(m.log));
}

TEST_CASE("Fake v2 server: stale steer is retry and a disconnect after write is uncertain") {
  for (const std::string mode : {"stale", "disconnect"}) {
    CAPTURE(mode);
    Machine m;
    Config config = with({codex_provider()});
    CliTurnRunner runner(config, m.host);
    TurnRequest req = request(m, "codex", "#fake hold\n#fake steer " + mode);
    req.live_lead = true;
    runner.start(41, req);
    REQUIRE(wait_until([&] {
      for (const json& entry : server_log(m.log)) {
        if (entry.value("dir", "") == "out" && entry["msg"].contains("result") &&
            entry["msg"]["result"].contains("turn"))
          return true;
      }
      return false;
    }));
    CHECK(runner.steer(41, "s1", "[Nexus steering s1]\nhello") == SteerOffer::submitted);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(41) == 1);
    const auto& events = turns.at(41);
    const auto* accepted = last_of(events, TurnEventKind::steer_accepted);
    CHECK(accepted == nullptr);
    const TurnEventKind expected =
        mode == "stale" ? TurnEventKind::steer_retry : TurnEventKind::steer_uncertain;
    const TurnEvent* resolved = last_of(events, expected);
    REQUIRE(resolved != nullptr);
    CHECK(resolved->ref == "s1");
    REQUIRE(events.back().kind == TurnEventKind::finished);
    CHECK(std::find_if(events.begin(), events.end(), [&](const TurnEvent& e) {
            return &e == resolved;
          }) != events.end());
    CHECK(&events.back() != resolved);
  }
}

TEST_CASE("Fake v2 server: approval requests decline and unsupported requests get -32601") {
  Machine m;
  Config config = with({codex_provider()});
  CliTurnRunner runner(config, m.host);
  runner.start(1, request(m, "codex", "#fake approval"));
  const auto turns = collect(runner, 1);
  REQUIRE(turns.count(1) == 1);
  REQUIRE(turns.at(1).back().kind == TurnEventKind::finished);

  REQUIRE(wait_until([&] {
    bool approval = false, unsupported = false;
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "in") continue;
      const json& msg = entry["msg"];
      if (!msg.contains("method")) {
        const json id = msg.value("id", json());
        if (id == "srv-1" && msg.contains("result") && msg["result"].value("decision", "") == "decline")
          approval = true;
        if (id == "srv-2" && msg.contains("error") &&
            msg["error"].value("code", 0) == -32601)
          unsupported = true;
      }
    }
    return approval && unsupported;
  }));
  bool approval = false, unsupported = false;
  for (const json& entry : server_log(m.log)) {
    if (entry.value("dir", "") != "in") continue;
    const json& msg = entry["msg"];
    if (msg.contains("method")) continue;
    if (msg.value("id", json()) == "srv-1") {
      REQUIRE(msg.contains("result"));
      CHECK(msg["result"].value("decision", "") == "decline");
      approval = true;
    }
    if (msg.value("id", json()) == "srv-2") {
      REQUIRE(msg.contains("error"));
      CHECK(msg["error"].value("code", 0) == -32601);
      unsupported = true;
    }
  }
  CHECK(approval);
  CHECK(unsupported);
}

TEST_CASE("Fake unsupported app server selects exec before dispatch") {
  Machine m;
  m.host.vars["NEXUS_FAKE_CODEX_APPSERVER_MODE"] = "unsupported";
  Config config = with({codex_provider()});
  CliTurnRunner runner(config, m.host);
  runner.start(1, request(m, "codex", "hello"));
  const auto turns = collect(runner, 1);
  REQUIRE(turns.count(1) == 1);
  const TurnEvent& end = turns.at(1).back();
  CHECK(end.kind == TurnEventKind::finished);
  CHECK(end.outcome == TurnOutcome::ok);
  CHECK(has_exec_log(m.log));
  CHECK_FALSE(has_appserver_log(m.log));
}

// ---- passive account snapshots -------------------------------------------------------

TEST_CASE("Claude publishes observed windows; DeepSeek never gets Claude quota") {
  {
    Machine m;
    Config config = with({claude_provider()});
    CliTurnRunner runner(config, m.host);
    TurnRequest req = request(m, "claude", "#fake replay " + utf8(fixture("claude_plain")));
    runner.start(1, req);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    AccountTelemetry telemetry;
    bool seen = false;
    REQUIRE(wait_until([&] {
      for (const AccountTelemetry& item : runner.poll_account()) {
        if (item.provider == "claude" && item.short_window && item.weekly_window) {
          telemetry = item;
          seen = true;
        }
      }
      return seen;
    }));
    CHECK(telemetry.short_window->label == "5-hour limit");
    CHECK(telemetry.weekly_window->label == "Weekly limit");
  }

  {
    Machine m;
    m.user["DEEPSEEK_API_KEY"] = "registry-only-key-0123456789";
    Config config = with({deepseek_provider()});
    CliTurnRunner runner(config, m.host);
    TurnRequest req = request(m, "deepseek", "#fake replay " + utf8(fixture("claude_plain")));
    runner.start(1, req);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    std::this_thread::sleep_for(200ms);
    for (int i = 0; i < 20; ++i) {
      for (const AccountTelemetry& item : runner.poll_account()) {
        if (item.provider == "deepseek") {
          CHECK_FALSE(item.short_window.has_value());
          CHECK_FALSE(item.weekly_window.has_value());
        }
      }
      std::this_thread::sleep_for(10ms);
    }
  }
}
