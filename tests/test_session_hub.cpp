// Parallel offices, docs/design/parallel-offices.md §4.5.
#include <doctest/doctest.h>

#include "platform_support.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <nexus/session.h>
#include <nexus/session_hub.h>
#include <nexus/usage_store.h>

#include "multi_root_fixture.h"

namespace {
namespace fs = std::filesystem;
using namespace nexus;
using nlohmann::json;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

std::string utf8(const fs::path& path) {
  const auto value = path.u8string();
  return {value.begin(), value.end()};
}

std::string read_file(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// Like the manual provider in test_chats, with an account-report mailbox as well.
struct ManualRunner final : TurnRunner {
  explicit ManualRunner(std::vector<std::string>& refreshes) : refreshes(refreshes) {}

  void start(std::uint64_t id, const TurnRequest& request) override {
    turns.push_back(id);
    TurnEvent event;
    event.turn = id;
    event.kind = TurnEventKind::session;
    event.ref = request.session.empty() ? "office-test-thread" : request.session;
    events.push_back(event);
  }

  void cancel(std::uint64_t id) override {
    cancellations.push_back(id);
    TurnEvent event;
    event.turn = id;
    event.kind = TurnEventKind::finished;
    event.outcome = TurnOutcome::cancelled;
    events.push_back(event);
  }

  void finish(std::string reply) {
    REQUIRE_FALSE(turns.empty());
    TurnEvent event;
    event.turn = turns.back();
    event.kind = TurnEventKind::finished;
    event.result = json{{"reply", reply}, {"tasks", json::array()}}.dump();
    events.push_back(event);
  }

  std::vector<TurnEvent> poll() override { return std::exchange(events, {}); }
  void refresh_account(std::string_view id) override { refreshes.emplace_back(id); }
  std::vector<AccountTelemetry> poll_account() override { return std::exchange(reports, {}); }

  std::vector<std::string>& refreshes;
  std::vector<std::uint64_t> turns, cancellations;
  std::vector<TurnEvent> events;
  std::vector<AccountTelemetry> reports;
  std::shared_ptr<int> lifetime = std::make_shared<int>();
};

struct Offices {
  fs::path root, work, work2, sub, data, settings, log;
  HostEnv host;
  std::int64_t now = 1'798'081'445'000;
  std::vector<std::string> refreshes;
  std::vector<int> runner_limits;
  ManualRunner* newest_runner = nullptr;
  std::shared_ptr<SessionHub> hub = std::make_shared<SessionHub>();

  explicit Offices(bool claude = false) {
    static unsigned serial = 0;
    root = fs::temp_directory_path() /
        ("nexus-offices-" + std::to_string(nexus_test::test_process_id()) + "-" + std::to_string(++serial));
    work = root / "work";
    work2 = root / "work2";
    sub = work / "sub";
    log = root / "log";
    host.home = root / "home";
    host.local_app_data = root / "local";
    data = host.local_app_data / "Nexus";
    settings = data / "config.json";
    for (const auto& dir : {work2, sub, log, host.home, data}) fs::create_directories(dir);
    nexus_test::add_base_env(host.vars);
    host.vars["NEXUS_FAKE_LOG"] = utf8(log);
    host.registry = [](EnvScope, std::string_view) -> std::optional<std::string> {
      return std::nullopt;
    };

    auto providers = json::array();
    for (const std::string id : {"claude", "codex", "deepseek", "gemini"}) {
      providers.push_back({{"id", id}, {"enabled", id == "codex" || (claude && id == "claude")},
                           {"exe", utf8(nexus_test::fake_program("fake_cli"))}});
    }
    std::ofstream(settings, std::ios::binary) <<
        json{{"schema", 1}, {"revision", 1}, {"lead", "codex"}, {"providers", providers},
             {"last_workspace", utf8(work)}}.dump(2);
  }

  ~Offices() {
    hub.reset();
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }

  SessionOptions options(const fs::path& folder = {}, bool manual = true) {
    SessionOptions options;
    options.host = host;
    options.workspace = utf8(folder);
    options.hub = hub;
    options.now_ms = [this] { return now; };
    if (manual) {
      options.make_runner = [this](const Config& config, const HostEnv&) {
        runner_limits.push_back(config.limits.max_parallel);
        auto runner = std::make_unique<ManualRunner>(refreshes);
        newest_runner = runner.get();
        return runner;
      };
    }
    return options;
  }

  void select(Session& session, const fs::path& folder) {
    std::string error;
    REQUIRE_MESSAGE(session.select_workspace(utf8(folder), error), error);
  }

  void new_chat(Session& session) {
    std::string error;
    REQUIRE_MESSAGE(session.new_chat(error), error);
  }

  void save_limit(Session& session, int limit) {
    auto config = session.config();
    config.limits.max_parallel = limit;
    config.last_workspace = utf8(sub);  // A stale caller's field must not win.
    std::string error;
    REQUIRE_MESSAGE(session.save_config(config, error), error);
  }

  SubmitRequest request(const fs::path& folder, std::string prompt = "office prompt") {
    return {std::move(prompt), utf8(folder), "codex"};
  }

  void submit(Session& session, const SubmitRequest& request) {
    std::string error;
    REQUIRE_MESSAGE(session.submit(request, error), error);
    session.update();
  }

  ManualRunner& start(Session& session, const fs::path& folder, std::string prompt = "office prompt") {
    submit(session, request(folder, std::move(prompt)));
    REQUIRE(newest_runner != nullptr);
    REQUIRE_FALSE(newest_runner->turns.empty());
    return *newest_runner;
  }

  void finish(Session& session, ManualRunner& runner, std::string reply = "office result") {
    runner.finish(std::move(reply));
    for (int i = 0; i < 10 && session.busy(); ++i) session.update();
    REQUIRE_FALSE(session.busy());
    CHECK(session.run().status == RunStatus::done);
  }

  std::size_t run_folders() const {
    if (!fs::exists(data / "runs")) return 0;
    return std::ranges::count_if(fs::directory_iterator(data / "runs"),
                                 [](const auto& entry) { return entry.is_directory(); });
  }

  std::string conflict(const Session& owner) const {
    return "Another office is running agents in " + owner.workspace() +
        ". Wait until that run ends, or choose another folder.";
  }
};

void check_final_event(const Offices& offices, const Session& session, const std::string& reply) {
  std::ifstream input(offices.data / "runs" / session.run().id / "events.jsonl");
  std::string line, last;
  while (std::getline(input, line)) if (!line.empty()) last = line;
  REQUIRE_FALSE(last.empty());
  const auto event = json::parse(last);
  CHECK(event.at("kind") == "run_finished");
  CHECK(event.at("run_status") == "done");
  CHECK(event.at("text") == reply);
}

void check_percent(const std::vector<AccountTelemetry>& readings, std::string_view id,
                   double expected) {
  const auto match = std::ranges::find(readings, id, &AccountTelemetry::provider);
  REQUIRE(match != readings.end());
  REQUIRE(match->short_window.has_value());
  CHECK(match->short_window->used_percent == expected);
}

AccountTelemetry reading(std::string id, std::string window, double percent, std::int64_t now) {
  AccountTelemetry report;
  report.provider = std::move(id);
  report.read_ms = now;
  report.short_window = UsageWindow{.id = std::move(window), .used_percent = percent,
                                     .observed_ms = now, .state = MeterState::fresh};
  return report;
}

struct Child {
  unsigned long pid = 0;
  explicit Child(unsigned long id) : pid(id) {}
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;
  ~Child() {
    if (pid != 0 && nexus_test::process_alive(pid)) nexus_test::kill_process(pid);
  }
  bool alive() const { return nexus_test::process_alive(pid); }
};

template <class Predicate>
bool wait_for(Predicate ready) {
  const auto deadline = Clock::now() + 2s;
  do {
    if (ready()) return true;
    std::this_thread::sleep_for(5ms);
  } while (Clock::now() < deadline);
  return false;
}

json fake_log(const Offices& offices, const std::string& marker) {
  for (const auto& entry : fs::directory_iterator(offices.log)) {
    if (entry.path().extension() != ".json") continue;
    const auto record = json::parse(read_file(entry.path()), nullptr, false);
    if (record.is_object() && record.value("stdin", "").find(marker) != std::string::npos)
      return record;
  }
  return {};
}

std::vector<std::string> earlier_ids(const Session& session) {
  std::vector<std::string> ids;
  for (const auto& run : session.earlier_runs()) ids.push_back(run->id);
  return ids;
}
}  // namespace

TEST_CASE("H1 limits saved in A are immediately visible to B and its next runner") {
  Offices offices;
  Session a(offices.options()), b(offices.options(offices.work2));
  offices.save_limit(a, 7);
  CHECK(b.config().limits.max_parallel == 7);
  offices.start(b, offices.work2);
  CHECK(offices.runner_limits.back() == 7);
}

TEST_CASE("H2 saving settings does not replace B's active runner") {
  Offices offices;
  Session a(offices.options()), b(offices.options(offices.work2));
  auto& running = offices.start(b, offices.work2);
  const std::weak_ptr<int> lifetime = running.lifetime;
  offices.save_limit(a, 7);
  const auto calls = offices.runner_limits.size();
  REQUIRE(b.busy());
  REQUIRE_FALSE(lifetime.expired());
  offices.finish(b, running);
  CHECK(offices.runner_limits.size() == calls);
  offices.new_chat(b);
  offices.start(b, offices.work2);
  CHECK(offices.runner_limits.size() == calls + 1);
  CHECK(offices.runner_limits.back() == 7);
}

TEST_CASE("H3 the last workspace follows selection and new chats across offices") {
  Offices offices;
  Session a(offices.options()), b(offices.options());
  offices.select(a, offices.work);
  offices.select(b, offices.work2);
  offices.save_limit(a, 7);
  const auto stored = [&] { return json::parse(read_file(offices.settings)).at("last_workspace"); };
  CHECK(stored() == utf8(fs::canonical(offices.work2)));
  CHECK(a.workspace() == utf8(fs::canonical(offices.work)));
  offices.start(a, offices.work);
  CHECK(stored() == utf8(fs::canonical(offices.work)));
  CHECK(b.workspace() == utf8(fs::canonical(offices.work2)));
}

TEST_CASE("H4 construction resolves the requested folder without saving it") {
  Offices offices;
  Session a(offices.options());
  const auto before = read_file(offices.settings);
  SUBCASE("existing folder") {
    Session b(offices.options(offices.work2));
    CHECK(b.workspace() == utf8(fs::canonical(offices.work2)));
    CHECK(read_file(offices.settings) == before);
  }
  SUBCASE("missing folder") {
    Session b(offices.options(offices.root / "missing"));
    CHECK(b.workspace().empty());
    CHECK(b.workspace_error() == "Choose a workspace folder");
    CHECK(read_file(offices.settings) == before);
  }
}

TEST_CASE("H5 simultaneous runs with overlapping turn IDs persist their own results") {
  Offices offices;
  Session a(offices.options()), b(offices.options(offices.work2));
  auto& first = offices.start(a, offices.work, "prompt in work");
  auto& second = offices.start(b, offices.work2, "prompt in work2");
  REQUIRE(a.busy());
  REQUIRE(b.busy());
  CHECK(first.turns.front() == second.turns.front());
  CHECK(a.run().id != b.run().id);
  offices.finish(b, second, "result in work2");
  CHECK(a.busy());
  offices.finish(a, first, "result in work");
  CHECK(offices.run_folders() == 2);
  CHECK(a.run().summary == "result in work");
  CHECK(b.run().summary == "result in work2");
  check_final_event(offices, a, "result in work");
  check_final_event(offices, b, "result in work2");
}

TEST_CASE("H6 same-folder submit is refused until the owner ends") {
  Offices offices;
  Session a(offices.options()), b(offices.options());
  auto& running = offices.start(a, offices.work);
  const auto request = offices.request(offices.work);
  std::string error;
  CHECK_FALSE(b.submit(request, error));
  CHECK(error == offices.conflict(a));
  offices.finish(a, running);
  offices.submit(b, request);
  CHECK(b.busy());
}

TEST_CASE("H7 nested folders and alternate spellings conflict") {
  Offices offices;
  auto owner = offices.work;
  auto contender = offices.sub;
  SUBCASE("child of the active folder") {}
  SUBCASE("parent of the active folder") { std::swap(owner, contender); }
#ifdef _WIN32
  // Windows-only: case-insensitive file systems alias WORK to work.
  SUBCASE("ASCII case alias") { contender = offices.root / "WORK"; }
#endif
  SUBCASE("dot-dot alias") { contender = offices.sub / ".."; }
  Session a(offices.options(owner)), b(offices.options(contender));
  offices.start(a, owner);
  std::string error;
  CHECK_FALSE(b.submit(offices.request(contender), error));
  CHECK(error == offices.conflict(a));
}

TEST_CASE("H8 refusal preserves an office's existing conversation and shared persistence") {
  Offices offices(true);
  Session a(offices.options()), b(offices.options(offices.work2));
  auto request = offices.request(offices.work2);
  request.lead = "claude";
  auto finish_b = [&] {
    offices.submit(b, request);
    offices.finish(b, *offices.newest_runner);
  };
  finish_b();
  request.continue_conversation = true;
  finish_b();
  REQUIRE_FALSE(b.earlier_runs().empty());
  offices.start(a, offices.work);
  const auto id = b.run().id;
  const auto earlier = earlier_ids(b);
  const auto continuation = b.continuation().mode;
  const auto before = read_file(offices.settings);
  const auto folders = offices.run_folders();
  const auto runners = offices.runner_limits.size();
  std::string error;
  CHECK_FALSE(b.submit(offices.request(offices.work), error));
  CHECK(error == offices.conflict(a));
  CHECK(b.run().id == id);
  CHECK(earlier_ids(b) == earlier);
  CHECK(b.continuation().mode == continuation);
  CHECK(read_file(offices.settings) == before);
  CHECK(offices.run_folders() == folders);
  CHECK(offices.runner_limits.size() == runners);
}

TEST_CASE("H9 live history survives a failed lookup and marks only the other office") {
  Offices offices;
  Session a(offices.options()), b(offices.options(offices.work2));
  offices.start(a, offices.work, "live office prompt");
  const auto check_history = [&](const Session& reader, bool elsewhere) {
    const auto history = reader.history();
    REQUIRE(history.size() == 1);
    CHECK(history.front().id == a.run().id);
    CHECK(history.front().prompt == "live office prompt");
    CHECK((history.front().status == RunStatus::planning ||
           history.front().status == RunStatus::running));
    CHECK(history.front().status == a.run().status);
    CHECK(history.front().open_elsewhere == elsewhere);
  };
  check_history(a, false);
  check_history(b, true);
  std::string error;
  CHECK_FALSE(b.open_run("20000101-000000-0000", error));
  CHECK(error == "Run not found");
  check_history(b, true);
}

TEST_CASE("H10 neither run of another office's chat can be opened until released") {
  Offices offices(true);
  Session a(offices.options()), b(offices.options(offices.work2));
  auto request = offices.request(offices.work);
  request.lead = "claude";
  offices.submit(a, request);
  offices.finish(a, *offices.newest_runner);
  const auto older = a.run().id;
  request.continue_conversation = true;
  offices.submit(a, request);
  offices.finish(a, *offices.newest_runner);
  const auto newer = a.run().id;
  REQUIRE(newer != older);
  REQUIRE(a.earlier_runs().size() == 1);
  const auto before = b.run().id;
  const auto chain = earlier_ids(b);
  const auto mode = b.continuation().mode;
  std::string error;
  for (const auto& id : {older, newer}) {
    CAPTURE(id);
    CHECK_FALSE(b.open_run(id, error));
    CHECK(error == "This chat is open in another office");
    CHECK(b.run().id == before);
    CHECK(earlier_ids(b) == chain);
    CHECK(b.continuation().mode == mode);
  }
  offices.new_chat(a);
  REQUIRE_MESSAGE(b.open_run(newer, error), error);
  CHECK(b.run().id == newer);
  offices.new_chat(b);
  CHECK_MESSAGE(b.open_run(older, error), error);
}

TEST_CASE("H11 the second session creates no account runner or probe") {
  Offices offices;
  Session a(offices.options());
  CHECK(offices.runner_limits.size() == 1);
  Session b(offices.options(offices.work2));
  b.update();
  CHECK(offices.runner_limits.size() == 1);
  CHECK(offices.refreshes == std::vector<std::string>{"codex"});
}

TEST_CASE("H12 Codex refresh waits for the last active Codex turn across offices") {
  Offices offices;
  Session a(offices.options()), b(offices.options(offices.work2));
  auto& first = offices.start(a, offices.work);
  auto& second = offices.start(b, offices.work2);
  // Advance the supplied clock beyond the initial probe's throttle window.
  offices.now += 300'001;
  const auto before = std::ranges::count(offices.refreshes, "codex");
  offices.finish(a, first);
  b.update();
  CHECK(std::ranges::count(offices.refreshes, "codex") == before);
  offices.finish(b, second);
  a.update();
  CHECK(std::ranges::count(offices.refreshes, "codex") == before + 1);
}

TEST_CASE("H13 both sessions see and persist reports from both runners") {
  Offices offices(true);
  {
    Session a(offices.options()), b(offices.options(offices.work2));
    auto request = offices.request(offices.work);
    request.lead = "claude";
    offices.submit(a, request);
    auto& first = *offices.newest_runner;
    auto& second = offices.start(b, offices.work2);
    // The valid window identifiers are defined in provider-usage-and-marks.md.
    first.reports.push_back(reading("claude", "five_hour", 25, offices.now));
    second.reports.push_back(reading("codex", "300m", 40, offices.now));
    a.update();
    b.update();
    for (const auto* office : {&a, &b}) {
      check_percent(office->account_telemetry(), "claude", 25);
      check_percent(office->account_telemetry(), "codex", 40);
    }
    offices.finish(a, first);
    offices.finish(b, second);
  }
  REQUIRE(fs::is_regular_file(offices.data / "account-usage.json"));
  std::string error;
  const auto config = load_config(offices.host, error);
  REQUIRE(error.empty());
  const auto saved = load_account_usage(offices.host, config, offices.now);
  check_percent(saved, "claude", 25);
  check_percent(saved, "codex", 40);
}

TEST_CASE("H14 destroying a busy session leaves the other run alive and releases its folder") {
  Offices offices;
  auto a = std::make_unique<Session>(offices.options());
  auto b = std::make_unique<Session>(offices.options(offices.work2));
  auto& first = offices.start(*a, offices.work);
  auto& second = offices.start(*b, offices.work2);
  SUBCASE("destroy the first office") {
    a.reset();
    CHECK(b->busy());
    CHECK_FALSE(b->folder_in_use(offices.work));
    offices.finish(*b, second);
  }
  SUBCASE("destroy the second office") {
    b.reset();
    CHECK(a->busy());
    CHECK_FALSE(a->folder_in_use(offices.work2));
    offices.finish(*a, first);
  }
}

TEST_CASE("H15 demo sessions keep their own scripted workspaces") {
  Offices offices;
  auto options = offices.options();
  options.demo = true;
  Session a(options);
  options.workspace = "C:/Demo/harbor";
  Session b(options);
  a.update();
  b.update();
  CHECK(a.run().workspace == "C:/Demo/aurora");
  CHECK(b.run().workspace == "C:/Demo/harbor");
  CHECK(a.busy());
  CHECK(b.busy());
  CHECK_FALSE(a.folder_in_use("C:/Demo/aurora"));
}

TEST_CASE("H17 cancelling one real child leaves the other office intact and permits prompt teardown") {
  Offices offices;
  auto a = std::make_unique<Session>(offices.options(offices.work, false));
  Session b(offices.options(offices.work2, false));
  offices.submit(*a, offices.request(offices.work, "hang in office A\n#fake hang"));
  offices.submit(b, offices.request(offices.work2, "hang in office B\n#fake hang"));
  json log_a, log_b;
  REQUIRE(wait_for([&] {
    a->update();
    b.update();
    log_a = fake_log(offices, "hang in office A");
    log_b = fake_log(offices, "hang in office B");
    return log_a.is_object() && log_b.is_object();
  }));
  const auto pid_a = log_a.at("pid").get<unsigned long>(),
             pid_b = log_b.at("pid").get<unsigned long>();
  REQUIRE(pid_a != pid_b);
  Child child_a(pid_a), child_b(pid_b);
  REQUIRE(child_a.alive());
  REQUIRE(child_b.alive());
  CHECK_FALSE(log_a.at("schema_text").get<std::string>().empty());
  CHECK_FALSE(log_b.at("schema_text").get<std::string>().empty());
  CHECK(log_a.at("schema_file") != log_b.at("schema_file"));
  SUBCASE("H17 cancellation reaps the child before an idle destructor") {
    a->cancel();
    REQUIRE(wait_for([&] {
      a->update();
      b.update();
      return !a->busy();
    }));
    CHECK(a->run().status == RunStatus::cancelled);
    CHECK(nexus_test::wait_process_gone(pid_a, 1s));
    const auto start = Clock::now();
    a.reset();
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    CHECK(elapsed.count() < 500);
  }
  SUBCASE("H14 destroying a busy session also reaps just its own child") {
    a.reset();
  }
  CHECK(nexus_test::wait_process_gone(pid_a, 1s));
  CHECK(child_b.alive());
  CHECK(b.busy());
  b.cancel();
  REQUIRE(wait_for([&] { b.update(); return !b.busy(); }));
  CHECK(nexus_test::wait_process_gone(pid_b, 1s));
}

TEST_CASE("H18 folder_in_use includes the caller and canonical ancestors and descendants") {
  Offices offices;
  Session a(offices.options()), b(offices.options(offices.work2));
  auto& running = offices.start(a, offices.work);
  CHECK(b.folder_in_use(offices.work));
  CHECK(b.folder_in_use(offices.sub));
  CHECK(b.folder_in_use(offices.root));
  CHECK_FALSE(b.folder_in_use(offices.work2));
  CHECK_FALSE(b.folder_in_use({}));
  CHECK_FALSE(b.folder_in_use(offices.root / "missing"));
  CHECK(a.folder_in_use(offices.work));
  offices.finish(a, running);
  CHECK_FALSE(a.folder_in_use(offices.work));
  CHECK_FALSE(b.folder_in_use(offices.work));
}

TEST_CASE("H19 private hubs keep independent snapshots and do not lock each other's workspace") {
  Offices offices;
  auto options = offices.options();
  options.hub.reset();
  Session a(options);
  auto b = std::make_unique<Session>(options);
  const auto before = b->config().limits.max_parallel;
  const int changed = before == 7 ? 6 : 7;
  offices.save_limit(a, changed);
  CHECK(b->config().limits.max_parallel == before);
  b = std::make_unique<Session>(options);
  CHECK(b->config().limits.max_parallel == changed);
  offices.start(a, offices.work);
  offices.start(*b, offices.work);
  CHECK(a.busy());
  CHECK(b->busy());
}

namespace {
struct MultiOffice {
  Offices offices;
  multi_root_test::Scratch tree;

