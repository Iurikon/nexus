#include <nexus/session.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nexus/cli_runner.h>
#include <nexus/engine.h>

#include "demo.h"
#include "text_util.h"

namespace nexus {
namespace {

namespace fs = std::filesystem;

constexpr const char* kEventsFile = "events.jsonl";
constexpr const char* kSettingsLocked = "Settings could not be read: the file cannot be opened";

std::int64_t system_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// ---- Role text -------------------------------------------------------------------------

std::string without_front_matter(const std::string& text) {
  std::string_view rest = text;
  if (rest.starts_with("\xEF\xBB\xBF")) rest.remove_prefix(3);
  const std::string_view whole = rest;
  const auto next_line = [&] {
    const std::string_view line = rest.substr(0, rest.find('\n'));
    rest.remove_prefix(std::min(line.size() + 1, rest.size()));
    return trim(line);
  };
  if (next_line() != "---") return std::string(trim(whole));
  while (!rest.empty()) {
    if (next_line() == "---") return std::string(trim(rest));
  }
  return std::string(trim(whole));  // never closed, so it is not front matter
}

std::string developer_instructions(const std::string& toml) {
  constexpr std::string_view open = "developer_instructions = \"\"\"";
  const std::size_t found = toml.find(open);
  if (found == std::string::npos) return {};
  const std::size_t begin = found + open.size();
  const std::size_t end = toml.find("\"\"\"", begin);
  if (end == std::string::npos) return {};
  return std::string(trim(std::string_view(toml).substr(begin, end - begin)));
}

// `role` is one of plan_roles(), so it is safe in a path.
std::string role_text(const fs::path& home, std::string_view role) {
  if (home.empty()) return {};
  const std::string name(role);
  std::string text = without_front_matter(read_file(home / ".claude" / "agents" / (name + ".md")));
  if (text.empty()) {
    text = developer_instructions(read_file(home / ".codex" / "agents" / (name + ".toml")));
  }
  if (role.ends_with("-implementer")) {
    const std::string shared = without_front_matter(
        read_file(home / ".claude" / "skills" / "executor-implement" / "SKILL.md"));
    if (!text.empty() && !shared.empty()) text += "\n\n";
    text += shared;
  }
  return text;
}

// ---- Saved runs ------------------------------------------------------------------------

bool has_ended(TaskStatus status) {
  return status != TaskStatus::pending && status != TaskStatus::running &&
         status != TaskStatus::waiting;
}

std::string new_run_id(std::int64_t now_ms) {
  const std::chrono::sys_seconds time{
      std::chrono::floor<std::chrono::seconds>(std::chrono::milliseconds(now_ms))};
  std::random_device random;
  return std::format("{:%Y%m%d-%H%M%S}-{:04x}", time, random() & 0xFFFFu);
}

// Ids come from the app, but they end up in a path.
bool valid_run_id(const std::string& id) {
  return !id.empty() && std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
  });
}

// The start and the end of a file are enough for the list, and files can be large.
std::optional<RunInfo> read_run_info(const fs::path& folder) {
  std::ifstream in(folder / kEventsFile, std::ios::binary);
  std::optional<Event> start;
  for (std::string line; !start && std::getline(in, line);) {
    start = event_from_line(line);
    if (start && start->kind != EventKind::run_started) start.reset();
  }
  if (!start) return std::nullopt;
  RunInfo info;
  info.id = path_to_utf8(folder.filename());
  info.prompt = first_line(start->text);
  info.workspace = start->ref;
  info.started_ms = start->time_ms;
  info.status = RunStatus::cancelled;  // unless its end is there

  constexpr std::streamoff tail = 512 * 1024;  // more than the longest summary, escaped
  in.clear();
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(std::max<std::streamoff>(size - tail, 0));
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  std::string_view last = trim(text);
  if (const std::size_t newline = last.rfind('\n'); newline != std::string_view::npos) {
    last.remove_prefix(newline + 1);
  }
  const std::optional<Event> end = event_from_line(last);
  if (end && end->kind == EventKind::run_finished && end->run_status) {
    info.status = *end->run_status;
  }
  return info;
}

