// Providers: live steering offers, partial streams, token snapshots, account telemetry and
// native consent. Spec: docs/design/nexus-live-workspace.md, Shared contracts and "providers"
// done checks, docs/design/provider-usage-and-marks.md, sections 3 and 6 (U1 to U12, U13d,
// U13f, U13j, M2 to M5 and M10), and the t1 user prompt design checks A1 to A9.
// No real provider, account or network: fake processes, recorded streams and an in-memory
// account HTTP adapter.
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
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

#include <nexus/cli_runner.h>
#include <nexus/events.h>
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
           ("nexus-provider-live-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++count));
    fs::create_directories(root);
    root = fs::canonical(root);  // the temporary folder can be reached through a link
    local = root / "local";
    home = root / "home";
    log = root / "log";
    workspace = root / u8"work \u010D";
    for (const fs::path& folder : {local, home, log, workspace}) fs::create_directories(folder);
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
  p.exe = nexus_test::fake_program("fake_cli").string();
  return p;
}

ProviderConfig deepseek_provider() {
  ProviderConfig p;
  p.id = "deepseek";
  p.label = "DeepSeek";
  p.kind = CliKind::claude;
  p.exe = nexus_test::fake_program("fake_cli").string();
  p.api_key_env = "DEEPSEEK_API_KEY";
  p.base_url = "https://api.deepseek.com/anthropic";
  return p;
}

ProviderConfig codex_provider() {
  ProviderConfig p;
  p.id = "codex";
  p.label = "Codex";
  p.kind = CliKind::codex;
  p.exe = nexus_test::fake_program("fake_codex_server").string();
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

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

bool same_path_text(std::string a, std::string b) {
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

std::vector<TurnEvent> pump_until(
    TurnRunner& runner, const std::function<bool(const std::vector<TurnEvent>&)>& reached,
    std::chrono::milliseconds limit = 10s) {
  std::vector<TurnEvent> events;
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    for (TurnEvent& event : runner.poll()) events.push_back(std::move(event));
    if (reached(events)) return events;
    std::this_thread::sleep_for(5ms);
  }
  return events;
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

const TurnEvent* approval_closed_event(const std::vector<TurnEvent>& events,
                                       PromptState state) {
  for (auto it = events.rbegin(); it != events.rend(); ++it)
    if (it->kind == TurnEventKind::approval_closed && it->prompt && it->prompt->state == state)
      return &*it;
  return nullptr;
}

int count_kind(const std::vector<TurnEvent>& events, TurnEventKind kind) {
  return static_cast<int>(
      std::count_if(events.begin(), events.end(), [&](const TurnEvent& e) { return e.kind == kind; }));
}

std::vector<json> response_messages(const Machine& m, const json& id) {
  std::vector<json> out;
  for (const json& entry : server_log(m.log)) {
    if (entry.value("dir", "") != "in") continue;
    const json& msg = entry["msg"];
    if (msg.contains("method") || !msg.contains("id")) continue;
    if (msg["id"] != id) continue;
    if (!msg.contains("result") && !msg.contains("error")) continue;
    out.push_back(msg);
  }
  return out;
}

std::vector<json> response_messages(const Machine& m) {
  std::vector<json> out;
  for (const json& entry : server_log(m.log)) {
    if (entry.value("dir", "") != "in") continue;
    const json& msg = entry["msg"];
    if (msg.contains("method") || !msg.contains("id")) continue;
    if (!msg.contains("result") && !msg.contains("error")) continue;
    out.push_back(msg);
  }
  return out;
}

// The fake logs a response before it ends the turn; allow for the file becoming visible.
std::vector<json> wait_for_responses(const Machine& m, const json& id, std::size_t count,
                                     std::chrono::milliseconds limit = 2s) {
  const auto end = std::chrono::steady_clock::now() + limit;
  for (;;) {
    std::vector<json> out = response_messages(m, id);
    if (out.size() >= count || std::chrono::steady_clock::now() >= end) return out;
    std::this_thread::sleep_for(5ms);
  }
}

json method_params(const Machine& m, const std::string& method, int nth = 0) {
  for (const json& entry : server_log(m.log)) {
    if (entry.value("dir", "") != "in") continue;
    const json& msg = entry["msg"];
    if (msg.value("method", "") != method) continue;
    if (nth-- == 0) return msg.value("params", json::object());
  }
  return json::object();
}

TurnRequest write_request(const Machine& m, std::string provider, std::string prompt,
                          std::vector<std::string> paths = {}) {
  TurnRequest r = request(m, std::move(provider), std::move(prompt));
  r.purpose = TurnPurpose::work;
  r.access = Access::write;
  r.paths = std::move(paths);
  return r;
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

  // Zero is a real value; bad fractions and bad timestamps are rejected field by field.
  const std::string zero =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":0,"resetsAt":10}})";
  const auto zero_window = parse_claude_windows(zero, 1);
  REQUIRE(zero_window.size() == 1);
  REQUIRE(zero_window[0].used_percent.has_value());
  CHECK(*zero_window[0].used_percent == doctest::Approx(0.0));

  // Use above the limit is real (provider-usage-and-marks.md, section 2).
  const std::string over_limit =
      R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":2.5,"resetsAt":10}})";
  const auto over = parse_claude_windows(over_limit, 1);
  REQUIRE(over.size() == 1);
  CHECK(over[0].used_percent.value_or(-1) == doctest::Approx(250.0));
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
    CHECK(fresh.problem.empty());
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
    CHECK(stale.probe_failed);
    CHECK(stale.problem == "DeepSeek rejected the API key");
    CHECK(stale.note == "Balance insufficient for API calls");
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
                                .exe = nexus_test::fake_program("fake_cli").string(),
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
    CAPTURE(c.provider.id);
    CAPTURE(c.provider.base_url);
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
    CAPTURE(event->tokens.input_tokens);
    CAPTURE(event->tokens.output_tokens);
    CAPTURE(event->tokens.final);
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

// The server's log shows a reply before the runner has read it, so the first offers can be early.
static SteerOffer steer_when_ready(CliTurnRunner& runner) {
  SteerOffer offer = SteerOffer::not_ready;
  wait_until([&] {
    offer = runner.steer(41, "s1", "[Nexus steering s1]\nhello");
    return offer != SteerOffer::not_ready;
  });
  return offer;
}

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

  CHECK(steer_when_ready(runner) == SteerOffer::submitted);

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
    CHECK(steer_when_ready(runner) == SteerOffer::submitted);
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
  // A1: the legacy #fake approval fixture stays on the fail-closed path.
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

// ---- native consent (t1 design, A2 to A9) -------------------------------------------

TEST_CASE("A2 enabled consent: command waits for approve and file waits for deny with typed replies") {
  SUBCASE("a command with integer id 17 waits for an explicit approve") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = true;
    std::mutex mutex;
    std::vector<NativeApprovalOperation> asked;
    NativeApprovalPolicy policy = [&](const TurnRequest&, const NativeApprovalOperation* op) {
      const std::lock_guard lock(mutex);
      if (!op) return true;
      asked.push_back(*op);
      return true;
    };
    CliTurnRunner runner(config, m.host, {}, policy);
    runner.start(1, write_request(m, "codex", "#fake consent-command"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(opened[0].prompt.kind == PromptKind::command);
    CHECK(opened[0].prompt.text == "echo test");
    CHECK(same_path_text(opened[0].prompt.cwd, utf8(m.workspace)));
    CHECK(opened[0].prompt.deadline_ms > 0);

    // Before the click the provider sees no decision.
    std::this_thread::sleep_for(150ms);
    CHECK(response_messages(m).empty());

    {
      const std::lock_guard lock(mutex);
      REQUIRE(asked.size() >= 1);
      CHECK(asked[0].kind == PromptKind::command);
      CHECK(asked[0].text == "echo test");
      CHECK(same_path_text(asked[0].cwd, utf8(m.workspace)));
    }
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                    ApprovalDecision::approve_once));
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::approved) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::approved) != nullptr);
    CHECK(count_kind(events, TurnEventKind::finished) == 1);
    const auto replies = response_messages(m, 17);
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == json::parse(R"({"id":17,"result":{"decision":"accept"}})"));
    CHECK(method_params(m, "thread/start").value("approvalPolicy", "") == "on-request");
    CHECK(method_params(m, "turn/start").value("approvalPolicy", "") == "on-request");
  }

  SUBCASE("an in-scope file change with string id 17 receives decline on Deny") {
    Machine m;
    Config config = with({codex_provider()});
    std::mutex mutex;
    std::vector<NativeApprovalOperation> asked;
    NativeApprovalPolicy policy = [&](const TurnRequest&, const NativeApprovalOperation* op) {
      if (!op) return true;
      const std::lock_guard lock(mutex);
      asked.push_back(*op);
      return true;
    };
    CliTurnRunner runner(config, m.host, {}, policy);
    runner.start(1, write_request(m, "codex", "#fake consent-file", {"src"}));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(opened[0].prompt.kind == PromptKind::file_change);
    CHECK(has(opened[0].prompt.text, "a.txt"));
    CHECK(has(opened[0].prompt.text, "-old"));
    CHECK(has(opened[0].prompt.text, "+new"));
    CHECK((has(opened[0].prompt.text, "update") || has(opened[0].prompt.text, "Update")));
    {
      const std::lock_guard lock(mutex);
      REQUIRE(asked.size() >= 1);
      CHECK(asked[0].kind == PromptKind::file_change);
      CHECK(has(asked[0].text, "a.txt"));
      CHECK(has(asked[0].text, "+new"));
    }
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                     ApprovalDecision::deny));
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::denied) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::denied) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    const auto replies = response_messages(m, "17");
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == json::parse(R"({"id":"17","result":{"decision":"decline"}})"));
  }
}