  MultiOffice() {
    fs::create_directories(tree.server / "src");
  }

  std::string app() const { return utf8(tree.app); }
  std::string server() const { return utf8(tree.server); }

  void saved(const fs::path& file) const {
    multi_root_test::write(file, R"({"folders":[{"path":"app"},{"path":"../server"}]})");
  }
  std::unique_ptr<Session> restart() {
    auto options = offices.options();
    options.hub = std::make_shared<SessionHub>();
    return std::make_unique<Session>(options);
  }
  void untitled(Session& session) {
    offices.select(session, tree.app);
    std::string error;
    REQUIRE_MESSAGE(session.add_folder(server(), error), error);
  }
};
}  // namespace

TEST_CASE("multi-root S3 adding a second folder creates an absolute untitled workspace and reopens it") {
  MultiOffice m;
  Session session(m.offices.options());
  m.untitled(session);
  const auto workspace = session.workspace_info();
  CHECK(workspace.untitled);
  CHECK(session.workspace() == m.app());
  CHECK((workspace.folders == std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));
  const auto file = fs::u8path(workspace.file);
  CHECK(fs::equivalent(file.parent_path(), m.offices.data / "workspaces"));
  CHECK(file.filename() == ("untitled-" + std::to_string(m.offices.now) + ".code-workspace"));
  const auto folders = json::parse(read_file(file)).at("folders");
  CHECK(folders == json::array({{{"path", multi_root_test::utf8(m.tree.app, true)}},
                                {{"path", multi_root_test::utf8(m.tree.server, true)}}}));
  const auto restart = m.restart();
  CHECK(restart->workspace_info() == workspace);
  CHECK(restart->workspace() == m.app());
}

TEST_CASE("multi-root S4 removing the second untitled folder restores the plain folder") {
  MultiOffice m;
  Session session(m.offices.options());
  m.untitled(session);
  const auto old_file = fs::u8path(session.workspace_info().file);
  REQUIRE(fs::exists(old_file));
  std::string error;
  REQUIRE_MESSAGE(session.remove_folder(m.server(), error), error);
  CHECK(session.workspace() == m.app());
  CHECK((session.workspace_info() == Workspace{"", false, {{"app", m.app()}}}));
  CHECK_FALSE(fs::exists(old_file));
  CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == m.app());
}