std::vector<RunInfo> read_history(const fs::path& runs) {
  std::vector<RunInfo> history;
  std::error_code error;
  for (fs::directory_iterator it(runs, error), end; !error && it != end; it.increment(error)) {
    if (std::optional<RunInfo> info = read_run_info(it->path())) {
      history.push_back(std::move(*info));
    }
  }
  std::sort(history.begin(), history.end(), [](const RunInfo& a, const RunInfo& b) {
    return a.started_ms != b.started_ms ? a.started_ms > b.started_ms : a.id > b.id;
  });
  return history;
}

std::string canonical_workspace(std::string_view text) {
  if (text.empty() || text.find('\0') != text.npos) return {};
  const fs::path path = path_from_utf8(text);
  std::error_code error;
  if (!path.is_absolute() || !fs::is_directory(path, error)) return {};
  const fs::path resolved = fs::canonical(path, error);
  return error ? std::string() : path_to_utf8(resolved);
}

// For a run whose program ended before it did.
void close_run(RunState& run, std::int64_t time_ms) {
  const std::vector<AgentState> agents = run.agents;
  for (const AgentState& agent : agents) {
    Event event;
    event.time_ms = time_ms;
    event.agent = agent.id;
    if (agent.turn_active) {
      event.kind = EventKind::turn_finished;
      apply(run, event);
    }
    if (has_ended(agent.status)) continue;
    event.kind = EventKind::task_status;
    event.status = TaskStatus::cancelled;
    event.text = agent.summary;
    apply(run, event);
  }
  for (const SteeringEntry& entry : run.steering) {
    if (entry.state != SteeringState::queued && entry.state != SteeringState::delivered) continue;
    Event event;
    event.time_ms = time_ms;
    event.agent = "lead";
    event.ref = entry.id;
    event.kind = entry.state == SteeringState::queued ? EventKind::steering_dropped
                                                      : EventKind::steering_unacknowledged;
    event.text = entry.state == SteeringState::queued ? "Run interrupted" : "Lead did not acknowledge";
    apply(run, event);
  }
  Event end;
  end.time_ms = time_ms;
  end.kind = EventKind::run_finished;
  end.run_status = RunStatus::cancelled;
  apply(run, end);
}

std::optional<RunState> read_run(const fs::path& folder) {
  std::ifstream in(folder / kEventsFile, std::ios::binary);
  RunState run;
  bool started = false, finished = false;
  std::int64_t last_ms = 0;
  for (std::string line; std::getline(in, line);) {
    const std::optional<Event> event = event_from_line(line);
    if (!event) continue;
    apply(run, *event);
    started = started || event->kind == EventKind::run_started;
    finished = finished || event->kind == EventKind::run_finished;
    last_ms = event->time_ms;
  }
  if (!started) return std::nullopt;
  if (!finished) close_run(run, last_ms);
  run.viewing_history = true;
  return run;
}

// ---- Keys ------------------------------------------------------------------------------

// Every key of every provider, also one that loses against a variable of another scope.
std::vector<std::string> known_keys(const Config& config, const HostEnv& host) {
  std::vector<std::string> keys;
  for (const ProviderConfig& provider : config.providers) {
    const std::string& name = provider.api_key_env;
    if (name.empty()) continue;
    if (const auto secret = find_secret(host, name)) keys.push_back(secret->value);
    if (!host.registry) continue;
    for (const EnvScope scope : {EnvScope::user, EnvScope::machine}) {
      if (const auto value = host.registry(scope, name)) keys.push_back(*value);
    }
  }
  std::erase_if(keys, [](const std::string& key) { return key.empty(); });
  std::ranges::sort(keys);
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return keys;
}

}  // namespace

struct Session::Impl {
  // What the last run left for the next one to go on with.
  struct Conversation {
    std::string provider, session, workspace;
  };

  SessionOptions options;
  Config config;
  std::string config_error, workspace, workspace_error, run_workspace;
  std::vector<ProviderStatus> providers;
  std::vector<AccountTelemetry> account;
  std::unique_ptr<TurnRunner> account_runner;
  std::map<std::string, int> active_providers;
  struct AccountTimes {
    std::int64_t short_window = 0, weekly_window = 0, balance = 0;
  };
  std::map<std::string, AccountTimes> account_times;
  std::uint64_t settings_generation = 0, runner_generation = 0;
  RunState run;
  std::vector<std::string> keys;  // of this machine, as of the last submit
  std::map<std::uint64_t, std::map<std::string, std::string>> delta_tails;