TEST_CASE("A3 ineligible and disallowed consent requests decline without an actionable card") {
  const auto run_case = [](const std::string& name, bool policy_present, bool host_allows,
                           Access access, bool allow_shell, const std::string& prompt,
                           const json& id, const std::vector<std::string>& paths = {}) {
    CAPTURE(name);
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = allow_shell;
    NativeApprovalPolicy policy = [host_allows](const TurnRequest&,
                                                const NativeApprovalOperation*) {
      return host_allows;
    };
    CliTurnRunner runner(config, m.host, {},
                         policy_present ? policy : NativeApprovalPolicy{});
    TurnRequest req = request(m, "codex", prompt);
    req.purpose = TurnPurpose::work;
    req.access = access;
    req.paths = paths;
    runner.start(1, req);
    const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return count_kind(es, TurnEventKind::finished) == 1;
    });
    CHECK(opened_prompts(events).empty());
    REQUIRE(count_kind(events, TurnEventKind::finished) == 1);
    const auto replies = response_messages(m, id);
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == json{{"id", id}, {"result", {{"decision", "decline"}}}});
    // Every denial without a question gives a visible notice.
    bool notice = false;
    for (const TurnEvent& event : events)
      if (event.kind == TurnEventKind::notice &&
          event.text.starts_with(nexus_test::kRefusedPrefix))
        notice = true;
    CHECK(notice);
    if (!policy_present || !host_allows)
      CHECK(method_params(m, "thread/start").value("approvalPolicy", "") == "never");
  };

  run_case("host gate absent", false, false, Access::write, true,
           "#fake consent-command", 17);
  run_case("host denied", true, false, Access::write, true, "#fake consent-command", 17);
  run_case("read-only task", true, true, Access::read, true, "#fake consent-command", 17);
  run_case("scope escaping patch", true, true, Access::write, false,
           "#fake consent-file escape", "17");
  run_case("patch outside the assigned paths", true, true, Access::write, false,
           "#fake consent-file", "17", {"docs"});
  run_case("command cwd outside the workspace", true, true, Access::write, true,
           "#fake consent-command outside-cwd", 17);
  run_case("file update moving outside the workspace", true, true, Access::write, false,
           "#fake consent-file move-outside", "17");
  run_case("grantRoot", true, true, Access::write, false, "#fake consent-file grant-root",
           "17");
  run_case("explicit decisions without accept", true, true, Access::write, true,
           "#fake consent-command no-accept", 17);

  SUBCASE("a command with allow_shell off opens a card") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = false;
    NativeApprovalPolicy allow = [](const TurnRequest&, const NativeApprovalOperation*) {
      return true;
    };
    CliTurnRunner runner(config, m.host, {}, allow);
    runner.start(1, write_request(m, "codex", "#fake consent-command"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(opened[0].prompt.kind == PromptKind::command);
    CHECK(opened[0].prompt.text == "echo test");
    CHECK(same_path_text(opened[0].prompt.cwd, utf8(m.workspace)));
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                     ApprovalDecision::approve_once));
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::approved) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::approved) != nullptr);
    CHECK(method_params(m, "thread/start").value("approvalPolicy", "") == "on-request");
  }

  SUBCASE("host revocation between opening and send writes decline and closes denied") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = true;
    std::atomic<bool> allow{true};
    NativeApprovalPolicy policy = [&](const TurnRequest&, const NativeApprovalOperation*) {
      return allow.load();
    };
    CliTurnRunner runner(config, m.host, {}, policy);
    runner.start(1, write_request(m, "codex", "#fake consent-command"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    allow.store(false);
    runner.respond_to_approval(opened[0].turn, opened[0].handle,
                               ApprovalDecision::approve_once);
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::denied) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::denied) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    const auto replies = response_messages(m, 17);
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == json::parse(R"({"id":17,"result":{"decision":"decline"}})"));
  }
}

TEST_CASE("A4 consent correlation keeps processes and typed IDs separate and answers once") {
  Machine a, b;
  Config config_a = with({codex_provider()});
  Config config_b = with({codex_provider()});
  config_a.allow_shell = true;
  config_b.allow_shell = true;
  NativeApprovalPolicy allow = [](const TurnRequest&, const NativeApprovalOperation*) {
    return true;
  };
  CliTurnRunner runner_a(config_a, a.host, {}, allow);
  CliTurnRunner runner_b(config_b, b.host, {}, allow);
  runner_a.start(1, write_request(
                       a, "codex",
                       "#fake consent-command id=str:17 cmd=one\n"
                       "#fake consent-command id=int:17 cmd=two"));
  runner_b.start(1, write_request(b, "codex", "#fake consent-command id=str:17 cmd=one"));

  const auto events_a = pump_until(runner_a, [](const std::vector<TurnEvent>& es) {
    return opened_prompts(es).size() == 2;
  });
  const auto events_b = pump_until(runner_b, [](const std::vector<TurnEvent>& es) {
    return opened_prompts(es).size() == 1;
  });
  const auto opened_a = opened_prompts(events_a);
  const auto opened_b = opened_prompts(events_b);
  REQUIRE(opened_a.size() == 2);
  REQUIRE(opened_b.size() == 1);
  OpenedPrompt string_one, integer_two;
  for (const OpenedPrompt& item : opened_a) {
    if (item.prompt.text == "echo one") string_one = item;
    if (item.prompt.text == "echo two") integer_two = item;
  }
  REQUIRE_FALSE(string_one.handle.empty());
  REQUIRE_FALSE(integer_two.handle.empty());
  CHECK(opened_b[0].prompt.text == "echo one");

  // Respond out of order across the processes and ID types.
  CHECK(runner_b.respond_to_approval(opened_b[0].turn, opened_b[0].handle,
                                     ApprovalDecision::approve_once));
  CHECK(runner_a.respond_to_approval(integer_two.turn, integer_two.handle,
                                     ApprovalDecision::deny));
  CHECK(runner_a.respond_to_approval(string_one.turn, string_one.handle,
                                     ApprovalDecision::approve_once));
  // A second click consumes nothing and writes nothing.
  CHECK_FALSE(runner_a.respond_to_approval(string_one.turn, string_one.handle,
                                           ApprovalDecision::approve_once));

  const auto closed_a = pump_until(runner_a, [](const std::vector<TurnEvent>& es) {
    return approval_closed_event(es, PromptState::approved) != nullptr &&
           approval_closed_event(es, PromptState::denied) != nullptr &&
           count_kind(es, TurnEventKind::finished) == 1;
  });
  const auto closed_b = pump_until(runner_b, [](const std::vector<TurnEvent>& es) {
    return approval_closed_event(es, PromptState::approved) != nullptr &&
           count_kind(es, TurnEventKind::finished) == 1;
  });
  REQUIRE(approval_closed_event(closed_a, PromptState::approved) != nullptr);
  REQUIRE(approval_closed_event(closed_a, PromptState::denied) != nullptr);
  REQUIRE(approval_closed_event(closed_b, PromptState::approved) != nullptr);

  const auto replies_a = response_messages(a);
  REQUIRE(replies_a.size() == 2);
  int integer_declined = 0, string_accepted = 0;
  for (const json& reply : replies_a) {
    if (reply["id"] == 17 && reply["result"] == json{{"decision", "decline"}})
      ++integer_declined;
    if (reply["id"] == "17" && reply["result"] == json{{"decision", "accept"}})
      ++string_accepted;
  }
  CHECK(integer_declined == 1);
  CHECK(string_accepted == 1);
  const auto replies_b = response_messages(b);
  REQUIRE(replies_b.size() == 1);
  CHECK(replies_b[0] == json::parse(R"({"id":"17","result":{"decision":"accept"}})"));
}

TEST_CASE("A5 consent validation: early waits for ACK and item, malformed declines, object id fails") {
  const auto allow_policy = [](const TurnRequest&, const NativeApprovalOperation* op) {
    if (!op) return true;
    return op->kind == PromptKind::command || op->kind == PromptKind::file_change;
  };

  SUBCASE("an early request opens once, after the session and matching item") {
    bool checked = false;
    for (int attempt = 0; attempt < 3 && !checked; ++attempt) {
      CAPTURE(attempt);
      Machine m;
      Config config = with({codex_provider()});
      config.allow_shell = true;
      CliTurnRunner runner(config, m.host, {}, allow_policy);
      runner.start(1, write_request(m, "codex", "#fake consent-command early"));
      auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
        return !opened_prompts(es).empty() ||
               count_kind(es, TurnEventKind::finished) == 1;
      });
      // A loaded machine can trip the 5 s App Server startup guard; try the fake again.
      if (has_exec_log(m.log)) continue;
      checked = true;
      REQUIRE(opened_prompts(events).size() == 1);
      int session_index = -1, open_index = -1;
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].kind == TurnEventKind::session && session_index < 0)
          session_index = static_cast<int>(i);
        if (events[i].kind == TurnEventKind::approval_opened && open_index < 0)
          open_index = static_cast<int>(i);
      }
      CHECK(session_index >= 0);
      CHECK(open_index > session_index);
      const auto opened = opened_prompts(events);
      CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                       ApprovalDecision::approve_once));
      events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
        return approval_closed_event(es, PromptState::approved) != nullptr &&
               count_kind(es, TurnEventKind::finished) == 1;
      });
      REQUIRE(approval_closed_event(events, PromptState::approved) != nullptr);
    }
    REQUIRE(checked);
  }

  SUBCASE("wrong turn, missing item, cwd or diff give no card and one decline") {
    for (const auto& [name, command, prompt, id] :
         std::vector<std::tuple<std::string, bool, std::string, json>>{
             {"wrong turn", true, "#fake consent-command wrong-turn", 17},
             {"missing item", true, "#fake consent-command no-item", 17},
             {"missing cwd", true, "#fake consent-command no-cwd", 17},
             {"missing diff", false, "#fake consent-file no-diff", "17"}}) {
      CAPTURE(name);
      bool checked = false;
      for (int attempt = 0; attempt < 3 && !checked; ++attempt) {
        CAPTURE(attempt);
        Machine m;
        Config config = with({codex_provider()});
        config.allow_shell = command;
        CliTurnRunner runner(config, m.host, {}, allow_policy);
        runner.start(1, write_request(m, "codex", prompt));
        const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
          return count_kind(es, TurnEventKind::finished) == 1;
        });
        if (has_exec_log(m.log)) continue;  // startup guard timed out under load
        checked = true;
        CHECK(opened_prompts(events).empty());
        const auto replies = wait_for_responses(m, id, 1);
        REQUIRE(replies.size() == 1);
        CHECK(replies[0] == json{{"id", id}, {"result", {{"decision", "decline"}}}});
      }
      CHECK_MESSAGE(checked, "Codex App Server fell back to exec before answering");
    }
  }

  SUBCASE("an object id closes the turn with Invalid Codex approval request") {
    bool checked = false;
    for (int attempt = 0; attempt < 3 && !checked; ++attempt) {
      CAPTURE(attempt);
      Machine m;
      Config config = with({codex_provider()});
      config.allow_shell = true;
      CliTurnRunner runner(config, m.host, {}, allow_policy);
      runner.start(1, write_request(m, "codex", "#fake consent-command id=obj"));
      const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
        return count_kind(es, TurnEventKind::finished) == 1;
      });
      if (has_exec_log(m.log)) continue;  // startup guard timed out under load
      checked = true;
      CHECK(opened_prompts(events).empty());
      const TurnEvent* end = last_of(events, TurnEventKind::finished);
      REQUIRE(end != nullptr);
      CHECK(end->outcome == TurnOutcome::failed);
      CHECK(end->text == "Invalid Codex approval request");
      CHECK(response_messages(m).empty());
    }
    REQUIRE(checked);
  }
}