TEST_CASE("multi-root S5 Save As adds the extension, deletes the untitled file, and persists the new file") {
  MultiOffice m;
  Session session(m.offices.options());
  m.untitled(session);
  const auto old_file = session.workspace_info().file;
  const auto saved = utf8(m.tree.ws / "x.code-workspace");
  std::string error;
  REQUIRE_MESSAGE(session.save_workspace_as(utf8(m.tree.ws / "x"), error), error);
  CHECK(session.workspace_info().file == saved);
  CHECK_FALSE(session.workspace_info().untitled);
  CHECK_FALSE(fs::exists(fs::u8path(old_file)));
  for (const auto& entry : session.recent_workspaces()) CHECK(entry.path != old_file);
  CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == saved);
  const auto restart = m.restart();
  CHECK(restart->workspace_info() == session.workspace_info());
}

TEST_CASE("multi-root S6 refused workspace operations preserve selection and disk state") {
  MultiOffice m;
  m.saved(m.tree.file);
  auto options = m.offices.options(m.tree.file);
  const auto invalid = m.tree.ws / "invalid.code-workspace";
  const auto unknown = m.tree.root / "unknown";
  multi_root_test::write(invalid, "{");
  const auto bad_json = "The workspace file cannot be read: " + utf8(invalid) + ". It is not valid JSON.";

  SUBCASE("all operations are refused before validation in demo or during a run") {
    std::string expected = "A run is active";
    SUBCASE("active run") {}
    SUBCASE("demo takes precedence") {
      options.demo = true;
      options.workspace.clear();
      expected = "Not available in demo mode";
    }
    Session session(options);
    if (options.demo) session.update();
    else m.offices.submit(session, m.offices.request({}));
    REQUIRE(session.busy());
    const auto workspace = session.workspace_info();
    const auto bytes = read_file(m.tree.file);
    const auto settings = read_file(m.offices.settings);
    std::string error;
    CHECK_FALSE(session.select_workspace(utf8(invalid), error));
    CHECK(error == expected);
    CHECK_FALSE(session.add_folder(utf8(unknown), error));
    CHECK(error == expected);
    CHECK_FALSE(session.remove_folder(utf8(unknown), error));
    CHECK(error == expected);
    CHECK_FALSE(session.save_workspace_as(utf8(unknown), error));
    CHECK(error == expected);
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.tree.file) == bytes);
    CHECK(read_file(m.offices.settings) == settings);
    CHECK_FALSE(fs::exists(m.tree.root / "unknown.code-workspace"));
  }

  SUBCASE("invalid select, duplicate add, unknown remove and Save As to another office") {
    Session session(options);
    const auto other_file = m.tree.ws / "other.code-workspace";
    m.saved(other_file);
    Session other(m.offices.options(other_file));
    const auto workspace = session.workspace_info();
    const auto bytes = read_file(m.tree.file);
    const auto settings = read_file(m.offices.settings);
    std::string error;
    CHECK_FALSE(session.select_workspace(utf8(invalid), error));
    CHECK(error == bad_json);
    const auto absent = utf8(m.tree.ws / "absent.code-workspace");
    CHECK_FALSE(session.select_workspace(absent, error));
    CHECK(error == "The workspace file does not exist: " + absent);
    CHECK_FALSE(session.select_workspace(utf8(unknown), error));
    CHECK(error == "Choose a workspace folder");
    CHECK_FALSE(session.add_folder(utf8(unknown), error));
    CHECK(error == "Choose a workspace folder");
#ifdef _WIN32
    CHECK_FALSE(session.add_folder(utf8(m.tree.ws / "APP"), error));
#else
    CHECK_FALSE(session.add_folder(utf8(m.tree.ws / "app"), error));
#endif
    CHECK(error == "This folder is already in the workspace: app");
    CHECK_FALSE(session.remove_folder(utf8(unknown), error));
    CHECK(error == "This folder is not in the workspace");
    CHECK_FALSE(session.save_workspace_as(utf8(other_file), error));
    CHECK(error == "This workspace is open in another office");
    CHECK(read_file(other_file) == bytes);
    REQUIRE_MESSAGE(session.save_workspace_as(utf8(m.tree.file), error), error);
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.tree.file) == bytes);
    CHECK(read_file(m.offices.settings) == settings);
  }

  SUBCASE("cannot remove the only existing folder") {
    fs::remove(m.tree.server / "src");
    fs::remove(m.tree.server);
    Session session(options);
    const auto workspace = session.workspace_info();
    const auto bytes = read_file(m.tree.file);
    const auto settings = read_file(m.offices.settings);
    std::string error;
    CHECK_FALSE(session.remove_folder(m.app(), error));
    CHECK(error == "A workspace needs at least one folder that exists");
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.tree.file) == bytes);
    CHECK(read_file(m.offices.settings) == settings);
  }

  SUBCASE("select forwards workspace load failures without changing settings") {
    Session session(options);
    const auto workspace = session.workspace_info();
    const auto settings = read_file(m.offices.settings);
    const auto source = read_file(m.tree.file);
    const auto path = utf8(invalid);
    const auto prefix = "The workspace file cannot be read: " + path + ". ";
    auto too_many = json::array({{{"path", "app"}}});
    for (int i = 0; i < 16; ++i) too_many.push_back({{"path", "root" + std::to_string(i)}});
    const std::vector<std::pair<std::string, std::string>> cases = {
        {std::string(1024 * 1024 + 1, ' '), prefix + "It is larger than 1 MiB."},
        {"[]", prefix + "It is not valid JSON."},
        {"{}", prefix + "It has no list of folders."},
        {json{{"folders", too_many}}.dump(), prefix + "It has more than 16 folders."},
        {R"({"folders":[{"path":"gone"}]})", "None of the folders of this workspace exist: " + path}};
    std::string error;
    for (const auto& [bytes, expected] : cases) {
      CAPTURE(expected);
      multi_root_test::write(invalid, bytes);
      CHECK_FALSE(session.select_workspace(path, error));
      CHECK(error == expected);
      CHECK(session.workspace_info() == workspace);
      CHECK(read_file(invalid) == bytes);
      CHECK(read_file(m.tree.file) == source);
      CHECK(read_file(m.offices.settings) == settings);
    }
#ifdef _WIN32
    // Windows-only: mandatory file lock via CreateFileW (POSIX has no mandatory lock, and CI runs as root).
    {
      multi_root_test::FileLock lock(invalid, 0);
      REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
      CHECK_FALSE(session.select_workspace(path, error));
      CHECK(error == prefix + "It cannot be opened.");
    }
#endif
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(invalid) == cases.back().first);
    CHECK(read_file(m.tree.file) == source);
    CHECK(read_file(m.offices.settings) == settings);
  }

  SUBCASE("a plain folder cannot be removed") {
    Session session(m.offices.options(m.tree.app));
    const auto workspace = session.workspace_info();
    const auto settings = read_file(m.offices.settings);
    std::string error;
    CHECK_FALSE(session.remove_folder(utf8(unknown), error));
    CHECK(error == "A workspace needs at least one folder that exists");
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.offices.settings) == settings);
  }

  SUBCASE("cannot save an empty workspace") {
    auto settings = json::parse(read_file(m.offices.settings));
    settings.erase("last_workspace");
    multi_root_test::write(m.offices.settings, settings.dump());
    Session session(m.offices.options());
    const auto bytes = read_file(m.offices.settings);
    std::string error;
    CHECK_FALSE(session.save_workspace_as(utf8(unknown), error));
    CHECK(error == "Choose a workspace folder");
    CHECK(session.workspace_info().folders.empty());
    CHECK(read_file(m.offices.settings) == bytes);
    CHECK_FALSE(fs::exists(m.tree.root / "unknown.code-workspace"));
  }

  SUBCASE("adding a seventeenth folder is refused") {
    auto entries = json::array({{{"path", "app"}}});
    for (int i = 1; i < 16; ++i) {
      const auto name = "root" + std::to_string(i);
      fs::create_directory(m.tree.ws / name);
      entries.push_back({{"path", name}});
    }
    const auto bytes = json{{"folders", entries}}.dump();
    multi_root_test::write(m.tree.file, bytes);
    Session session(options);
    const auto workspace = session.workspace_info();
    REQUIRE(workspace.folders.size() == 16);
    const auto settings = read_file(m.offices.settings);
    std::string error;
    CHECK_FALSE(session.add_folder(m.server(), error));
    CHECK(error == "A workspace can have at most 16 folders");
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.tree.file) == bytes);
    CHECK(read_file(m.offices.settings) == settings);
  }