  std::unique_ptr<TurnRunner> runner;  // outlives the engine
  std::unique_ptr<Engine> engine;
  Conversation conversation;
  bool demo_started = false;

  std::ofstream file;
  bool saving = false;
  std::optional<RunInfo> live;                  // the current run, if it has a file
  std::optional<std::vector<RunInfo>> history;  // the others; read when first needed

  fs::path runs_folder() const { return data_dir(options.host) / "runs"; }
  bool busy() const { return engine && engine->active(); }

  bool can_continue() const {
    return !options.demo && !busy() && !conversation.session.empty() &&
           !workspace.empty() && equal_ignoring_case(workspace, canonical_workspace(conversation.workspace)) &&
           std::any_of(providers.begin(), providers.end(), [&](const ProviderStatus& p) {
             return p.id == conversation.provider && p.available;
           });
  }

  void find_providers() {
    if (!options.demo) {
      providers = discover_providers(config, options.host);
      return;
    }
    providers.clear();
    for (const ProviderConfig& provider : config.providers) {
      ProviderStatus& status = providers.emplace_back();
      status.id = provider.id;
      status.label = provider.label;
      status.available = true;
    }
  }

  std::unique_ptr<TurnRunner> make_runner() const {
    if (options.make_runner) return options.make_runner(config, options.host);
    return std::make_unique<CliTurnRunner>(config, options.host);
  }

  void refresh_account(std::string_view only = {}) {
    if (!account_runner) return;
    for (const auto& provider : config.providers) {
      if (provider.enabled && (provider.id == "codex" || provider.id == "deepseek") &&
          (only.empty() || only == provider.id)) account_runner->refresh_account(provider.id);
    }
  }

  void reset_account_runner() {
    if (options.demo) return;
    ++settings_generation;
    for (auto& key : known_keys(config, options.host)) {
      if (std::ranges::find(keys, key) == keys.end()) keys.push_back(std::move(key));
    }
    account.clear();
    account_times.clear();
    account_runner = make_runner();
    refresh_account();
  }

  void merge_account(AccountTelemetry item) {
    const auto configured = std::ranges::find(config.providers, item.provider, &ProviderConfig::id);
    // Injected adapters can exercise independent provider feeds without launching every CLI.
    if (configured == config.providers.end() || (!configured->enabled && !options.make_runner)) return;
    auto existing = std::ranges::find(account, item.provider, &AccountTelemetry::provider);
    if (existing == account.end()) {
      existing = account.insert(account.end(), AccountTelemetry{});
      existing->provider = item.provider;
    }
    auto& prior = *existing;
    auto& times = account_times[item.provider];
    if (item.probe_failed) {
      for (auto* window : {&prior.short_window, &prior.weekly_window}) {
        if (*window) (*window)->state = MeterState::stale;
      }
      if (prior.balance_observed_ms) prior.balance_state = MeterState::stale;
      if (prior.note.empty()) prior.note = redact(std::move(item.note), keys);
      return;
    }
    std::int64_t observed = std::max({item.balance_observed_ms,
                                   item.short_window ? item.short_window->observed_ms : 0,
                                   item.weekly_window ? item.weekly_window->observed_ms : 0});
    if (observed == 0) observed = options.now_ms();
    if (observed >= std::max({times.short_window, times.weekly_window, times.balance})) {
      if (!item.note.empty() || item.full_snapshot) prior.note = redact(std::move(item.note), keys);
    }
    const auto window = [&](auto& value, auto& incoming, std::int64_t& time) {
      if (incoming && incoming->observed_ms >= time) {
        time = incoming->observed_ms;
        value = std::move(incoming);
      } else if (!incoming && item.full_snapshot && observed >= time) {
        value.reset();
        time = observed;
      }
    };
    window(prior.short_window, item.short_window, times.short_window);
    window(prior.weekly_window, item.weekly_window, times.weekly_window);
    if (item.balance_observed_ms && item.balance_observed_ms >= times.balance) {
      times.balance = item.balance_observed_ms;
      prior.balances = std::move(item.balances);
      prior.balance_available = item.balance_available;
      prior.balance_state = item.balance_state;
      prior.balance_observed_ms = item.balance_observed_ms;
    } else if (!item.balance_observed_ms && item.full_snapshot && observed >= times.balance) {
      times.balance = observed;
      prior.balances.clear();
      prior.balance_available.reset();
      prior.balance_state = MeterState::unavailable;
      prior.balance_observed_ms = 0;
    }
  }