TEST_CASE("A6 consent withdrawal and cancel close without an accept") {
  const auto allow_policy = [](const TurnRequest&, const NativeApprovalOperation* op) {
    if (!op) return true;
    return op->kind == PromptKind::command;
  };

  SUBCASE("a provider withdrawal is withdrawn and a late click consumes nothing") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = true;
    CliTurnRunner runner(config, m.host, {}, allow_policy);
    runner.start(1, write_request(m, "codex", "#fake consent-command withdraw"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return opened_prompts(es).size() == 1 &&
             approval_closed_event(es, PromptState::withdrawn) != nullptr;
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    REQUIRE(approval_closed_event(events, PromptState::withdrawn) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    CHECK_FALSE(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                           ApprovalDecision::approve_once));
    CHECK(response_messages(m, 17).empty());
    if (count_kind(events, TurnEventKind::finished) == 0) {
      auto more = pump_until(runner, [](const std::vector<TurnEvent>& es) {
        return count_kind(es, TurnEventKind::finished) == 1;
      });
      events.insert(events.end(), more.begin(), more.end());
    }
    CHECK(count_kind(events, TurnEventKind::finished) == 1);
  }

  SUBCASE("cancellation while waiting declines and ends cancelled with one finished event") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = true;
    CliTurnRunner runner(config, m.host, {}, allow_policy);
    runner.start(1, write_request(m, "codex", "#fake consent-command"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    REQUIRE(opened_prompts(events).size() == 1);
    runner.cancel(1);
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::cancelled) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::cancelled) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    const auto replies = response_messages(m, 17);
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == json::parse(R"({"id":17,"result":{"decision":"decline"}})"));
    REQUIRE(count_kind(events, TurnEventKind::finished) == 1);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::cancelled);
  }
}

TEST_CASE("A7 accepted consent that cannot resolve is uncertain; a failed operation stays approved") {
  const auto allow_policy = [](const TurnRequest&, const NativeApprovalOperation* op) {
    if (!op) return true;
    return op->kind == PromptKind::command;
  };

  SUBCASE("disconnect after accept is uncertain and is not resent or retried") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = true;
    CliTurnRunner runner(config, m.host, {}, allow_policy);
    runner.start(1, write_request(m, "codex", "#fake consent-command disconnect-accept"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                     ApprovalDecision::approve_once));
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::uncertain) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::uncertain) != nullptr);
    CHECK(approval_closed_event(events, PromptState::approved) == nullptr);
    const auto replies = response_messages(m, 17);
    REQUIRE(replies.size() == 1);
    CHECK(replies[0] == json::parse(R"({"id":17,"result":{"decision":"accept"}})"));
    CHECK_FALSE(has_exec_log(m.log));
    int turn_starts = 0;
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "in") continue;
      if (entry["msg"].value("method", "") == "turn/start") ++turn_starts;
    }
    CHECK(turn_starts == 1);
    CHECK(last_of(events, TurnEventKind::finished)->outcome == TurnOutcome::failed);
  }

  SUBCASE("a resolved accept stays approved when the operation then fails") {
    Machine m;
    Config config = with({codex_provider()});
    config.allow_shell = true;
    CliTurnRunner runner(config, m.host, {}, allow_policy);
    runner.start(1, write_request(m, "codex", "#fake consent-command resolve-fail"));
    auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return !opened_prompts(es).empty();
    });
    const auto opened = opened_prompts(events);
    REQUIRE(opened.size() == 1);
    CHECK(runner.respond_to_approval(opened[0].turn, opened[0].handle,
                                     ApprovalDecision::approve_once));
    events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
      return approval_closed_event(es, PromptState::approved) != nullptr &&
             count_kind(es, TurnEventKind::finished) == 1;
    });
    REQUIRE(approval_closed_event(events, PromptState::approved) != nullptr);
    const bool failed_tool = std::any_of(events.begin(), events.end(), [](const TurnEvent& e) {
      return e.kind == TurnEventKind::tool_finished && e.error;
    });
    CHECK(failed_tool);
  }
}

TEST_CASE("A8 an account probe approval declines immediately with no prompt") {
  Machine m;
  Config config = with({codex_provider()});
  m.host.vars["NEXUS_FAKE_ACCOUNT_APPROVAL"] = "command";
  CliTurnRunner runner(config, m.host);
  runner.refresh_account("codex");
  std::vector<TurnEvent> events;
  const bool saw = wait_until([&] {
    for (TurnEvent& event : runner.poll()) events.push_back(std::move(event));
    bool requested = false, declined = false;
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") == "out" &&
          entry["msg"].value("method", "") == "item/commandExecution/requestApproval")
        requested = true;
      if (entry.value("dir", "") == "in" && !entry["msg"].contains("method") &&
          entry["msg"].value("id", json()) == "acct-1" && entry["msg"].contains("result") &&
          entry["msg"]["result"].value("decision", "") == "decline")
        declined = true;
    }
    return requested && declined;
  });
  REQUIRE(saw);
  for (TurnEvent& event : runner.poll()) events.push_back(std::move(event));
  CHECK(opened_prompts(events).empty());
  const auto replies = response_messages(m, "acct-1");
  REQUIRE(replies.size() == 1);
  CHECK(replies[0] == json::parse(R"({"id":"acct-1","result":{"decision":"decline"}})"));
}