#ifdef _WIN32
  // Windows-only: mandatory file lock via CreateFileW (POSIX has no mandatory lock, and CI runs as root).
  SUBCASE("settings replacement fails and an unwritten selection leaves no untitled file") {
    Session session(m.offices.options(m.tree.app));
    const auto workspace = session.workspace_info();
    const auto settings = read_file(m.offices.settings);
    multi_root_test::FileLock lock(m.offices.settings, FILE_SHARE_READ);
    REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
    std::string error;
    CHECK_FALSE(session.select_workspace(m.server(), error));
    CHECK(error == "Could not save workspace selection");
    CHECK_FALSE(session.add_folder(m.server(), error));
    CHECK(error == "Could not save workspace selection");
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.offices.settings) == settings);
    const auto untitled = m.offices.data / "workspaces";
    if (fs::exists(untitled)) CHECK(fs::is_empty(untitled));
  }
#endif

  SUBCASE("failed replacement or invalid reread leaves the selected saved workspace unchanged") {
    Session session(options);
    const auto workspace = session.workspace_info();
    const auto settings = read_file(m.offices.settings);
    std::string error;
#ifdef _WIN32
    // Windows-only: mandatory file lock via CreateFileW.
    SUBCASE("saved workspace is locked against replacement") {
      const auto bytes = read_file(m.tree.file);
      multi_root_test::FileLock lock(m.tree.file, FILE_SHARE_READ);
      REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
      for (const auto add : {true, false}) {
        const auto result = add ? session.add_folder(utf8(m.tree.docs), error)
                                : session.remove_folder(m.server(), error);
        CHECK_FALSE(result);
        CHECK(error.starts_with("The workspace could not be saved: " + utf8(m.tree.file) + ". "));
      }
      CHECK(read_file(m.tree.file) == bytes);
    }
#endif
    SUBCASE("saved workspace was changed to invalid JSON") {
      multi_root_test::write(m.tree.file, "{");
      CHECK_FALSE(session.add_folder(utf8(m.tree.docs), error));
      CHECK(error == "The workspace file cannot be read: " + utf8(m.tree.file) + ". It is not valid JSON.");
      CHECK(read_file(m.tree.file) == "{");
    }
#ifdef _WIN32
    // Windows-only: mandatory file lock via CreateFileW.
    SUBCASE("Save As destination is locked against replacement") {
      const auto target = m.tree.ws / "destination.code-workspace";
      const auto source = read_file(m.tree.file);
      multi_root_test::write(target, "previous destination");
      multi_root_test::FileLock lock(target, FILE_SHARE_READ);
      REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
      CHECK_FALSE(session.save_workspace_as(utf8(target), error));
      CHECK(error.starts_with("The workspace could not be saved: " + utf8(target) + ". "));
      CHECK(read_file(target) == "previous destination");
      CHECK(read_file(m.tree.file) == source);
    }
#endif
    CHECK(session.workspace_info() == workspace);
    CHECK(read_file(m.offices.settings) == settings);
  }
}

TEST_CASE("multi-root S7 opens with one missing root and reports unavailable after all vanish") {
  MultiOffice m;
  multi_root_test::write(m.tree.file, R"({"folders":[{"path":"../server"},{"path":"app"}]})");
  fs::remove(m.tree.server / "src");
  fs::remove(m.tree.server);
  Session session(m.offices.options());
  m.offices.select(session, m.tree.file);
  CHECK(session.workspace() == m.app());
  CHECK((session.workspace_info().folders ==
         std::vector<WorkspaceFolder>{{"server", m.server(), true}, {"app", m.app()}}));
  CHECK(session.workspace_error() == "Folder not found: " + m.server());
  REQUIRE(fs::remove(m.tree.app));
  const auto restart = m.restart();
  CHECK(restart->workspace().empty());
  CHECK(restart->workspace_error() == "Last workspace is unavailable");
}