  void poll_account() {
    if (options.demo) return;
    if (account_runner) {
      for (auto& item : account_runner->poll_account()) merge_account(std::move(item));
    }
    if (runner && runner_generation == settings_generation) {
      for (auto& item : runner->poll_account()) merge_account(std::move(item));
    }
    const auto now = options.now_ms();
    const auto expired = [&](std::int64_t observed) { return observed <= now - 5 * 60 * 1000; };
    for (auto& item : account) {
      for (auto* window : {&item.short_window, &item.weekly_window}) {
        if (*window && (*window)->state == MeterState::fresh &&
            (expired((*window)->observed_ms) ||
             ((*window)->resets_ms && *(*window)->resets_ms <= now))) {
          (*window)->state = MeterState::stale;
        }
      }
      if (item.balance_state == MeterState::fresh && expired(item.balance_observed_ms)) {
        item.balance_state = MeterState::stale;
      }
    }
  }

  std::vector<RunInfo>& saved_runs() {
    if (!history) history = read_history(runs_folder());
    return *history;
  }

  RunInfo live_info() const {
    RunInfo info = *live;
    info.prompt = first_line(run.prompt);
    info.workspace = run.workspace;
    info.started_ms = run.started_ms;
    info.status = run.status;
    return info;
  }

  // A folder for the run that has just started. Without one the run goes on unsaved.
  void open_file() {
    saved_runs();  // read before the new run is among them
    live.reset();
    file = std::ofstream();
    const std::int64_t now = options.now_ms();
    std::error_code error;
    fs::create_directories(runs_folder(), error);
    for (int attempt = 0; attempt < 10 && !live; ++attempt) {
      const std::string id = new_run_id(now);
      const fs::path folder = runs_folder() / id;
      if (!fs::create_directory(folder, error)) continue;  // taken, or not possible
      file.open(folder / kEventsFile, std::ios::binary);
      live.emplace().id = id;
    }
    saving = true;  // a file that did not open fails at the first event
  }

  void save(const std::vector<Event>& events) {
    if (!saving || events.empty()) return;
    for (const Event& event : events) file << to_line(event) << '\n';
    file.flush();
    if (file.is_open() && file.good()) return;
    saving = false;
    Event notice;
    notice.kind = EventKind::notice;
    notice.time_ms = options.now_ms();
    notice.text = "This run is not saved: cannot write in " + path_to_utf8(runs_folder());
    apply(run, notice);
  }

  // Redact decoded values, including secrets split across streamed deltas.
  void hide_keys(Event& event) {
    if (keys.empty()) return;
    const auto clean = [&](std::string& value) { value = redact(std::move(value), keys); };
    if (event.kind == EventKind::text_delta) {
      auto& tail = delta_tails[event.turn][event.ref];
      tail += event.text;
      clean(tail);
      std::size_t hold = 0;
      for (const auto& key : keys) {
        const auto candidate = std::string_view(key);
        for (auto size = std::min(tail.size(), candidate.size() - 1); size > hold; --size) {
          if (tail.ends_with(candidate.substr(0, size))) {
            hold = size;
            break;
          }
        }
      }
      event.text = tail.substr(0, tail.size() - hold);
      tail.erase(0, tail.size() - hold);
    } else {
      if (event.kind == EventKind::text) {
        if (auto turn = delta_tails.find(event.turn); turn != delta_tails.end()) {
          turn->second.erase(event.ref);
        }
      }
      if (event.kind == EventKind::turn_finished) delta_tails.erase(event.turn);
      clean(event.text);
    }
    if (event.kind == EventKind::session || event.kind == EventKind::tool_started ||
        event.kind == EventKind::tool_finished || event.kind == EventKind::text ||
        event.kind == EventKind::text_delta) clean(event.ref);
    if (event.message) clean(event.message->body);
    if (event.plan) {
      clean(event.plan->reply);
      for (auto& task : event.plan->tasks) {
        clean(task.title);
        clean(task.instructions);
        for (auto& path : task.paths) clean(path);
      }
    }
    if (event.report) {
      clean(event.report->summary);
      clean(event.report->report);
      for (auto& path : event.report->files_changed) clean(path);
      for (auto& message : event.report->messages) clean(message.body);
      for (auto& finding : event.report->findings) clean(finding.body);
    }
  }

