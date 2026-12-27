// Provider refresh contract tests (checks E1-E8).
// Spec: docs/design/releases-ports-scores.md section 5.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <app/agent_windows.h>
#include <nexus/cli_runner.h>
#include <nexus/config.h>
#include <nexus/session.h>
#include <nexus/turn.h>

namespace fs = std::filesystem;
using namespace nexus;
using namespace nexus::app;
using nlohmann::json;

namespace {

constexpr std::int64_t kStart = 1'798'081'445'000;

std::string utf8(const fs::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

void write_file(const fs::path& path, std::string_view text = "x") {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

fs::path fake_exe(const fs::path& dir, std::string_view name) {
#ifdef _WIN32
  const fs::path path = dir / (std::string(name) + ".exe");
#else
  const fs::path path = dir / std::string(name);
#endif
  write_file(path, "fake");
#ifndef _WIN32
  fs::permissions(path, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec,
                  fs::perm_options::add);
#endif
  return path;
}

struct SpyRunner final : TurnRunner {
  std::vector<std::string> refresh_now_calls;
  std::vector<AccountTelemetry> queued_telemetry;
  std::vector<TurnRequest> started;

  void start(std::uint64_t id, const TurnRequest& req) override {
    started.push_back(req);
    TurnEvent ev;
    ev.turn = id;
    ev.kind = TurnEventKind::finished;
    ev.outcome = TurnOutcome::ok;
    ev.result = json{{"reply", "ok"}, {"tasks", json::array()}, {"user_question", ""}}.dump();
    events_.push_back(std::move(ev));
  }
  void cancel(std::uint64_t) override {}
  std::vector<TurnEvent> poll() override {
    std::vector<TurnEvent> out;
    out.swap(events_);
    return out;
  }
  void refresh_account(std::string_view) override {}
  void refresh_account_now(std::string_view provider) override {
    refresh_now_calls.emplace_back(provider);
  }
  std::vector<AccountTelemetry> poll_account() override {
    std::vector<AccountTelemetry> out;
    out.swap(queued_telemetry);
    return out;
  }

  std::vector<TurnEvent> events_;
};

struct Machine {
  fs::path root, local, home, work, bin;
  std::atomic<std::int64_t> now{kStart};
  HostEnv current_host;

  Machine() {
    static std::atomic<int> count{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = fs::temp_directory_path() /
           ("nexus-test-refresh-" + std::to_string(stamp) + "-" + std::to_string(++count));
    local = root / "local";
    home = root / "home";
    work = root / "work";
    bin = root / "bin";
    for (const fs::path& d : {local, home, work, bin}) fs::create_directories(d);
    current_host.home = home;
    current_host.local_app_data = local;
    current_host.registry = [](EnvScope, std::string_view) { return std::optional<std::string>(); };
  }
  ~Machine() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  fs::path data() const { return local / "Nexus"; }

  void write_config(const std::vector<std::string>& enabled,
                    const std::map<std::string, std::string>& exes = {}) {
    json providers = json::array();
    for (const char* id : {"claude", "codex", "gemini", "deepseek"}) {
      json p = {{"id", id},
                {"enabled", std::find(enabled.begin(), enabled.end(), id) != enabled.end()}};
      if (const auto it = exes.find(id); it != exes.end()) p["exe"] = it->second;
      providers.push_back(std::move(p));
    }
    write_file(data() / "config.json", json{{"schema", 1}, {"providers", providers}}.dump());
  }

  const ProviderStatus* find_provider(const Session& session, std::string_view id) const {
    for (const ProviderStatus& p : session.providers())
      if (p.id == id) return &p;
    return nullptr;
  }
};

}  // namespace

TEST_CASE("E1: CLI appearing after start is found on refresh and next run gets new PATH") {
  Machine m;
  m.write_config({"codex"});
  m.current_host.vars["PATH"] = "";

  HostEnv reloaded = m.current_host;
  reloaded.vars["PATH"] = utf8(m.bin);

  std::vector<HostEnv> runner_hosts;
  SessionOptions opts;
  opts.host = m.current_host;
  opts.host.reload = [&] { return reloaded; };
  opts.now_ms = [&] { return m.now.load(); };
  opts.workspace = utf8(m.work);
  opts.make_runner = [&](const Config&, const HostEnv& env) {
    runner_hosts.push_back(env);
    return std::make_unique<SpyRunner>();
  };

  Session session(opts);
  REQUIRE(m.find_provider(session, "codex") != nullptr);
  CHECK_FALSE(m.find_provider(session, "codex")->available);
  const std::size_t initial_runners = runner_hosts.size();

  // Install codex into bin/ after start and refresh.
  fake_exe(m.bin, "codex");
  session.refresh_providers();

  REQUIRE(m.find_provider(session, "codex") != nullptr);
  CHECK(m.find_provider(session, "codex")->available);
  CHECK(session.provider_refresh().ready == std::vector<std::string>{"codex"});
  CHECK(session.provider_refresh().lost.empty());
  CHECK(runner_hosts.size() > initial_runners);
  CHECK(runner_hosts.back().vars.at("PATH") == utf8(m.bin));

  // Next run gets the reloaded PATH.
  SubmitRequest req;
  req.prompt = "hello";
  req.workspace = utf8(m.work);
  req.lead = "codex";
  std::string error;
  const std::size_t before_run = runner_hosts.size();
  REQUIRE(session.submit(req, error));
  REQUIRE(runner_hosts.size() > before_run);  // the run does not use a runner of the old host
  CHECK(runner_hosts.back().vars.at("PATH") == utf8(m.bin));
}

TEST_CASE("E2: CLI disappearing after start is reported in lost") {
  Machine m;
  m.write_config({"codex"});
  fake_exe(m.bin, "codex");
  m.current_host.vars["PATH"] = utf8(m.bin);

  HostEnv reloaded = m.current_host;
  reloaded.vars["PATH"] = "";

  SessionOptions opts;
  opts.host = m.current_host;
  opts.host.reload = [&] { return reloaded; };
  opts.now_ms = [&] { return m.now.load(); };
  opts.workspace = utf8(m.work);
  opts.make_runner = [](const Config&, const HostEnv&) { return std::make_unique<SpyRunner>(); };

  Session session(opts);
  REQUIRE(m.find_provider(session, "codex") != nullptr);
  REQUIRE(m.find_provider(session, "codex")->available);

  session.refresh_providers();
  REQUIRE(m.find_provider(session, "codex") != nullptr);
  CHECK_FALSE(m.find_provider(session, "codex")->available);
  CHECK(session.provider_refresh().lost == std::vector<std::string>{"codex"});
  CHECK(session.provider_refresh().ready.empty());
}

TEST_CASE("E3: reload returning the same host does not recreate the runner") {
  Machine m;
  m.write_config({"claude"});
  const fs::path exe = fake_exe(m.bin, "claude");
  m.current_host.vars["PATH"] = utf8(m.bin);

  int runner_creations = 0;
  SessionOptions opts;
  opts.host = m.current_host;
  opts.host.reload = [&] { return m.current_host; };
  opts.now_ms = [&] { return m.now.load(); };
  opts.workspace = utf8(m.work);
  opts.make_runner = [&](const Config&, const HostEnv&) {
    ++runner_creations;
    return std::make_unique<SpyRunner>();
  };

  Session session(opts);
  const int before = runner_creations;
  session.refresh_providers();
  CHECK(runner_creations == before);
  (void)exe;
}

TEST_CASE("E4 and E5: refresh progress, repeated click ignored, answer finishes, 60s timeout fails") {
  SUBCASE("E4: running -> second click ignored -> answer finishes with finished_ms") {
    Machine m;
    const fs::path exe = fake_exe(m.bin, "codex");
    m.write_config({"codex"}, {{"codex", utf8(exe)}});

    SpyRunner* spy = nullptr;
    SessionOptions opts;
    opts.host = m.current_host;
    opts.now_ms = [&] { return m.now.load(); };
    opts.workspace = utf8(m.work);
    opts.make_runner = [&](const Config&, const HostEnv&) {
      auto r = std::make_unique<SpyRunner>();
      spy = r.get();
      return r;
    };

    Session session(opts);
    REQUIRE(spy != nullptr);
    spy->refresh_now_calls.clear();

    session.refresh_providers();
    CHECK(session.provider_refresh().running);
    CHECK(spy->refresh_now_calls == std::vector<std::string>{"codex"});

    // Second click while running is ignored.
    session.refresh_providers();
    CHECK(session.provider_refresh().running);
    CHECK(spy->refresh_now_calls.size() == 1);

    // Runner answers.
    m.now.store(kStart + 500);
    AccountTelemetry reply;
    reply.provider = "codex";
    reply.read_ms = kStart + 500;
    spy->queued_telemetry.push_back(reply);
    session.update();

    CHECK_FALSE(session.provider_refresh().running);
    CHECK(session.provider_refresh().finished_ms == kStart + 500);
    CHECK(session.provider_refresh().failed.empty());
  }

  SUBCASE("E5: no answer after 60 s finishes and marks provider failed") {
    Machine m;
    const fs::path exe = fake_exe(m.bin, "codex");
    m.write_config({"codex"}, {{"codex", utf8(exe)}});

    SessionOptions opts;
    opts.host = m.current_host;
    opts.now_ms = [&] { return m.now.load(); };
    opts.workspace = utf8(m.work);
    opts.make_runner = [](const Config&, const HostEnv&) { return std::make_unique<SpyRunner>(); };

    Session session(opts);
    session.refresh_providers();
    REQUIRE(session.provider_refresh().running);

    m.now.store(kStart + 60'000);
    session.update();
    CHECK_FALSE(session.provider_refresh().running);
    CHECK(session.provider_refresh().failed == std::vector<std::string>{"codex"});
  }
}

TEST_CASE("E6: only Claude enabled finishes refresh in the same call") {
  Machine m;
  const fs::path exe = fake_exe(m.bin, "claude");
  m.write_config({"claude"}, {{"claude", utf8(exe)}});

  SessionOptions opts;
  opts.host = m.current_host;
  opts.now_ms = [&] { return m.now.load(); };
  opts.workspace = utf8(m.work);
  opts.make_runner = [](const Config&, const HostEnv&) { return std::make_unique<SpyRunner>(); };

  Session session(opts);
  session.refresh_providers();
  CHECK_FALSE(session.provider_refresh().running);
  CHECK(session.provider_refresh().finished_ms == kStart);
  CHECK(session.provider_refresh().failed.empty());
}

TEST_CASE("E7: CliTurnRunner::refresh_account_now bypasses the 10 s pause") {
  Machine m;
  Config cfg = Config::defaults();
  const fs::path exe = fake_exe(m.bin, "claude");
  for (auto& p : cfg.providers) {
    p.enabled = (p.id == "deepseek");
    if (p.id == "deepseek") p.exe = utf8(exe);
  }
  m.current_host.vars["DEEPSEEK_API_KEY"] = "fake-deepseek-key";

  std::atomic<int> calls{0};
  const std::string body =
      R"({"is_available":true,"balance_infos":[{"currency":"USD","total_balance":"5.00"}]})";
  AccountHttpGet http = [&](std::string_view, std::string_view, std::stop_token) -> HttpReply {
    calls.fetch_add(1);
    return HttpReply{200, body};
  };

  CliTurnRunner runner(cfg, m.current_host, http);
  runner.refresh_account("deepseek");

  const auto deadline1 = std::chrono::steady_clock::now() + std::chrono::seconds{5};
  bool got_first = false;
  while (std::chrono::steady_clock::now() < deadline1) {
    for (const auto& t : runner.poll_account())
      if (t.provider == "deepseek" && t.read_ms != 0) got_first = true;
    if (got_first && calls.load() >= 1) break;
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  REQUIRE(got_first);
  REQUIRE(calls.load() == 1);

  const auto t0 = std::chrono::steady_clock::now();
  runner.refresh_account_now("deepseek");
  const auto deadline2 = t0 + std::chrono::seconds{2};
  while (std::chrono::steady_clock::now() < deadline2 && calls.load() < 2)
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  CHECK(calls.load() >= 2);
}

TEST_CASE("E8: refresh_text formats every state and pluralization") {
  const Config cfg = Config::defaults();

  ProviderRefresh never;
  CHECK(refresh_text(never, cfg, "12:03:05") == "");

  ProviderRefresh running;
  running.running = true;
  CHECK(refresh_text(running, cfg, "12:03:05") == "Refreshing...");

  ProviderRefresh plain;
  plain.finished_ms = kStart;
  CHECK(refresh_text(plain, cfg, "12:03:05") == "Checked 12:03:05.");

  ProviderRefresh one_each = plain;
  one_each.ready = {"codex"};
  one_each.lost = {"gemini"};
  one_each.failed = {"deepseek"};
  CHECK(refresh_text(one_each, cfg, "12:03:05") ==
        "Checked 12:03:05. Codex is ready now. Gemini is not available any more. "
        "Could not read the usage of DeepSeek.");

  ProviderRefresh two_each = plain;
  two_each.ready = {"codex", "gemini"};
  two_each.lost = {"claude", "gemini"};
  two_each.failed = {"codex", "deepseek"};
  CHECK(refresh_text(two_each, cfg, "12:03:05") ==
        "Checked 12:03:05. Codex, Gemini are ready now. Claude, Gemini are not available any "
        "more. Could not read the usage of Codex, DeepSeek.");
}