TEST_CASE("multi-root S8 a workspace file is exclusive across offices even in other letter case") {
  MultiOffice m;
  m.saved(m.tree.file);
  Session a(m.offices.options(m.tree.file)), b(m.offices.options(m.tree.app));
  std::string error;
  CHECK_FALSE(b.select_workspace(
      multi_root_test::case_alias({}, utf8(m.tree.file), utf8(m.tree.ws / "A.CODE-WORKSPACE")), error));
  CHECK(error == "This workspace is open in another office");
  CHECK(a.workspace_info().file == utf8(m.tree.file));
  CHECK(b.workspace_info().file.empty());
}

TEST_CASE("multi-root S9 refuses overlap in the second root but accepts the plain first root") {
  MultiOffice m;
  m.saved(m.tree.file);
  Session a(m.offices.options(m.tree.server)), b(m.offices.options(m.tree.file));
  auto& running = m.offices.start(a, m.tree.server);
  std::string error;
  CHECK_FALSE(b.submit(m.offices.request({}), error));
  CHECK(error == "Another office is running agents in " + m.server() +
      ", which overlaps the folder server of this workspace. Wait until that run ends, "
      "or remove that folder from the workspace.");
  CHECK_FALSE(b.busy());
  auto& separate = m.offices.start(b, m.tree.app);
  CHECK(a.busy());
  CHECK(b.busy());
  CHECK(b.run().folders.empty());
  m.offices.finish(b, separate);
  m.offices.finish(a, running);
}

TEST_CASE("multi-root S10 a plain office conflicts with a nested path of a running secondary root") {
  MultiOffice m;
  m.saved(m.tree.file);
  Session a(m.offices.options(m.tree.file)), b(m.offices.options(m.tree.server / "src"));
  auto& running = m.offices.start(a, {});
  std::string error;
  CHECK_FALSE(b.submit(m.offices.request(m.tree.server / "src"), error));
  CHECK(error == "Another office is running agents in " + m.server() +
      ". Wait until that run ends, or choose another folder.");
  CHECK_FALSE(b.busy());
  m.offices.finish(a, running);
}

TEST_CASE("multi-root S11 folder_in_use includes an active secondary root and excludes unrelated roots") {
  MultiOffice m;
  m.saved(m.tree.file);
  Session a(m.offices.options(m.tree.file)), b(m.offices.options(m.tree.docs));
  auto& running = m.offices.start(a, {});
  CHECK(b.folder_in_use(m.tree.server / "src"));
  CHECK_FALSE(b.folder_in_use(m.tree.docs));
  m.offices.finish(a, running);
  CHECK_FALSE(b.folder_in_use(m.tree.server / "src"));
}

TEST_CASE("multi-root S12 recents are newest first with separate saved and untitled titles") {
  MultiOffice m;
  m.saved(m.tree.file);
  Session session(m.offices.options());
  m.untitled(session);
  const auto untitled = session.workspace_info().file;
  m.offices.select(session, m.tree.file);
  const auto recents = session.recent_workspaces();
  REQUIRE(recents.size() >= 3);
  CHECK(recents[0].path == utf8(m.tree.file));
  CHECK(recents[0].title == utf8(m.tree.file));
  CHECK(recents[1].path == untitled);
  CHECK(recents[1].title == "app + server (Untitled)");
  CHECK(recents[2].path == m.app());
  CHECK(recents[2].title == m.app());
}

TEST_CASE("multi-root S17 prepare_workspace_open locks workspace files and applies with persistence") {
  MultiOffice m;
  m.saved(m.tree.file);

  SUBCASE("saved workspace file locks until PreparedWorkspaceChange is destroyed and persists recents") {
    Session session(m.offices.options(m.tree.app));
    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, true);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    CHECK(error.empty());
    CHECK(prepared->kind == WorkspaceChangeKind::open);
    CHECK(prepared->workspace.file == utf8(m.tree.file));
    CHECK_FALSE(prepared->workspace.untitled);
    CHECK((prepared->workspace.folders ==
           std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));
    CHECK(prepared->missing_error.empty());
    CHECK(prepared->persist_entry == utf8(m.tree.file));
    CHECK(prepared->file_guard != nullptr);

#ifdef _WIN32
    // Windows-only: file_guard holds a mandatory deny-write handle on Windows; POSIX uses advisory flock.
    const HANDLE writer = CreateFileW(m.tree.file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(writer == INVALID_HANDLE_VALUE);
    if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
    std::string write_error;
    CHECK_FALSE(change_workspace(m.tree.file, {utf8(m.tree.docs), "", {}, false}, write_error));
#endif

    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace_info() == prepared->workspace);
    CHECK(session.workspace() == m.app());
    CHECK(session.workspace_error().empty());
    CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == utf8(m.tree.file));
    const auto recents = session.recent_workspaces();
    REQUIRE_FALSE(recents.empty());
    CHECK(recents.front().path == utf8(m.tree.file));

    // Releasing PreparedWorkspaceChange unlocks the file immediately.
    prepared.reset();
    std::string unlock_error;
    CHECK_MESSAGE(change_workspace(m.tree.file, {utf8(m.tree.docs), "", {}, false}, unlock_error),
                  unlock_error);
  }

  SUBCASE("workspace file with a missing folder carries missing_error into Session") {
    multi_root_test::write(m.tree.file, R"({"folders":[{"path":"../server"},{"path":"app"}]})");
    fs::remove(m.tree.server / "src");
    fs::remove(m.tree.server);
    Session session(m.offices.options(m.tree.app));
    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, true);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    CHECK(prepared->missing_error == "Folder not found: " + m.server());
    CHECK((prepared->workspace.folders ==
           std::vector<WorkspaceFolder>{{"server", m.server(), true}, {"app", m.app()}}));
    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace() == m.app());
    CHECK(session.workspace_info() == prepared->workspace);
    CHECK(session.workspace_error() == "Folder not found: " + m.server());
  }

  SUBCASE("plain folder open keeps single-folder behaviour and persists recents") {
    Session session(m.offices.options(m.tree.app));
    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, m.server(), error, true);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    CHECK(prepared->kind == WorkspaceChangeKind::open);
    CHECK((prepared->workspace == Workspace{"", false, {{"server", m.server()}}}));
    CHECK(prepared->missing_error.empty());
    CHECK(prepared->persist_entry == m.server());
    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace() == m.server());
    CHECK(session.workspace_info() == prepared->workspace);
    CHECK(session.workspace_error().empty());
    CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == m.server());
    const auto recents = session.recent_workspaces();
    REQUIRE_FALSE(recents.empty());
    CHECK(recents.front().path == m.server());
  }

  SUBCASE("prepare_workspace_open reports missing and unreadable targets") {
    std::string error;
    const auto absent = utf8(m.tree.ws / "absent.code-workspace");
    CHECK_FALSE(prepare_workspace_open(m.offices.host, absent, error, true).has_value());
    CHECK(error == "The workspace file does not exist: " + absent);

    error.clear();
    CHECK_FALSE(
        prepare_workspace_open(m.offices.host, utf8(m.tree.root / "unknown"), error, true)
            .has_value());
    CHECK(error == "Choose a workspace folder");

#ifdef _WIN32
    // Windows-only: mandatory file lock via CreateFileW.
    multi_root_test::FileLock lock(m.tree.file, 0);
    REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
    error.clear();
    CHECK_FALSE(prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, true).has_value());
    CHECK(error == "The workspace file cannot be read: " + utf8(m.tree.file) +
                       ". It cannot be opened.");
#endif
  }
}