  // Moves everything new from the engine into the state and the file.
  void pull() {
    if (!busy()) return;
    std::vector<Event> events = engine->pump();
    std::set<std::string> completed;
    for (Event& event : events) {
      if (event.kind == EventKind::turn_started) ++active_providers[event.provider];
      if (event.kind == EventKind::turn_finished) {
        auto& count = active_providers[event.provider];
        if (count > 0) --count;
        completed.insert(event.provider);
      }
      hide_keys(event);
      apply(run, event);
    }
    for (const auto& provider : completed) {
      if (active_providers[provider] == 0) refresh_account(provider);
    }
    save(events);
    if (busy()) return;

    if (const AgentState* lead = run.agent("lead")) {
      conversation = {lead->provider, lead->session, run_workspace};
    }
    file = std::ofstream();
    saving = false;
    if (live) {
      saved_runs().insert(saved_runs().begin(), live_info());
      live.reset();
    }
  }

  bool submit(const SubmitRequest& request, std::string& error) {
    const auto refuse = [&](const char* reason) {
      error = reason;
      return false;
    };
    if (busy()) return refuse("A run is already active");
    if (!options.demo) keys = known_keys(config, options.host);
    RunRequest start;
    start.prompt = keys.empty() ? request.prompt : redact(request.prompt, keys);
    if (trim(start.prompt).empty()) return refuse("The prompt is empty");
    find_providers();

    std::string folder = request.workspace.empty() ? workspace : request.workspace;
    if (options.demo) folder = kDemoWorkspace;
    start.lead_provider = request.lead.empty() ? config.lead : request.lead;
    if (request.continue_conversation && !options.demo) {
      if (!can_continue()) return refuse("This conversation cannot be continued");
      folder = conversation.workspace;
      start.lead_provider = conversation.provider;
      start.lead_session = conversation.session;
    }
    if (!options.demo) {
      folder = canonical_workspace(folder);
      if (folder.empty()) return refuse("Choose a workspace folder");
    }
    start.workspace = path_from_utf8(folder);

    if (!engine || runner_generation != settings_generation) {
      EngineDeps deps;
      deps.now_ms = options.now_ms;
      engine.reset();
      if (options.demo) {
        runner = std::make_unique<ScriptedRunner>(demo_script, options.now_ms);
      } else {
        runner = make_runner();
        deps.role_text = [this](std::string_view role) { return role_text(options.host.home, role); };
        deps.redact = [this](std::string_view text) { return redact(std::string(text), keys); };
      }
      runner_generation = settings_generation;
      deps.runner = runner.get();
      engine = std::make_unique<Engine>(std::move(deps));
    }
    if (!engine->start(start, providers, config.limits, error)) return false;

    run_workspace = folder;
    active_providers.clear();
    delta_tails.clear();
    if (!options.demo) {
      open_file();
      if (!request.continue_conversation) remember_workspace(folder, error);
    }
    pull();
    return true;
  }

  bool remember_workspace(const std::string& folder, std::string& error) {
    if (!workspace.empty() && equal_ignoring_case(workspace, folder)) {
      workspace_error.clear();
      return true;
    }
    Config draft = config;
    draft.last_workspace = folder;
    std::string detail = config_error == kSettingsLocked ? config_error : std::string();
    if (!detail.empty() || !nexus::save_config(options.host, draft, detail)) {
      error = "Could not save workspace selection";
      workspace_error = error + ". " + detail;
      return false;
    }
    config.last_workspace = folder;
    workspace = folder;
    workspace_error.clear();
    return true;
  }