TEST_CASE("A9 a configured secret across the preview boundary declines and appears in no event") {
  Machine m;
  const std::string secret = "nexus-secret-key-0123456789";
  m.host.vars["NEXUS_TEST_SECRET"] = secret;
  const fs::path secret_file = m.root / "secret.txt";
  write_file(secret_file, secret);
  Config config = with({codex_provider()});
  ProviderConfig other;
  other.id = "other";
  other.label = "Other";
  other.kind = CliKind::claude;
  other.api_key_env = "NEXUS_TEST_SECRET";
  other.enabled = false;
  config.providers.push_back(other);
  config.allow_shell = true;
  NativeApprovalPolicy allow = [](const TurnRequest&, const NativeApprovalOperation*) {
    return true;
  };
  CliTurnRunner runner(config, m.host, {}, allow);
  runner.start(1, write_request(m, "codex",
                                "#fake consent-command secretfile=" + utf8(secret_file)));
  const auto events = pump_until(runner, [](const std::vector<TurnEvent>& es) {
    return count_kind(es, TurnEventKind::finished) == 1;
  });
  CHECK(opened_prompts(events).empty());
  bool wire_had_secret = false;
  for (const json& entry : server_log(m.log)) {
    if (entry.value("dir", "") != "out") continue;
    if (entry["msg"].value("method", "") != "item/commandExecution/requestApproval") continue;
    if (entry["msg"].dump().find(secret) != std::string::npos) wire_had_secret = true;
  }
  CHECK(wire_had_secret);
  const auto replies = response_messages(m, 17);
  REQUIRE(replies.size() == 1);
  CHECK(replies[0] == json::parse(R"({"id":17,"result":{"decision":"decline"}})"));
  for (const TurnEvent& event : events) {
    CHECK(event.text.find(secret) == std::string::npos);
    CHECK(event.ref.find(secret) == std::string::npos);
    CHECK(event.result.find(secret) == std::string::npos);
    if (event.prompt) {
      CHECK(event.prompt->text.find(secret) == std::string::npos);
      CHECK(event.prompt->cwd.find(secret) == std::string::npos);
    }
  }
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

// ---- usage rules shared by the core and the app (provider-usage-and-marks.md) -----------

namespace {

constexpr std::int64_t NOW = 1'800'000'000'000;

UsageWindow usage_window(std::string id, std::optional<double> percent,
                         std::optional<std::int64_t> resets_ms, std::int64_t observed_ms) {
  UsageWindow window;
  window.id = std::move(id);
  window.used_percent = percent;
  window.resets_ms = resets_ms;
  window.observed_ms = observed_ms;
  window.state = MeterState::fresh;
  return window;
}

std::string claude_flat(const std::string& utilization) {
  return R"({"type":"rate_limit_event","rate_limit_info":{"rateLimitType":"five_hour","utilization":)" +
         utilization + R"(,"resetsAt":1800003600}})";
}

std::string codex_primary(const std::string& percent) {
  return R"({"id":2,"result":{"rateLimitsByLimitId":{"codex":{"primary":{"usedPercent":)" +
         percent + R"(,"windowDurationMins":300,"resetsAt":1800003600}}}}})";
}

// Two readable buckets: 25% of 300 minutes and 60% of 10080 minutes. Reset in the year 2100.
const std::string kBuckets =
    R"("primary":{"usedPercent":25,"windowDurationMins":300,"resetsAt":4102444800},)"
    R"("secondary":{"usedPercent":60,"windowDurationMins":10080,"resetsAt":4102444800})";

const std::string kNoLimits = "No usage limits reported for this account";
const std::string kUnknownFormat = "Codex sent usage in an unknown format";
const std::string kSignIn = "Sign in to Codex with ChatGPT to see usage";
const std::string kOldCodex = "This Codex version does not report usage";
const std::string kReadFailed = "Codex could not read usage";

void check_both_windows(const std::vector<UsageWindow>& windows) {
  REQUIRE(windows.size() == 2);
  const auto short_window = window_with_label(windows, "5h limit");
  const auto weekly = window_with_label(windows, "Weekly limit");
  REQUIRE(short_window.has_value());
  REQUIRE(weekly.has_value());
  CHECK(short_window->id == "300m");
  CHECK(weekly->id == "10080m");
  CHECK(short_window->used_percent.value_or(-1) == doctest::Approx(25.0));
  CHECK(weekly->used_percent.value_or(-1) == doctest::Approx(60.0));
}

// A reply without windows, or with the wrong ones, is described by these two values.
void check_reply(const std::string& line, bool complete, const std::string& problem) {
  CAPTURE(line);
  const AccountReply reply = parse_codex_account(line, NOW);
  CHECK(reply.windows.empty());
  CHECK(reply.complete == complete);
  CHECK(reply.problem == problem);
}

}  // namespace

TEST_CASE("U1 a newer window supersedes unless it only loses the percentage of the same period") {
  const std::optional<UsageWindow> prior = usage_window("five_hour", 25.0, NOW + 3'600'000, NOW);
  const auto without_percent = [](std::optional<std::int64_t> resets_ms) {
    return usage_window("five_hour", std::nullopt, resets_ms, NOW + 1);
  };
  CHECK_FALSE(supersedes(without_percent(NOW + 3'600'000), prior));
  CHECK_FALSE(supersedes(without_percent(NOW + 3'600'000 + 59'999), prior));
  CHECK_FALSE(supersedes(without_percent(NOW + 3'600'000 + 60'000), prior));
  CHECK_FALSE(supersedes(without_percent(NOW + 3'600'000 - 60'000), prior));
  CHECK(supersedes(without_percent(NOW + 3'600'000 + 60'001), prior));
  CHECK(supersedes(usage_window("five_hour", 30.0, NOW + 3'600'000, NOW + 1), prior));
  CHECK_FALSE(supersedes(usage_window("five_hour", 30.0, NOW + 3'600'000, NOW - 1), prior));
  CHECK(supersedes(without_percent(NOW + 3'600'000), std::nullopt));

  // The rule needs the same id, and a percentage to lose.
  CHECK(supersedes(usage_window("300m", std::nullopt, NOW + 3'600'000, NOW + 1), prior));
  const std::optional<UsageWindow> bare =
      usage_window("five_hour", std::nullopt, NOW + 3'600'000, NOW);
  CHECK(supersedes(without_percent(NOW + 3'600'000), bare));
}

TEST_CASE("U2 usage is stale after five minutes, at its reset or when marked") {
  UsageWindow window = usage_window("five_hour", 25.0, std::nullopt, NOW);
  CHECK_FALSE(usage_stale(window, NOW + 300'000));
  CHECK(usage_stale(window, NOW + 300'001));

  window.resets_ms = NOW + 10;
  CHECK_FALSE(usage_stale(window, NOW + 9));
  CHECK(usage_stale(window, NOW + 10));

  window.resets_ms.reset();
  window.state = MeterState::stale;
  CHECK(usage_stale(window, NOW));
}

TEST_CASE("U3 the window id decides the label and the weekly slot") {
  CHECK(usage_window_label("five_hour") == "5-hour limit");
  CHECK(usage_window_label("seven_day") == "Weekly limit");
  CHECK(usage_window_label("10080m") == "Weekly limit");
  CHECK(usage_window_label("300m") == "5h limit");
  CHECK(usage_window_label("15m") == "15m limit");
  CHECK(usage_window_label("2880m") == "2d limit");
  for (const char* unknown : {"0m", "015m", "10081m", "abc", "", "m", "-5m", "300", "300mm",
                              "99999999999999999999m"}) {
    CAPTURE(unknown);
    CHECK(usage_window_label(unknown).empty());
    CHECK_FALSE(is_weekly_window(unknown));
  }
  CHECK(is_weekly_window("seven_day"));
  CHECK(is_weekly_window("10080m"));
  CHECK_FALSE(is_weekly_window("five_hour"));
  CHECK_FALSE(is_weekly_window("300m"));
}

TEST_CASE("U4 percentages from 0 to 1000 are accepted, others leave the reset time") {
  struct Case {
    const char* sent;
    std::optional<double> percent;
  };
  for (const Case& c : {Case{"1.12", 112.0}, Case{"2.5", 250.0}, Case{"10", 1000.0},
                        Case{"10.5", std::nullopt}, Case{"-0.1", std::nullopt}}) {
    CAPTURE(c.sent);
    const auto windows = parse_claude_windows(claude_flat(c.sent), NOW);
    REQUIRE(windows.size() == 1);
    CHECK(windows[0].resets_ms == NOW + 3'600'000);
    REQUIRE(windows[0].used_percent.has_value() == c.percent.has_value());
    if (c.percent) CHECK(*windows[0].used_percent == doctest::Approx(*c.percent));
  }
  for (const Case& c : {Case{"112", 112.0}, Case{"1000", 1000.0}, Case{"1001", std::nullopt},
                        Case{"-1", std::nullopt}}) {
    CAPTURE(c.sent);
    const auto windows = parse_codex_windows(codex_primary(c.sent), NOW);
    REQUIRE(windows.size() == 1);
    CHECK(windows[0].resets_ms == NOW + 3'600'000);
    REQUIRE(windows[0].used_percent.has_value() == c.percent.has_value());
    if (c.percent) CHECK(*windows[0].used_percent == doctest::Approx(*c.percent));
  }
}

TEST_CASE("U5 Codex limits without a limit id count as codex") {
  for (const std::string id : {R"("limitId":null,)", "", R"("limitId":"codex",)"}) {
    CAPTURE(id);
    const std::string snapshot = R"("rateLimits":{)" + id + kBuckets + "}";
    const AccountReply reply =
        parse_codex_account(R"({"id":2,"result":{)" + snapshot + "}}", NOW);
    check_both_windows(reply.windows);
    CHECK(reply.complete);
    CHECK(reply.problem.empty());
    // Notifications choose their bucket in the same way.
    check_both_windows(parse_codex_windows(
        R"({"method":"account/rateLimits/updated","params":{)" + snapshot + "}}", NOW));
  }
  // The map wins only if its codex entry is an object.
  const AccountReply fallback = parse_codex_account(
      R"({"id":2,"result":{"rateLimitsByLimitId":{"codex":null},"rateLimits":{"limitId":null,)" +
          kBuckets + "}}}",
      NOW);
  check_both_windows(fallback.windows);
  CHECK(fallback.complete);
}

TEST_CASE("U6 the limits of another id are not shown as Codex usage") {
  const std::string snapshot = R"("rateLimits":{"limitId":"other",)" + kBuckets + "}";
  check_reply(R"({"id":2,"result":{)" + snapshot + "}}", false, kUnknownFormat);
  CHECK(parse_codex_windows(
            R"({"method":"account/rateLimits/updated","params":{)" + snapshot + "}}", NOW)
            .empty());
}

TEST_CASE("U7 a Codex account without limits differs from a reply that is not understood") {
  check_reply(
      R"({"id":2,"result":{"rateLimitsByLimitId":{"codex":{"primary":null,"secondary":null}}}})",
      true, kNoLimits);
  check_reply(
      R"({"id":2,"result":{"rateLimits":{"limitId":"codex","primary":null,"secondary":null}}})",
      true, kNoLimits);

  // Only two present and null slots say "no limits". The rest is not understood.
  check_reply(R"({"id":2,"result":null})", false, kUnknownFormat);
  check_reply(R"({"id":2,"result":{"rateLimitsByLimitId":{}}})", false, kUnknownFormat);
  check_reply(R"({"id":2,"result":{"rateLimits":null,"rateLimitsByLimitId":null}})", false,
              kUnknownFormat);
  check_reply(R"({"id":2,"result":{"rateLimits":{"limitId":null}}})", false, kUnknownFormat);
  check_reply(R"({"id":2,"result":{"rateLimits":{"limitId":"codex","primary":null}}})", false,
              kUnknownFormat);
  check_reply(R"({"id":2,"result":{}})", false, kUnknownFormat);
  check_reply(R"({"id":2,"result":{"rateLimits":null}})", false, kUnknownFormat);
  check_reply(R"({"id":2,"result":{"rateLimitsByLimitId":{"other":{"primary":null}}}})", false,
              kUnknownFormat);
  check_reply(R"({"id":2,"result":[]})", false, kUnknownFormat);
}

TEST_CASE("U8 one unreadable Codex bucket makes the reply partial") {
  const std::string primary = R"("primary":{"usedPercent":25,"windowDurationMins":300})";
  const AccountReply partial = parse_codex_account(
      R"({"id":2,"result":{"rateLimits":{)" + primary +
          R"(,"secondary":{"usedPercent":60,"windowDurationMins":null}}}})",
      NOW);
  REQUIRE(partial.windows.size() == 1);
  CHECK(partial.windows[0].id == "300m");
  CHECK_FALSE(partial.complete);
  CHECK(partial.problem.empty());

  check_reply(
      R"({"id":2,"result":{"rateLimits":{"primary":{"usedPercent":25,"windowDurationMins":null}}}})",
      false, kUnknownFormat);

  // The longer of two short windows is not shown, but it was readable.
  const AccountReply two_short = parse_codex_account(
      R"({"id":2,"result":{"rateLimits":{)" + primary +
          R"(,"secondary":{"usedPercent":60,"windowDurationMins":15}}}})",
      NOW);
  REQUIRE(two_short.windows.size() == 1);
  CHECK(two_short.windows[0].id == "15m");
  CHECK(two_short.complete);
  CHECK(two_short.problem.empty());
}

TEST_CASE("U9 Codex errors become fixed texts and never quote the provider") {
  const auto error = [](int code, const std::string& message) {
    return json{{"id", 2}, {"error", {{"code", code}, {"message", message}}}}.dump();
  };
  check_reply(error(-32600, "codex account authentication required to read rate limits"), true,
              kSignIn);
  check_reply(error(-32000, "Authentication Required"), true, kSignIn);
  check_reply(error(-32600, "Invalid request: unknown variant `account/rateLimits/read`"), true,
              kOldCodex);
  check_reply(error(-32601, "Method not found"), true, kOldCodex);
  // The exact comparison also shows that the secret is not in the text.
  check_reply(error(-32000, "secret-token-123"), false, kReadFailed);
  check_reply(R"({"id":2,"error":{"code":"x","message":5}})", false, kReadFailed);

  for (const char* broken : {"", "broken", "[]", "{\"id\":2,\"result\":"}) {
    CAPTURE(broken);
    AccountReply reply;
    CHECK_NOTHROW(reply = parse_codex_account(broken, NOW));
    CHECK(reply.windows.empty());
    CHECK_FALSE(reply.complete);
  }
}

TEST_CASE("U10 the account settings decide which meter a provider has") {
  const Config defaults = Config::defaults();
  REQUIRE(defaults.providers.size() == 4);
  const ProviderConfig claude = defaults.providers[0], codex = defaults.providers[1],
                       gemini = defaults.providers[2], deepseek = defaults.providers[3];
  CHECK(account_meter(claude) == AccountMeter::claude_limits);
  CHECK(account_meter(codex) == AccountMeter::codex_limits);
  CHECK(account_meter(gemini) == AccountMeter::antigravity_limits);
  CHECK(account_meter(deepseek) == AccountMeter::deepseek_balance);

  const auto changed = [](ProviderConfig provider, auto change) {
    change(provider);
    return account_meter(provider);
  };
  CHECK(changed(codex, [](auto& p) { p.id = "codex-2"; }) == AccountMeter::codex_limits);
  CHECK(changed(codex, [](auto& p) { p.base_url = "https://other.test"; }) == AccountMeter::none);
  CHECK(changed(codex, [](auto& p) { p.api_key_env = "KEY"; }) == AccountMeter::none);
  CHECK(changed(claude, [](auto& p) { p.base_url = "https://other.test"; }) == AccountMeter::none);
  CHECK(changed(claude, [](auto& p) { p.api_key_env = "KEY"; }) == AccountMeter::none);
  CHECK(changed(claude, [](auto& p) { p.id = "claude-2"; }) == AccountMeter::none);
  CHECK(changed(deepseek, [](auto& p) { p.base_url = "https://other.test"; }) ==
        AccountMeter::none);
  for (const ProviderConfig& provider : defaults.providers) {
    CAPTURE(provider.id);
    CHECK(changed(provider, [](auto& p) { p.enabled = false; }) == AccountMeter::none);
  }
}

// ---- account reads by the runner ---------------------------------------------------------

namespace {

// A runner whose fake Codex answers a usage read with what the file holds at that moment.
struct CodexReads {
  explicit CodexReads(const std::string& first, ProviderConfig provider = codex_provider())
      : id(provider.id) {
    answer(first);
    m.host.vars["NEXUS_FAKE_RATE_LIMITS_FILE"] = utf8(m.root / "limits.txt");
    runner = std::make_unique<CliTurnRunner>(with({std::move(provider)}), m.host);
    runner->refresh_account(id);
  }
  void answer(const std::string& reply) { write_file(m.root / "limits.txt", reply); }

  Machine m;
  std::string id;
  std::unique_ptr<CliTurnRunner> runner;
};

const std::string kGoodReply =
    R"("result":{"rateLimitsByLimitId":{"codex":{"limitId":"codex",)" + kBuckets + "}}}";

}  // namespace

namespace {

// One notification of a window during a turn, for a prompt.
std::string limits(const char* slot, double percent, int minutes, bool reset) {
  json window = {{"usedPercent", percent}, {"windowDurationMins", minutes}};
  if (reset) window["resetsAt"] = 4102444800;
  return "\n#fake limits " + json{{"limitId", "codex"}, {slot, window}}.dump();
}
const std::string kShort25 = limits("primary", 25, 300, true);
const std::string kShort10 = limits("primary", 10, 300, false);  // less use: another period

// Runs one turn. The account is not polled.
void run_turn(CliTurnRunner& runner, const Machine& m, std::uint64_t id, const std::string& prompt) {
  runner.start(id, request(m, "codex", "hello" + prompt));
  const auto turns = collect(runner, 1);
  REQUIRE(turns.count(id) == 1);
  const TurnEvent* end = last_of(turns.at(id), TurnEventKind::finished);
  REQUIRE(end != nullptr);
  REQUIRE(end->outcome == TurnOutcome::ok);
}

// How many servers got a usage read and have ended.
int ended_reads(const Machine& m) {
  int ended = 0;
  for (const auto& entry : fs::directory_iterator(m.log)) {
    if (read_file(entry.path()).find("account/rateLimits/read") == std::string::npos) continue;
    const std::string name = utf8(entry.path().filename());
    if (name.starts_with("appserver-") && name.ends_with(".jsonl")) {
      const unsigned long pid = std::stoul(name.substr(10, name.size() - 16));
      if (nexus_test::process_alive(pid)) continue;
    }
    ++ended;
  }
  return ended;
}

// Waits until the result of a read is there, without polling the account.
void await_read(const Machine& m, int nth) {
  REQUIRE(wait_until([&] { return ended_reads(m) >= nth; }, 25s));
  std::this_thread::sleep_for(500ms);  // from the end of the server to the snapshot
}

// All that happened since the last poll is one snapshot.
AccountTelemetry only_snapshot(CliTurnRunner& runner) {
  const std::vector<AccountTelemetry> items = runner.poll_account();
  REQUIRE(items.size() == 1);
  CHECK(items[0].provider == "codex");
  return items[0];
}

double percent_of(const std::optional<UsageWindow>& window) {
  return window ? window->used_percent.value_or(-1) : -1;
}

// U13j, second part: a complete read clears, the next one fails, and nobody polls between them.
// The second read comes ten seconds after the first, so the caller can use the time.
struct UnpolledClearing {
  Machine m;
  std::unique_ptr<CliTurnRunner> runner;

  void answer(const std::string& reply) { write_file(m.root / "limits.txt", reply); }
  void begin() {
    answer(R"("error":{"code":-32600,"message":"codex account authentication required to read rate limits"})");
    m.host.vars["NEXUS_FAKE_RATE_LIMITS_FILE"] = utf8(m.root / "limits.txt");
    runner = std::make_unique<CliTurnRunner>(with({codex_provider()}), m.host);
    run_turn(*runner, m, 1, limits("secondary", 60, 10080, true));
    runner->refresh_account("codex");
    await_read(m, 1);
    answer(R"("result":{})");
    runner->refresh_account("codex");
  }
  void check() {
    await_read(m, 2);
    const AccountTelemetry item = only_snapshot(*runner);
    CHECK(item.probe_failed);
    CHECK_FALSE(item.full_snapshot);
    CHECK(item.problem == kUnknownFormat);
    CHECK_FALSE(item.short_window.has_value());
    CHECK_FALSE(item.weekly_window.has_value());
    const std::int64_t cleared = item.weekly_times.cleared_ms;
    CHECK(cleared > 0);
    CHECK(cleared < item.read_ms);
    CHECK(item.short_times.cleared_ms == cleared);
    CHECK(item.short_times.answered_ms == cleared);
    CHECK(item.weekly_times.answered_ms == cleared);
  }
};

}  // namespace

TEST_CASE("U11, U13j the next Codex read keeps, replaces or clears; one without an answer says why") {
  UnpolledClearing unpolled;
  unpolled.begin();
  // Reads of one provider are ten seconds apart and a silent one takes eight, so all of them
  // wait together.
  Machine files;
  const auto with_exe = [](const fs::path& exe) {
    ProviderConfig provider = codex_provider();
    provider.exe = utf8(exe);
    return provider;
  };
  const fs::path not_a_program = files.root / nexus_test::program_filename("not-a-program");
  write_file(not_a_program, "not a program");
  nexus_test::make_executable(not_a_program);
  ProviderConfig second_codex = codex_provider();
  second_codex.id = "codex-2";
  struct Unanswered {
    std::string reply;
    ProviderConfig provider;
    std::string problem;
  };
  const Unanswered unanswered[] = {
      {"close", codex_provider(), "Codex closed before reporting usage"},
      {"silent", codex_provider(), "Codex did not answer in time"},
      {"close", with_exe(not_a_program), "Could not start Codex"},
      {"close", with_exe(files.root / nexus_test::program_filename("missing")), "Codex is not available"},
      {R"("error":{"code":-32000,"message":"secret-token-123"})", second_codex, kReadFailed},
  };
  std::vector<std::unique_ptr<CodexReads>> failing;
  for (const Unanswered& c : unanswered)
    failing.push_back(std::make_unique<CodexReads>(c.reply, c.provider));

  struct Case {
    std::string second, problem;
    bool failed;
    std::optional<double> short_percent, weekly_percent;
    MeterState weekly_state;
  };
  const Case cases[] = {
      {R"("result":{})", kUnknownFormat, true, 25.0, 60.0, MeterState::stale},
      {R"("result":null)", kUnknownFormat, true, 25.0, 60.0, MeterState::stale},
      {R"("error":{"code":-32600,"message":"codex account authentication required to read rate limits"})",
       kSignIn, false, std::nullopt, std::nullopt, MeterState::unavailable},
      {R"("result":{"rateLimits":{"primary":{"usedPercent":30,"windowDurationMins":300,"resetsAt":4102444800},"secondary":{"usedPercent":70,"windowDurationMins":null}}})",
       "", false, 30.0, 60.0, MeterState::fresh},
  };
  std::vector<std::unique_ptr<CodexReads>> reads;
  for (std::size_t i = 0; i < std::size(cases); ++i)
    reads.push_back(std::make_unique<CodexReads>(kGoodReply));
  std::vector<AccountTelemetry> first;
  for (auto& read : reads) {
    // Longer than the usual wait: starting many programs at once can stall for five seconds.
    first.push_back(latest_telemetry(*read->runner, "codex", 10s));
    REQUIRE(first.back().short_window.has_value());
    REQUIRE(first.back().weekly_window.has_value());
    CHECK(first.back().short_window->state == MeterState::fresh);
    CHECK(first.back().problem.empty());
    CHECK_FALSE(first.back().probe_failed);
    CHECK(first.back().read_ms >= first.back().short_window->observed_ms);
    CHECK(first.back().read_ms > 0);
  }
  for (std::size_t i = 0; i < reads.size(); ++i) {
    reads[i]->answer(cases[i].second);
    reads[i]->runner->refresh_account("codex");
  }
  for (std::size_t i = 0; i < reads.size(); ++i) {
    const Case& c = cases[i];
    CAPTURE(c.second);
    const AccountTelemetry next = latest_telemetry(*reads[i]->runner, "codex", 20s);
    REQUIRE(next.provider == "codex");
    CHECK(next.problem == c.problem);
    CHECK(next.note.empty());
    CHECK(next.probe_failed == c.failed);
    CHECK(next.read_ms > first[i].read_ms);
    REQUIRE(next.short_window.has_value() == c.short_percent.has_value());
    REQUIRE(next.weekly_window.has_value() == c.weekly_percent.has_value());
    if (!c.short_percent) continue;
    CHECK(next.short_window->used_percent.value_or(-1) == doctest::Approx(*c.short_percent));
    CHECK(next.weekly_window->used_percent.value_or(-1) == doctest::Approx(*c.weekly_percent));
    CHECK(next.weekly_window->state == c.weekly_state);
    CHECK(next.weekly_window->observed_ms == first[i].weekly_window->observed_ms);
    if (c.failed) CHECK(next.short_window->state == MeterState::stale);
  }

  for (std::size_t i = 0; i < failing.size(); ++i) {
    CAPTURE(unanswered[i].problem);
    const AccountTelemetry item = latest_telemetry(*failing[i]->runner, failing[i]->id, 15s);
    CHECK(item.provider == unanswered[i].provider.id);
    CHECK(item.problem == unanswered[i].problem);
    CHECK(item.note.empty());
    CHECK(item.probe_failed);
    CHECK(item.read_ms > 0);
    CHECK_FALSE(item.full_snapshot);
    CHECK_FALSE(item.short_window.has_value());
    CHECK_FALSE(item.weekly_window.has_value());
  }

  unpolled.check();
}

TEST_CASE("U13d a partial update keeps a reset only within the same period") {
  const auto window = [](double percent, std::optional<std::int64_t> reset, std::int64_t observed) {
    UsageWindow w;
    w.id = "300m";
    w.label = "5h limit";
    w.used_percent = percent;
    w.resets_ms = reset;
    w.observed_ms = observed;
    w.state = MeterState::fresh;
    return w;
  };
  using Reset = std::optional<std::int64_t>;
  const Reset known_reset = NOW + 3'600'000;
  struct Case {
    std::string what;
    UsageWindow incoming;
    bool same_period;
    double percent;
    Reset reset;
    std::int64_t observed_ms;
  };
  const Case cases[] = {
      {"more use, no reset", window(40, std::nullopt, NOW + 1000), true, 40, known_reset, NOW + 1000},
      {"less use, no reset", window(10, std::nullopt, NOW + 1000), false, 10, std::nullopt,
       NOW + 1000},
      {"observed at the known reset", window(40, std::nullopt, NOW + 3'600'000), false, 40,
       std::nullopt, NOW + 3'600'000},
      {"a reset of its own", window(40, NOW + 7'200'000, NOW + 1000), true, 40, NOW + 7'200'000,
       NOW + 1000},
      {"an older observation", window(40, std::nullopt, NOW - 1), true, 25, known_reset, NOW},
  };
  for (const Case& c : cases) {
    CAPTURE(c.what);
    std::optional<UsageWindow> known = window(25, known_reset, NOW);
    CHECK(merge_partial(known, c.incoming) == c.same_period);
    REQUIRE(known.has_value());
    CHECK(known->used_percent.value_or(-1) == doctest::Approx(c.percent));
    CHECK(known->resets_ms == c.reset);
    CHECK(known->observed_ms == c.observed_ms);
  }
  std::optional<UsageWindow> none;
  CHECK(merge_partial(none, window(40, std::nullopt, NOW)));
  REQUIRE(none.has_value());
  CHECK(none->used_percent.value_or(-1) == doctest::Approx(40));
}

TEST_CASE("U13f notifications combined before a poll still tell that a reset was lost") {
  for (const bool third : {false, true}) {
    CAPTURE(third);
    Machine m;
    CliTurnRunner runner(with({codex_provider()}), m.host);
    run_turn(runner, m, 1,
             kShort25 + kShort10 + (third ? limits("primary", 12, 300, false) : ""));
    const AccountTelemetry item = only_snapshot(runner);
    REQUIRE(item.short_window.has_value());
    CHECK(percent_of(item.short_window) == doctest::Approx(third ? 12.0 : 10.0));
    CHECK_FALSE(item.short_window->resets_ms.has_value());
    CHECK_FALSE(item.weekly_window.has_value());
    CHECK(item.read_ms == 0);
    CHECK(item.short_times.reset_lost_ms > 0);
    // The 12% continue the period of the 10%, so the loss keeps the earlier time.
    if (third) CHECK(item.short_times.reset_lost_ms < item.short_window->observed_ms);
    else CHECK(item.short_times.reset_lost_ms == item.short_window->observed_ms);
    CHECK(item.weekly_times.reset_lost_ms == 0);
    CHECK(item.short_times.answered_ms == 0);
    CHECK(item.weekly_times.answered_ms == 0);
  }
}

TEST_CASE("U13j a loss survives a partial read of the other window that nobody polled between") {
  const std::string partial =
      R"("result":{"rateLimits":{"primary":{"usedPercent":30,"windowDurationMins":null},)"
      R"("secondary":{"usedPercent":60,"windowDurationMins":10080}}})";
  for (const bool another : {false, true}) {
    CAPTURE(another);
    Machine m;
    write_file(m.root / "limits.txt", partial);
    m.host.vars["NEXUS_FAKE_RATE_LIMITS_FILE"] = utf8(m.root / "limits.txt");
    CliTurnRunner runner(with({codex_provider()}), m.host);
    run_turn(runner, m, 1, kShort25 + kShort10);
    runner.refresh_account("codex");
    await_read(m, 1);
    if (another) run_turn(runner, m, 2, limits("primary", 11, 300, false));

    const AccountTelemetry item = only_snapshot(runner);
    REQUIRE(item.short_window.has_value());
    REQUIRE(item.weekly_window.has_value());
    CHECK(percent_of(item.short_window) == doctest::Approx(another ? 11.0 : 10.0));
    CHECK(percent_of(item.weekly_window) == doctest::Approx(60.0));
    CHECK_FALSE(item.full_snapshot);
    CHECK_FALSE(item.probe_failed);
    CHECK(item.problem.empty());
    CHECK(item.short_times.answered_ms == 0);
    CHECK(item.weekly_times.answered_ms >= item.weekly_window->observed_ms);
    CHECK(item.short_times.reset_lost_ms > 0);
    if (another) {
      CHECK(item.read_ms == 0);
      // Both times are those from before the 11%.
      CHECK(item.short_times.reset_lost_ms < item.weekly_window->observed_ms);
      CHECK(item.weekly_times.answered_ms < item.short_window->observed_ms);
    } else {
      CHECK(item.read_ms > 0);
      CHECK(item.weekly_times.answered_ms == item.read_ms);
      CHECK(item.short_times.reset_lost_ms == item.short_window->observed_ms);
    }
  }
}

TEST_CASE("U12 a DeepSeek balance that cannot be read says why") {
  struct Case {
    int status;
    std::string body, problem;
  };
  for (const Case& c : {Case{503, "", "DeepSeek answered with HTTP 503"},
                        Case{403, "", "DeepSeek rejected the API key"},
                        Case{0, "", "DeepSeek could not be reached"},
                        Case{200, "secret-body", "DeepSeek sent the balance in an unknown format"}}) {
    CAPTURE(c.status);
    Machine m;
    m.user["DEEPSEEK_API_KEY"] = "registry-only-key-0123456789";
    FakeHttp http;
    http.status = c.status;
    http.body = c.body;
    CliTurnRunner runner(with({deepseek_provider()}), m.host, http.handler());
    runner.refresh_account("deepseek");
    const AccountTelemetry item = latest_telemetry(runner, "deepseek");
    CHECK(item.provider == "deepseek");
    CHECK(item.balances.empty());
    CHECK(item.balance_state == MeterState::unavailable);
    CHECK(item.read_ms > 0);
    CHECK(item.problem == c.problem);
    CHECK(item.note.empty());
    CHECK(item.probe_failed);
    CHECK_FALSE(item.full_snapshot);
  }

  Machine m;  // no key anywhere
  FakeHttp http;
  CliTurnRunner runner(with({deepseek_provider()}), m.host, http.handler());
  runner.refresh_account("deepseek");
  const AccountTelemetry item = latest_telemetry(runner, "deepseek");
  CHECK(item.provider == "deepseek");
  CHECK(item.problem == "No API key for the balance");
  CHECK(item.note.empty());
  CHECK(item.full_snapshot);
  CHECK_FALSE(item.probe_failed);
  CHECK(item.read_ms > 0);
  CHECK(item.balance_cleared_ms == item.read_ms);  // a complete read without a balance
  CHECK(http.call_count() == 0);
}

// ---- configured effort -------------------------------------------------------------------

TEST_CASE("The Codex app server gets the configured model and effort, and neither when unset") {
  for (const bool configured : {true, false}) {
    CAPTURE(configured);
    Machine m;
    ProviderConfig provider = codex_provider();
    if (configured) {
      provider.model = "model-a";
      provider.effort = "high";
    }
    CliTurnRunner runner(with({provider}), m.host);
    runner.start(1, request(m, "codex", "hello"));
    REQUIRE(collect(runner, 1).count(1) == 1);
    int starts = 0;
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "in" || entry["msg"].value("method", "") != "turn/start")
        continue;
      ++starts;
      const json& params = entry["msg"]["params"];
      CHECK(params.contains("model") == configured);
      CHECK(params.contains("effort") == configured);
      if (configured) {
        CHECK(params.value("model", "") == "model-a");
        CHECK(params.value("effort", "") == "high");
      }
    }
    CHECK(starts == 1);
  }
}

// ---- M2 to M5: the model and reasoning level a turn reports ----------------------------

namespace {

void check_info(const ModelInfo& info, const std::string& model, bool model_reported,
                const std::string& effort, bool effort_reported) {
  CHECK(info.model == model);
  CHECK(info.model_reported == model_reported);
  CHECK(info.effort == effort);
  CHECK(info.effort_reported == effort_reported);
}

// The model events of one turn. Its very first event is one of them.
std::vector<ModelInfo> model_events(const std::vector<TurnEvent>& events) {
  std::vector<ModelInfo> out;
  REQUIRE_FALSE(events.empty());
  CHECK(events.front().kind == TurnEventKind::model);
  for (const TurnEvent& event : events)
    if (event.kind == TurnEventKind::model) out.push_back(event.model);
  REQUIRE_FALSE(out.empty());
  return out;
}

// Runs one turn and gives its model events.
std::vector<ModelInfo> models_of(Machine& m, const ProviderConfig& provider,
                                 const std::string& prompt) {
  CliTurnRunner runner(with({provider}), m.host);
  runner.start(1, request(m, provider.id, prompt));
  auto turns = collect(runner, 1);
  REQUIRE(turns.count(1) == 1);
  REQUIRE(last_of(turns[1], TurnEventKind::finished) != nullptr);
  return model_events(turns[1]);
}

// Runs one Claude turn whose program prints these lines.
std::vector<ModelInfo> claude_models(const std::vector<json>& lines) {
  Machine m;
  std::string text;
  for (const json& line : lines) text += line.dump() + "\n";
  text += R"({"type":"result","subtype":"success","is_error":false,"result":"ok","total_cost_usd":0,"usage":{"input_tokens":1,"output_tokens":1}})"
          "\n";
  const fs::path file = m.root / "stream.jsonl";
  write_file(file, text);
  return models_of(m, claude_provider(), "hello\n#fake replay " + file.generic_string());
}

json claude_init(const std::string& model) {
  return {{"type", "system"}, {"subtype", "init"}, {"session_id", "s"}, {"model", model}};
}

json claude_said(const json& model, const json& parent = nullptr) {
  static int count = 0;
  json message = {{"id", "msg_" + std::to_string(++count)},
                  {"role", "assistant"},
                  {"content", json::array({json{{"type", "text"}, {"text", "x"}}})}};
  if (!model.is_null()) message["model"] = model;
  return {{"type", "assistant"}, {"message", message}, {"parent_tool_use_id", parent}};
}

}  // namespace

TEST_CASE("M2 a Claude turn starts with its settings, then the stream names the model") {
  Machine m;
  ProviderConfig provider = claude_provider();
  provider.model = "sonnet";
  provider.effort = "high";
  const auto models =
      models_of(m, provider, "hello\n#fake replay " + fixture("claude_plain").generic_string());
  check_info(models.front(), "sonnet", false, "high", false);
  check_info(models.back(), "claude-haiku-5-5", true, "high", false);
  // The init line and the answer name the same model, which is sent once.
  CHECK(models.size() == 2);
}

TEST_CASE("M3 the latest named model of a Claude stream wins, placeholders do not count") {
  const auto both = claude_models({claude_init("model-a"), claude_said("model-b")});
  check_info(both.front(), "", false, "", false);
  check_info(both.back(), "model-b", true, "", false);
  CHECK(both.size() == 3);

  const json started = {{"type", "stream_event"},
                        {"event", {{"type", "message_start"},
                                   {"message", {{"id", "msg_s"}, {"model", "model-c"}}}}}};
  check_info(claude_models({claude_init("model-a"), started}).back(), "model-c", true, "", false);

  const json ignored[] = {claude_said("<synthetic>"), claude_said(""), claude_said(nullptr),
                          claude_said("model-b", "toolu_1")};
  for (const json& line : ignored) {
    CAPTURE(line.dump());
    const auto models = claude_models({claude_init("model-a"), line});
    CHECK(models.size() == 2);
    check_info(models.back(), "model-a", true, "", false);
  }
}

TEST_CASE("M4 the Codex app server names the model and reasoning level it uses") {
  struct Case {
    std::string what;
    const char* set_model;
    const char* set_effort;
    const char* reply_effort;  // raw JSON, the reply always names gpt-x
    const char* directive;
    ModelInfo last;
  };
  const Case cases[] = {
      {"nothing set", "", "", R"("medium")", "", {"gpt-x", "medium", true, true}},
      {"no level", "", "", "null", "", {"gpt-x", "", true, false}},
      {"level set", "", "low", R"("medium")", "", {"gpt-x", "low", true, false}},
      {"same model set", "gpt-x", "", "null", "", {"gpt-x", "", true, false}},
      {"another model set", "gpt-z", "", "null", "", {"gpt-z", "", false, false}},
      {"rerouted", "", "low", R"("medium")", "#fake reroute gpt-y", {"gpt-y", "low", true, false}},
      {"another turn", "", "low", R"("medium")", "#fake reroute-other gpt-y",
       {"gpt-x", "low", true, false}},
      {"new settings", "", "low", R"("medium")", "#fake settings gpt-y xhigh",
       {"gpt-y", "xhigh", true, true}},
      {"another thread", "", "low", R"("medium")", "#fake settings-other gpt-y xhigh",
       {"gpt-x", "low", true, false}},
      // A reroute names the turn, so what describes only the thread does not undo it.
      {"settings after the reroute", "", "", R"("medium")",
       "#fake reroute gpt-y\n#fake settings gpt-x high", {"gpt-y", "high", true, true}},
      {"a second reroute", "", "", R"("medium")",
       "#fake reroute gpt-y\n#fake settings gpt-x high\n#fake reroute gpt-z",
       {"gpt-z", "high", true, true}},
      {"settings before the reroute", "", "", R"("medium")",
       "#fake settings gpt-x high\n#fake reroute gpt-y", {"gpt-y", "high", true, true}},
      {"settings after the reroute of another turn", "", "", R"("medium")",
       "#fake reroute-other gpt-z\n#fake settings gpt-y high", {"gpt-y", "high", true, true}},
  };
  for (const Case& c : cases) {
    CAPTURE(c.what);
    Machine m;
    m.host.vars["NEXUS_FAKE_THREAD_MODEL"] = "gpt-x";
    m.host.vars["NEXUS_FAKE_THREAD_EFFORT"] = c.reply_effort;
    ProviderConfig provider = codex_provider();
    provider.model = c.set_model;
    provider.effort = c.set_effort;
    const auto models = models_of(m, provider, std::string("hello\n") + c.directive);
    check_info(models.front(), c.set_model, false, c.set_effort, false);
    check_info(models.back(), c.last.model, c.last.model_reported, c.last.effort,
               c.last.effort_reported);
    CHECK_FALSE(has_exec_log(m.log));
  }
}

TEST_CASE("M4 a reroute ends with its turn, also on the same thread") {
  Machine m;
  m.host.vars["NEXUS_FAKE_THREAD_MODEL"] = "gpt-x";
  CliTurnRunner runner(with({codex_provider()}), m.host);
  runner.start(1, request(m, "codex", "hello\n#fake reroute gpt-y"));
  auto first = collect(runner, 1);
  REQUIRE(first.count(1) == 1);
  check_info(model_events(first[1]).back(), "gpt-y", true, "", false);
  const TurnEvent* session = last_of(first[1], TurnEventKind::session);
  REQUIRE(session != nullptr);

  TurnRequest next = request(m, "codex", "again\n#fake settings gpt-w high");
  next.session = session->ref;
  runner.start(2, next);
  auto second = collect(runner, 1);
  REQUIRE(second.count(2) == 1);
  const auto models = model_events(second[2]);
  REQUIRE(models.size() == 3);
  check_info(models[0], "", false, "", false);
  check_info(models[1], "gpt-x", true, "", false);  // the reply
  check_info(models[2], "gpt-w", true, "high", true);
}

TEST_CASE("M5 Codex exec reports nothing, so the settings stay settings") {
  Machine m;
  m.host.vars["NEXUS_FAKE_CODEX_APPSERVER_MODE"] = "unsupported";
  m.host.vars["NEXUS_FAKE_THREAD_MODEL"] = "gpt-y";
  ProviderConfig provider = codex_provider();
  provider.model = "gpt-x";
  const auto models = models_of(m, provider, "hello");
  CHECK(has_exec_log(m.log));
  CHECK(models.size() == 1);
  check_info(models.back(), "gpt-x", false, "", false);
}

TEST_CASE("M10 the runner redacts a key inside a reported model name") {
  Machine m;
  const std::string key = "registry-only-key-0123456789";
  m.user["DEEPSEEK_API_KEY"] = key;
  const fs::path file = m.root / "stream.jsonl";
  write_file(file, claude_init("proxy-" + key).dump() + "\n");
  const auto models =
      models_of(m, deepseek_provider(), "hello\n#fake replay " + file.generic_string());
  CHECK(models.back().model.find(key) == std::string::npos);
  check_info(models.back(), "proxy-[redacted]", true, "", false);
}

TEST_CASE("M10 the runner redacts the whole value of both fields and shortens neither") {
  // The limit of 128 bytes belongs to the session: half a key no longer matches a known key.
  const std::string name(200, 'm');
  check_info(claude_models({claude_init(name)}).back(), name, true, "", false);

  Machine m;
  const std::string key = "registry-only-key-0123456789abcd";
  REQUIRE(key.size() == 32);
  m.user["DEEPSEEK_API_KEY"] = key;
  const std::string crossing = std::string(120, 'm') + key;
  m.host.vars["NEXUS_FAKE_THREAD_MODEL"] = crossing;
  m.host.vars["NEXUS_FAKE_THREAD_EFFORT"] = json(crossing).dump();
  CliTurnRunner runner(with({codex_provider(), deepseek_provider()}), m.host);
  runner.start(1, request(m, "codex", "hello"));
  auto turns = collect(runner, 1);
  REQUIRE(turns.count(1) == 1);
  const std::string redacted = std::string(120, 'm') + "[redacted]";
  check_info(model_events(turns[1]).back(), redacted, true, redacted, true);
}

// K7 of docs/design/chat-markdown-chrome.md, section 5: the Codex auto-compact setting in
// App Server and exec, absent for 0 and for the account probe.
TEST_CASE("K7 Codex auto-compact setting in App Server and exec, not in the probe") {
  SUBCASE("App Server turn has it, the account probe does not") {
    Machine m;
    ProviderConfig provider = codex_provider();
    provider.auto_compact_tokens = 300000;
    CliTurnRunner runner(with({provider}), m.host);
    runner.refresh_account("codex");
    runner.start(1, request(m, "codex", "hello"));
    REQUIRE(collect(runner, 1).count(1) == 1);
    REQUIRE(wait_until([&] {
      bool turn = false, probe = false;
      for (const json& entry : server_log(m.log)) {
        if (entry.value("dir", "") != "in") continue;
        const std::string method = entry["msg"].value("method", "");
        if (method == "turn/start") turn = true;
        if (method == "account/rateLimits/read") probe = true;
      }
      return turn && probe;
    }));

    std::vector<std::pair<std::string, std::vector<std::string>>> processes;
    for (const auto& entry : fs::directory_iterator(m.log)) {
      if (entry.path().extension() != ".jsonl") continue;
      if (!utf8(entry.path().filename()).starts_with("appserver-")) continue;
      std::vector<std::string> args;
      bool turn = false, probe = false;
      std::ifstream in(entry.path(), std::ios::binary);
      for (std::string line; std::getline(in, line);) {
        const json parsed = json::parse(line, nullptr, false);
        if (!parsed.is_object()) continue;
        if (parsed.value("dir", "") == "args" && parsed["msg"].is_array()) {
          for (const json& arg : parsed["msg"]) args.push_back(arg.get<std::string>());
        }
        if (parsed.value("dir", "") != "in") continue;
        const std::string method = parsed["msg"].value("method", "");
        if (method == "turn/start") turn = true;
        if (method == "account/rateLimits/read") probe = true;
      }
      if (turn) processes.push_back({"turn", args});
      if (probe) processes.push_back({"probe", args});
    }
    REQUIRE(processes.size() >= 2);
    bool checked_turn = false, checked_probe = false;
    const std::string setting =
        std::string(nexus_test::kCodexCompactConfig) + "=300000";
    for (const auto& [kind, args] : processes) {
      const auto at = std::find(args.begin(), args.end(), setting);
      if (kind == "turn") {
        checked_turn = true;
        REQUIRE(at != args.end());
        const auto server = std::find(args.begin(), args.end(), "app-server");
        REQUIRE(server != args.end());
        CHECK(at < server);
        CHECK(*(at - 1) == "-c");
      } else {
        checked_probe = true;
        CHECK(at == args.end());
      }
    }
    CHECK(checked_turn);
    CHECK(checked_probe);
  }
  SUBCASE("zero leaves it out of App Server and exec") {
    Machine m;
    ProviderConfig provider = codex_provider();
    provider.auto_compact_tokens = 0;
    CliTurnRunner runner(with({provider}), m.host);
    runner.start(1, request(m, "codex", "hello"));
    REQUIRE(collect(runner, 1).count(1) == 1);
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "args") continue;
      for (const json& arg : entry["msg"]) CHECK_FALSE(arg.get<std::string>().starts_with(
          std::string(nexus_test::kCodexCompactConfig) + "="));
    }
    // The same for the exec route. The runner copied HostEnv at construction, so build a
    // fresh runner after asking the fake for the unsupported App Server mode.
    m.host.vars["NEXUS_FAKE_CODEX_APPSERVER_MODE"] = "unsupported";
    CliTurnRunner exec_runner(with({provider}), m.host);
    exec_runner.start(1, write_request(m, "codex", "hello"));
    REQUIRE(collect(exec_runner, 1).count(1) == 1);
    bool saw_exec = false;
    for (const auto& entry : fs::directory_iterator(m.log)) {
      if (!utf8(entry.path().filename()).starts_with("exec-")) continue;
      const json log = json::parse(read_file(entry.path()), nullptr, false);
      REQUIRE(log.is_object());
      for (const json& arg : log.value("args", json::array()))
        CHECK_FALSE(arg.get<std::string>().starts_with(
            std::string(nexus_test::kCodexCompactConfig) + "="));
      saw_exec = true;
    }
    CHECK(saw_exec);
  }
  SUBCASE("exec has it after --disable apps") {
    Machine m;
    m.host.vars["NEXUS_FAKE_CODEX_APPSERVER_MODE"] = "unsupported";
    ProviderConfig provider = codex_provider();
    provider.auto_compact_tokens = 300000;
    CliTurnRunner runner(with({provider}), m.host);
    runner.start(1, write_request(m, "codex", "hello"));
    REQUIRE(collect(runner, 1).count(1) == 1);
    bool checked = false;
    for (const auto& entry : fs::directory_iterator(m.log)) {
      if (!utf8(entry.path().filename()).starts_with("exec-")) continue;
      const json log = json::parse(read_file(entry.path()), nullptr, false);
      REQUIRE(log.is_object());
      const std::vector<std::string> args = log.value("args", std::vector<std::string>{});
      const auto setting = std::find(args.begin(), args.end(),
                                     std::string(nexus_test::kCodexCompactConfig) + "=300000");
      REQUIRE(setting != args.end());
      CHECK(*(setting - 1) == "-c");
      const auto apps = std::find(args.begin(), args.end(), "apps");
      REQUIRE(apps != args.end());
      CHECK(setting > apps);
      checked = true;
    }
    CHECK(checked);
  }
}

// R9 of docs/design/chat-markdown-chrome.md, section 1.3: the Codex App Server error to
// thread/resume for a missing thread marks the session lost and does not fall back to exec.
TEST_CASE("R9 a missing Codex thread marks the session lost and does not fall back to exec") {
  Machine m;
  m.host.vars[nexus_test::kFakeCodexMissingThreadEnv] = "1";
  CliTurnRunner runner(with({codex_provider()}), m.host);
  TurnRequest r = request(m, "codex", "hello");
  r.session = "missing-thread";
  runner.start(1, r);
  const auto turns = collect(runner, 1);
  REQUIRE(turns.count(1) == 1);
  const TurnEvent* end = last_of(turns.at(1), TurnEventKind::finished);
  REQUIRE(end != nullptr);
  CHECK(end->outcome == TurnOutcome::failed);
  CHECK(end->session_lost);
  CHECK_FALSE(has_exec_log(m.log));
}

// Multi-root R5 of docs/design/multi-root-workspaces.md §5.8.
TEST_CASE("multi-root R5 Codex app server writableRoots for write and read tasks") {
  auto make_folders = [](const Machine& m) {
    const fs::path second = m.root / "second";
    const fs::path third = m.root / "third";
    fs::create_directories(second);
    fs::create_directories(third);
    return std::vector<WorkspaceFolder>{
        {"main", utf8(fs::canonical(m.workspace))},
        {"second", utf8(fs::canonical(second))},
        {"third", utf8(fs::canonical(third))},
    };
  };

  SUBCASE("write task in second sends main and second; accepted when server echoes second") {
    Machine m;
    const auto folders = make_folders(m);
    m.host.vars["NEXUS_FAKE_CODEX_THREAD_ROOTS"] =
        json::array({folders[0].path, folders[1].path}).dump();
    CliTurnRunner runner(with({codex_provider()}), m.host);
    TurnRequest r = write_request(m, "codex", "hello");
    r.folders = folders;
    r.paths = {"second/a.txt"};
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    CHECK(last_of(turns.at(1), TurnEventKind::finished)->outcome == TurnOutcome::ok);
    CHECK_FALSE(has_exec_log(m.log));
    bool checked_turn_start = false;
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "in") continue;
      if (entry["msg"].value("method", "") != "turn/start") continue;
      CHECK(entry["msg"]["params"]["sandboxPolicy"]["type"] == "workspaceWrite");
      const auto& roots = entry["msg"]["params"]["sandboxPolicy"]["writableRoots"];
      REQUIRE(roots.is_array());
      CHECK(roots.size() == 2);
      CHECK(same_path_text(roots[0].get<std::string>(), folders[0].path));
      CHECK(same_path_text(roots[1].get<std::string>(), folders[1].path));
      checked_turn_start = true;
    }
    CHECK(checked_turn_start);
  }

  SUBCASE("a returned root counts as the folder it leads to") {
    Machine m;
    const auto folders = make_folders(m);
    // <root>/to-second leads to the approved folder; <root>/link leads to <root>/away/inner.
    const fs::path to_second = m.root / "to-second";
    const fs::path link = m.root / "link";
    fs::create_directories(m.root / "away" / "inner");
    fs::create_directories(m.root / "away" / "second");
    REQUIRE(nexus_test::make_folder_link(to_second, m.root / "second"));
    REQUIRE(nexus_test::make_folder_link(link, m.root / "away" / "inner"));
    std::string reported;
    bool accepted = false;
    SUBCASE("a link to an approved folder is accepted") {
      reported = utf8(to_second);
      accepted = true;
    }
    SUBCASE("a link to another folder is refused") { reported = utf8(link); }
    SUBCASE("a folder that does not exist is refused") { reported = utf8(m.root / "gone"); }
    SUBCASE("a relative path is refused") { reported = "second"; }
#ifndef _WIN32
    // Windows removes ".." from the text before it follows links; other systems do not. As text
    // both of these are <root>/second.
    SUBCASE("a link and .. that lead outside are refused") {
      reported = utf8(m.root) + "/link/../second";
    }
    SUBCASE("a missing folder and .. are refused") {
      reported = utf8(m.root) + "/gone/../second";
    }
#endif
    CAPTURE(reported);
    m.host.vars["NEXUS_FAKE_CODEX_THREAD_ROOTS"] =
        json::array({folders[0].path, reported}).dump();
    CliTurnRunner runner(with({codex_provider()}), m.host);
    TurnRequest r = write_request(m, "codex", "hello");
    r.folders = folders;
    r.paths = {"second/a.txt"};
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    nexus_test::remove_folder_link(to_second);
    nexus_test::remove_folder_link(link);
    REQUIRE(turns.count(1) == 1);
    CHECK(last_of(turns.at(1), TurnEventKind::finished)->outcome == TurnOutcome::ok);
    bool turn_start = false;
    for (const json& entry : server_log(m.log))
      if (entry.value("dir", "") == "in" && entry["msg"].value("method", "") == "turn/start")
        turn_start = true;
    CHECK(turn_start == accepted);
    CHECK(has_exec_log(m.log) != accepted);
  }

  SUBCASE("server reply with third root falls back to codex exec") {
    Machine m;
    const auto folders = make_folders(m);
    m.host.vars["NEXUS_FAKE_CODEX_THREAD_ROOTS"] =
        json::array({folders[0].path, folders[2].path}).dump();
    CliTurnRunner runner(with({codex_provider()}), m.host);
    TurnRequest r = write_request(m, "codex", "hello");
    r.folders = folders;
    r.paths = {"second/a.txt"};
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    CHECK(last_of(turns.at(1), TurnEventKind::finished)->outcome == TurnOutcome::ok);
    CHECK(has_exec_log(m.log));
  }

  SUBCASE("read task sends no writableRoots") {
    Machine m;
    const auto folders = make_folders(m);
    CliTurnRunner runner(with({codex_provider()}), m.host);
    TurnRequest r = request(m, "codex", "hello");
    r.folders = folders;
    runner.start(1, r);
    const auto turns = collect(runner, 1);
    REQUIRE(turns.count(1) == 1);
    CHECK(last_of(turns.at(1), TurnEventKind::finished)->outcome == TurnOutcome::ok);
    CHECK_FALSE(has_exec_log(m.log));
    int turn_starts = 0;
    for (const json& entry : server_log(m.log)) {
      if (entry.value("dir", "") != "in") continue;
      if (entry["msg"].value("method", "") != "turn/start") continue;
      const json& policy = entry["msg"]["params"]["sandboxPolicy"];
      CHECK(policy["type"] == "readOnly");
      CHECK_FALSE(policy.contains("writableRoots"));
      ++turn_starts;
    }
    CHECK(turn_starts == 1);
  }
}