TEST_CASE("multi-root S18 prepared snapshots apply in memory and detect external changes") {
  MultiOffice m;
  m.saved(m.tree.file);

  SUBCASE("apply_workspace_change uses the prepared file snapshot after file and folder vanish") {
    Session session(m.offices.options(m.tree.docs));
    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, false);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    const Workspace snapshot = prepared->workspace;

    // Remove the workspace file and one folder from disk before apply.
    REQUIRE(fs::remove(m.tree.file));
    fs::remove(m.tree.server / "src");
    REQUIRE(fs::remove(m.tree.server));

    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace_info() == snapshot);
    CHECK(session.workspace() == m.app());
    CHECK(session.workspace_error().empty());
  }

  SUBCASE("apply_workspace_change uses the prepared plain-folder snapshot after folder vanishes") {
    Session session(m.offices.options(m.tree.docs));
    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, m.server(), error, false);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    const Workspace snapshot = prepared->workspace;

    fs::remove(m.tree.server / "src");
    REQUIRE(fs::remove(m.tree.server));

    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace_info() == snapshot);
    CHECK(session.workspace() == m.server());
    CHECK(session.workspace_error().empty());
  }

  SUBCASE("SessionOptions::prepared_workspace applies in memory without disk reads or saving") {
    // Initialize the hub first so any fixture settings migration happens before the byte baseline.
    Session init(m.offices.options(m.tree.docs));
    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, false);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    const Workspace snapshot = prepared->workspace;

    REQUIRE(fs::remove(m.tree.file));
    fs::remove(m.tree.server / "src");
    REQUIRE(fs::remove(m.tree.server));
    REQUIRE(fs::remove(m.tree.app));
    const auto settings_before = read_file(m.offices.settings);

    auto options = m.offices.options(m.tree.root / "missing");
    options.prepared_workspace = *prepared;
    Session first(options);
    CHECK(first.workspace_info() == snapshot);
    CHECK(first.workspace() == m.app());
    CHECK(first.workspace_error().empty());
    CHECK(read_file(m.offices.settings) == settings_before);

    // Another session on the same hub detects the duplicate file in memory.
    Session second(options);
    CHECK(second.workspace().empty());
    CHECK(second.workspace_info().folders.empty());
    CHECK(second.workspace_error() == "This workspace is open in another office");
    CHECK(read_file(m.offices.settings) == settings_before);
  }

  SUBCASE("apply_workspace_change refreshes an existing chat continuation in memory without resolving folders") {
    Session session(m.offices.options(m.tree.app));
    auto& runner = m.offices.start(session, m.tree.app);
    m.offices.finish(session, runner);
    REQUIRE(session.continuation().mode == ContinueMode::resume);
    REQUIRE(session.continuation().folders.empty());

    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, false);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    const Workspace snapshot = prepared->workspace;

    // Remove the workspace file and both folders (including the chat's recorded main folder).
    REQUIRE(fs::remove(m.tree.file));
    fs::remove(m.tree.server / "src");
    REQUIRE(fs::remove(m.tree.server));
    REQUIRE(fs::remove(m.tree.app));

    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace_info() == snapshot);
    CHECK(session.workspace() == m.app());
    CHECK(session.workspace_error().empty());
    CHECK(session.continuation().mode == ContinueMode::resume);
    CHECK(session.continuation().workspace == m.app());
    CHECK((session.continuation().folders ==
           std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));
    CHECK(session.target_workspace() == m.app());
    CHECK((session.target_folders() ==
           std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));
  }

  SUBCASE("apply_workspace_change switches from plain A with a displayed A/B chat to unrelated C without probing chat folders") {
    Session session(m.offices.options(m.tree.file));
    auto& runner = m.offices.start(session, {});
    m.offices.finish(session, runner);
    REQUIRE((session.run().folders ==
             std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));

    // Switch to plain A so the displayed A/B chat currently continues under Rule 1.
    m.offices.select(session, m.tree.app);
    REQUIRE(session.continuation().mode == ContinueMode::resume);
    REQUIRE(session.continuation().folders.empty());

    std::string error;
    auto prepared = prepare_workspace_open(m.offices.host, utf8(m.tree.docs), error, false);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    const Workspace snapshot = prepared->workspace;

    // Remove A, B, C and the workspace file before apply so any Rule 3 disk probe is caught.
    REQUIRE(fs::remove(m.tree.file));
    fs::remove(m.tree.server / "src");
    REQUIRE(fs::remove(m.tree.server));
    REQUIRE(fs::remove(m.tree.app));
    REQUIRE(fs::remove(m.tree.docs));

    REQUIRE_MESSAGE(session.apply_workspace_change(*prepared, error), error);
    CHECK(session.workspace_info() == snapshot);
    CHECK(session.workspace() == utf8(m.tree.docs));
    CHECK(session.workspace_error().empty());
    // Not looked up yet (9.3). A probe here would already report the main folder as missing.
    CHECK(session.continuation().mode == ContinueMode::none);
    CHECK(session.continuation().folders.empty());
    CHECK(session.continuation().reason == "Checking chat folders...");
    CHECK(session.target_workspace() == m.app());
    CHECK(session.target_folders().empty());
  }

  SUBCASE("locked re-prepare detects a folder list changed since unlocked confirmation probe") {
    std::string error;
    auto probe = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, false);
    REQUIRE_MESSAGE(probe.has_value(), error);

    multi_root_test::write(
        m.tree.file, R"({"folders":[{"path":"app"},{"path":"../server"},{"path":"../docs"}]})");

    auto confirmed = prepare_workspace_open(m.offices.host, utf8(m.tree.file), error, true);
    REQUIRE_MESSAGE(confirmed.has_value(), error);
    CHECK(confirmed->file_guard != nullptr);
    CHECK(confirmed->workspace.folders != probe->workspace.folders);
    CHECK(confirmed->workspace.folders.size() == 3);
  }
}

TEST_CASE("multi-root S19 prepare and apply for add, remove, and save_as") {
  MultiOffice m;
  m.saved(m.tree.file);

  SUBCASE("plain to untitled add and untitled 2 to 1 remove deletes untitled file only on apply") {
    auto settings = json::parse(read_file(m.offices.settings));
    settings.erase("last_workspace");
    multi_root_test::write(m.offices.settings, settings.dump());
    Session session(m.offices.options());
    REQUIRE(session.workspace_info().folders.empty());

    // Empty -> plain folder via prepare_workspace_add.
    std::string error;
    auto first = prepare_workspace_add(m.offices.host, session.workspace_info(), m.app(),
                                       m.offices.now, error);
    REQUIRE_MESSAGE(first.has_value(), error);
    CHECK(first->kind == WorkspaceChangeKind::add);
    CHECK((first->workspace == Workspace{"", false, {{"app", m.app()}}}));
    CHECK(first->created_untitled.empty());
    CHECK(first->persist_entry == m.app());
    CHECK((first->expected_workspace == Workspace{}));
    REQUIRE_MESSAGE(session.apply_workspace_change(*first, error), error);
    CHECK(session.workspace() == m.app());

    // Plain -> untitled via prepare_workspace_add.
    const Workspace plain = session.workspace_info();
    auto added = prepare_workspace_add(m.offices.host, plain, m.server(), m.offices.now, error);
    REQUIRE_MESSAGE(added.has_value(), error);
    CHECK(added->kind == WorkspaceChangeKind::add);
    CHECK(added->workspace.untitled);
    CHECK((added->workspace.folders ==
           std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));
    CHECK_FALSE(added->created_untitled.empty());
    CHECK(added->created_untitled == added->workspace.file);
    CHECK(added->persist_entry == added->workspace.file);
    CHECK((added->expected_workspace == plain));
    const fs::path untitled_path = fs::u8path(added->created_untitled);
    REQUIRE(fs::exists(untitled_path));
    REQUIRE_MESSAGE(session.apply_workspace_change(*added, error), error);
    CHECK(session.workspace_info() == added->workspace);
    CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == added->workspace.file);

    // Untitled 2 -> 1 remove must not delete the untitled file until apply succeeds.
    const Workspace untitled = session.workspace_info();
    auto removed = prepare_workspace_remove(m.offices.host, untitled, m.server(), error);
    REQUIRE_MESSAGE(removed.has_value(), error);
    CHECK(removed->kind == WorkspaceChangeKind::remove);
    CHECK((removed->workspace == Workspace{"", false, {{"app", m.app()}}}));
    CHECK(removed->persist_entry == m.app());
    CHECK(removed->remove_untitled == untitled.file);
    CHECK((removed->expected_workspace == untitled));
    CHECK(fs::exists(untitled_path));
    REQUIRE_MESSAGE(session.apply_workspace_change(*removed, error), error);
    CHECK((session.workspace_info() == Workspace{"", false, {{"app", m.app()}}}));
    CHECK_FALSE(fs::exists(untitled_path));
    CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == m.app());
  }

  SUBCASE("saved add and saved remove update the workspace file and apply cleanly") {
    Session session(m.offices.options(m.tree.file));
    const Workspace initial = session.workspace_info();
    std::string error;
    auto added =
        prepare_workspace_add(m.offices.host, initial, utf8(m.tree.docs), m.offices.now, error);
    REQUIRE_MESSAGE(added.has_value(), error);
    CHECK_FALSE(added->workspace.untitled);
    CHECK(added->workspace.file == initial.file);
    CHECK((added->workspace.folders == std::vector<WorkspaceFolder>{{"app", m.app()},
                                                                    {"server", m.server()},
                                                                    {"docs", utf8(m.tree.docs)}}));
    CHECK(added->persist_entry.empty());
    CHECK(added->created_untitled.empty());
    CHECK((added->expected_workspace == initial));
    REQUIRE_MESSAGE(session.apply_workspace_change(*added, error), error);
    CHECK(session.workspace_info() == added->workspace);

    const Workspace with_docs = session.workspace_info();
    auto removed = prepare_workspace_remove(m.offices.host, with_docs, utf8(m.tree.docs), error);
    REQUIRE_MESSAGE(removed.has_value(), error);
    CHECK(removed->kind == WorkspaceChangeKind::remove);
    CHECK(removed->workspace.file == initial.file);
    CHECK_FALSE(removed->workspace.untitled);
    CHECK((removed->workspace.folders ==
           std::vector<WorkspaceFolder>{{"app", m.app()}, {"server", m.server()}}));
    CHECK(removed->remove_untitled.empty());
    CHECK((removed->expected_workspace == with_docs));
    REQUIRE_MESSAGE(session.apply_workspace_change(*removed, error), error);
    CHECK(session.workspace_info() == removed->workspace);
  }

  SUBCASE("save_as handles no-op, open-elsewhere before writing, and untitled cleanup on apply") {
    Session session(m.offices.options(m.tree.file));
    const Workspace saved = session.workspace_info();
    const auto settings_before = read_file(m.offices.settings);
    std::string error;

    // Empty workspace refused.
    CHECK_FALSE(
        prepare_workspace_save_as(m.offices.host, Workspace{}, utf8(m.tree.ws / "x"), {}, error)
            .has_value());
    CHECK(error == "Choose a workspace folder");

    // Same file is a no-op.
    error.clear();
    auto same = prepare_workspace_save_as(
        m.offices.host, saved,
        multi_root_test::case_alias({}, utf8(m.tree.file), utf8(m.tree.ws / "A.CODE-WORKSPACE")), {}, error);
    REQUIRE_MESSAGE(same.has_value(), error);
    CHECK(same->kind == WorkspaceChangeKind::save_as);
    CHECK(same->no_op);
    CHECK(same->workspace == saved);
    CHECK((same->expected_workspace == saved));
    REQUIRE_MESSAGE(session.apply_workspace_change(*same, error), error);
    CHECK(session.workspace_info() == saved);
    CHECK(read_file(m.offices.settings) == settings_before);

    // Refuses a target open in another office before writing or creating it.
    const auto elsewhere_new = m.tree.ws / "elsewhere_new.code-workspace";
#ifdef _WIN32
    const auto elsewhere_new_open = utf8(m.tree.ws / "ELSEWHERE_NEW.CODE-WORKSPACE");
#else
    const auto elsewhere_new_open = utf8(elsewhere_new);
#endif
    error.clear();
    CHECK_FALSE(prepare_workspace_save_as(m.offices.host, saved, utf8(elsewhere_new),
                                          {elsewhere_new_open}, error)
                    .has_value());
    CHECK(error == "This workspace is open in another office");
    CHECK_FALSE(fs::exists(elsewhere_new));

    const auto elsewhere_existing = m.tree.ws / "elsewhere_existing.code-workspace";
    multi_root_test::write(elsewhere_existing, "sentinel");
    error.clear();
    CHECK_FALSE(prepare_workspace_save_as(m.offices.host, saved, utf8(elsewhere_existing),
                                          {utf8(elsewhere_existing)}, error)
                    .has_value());
    CHECK(error == "This workspace is open in another office");
    CHECK(read_file(elsewhere_existing) == "sentinel");

    // Untitled -> saved appends extension and deletes old untitled only on apply.
    m.untitled(session);
    const Workspace untitled = session.workspace_info();
    const fs::path old_untitled = fs::u8path(untitled.file);
    REQUIRE(fs::exists(old_untitled));
    const fs::path exported = m.tree.ws / "exported.code-workspace";
    error.clear();
    auto saved_as = prepare_workspace_save_as(m.offices.host, untitled,
                                              utf8(m.tree.ws / "exported"), {}, error);
    REQUIRE_MESSAGE(saved_as.has_value(), error);
    CHECK(saved_as->kind == WorkspaceChangeKind::save_as);
    CHECK_FALSE(saved_as->no_op);
    CHECK(saved_as->workspace.file == utf8(exported));
    CHECK_FALSE(saved_as->workspace.untitled);
    CHECK(saved_as->persist_entry == utf8(exported));
    CHECK(saved_as->remove_untitled == untitled.file);
    CHECK((saved_as->expected_workspace == untitled));
    CHECK(fs::exists(old_untitled));
    REQUIRE_MESSAGE(session.apply_workspace_change(*saved_as, error), error);
    CHECK(session.workspace_info() == saved_as->workspace);
    CHECK_FALSE(fs::exists(old_untitled));
    CHECK(json::parse(read_file(m.offices.settings)).at("last_workspace") == utf8(exported));
  }
}