  bool select_workspace(std::string_view path, std::string& error) {
    error.clear();
    if (options.demo) error = "Not available in demo mode";
    else if (busy()) error = "A run is active";
    else {
      const auto resolved = canonical_workspace(path);
      if (!resolved.empty()) return remember_workspace(resolved, error);
      error = "Choose a workspace folder";
    }
    return false;
  }

};

Session::Session(SessionOptions options) : impl_(std::make_unique<Impl>()) {
  impl_->options = std::move(options);
  if (!impl_->options.now_ms) impl_->options.now_ms = system_now_ms;
  impl_->config = impl_->options.demo ? Config::defaults()
                                      : load_config(impl_->options.host, impl_->config_error);
  if (!impl_->options.demo) {
    impl_->keys = known_keys(impl_->config, impl_->options.host);
    impl_->workspace = canonical_workspace(impl_->config.last_workspace);
    if (impl_->workspace.empty() && !impl_->config.last_workspace.empty()) {
      impl_->workspace_error = "Last workspace is unavailable";
    }
  }
  impl_->find_providers();
  impl_->reset_account_runner();
}

Session::~Session() = default;

void Session::update() {
  if (impl_->options.demo && !impl_->demo_started) {
    impl_->demo_started = true;
    SubmitRequest request;
    request.prompt = kDemoPrompt;
    std::string ignored;  // a run that was submitted earlier goes on
    impl_->submit(request, ignored);
  }
  impl_->pull();
  impl_->poll_account();
}

const RunState& Session::run() const { return impl_->run; }
bool Session::busy() const { return impl_->busy(); }

bool Session::submit(const SubmitRequest& request, std::string& error) {
  error.clear();
  return impl_->submit(request, error);
}

void Session::cancel() {
  if (impl_->busy()) impl_->engine->cancel();
}

bool Session::steer(std::string_view text, std::string& id, std::string& error) {
  if (impl_->engine) return impl_->engine->steer(text, id, error);
  id.clear();
  error = "No active run";
  return false;
}

bool Session::select_workspace(std::string_view path, std::string& error) {
  return impl_->select_workspace(path, error);
}

const std::string& Session::workspace() const {
  return busy() ? impl_->run_workspace : impl_->workspace;
}
const std::string& Session::workspace_error() const { return impl_->workspace_error; }
const std::vector<AccountTelemetry>& Session::account_telemetry() const { return impl_->account; }

bool Session::can_continue() const { return impl_->can_continue(); }

const Config& Session::config() const { return impl_->config; }
const std::string& Session::config_error() const { return impl_->config_error; }

bool Session::save_config(const Config& config, std::string& error) {
  error.clear();
  if (impl_->options.demo) {
    error = "Not available in demo mode";
    return false;
  }
  Config draft = config;
  draft.last_workspace = impl_->config.last_workspace;
  if (!nexus::save_config(impl_->options.host, draft, error,
                          impl_->config_error == kSettingsLocked)) return false;
  // Read back, because numbers out of range were clamped on the way.
  impl_->config = load_config(impl_->options.host, impl_->config_error);
  impl_->find_providers();
  impl_->reset_account_runner();
  return true;
}

const std::vector<ProviderStatus>& Session::providers() const { return impl_->providers; }
void Session::refresh_providers() {
  impl_->find_providers();
  impl_->refresh_account();
}

std::vector<RunInfo> Session::history() const {
  if (impl_->options.demo) return {};
  std::vector<RunInfo> history = impl_->saved_runs();
  if (impl_->live) history.insert(history.begin(), impl_->live_info());
  return history;
}

bool Session::open_run(const std::string& id, std::string& error) {
  error.clear();
  if (busy()) {
    error = "A run is active";
    return false;
  }
  std::optional<RunState> run;
  if (!impl_->options.demo && valid_run_id(id)) run = read_run(impl_->runs_folder() / id);
  if (!run) {
    error = "Run not found";
    return false;
  }
  impl_->run = std::move(*run);
  return true;
}

}  // namespace nexus