TEST_CASE("multi-root S20 apply_workspace_change errors preserve state and clean up created_untitled") {
  MultiOffice m;
  m.saved(m.tree.file);

  const auto make_untitled_add = [&](const Workspace& base) {
    std::string error;
    auto prepared =
        prepare_workspace_add(m.offices.host, base, m.server(), ++m.offices.now, error);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    REQUIRE_FALSE(prepared->created_untitled.empty());
    REQUIRE(fs::exists(fs::u8path(prepared->created_untitled)));
    return *prepared;
  };

  SUBCASE("demo mode refuses apply and deletes created_untitled") {
    auto options = m.offices.options();
    options.demo = true;
    Session session(options);
    session.update();
    const Workspace before = session.workspace_info();
    const Workspace plain{"", false, {{"app", m.app()}}};
    const auto prepared = make_untitled_add(plain);
    const fs::path created = fs::u8path(prepared.created_untitled);
    std::string error;
    CHECK_FALSE(session.apply_workspace_change(prepared, error));
    CHECK(error == "Not available in demo mode");
    CHECK(session.workspace_info() == before);
    CHECK_FALSE(fs::exists(created));
  }

  SUBCASE("active run refuses apply (including no-op) and deletes created_untitled") {
    Session session(m.offices.options(m.tree.app));
    const Workspace plain = session.workspace_info();
    auto& running = m.offices.start(session, m.tree.app);
    const auto prepared = make_untitled_add(plain);
    const fs::path created = fs::u8path(prepared.created_untitled);
    std::string error;
    CHECK_FALSE(session.apply_workspace_change(prepared, error));
    CHECK(error == "A run is active");
    CHECK(session.workspace_info() == plain);
    CHECK_FALSE(fs::exists(created));

    PreparedWorkspaceChange noop;
    noop.no_op = true;
    noop.workspace = plain;
    error.clear();
    CHECK_FALSE(session.apply_workspace_change(noop, error));
    CHECK(error == "A run is active");
    m.offices.finish(session, running);
  }

  SUBCASE("stale expected_workspace refuses apply (including no-op) and deletes created_untitled") {
    Session session(m.offices.options(m.tree.app));
    const Workspace plain_app = session.workspace_info();
    const auto prepared = make_untitled_add(plain_app);
    const fs::path created = fs::u8path(prepared.created_untitled);
    m.offices.select(session, m.tree.docs);
    const Workspace current = session.workspace_info();
    std::string error;
    CHECK_FALSE(session.apply_workspace_change(prepared, error));
    CHECK(error == "The workspace changed before this action could be applied");
    CHECK(session.workspace_info() == current);
    CHECK_FALSE(fs::exists(created));

    PreparedWorkspaceChange stale_noop;
    stale_noop.no_op = true;
    stale_noop.workspace = plain_app;
    stale_noop.expected_workspace = plain_app;
    error.clear();
    CHECK_FALSE(session.apply_workspace_change(stale_noop, error));
    CHECK(error == "The workspace changed before this action could be applied");
  }

  SUBCASE("empty folders refuses apply and deletes created_untitled") {
    Session session(m.offices.options(m.tree.app));
    const Workspace before = session.workspace_info();
    auto prepared = make_untitled_add(before);
    const fs::path created = fs::u8path(prepared.created_untitled);
    prepared.workspace.folders.clear();
    std::string error;
    CHECK_FALSE(session.apply_workspace_change(prepared, error));
    CHECK(error == "Choose a workspace folder");
    CHECK(session.workspace_info() == before);
    CHECK_FALSE(fs::exists(created));
  }

  SUBCASE("workspace open in another office refuses apply and deletes created_untitled") {
    Session other(m.offices.options(m.tree.file));
    Session session(m.offices.options(m.tree.app));
    const Workspace before = session.workspace_info();
    auto prepared = make_untitled_add(before);
    const fs::path created = fs::u8path(prepared.created_untitled);
#ifdef _WIN32
    prepared.workspace.file = utf8(m.tree.ws / "A.CODE-WORKSPACE");
#else
    prepared.workspace.file = utf8(m.tree.ws / "a.code-workspace");
#endif
    std::string error;
    CHECK_FALSE(session.apply_workspace_change(prepared, error));
    CHECK(error == "This workspace is open in another office");
    CHECK(session.workspace_info() == before);
    CHECK_FALSE(fs::exists(created));
  }

#ifdef _WIN32
  // Windows-only: mandatory deny-write lock via FileLock (POSIX has no mandatory lock, and CI runs as root).
  SUBCASE("locked settings refuses apply, preserves state, and deletes created_untitled") {
    const auto missing_ws = m.tree.ws / "missing_one.code-workspace";
    const auto gone = m.tree.root / "gone";
    multi_root_test::write(missing_ws, R"({"folders":[{"path":"app"},{"path":"../gone"}]})");
    Session session(m.offices.options(missing_ws));
    const Workspace before = session.workspace_info();
    const std::string error_before = session.workspace_error();
    REQUIRE(error_before == "Folder not found: " + utf8(gone));
    const auto settings_before = read_file(m.offices.settings);
    auto prepared = make_untitled_add(Workspace{"", false, {{"app", m.app()}}});
    prepared.expected_workspace = before;
    REQUIRE(prepared.missing_error.empty());
    const fs::path created = fs::u8path(prepared.created_untitled);
    multi_root_test::FileLock lock(m.offices.settings, FILE_SHARE_READ);
    REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
    std::string error;
    CHECK_FALSE(session.apply_workspace_change(prepared, error));
    CHECK(error == "Could not save workspace selection");
    CHECK(session.workspace_info() == before);
    CHECK(session.workspace_error() == error_before);
    CHECK(read_file(m.offices.settings) == settings_before);
    CHECK_FALSE(fs::exists(created));
  }
#endif
}

namespace {
#ifdef _WIN32
// Windows-only: PE IAT hook on CreateThread to observe background lookup threads directly.
class StartedThreads {
 public:
  StartedThreads() {
    REQUIRE(current == nullptr);
    real = reinterpret_cast<Create>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateThread"));
    REQUIRE(real != nullptr);
    slot = import_of(real);
    REQUIRE_MESSAGE(slot != nullptr, "CreateThread is not among the imports");
    owner = GetCurrentThreadId();
    current = this;
    REQUIRE(put(&record));
  }
  ~StartedThreads() {
    put(real);
    current = nullptr;
    for (const HANDLE thread : threads) CloseHandle(thread);
  }
  StartedThreads(const StartedThreads&) = delete;
  StartedThreads& operator=(const StartedThreads&) = delete;

  std::size_t count() const { return threads.size(); }
  bool ended() const {
    return std::ranges::all_of(threads, [](HANDLE thread) {
      return WaitForSingleObject(thread, 20'000) == WAIT_OBJECT_0;
    });
  }

 private:
  using Create = decltype(&CreateThread);

  static HANDLE WINAPI record(LPSECURITY_ATTRIBUTES security, SIZE_T stack, LPTHREAD_START_ROUTINE run,
                              LPVOID argument, DWORD flags, LPDWORD id) {
    const HANDLE thread = real(security, stack, run, argument, flags, id);
    const DWORD error = GetLastError();
    if (thread && current && GetCurrentThreadId() == owner) {
      HANDLE copy = nullptr;
      // Without a copy ended() fails on the null handle.
      DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &copy, SYNCHRONIZE, FALSE, 0);
      current->threads.push_back(copy);
    }
    SetLastError(error);
    return thread;
  }
  static Create* import_of(Create function) {
    auto* const base = reinterpret_cast<std::byte*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imports.VirtualAddress) return nullptr;
    for (auto* dll = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress);
         dll->Name; ++dll) {
      for (auto* entry = reinterpret_cast<Create*>(base + dll->FirstThunk); *entry; ++entry) {
        if (*entry == function) return entry;
      }
    }
    return nullptr;
  }
  static bool put(Create function) {
    DWORD access = 0;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &access)) return false;
    *slot = function;
    return VirtualProtect(slot, sizeof(*slot), access, &access) != FALSE;
  }

  inline static StartedThreads* current = nullptr;
  inline static Create real = nullptr;
  inline static Create* slot = nullptr;
  inline static DWORD owner = 0;
  std::vector<HANDLE> threads;
};
#endif

const std::string kChecking = "Checking chat folders...";

struct ChatLookup : MultiOffice {
  using Folders = std::vector<WorkspaceFolder>;

  void delete_server() const {
    fs::remove(tree.server / "src");
    REQUIRE(fs::remove(tree.server));
  }
  std::string docs() const { return utf8(tree.docs); }
  std::string server_missing() const {
    return "Folder not found, agents cannot use it: " + server();
  }
  std::string app_missing() const { return "The folder of this chat does not exist: " + app(); }

  void chat(Session& session, const fs::path& folder = {}) {
    auto& runner = offices.start(session, folder);
    offices.finish(session, runner);
    REQUIRE(session.continuation().mode == ContinueMode::resume);
  }
  PreparedWorkspaceChange open(const std::string& path) const {
    std::string error;
    auto prepared = prepare_workspace_open(offices.host, path, error, false);
    REQUIRE_MESSAGE(prepared.has_value(), error);
    return *prepared;
  }
  void apply(Session& session, const PreparedWorkspaceChange& prepared) const {
    std::string error;
    REQUIRE_MESSAGE(session.apply_workspace_change(prepared, error), error);
  }

  void apply_without_look_up(Session& session, const PreparedWorkspaceChange& prepared) const {
#ifdef _WIN32
    const StartedThreads threads;
    apply(session, prepared);
    CHECK(threads.count() == 0);
    CHECK(threads.ended());
#else
    apply(session, prepared);
#endif
  }
  // The look-up has ended when this returns, and update() was not called.
  void apply_and_finish_look_up(Session& session, const PreparedWorkspaceChange& prepared) const {
#ifdef _WIN32
    const StartedThreads threads;
    apply(session, prepared);
    REQUIRE(threads.count() > 0);
    REQUIRE(threads.ended());
#else
    apply(session, prepared);
    std::this_thread::sleep_for(200ms);
#endif
  }

  void check_unverified_main(const Session& session) const {
    CHECK(session.continuation().mode == ContinueMode::none);
    CHECK(session.continuation().reason == kChecking);
    CHECK(session.continuation().folders.empty());
    CHECK(session.target_folders().empty());
    CHECK(session.target_workspace() == app());
    CHECK_FALSE(session.can_continue());
  }
  void check_app_only(const Session& session, const std::string& reason) const {
    CHECK(session.continuation().mode == ContinueMode::resume);
    CHECK(session.continuation().workspace == app());
    CHECK(session.continuation().folders.empty());  // two or more, or empty
    CHECK(session.continuation().reason == reason);
    CHECK((session.target_folders() == Folders{{"app", app()}}));
    CHECK(session.target_workspace() == app());
  }
  void check_app_missing(const Session& session) const {
    CHECK(session.continuation().mode == ContinueMode::none);
    CHECK(session.continuation().reason == app_missing());
    CHECK(session.target_folders().empty());
  }
};
}  // namespace

TEST_CASE("multi-root S21 an applied change never advertises a chat folder that was not verified") {
  ChatLookup m;
  m.saved(m.tree.file);
  Session session(m.offices.options(m.tree.file));
  m.chat(session);
  REQUIRE((session.run().folders == ChatLookup::Folders{{"app", m.app()}, {"server", m.server()}}));
  REQUIRE((session.chat_folder_paths() == std::vector<std::string>{m.app(), m.server()}));
  auto prepared = m.open(m.docs());

  SUBCASE("(a) nothing was looked up and B is deleted") {
    m.delete_server();
    m.apply(session, prepared);
    CHECK(session.workspace() == m.docs());
    m.check_unverified_main(session);

    CHECK(wait_for([&] {
      session.update();
      return session.continuation().reason == m.server_missing();
    }));
    m.check_app_only(session, m.server_missing());
  }

  SUBCASE("(a) nothing was looked up and the main folder is deleted") {
    REQUIRE(fs::remove(m.tree.app));
    m.apply(session, prepared);
    m.check_unverified_main(session);

    CHECK(wait_for([&] {
      session.update();
      return session.continuation().reason == m.app_missing();
    }));
    m.check_app_missing(session);
  }

  SUBCASE("(b) A is verified and B, not verified, is deleted") {
    m.delete_server();
    prepared.chat_folders = {{m.app(), m.app()}};
    m.apply(session, prepared);
    m.check_app_only(session, "");

    CHECK(wait_for([&] {
      session.update();
      return session.continuation().reason == m.server_missing();
    }));
    m.check_app_only(session, m.server_missing());
  }

  SUBCASE("(b) A is verified and B, not verified, exists") {
    prepared.chat_folders = {{m.app(), m.app()}};
    m.apply(session, prepared);
    m.check_app_only(session, "");

    const ChatLookup::Folders both{{"app", m.app()}, {"server", m.server()}};
    CHECK(wait_for([&] {
      session.update();
      return session.target_folders() == both;
    }));
    CHECK(session.continuation().mode == ContinueMode::resume);
    CHECK(session.continuation().folders == both);
    CHECK(session.continuation().reason.empty());
  }

  SUBCASE("(c) look_up_chat_folders verified both and no look-up follows") {
    m.delete_server();
    look_up_chat_folders(prepared, session.chat_folder_paths());
    CHECK((prepared.chat_folders ==
           std::vector<std::pair<std::string, std::string>>{{m.app(), m.app()}, {m.server(), ""}}));

    // A look-up started by the apply would find B again.
    fs::create_directories(m.tree.server);
    m.apply_without_look_up(session, prepared);
    m.check_app_only(session, m.server_missing());
    session.update();
    m.check_app_only(session, m.server_missing());
  }
}

TEST_CASE("multi-root S22 update discards a chat-folder look-up from before a newer change") {
  ChatLookup m;
  Session session(m.offices.options(m.tree.app));
  m.chat(session, m.tree.app);
  const std::string id = session.run().id;

  // The look-up finds A missing and ends, but its result is not taken.
  REQUIRE(fs::remove(m.tree.app));
  m.apply_and_finish_look_up(session, m.open(m.docs()));
  m.check_unverified_main(session);
  REQUIRE(fs::create_directory(m.tree.app));

  SUBCASE("a newer apply of A resumes in A") {
    m.apply_without_look_up(session, m.open(m.app()));
    m.check_app_only(session, "");
    session.update();
    m.check_app_only(session, "");
    CHECK(session.workspace() == m.app());
  }

  SUBCASE("a newer apply of A starts no look-up of its own") {
    const auto prepared = m.open(m.app());
    REQUIRE(fs::remove(m.tree.app));  // a look-up would find A missing
    m.apply_without_look_up(session, prepared);
    m.check_app_only(session, "");
    session.update();
    m.check_app_only(session, "");
  }

  SUBCASE("a newer apply of another folder takes only its own look-up") {
    m.apply(session, m.open(m.server()));
    m.check_unverified_main(session);
    CHECK(wait_for([&] {
      session.update();
      return session.continuation().reason != kChecking;
    }));
    m.check_app_only(session, "");
  }

  SUBCASE("open_run") {
    std::string error;
    REQUIRE_MESSAGE(session.open_run(id, error), error);
    m.check_app_only(session, "");
    session.update();
    m.check_app_only(session, "");
  }

  SUBCASE("new_chat") {
    m.offices.new_chat(session);
    for (const bool updated : {false, true}) {
      CAPTURE(updated);
      if (updated) session.update();
      CHECK(session.continuation().mode == ContinueMode::none);
      CHECK(session.continuation().reason.empty());
      CHECK((session.target_folders() == ChatLookup::Folders{{"docs", m.docs()}}));
      CHECK(session.target_workspace() == m.docs());
    }
  }
}
