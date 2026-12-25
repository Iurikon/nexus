#include <nexus/usage_store.h>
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
#include <ranges>
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
struct SavedRun {
  RunInfo info;
  std::string parent;
};

constexpr std::size_t kMaxChatRuns = 50;
constexpr std::string_view kEarlierUnavailable = "Earlier messages are not available";

bool ordinary_entry(const fs::path& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

std::optional<SavedRun> read_run_info(const fs::path& folder) {
  if (!valid_run_id(path_to_utf8(folder.filename())) || !ordinary_entry(folder) ||
      !ordinary_entry(folder / kEventsFile)) return std::nullopt;
  std::ifstream in(folder / kEventsFile, std::ios::binary);
  std::optional<Event> start;
  for (std::string line; !start && std::getline(in, line);) {
    start = event_from_line(line);
    if (start && start->kind != EventKind::run_started) start.reset();
  }
  if (!start) return std::nullopt;
  RunInfo info;
  info.id = path_to_utf8(folder.filename());
  info.latest_prompt = info.prompt = first_line(start->text);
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
  return SavedRun{std::move(info), start->parent};
}

std::vector<SavedRun> read_history(const fs::path& runs) {
  std::vector<SavedRun> history;
  std::error_code error;
  for (fs::directory_iterator it(runs, error), end; !error && it != end; it.increment(error)) {
    if (std::optional<SavedRun> info = read_run_info(it->path())) {
      history.push_back(std::move(*info));
    }
  }
  std::sort(history.begin(), history.end(), [](const SavedRun& a, const SavedRun& b) {
    return a.info.started_ms != b.info.started_ms ? a.info.started_ms > b.info.started_ms : a.info.id > b.info.id;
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
  const auto id = path_to_utf8(folder.filename());
  if (!valid_run_id(id) || !ordinary_entry(folder) || !ordinary_entry(folder / kEventsFile))
    return std::nullopt;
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
  if (!started || in.bad()) return std::nullopt;
  run.id = id;
  if (!finished) close_run(run, last_ms);
  for (auto& prompt : run.prompts) {
    if (prompt.state == PromptState::pending) prompt.state = PromptState::interrupted;
    if (prompt.state == PromptState::submitted) prompt.state = PromptState::uncertain;
    prompt.text.clear();
    prompt.cwd.clear();
    prompt.deadline_ms = 0;
  }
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

std::string prefix_utf8(std::string text, std::size_t limit) {
  if (text.size() <= limit) return text;
  while (limit && (static_cast<unsigned char>(text[limit]) & 0xC0) == 0x80) --limit;
  text.resize(limit);
  return text;
}

std::string task_context(const RunState& run, const std::vector<std::string>& keys) {
  std::string text;
  const auto field = [&](const std::string& value) {
    return prefix_utf8(redact(value, keys), 8192);
  };
  for (const auto& agent : run.agents) {
    if (agent.id == "lead") continue;
    text += "Task " + field(agent.title) + " (" + std::string(to_string(agent.status)) +
            "): " + field(agent.summary) + "\n";
    if (text.size() > 48 * 1024) break;
  }
  return text;
}

std::string chat_context(const RunState& head,
                         const std::vector<std::shared_ptr<const RunState>>& earlier,
                         const std::vector<std::string>& keys) {
  const auto exchange = [&](const RunState& run) {
    return "User: " + prefix_utf8(redact(run.prompt, keys), 8192) +
           "\nAnswer (" + std::string(to_string(run.status)) + "): " +
           prefix_utf8(redact(run.summary, keys), 8192) + "\n" + task_context(run, keys);
  };
  constexpr std::size_t limit = 48 * 1024;
  std::vector<std::string> records;
  std::size_t size = 0;
  const auto add = [&](const RunState& run) {
    auto record = exchange(run);
    if (record.size() > limit - size && !records.empty()) return false;
    size += record.size();
    records.push_back(std::move(record));
    return true;
  };
  add(head);
  for (auto it = earlier.rbegin(); it != earlier.rend() && size < limit; ++it) {
    if (!add(**it)) break;
  }
  std::string header;
  while (records.size() < earlier.size() + 1) {
    header = "[" + std::to_string(earlier.size() + 1 - records.size()) +
             " earlier exchanges left out]\n";
    if (size + header.size() <= limit || records.size() == 1) break;
    size -= records.back().size();
    records.pop_back();
  }
  for (const auto& record : records) header += record;
  return prefix_utf8(std::move(header), limit);
}

}  // namespace

struct Session::Impl {

  SessionOptions options;
  Config config;
  std::string config_error, workspace, workspace_error, run_workspace;
  std::vector<ProviderStatus> providers;
  std::vector<AccountTelemetry> account;
  std::unique_ptr<TurnRunner> account_runner;
  std::map<std::string, int> active_providers;
  struct AccountTimes {
    std::int64_t last_read = 0, last_failed = 0, last_passive = 0, requested = 0;
    std::int64_t short_reset_observed = 0, weekly_reset_observed = 0;
    std::int64_t short_loaded = 0, weekly_loaded = 0;
    std::string problem;
    bool failed = false;
  };
  std::map<std::string, AccountTimes> account_times;
  std::map<std::string, std::uint64_t> account_generation;
  bool usage_dirty = false;
  std::optional<std::int64_t> last_usage_save;
  std::uint64_t settings_generation = 0, runner_generation = 0;
  RunState run;
  std::vector<std::string> keys;  // of this machine, as of the last submit
  std::map<std::uint64_t, std::map<std::string, std::string>> delta_tails;

  std::unique_ptr<TurnRunner> runner;  // outlives the engine
  std::unique_ptr<Engine> engine;
  Continuation next;
  std::vector<std::shared_ptr<const RunState>> earlier;
  bool demo_started = false, incomplete_chat = false;

  std::ofstream file;
  bool saving = false;
  std::optional<SavedRun> live;                  // the current run, if it has a file
  std::optional<std::vector<SavedRun>> history;  // the others; read when first needed

  fs::path runs_folder() const { return data_dir(options.host) / "runs"; }
  bool busy() const { return engine && engine->active(); }

  const ProviderStatus* available(std::string_view id) const {
    const auto entry = std::ranges::find(providers, id, &ProviderStatus::id);
    return entry != providers.end() && entry->available ? &*entry : nullptr;
  }

  const ProviderStatus* replay_provider(std::string_view preferred = {}) const {
    if (const auto* provider = available(preferred)) return provider;
    if (const auto* provider = available(config.lead)) return provider;
    const auto entry = std::ranges::find(providers, true, &ProviderStatus::available);
    return entry != providers.end() ? &*entry : nullptr;
  }

  std::string provider_label(std::string_view id) const {
    const auto entry = std::ranges::find(providers, id, &ProviderStatus::id);
    if (entry != providers.end() && !entry->label.empty()) return entry->label;
    const auto defaults = Config::defaults();
    const auto row = std::ranges::find(defaults.providers, id, &ProviderConfig::id);
    return row == defaults.providers.end() ? std::string(id) : row->label;
  }

  Continuation get_continuation(std::string_view preferred = {}, bool fresh = false) const {
    Continuation result;
    const auto* lead = run.agent("lead");
    if (options.demo || busy() || !lead) return result;
    result.title = first_line(earlier.empty() ? run.prompt : earlier.front()->prompt);
    result.workspace = canonical_workspace(run.workspace);
    if (result.workspace.empty()) {
      result.reason = "The folder of this chat does not exist: " + run.workspace;
      return result;
    }
    const auto* own = available(lead->provider);
    if (own && !lead->session.empty() && !fresh) {
      result.mode = ContinueMode::resume;
      result.provider = own->id;
      return result;
    }
    const auto* fallback = fresh && own ? own : replay_provider(preferred);
    if (!fallback) {
      result.reason = "No provider is available";
      return result;
    }
    result.mode = ContinueMode::replay;
    result.provider = fallback->id;
    if (!own && !lead->session.empty()) {
      result.reason = provider_label(lead->provider) + " is not available. " +
                      provider_label(fallback->id) + " gets the earlier messages as text.";
    } else if (lead->session.empty()) {
      result.reason = "The provider session was not saved. The earlier messages are sent as text.";
    } else {
      result.reason = "The provider starts again and gets the earlier messages as text.";
    }
    return result;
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
    return std::make_unique<CliTurnRunner>(config, options.host, AccountHttpGet{},
        [](const TurnRequest& turn, const NativeApprovalOperation*) {
          return turn.access == Access::write;
        });
  }

  void refresh_account(std::string_view only = {}) {
    if (!account_runner) return;
    for (const auto& provider : config.providers) {
      const auto meter = account_meter(provider);
      if ((meter == AccountMeter::codex_limits || meter == AccountMeter::deepseek_balance) &&
          (only.empty() || only == provider.id)) {
        account_times[provider.id].requested = options.now_ms();
        account_runner->refresh_account(provider.id);
      }
    }
  }

  void reset_account_runner() {
    if (options.demo) return;
    ++settings_generation;
    for (auto& key : known_keys(config, options.host)) {
      if (std::ranges::find(keys, key) == keys.end()) keys.push_back(std::move(key));
    }
    account_runner = make_runner();
    refresh_account();
  }

  void save_usage(bool force = false) {
    if (options.demo || !usage_dirty) return;
    const auto now = options.now_ms();
    if (!force && last_usage_save && now - *last_usage_save < 5000) return;
    last_usage_save = now;
    if (save_account_usage(options.host, config, account)) usage_dirty = false;
  }

  void merge_account(std::vector<AccountTelemetry> items) {
    const auto now = options.now_ms();
    for (auto& incoming : items) {
      if (!incoming.read_ms && (incoming.full_snapshot || incoming.probe_failed))
        incoming.read_ms = now;
    }
    for (const auto& provider : config.providers) {
      if (!provider.enabled && !options.make_runner) continue;
      std::vector<AccountTelemetry*> updates;
      for (auto& incoming : items) {
        if (incoming.provider == provider.id) updates.push_back(&incoming);
      }
      if (updates.empty()) continue;
      auto found = std::ranges::find(account, provider.id, &AccountTelemetry::provider);
      auto& known = found == account.end() ? account.emplace_back() : *found;
      known.provider = provider.id;
      auto& times = account_times[provider.id];
      const auto merge_slot = [&](auto AccountTelemetry::* slot, auto AccountTelemetry::* facts,
                                  std::int64_t& reset_observed, std::int64_t& loaded) {
        auto& current = known.*slot;
        const auto old = current;
        auto& histories = known.*facts;
        for (const auto* update : updates) {
          const auto& reported = update->*facts;
          histories.reset_lost_ms = std::max(histories.reset_lost_ms, reported.reset_lost_ms);
          histories.answered_ms = std::max(histories.answered_ms, reported.answered_ms);
          histories.cleared_ms = std::max(histories.cleared_ms, reported.cleared_ms);
          if (update->full_snapshot && !update->probe_failed) {
            histories.answered_ms = std::max(histories.answered_ms, update->read_ms);
            if (!(update->*slot)) histories.cleared_ms = std::max(histories.cleared_ms, update->read_ms);
          }
        }
        if (current && current->observed_ms <= histories.cleared_ms) current.reset();
        if (current && reset_observed <= histories.cleared_ms) current->resets_ms.reset();
        auto ordered = updates;
        std::stable_sort(ordered.begin(), ordered.end(), [&](const auto* a, const auto* b) {
          const auto order = [&](const auto* item) {
            const auto& value = item->*slot;
            return std::pair{value ? value->observed_ms : std::int64_t{}, item->read_ms != 0};
          };
          return order(a) < order(b);
        });
        for (const auto* item : ordered) {
          const auto& value = item->*slot;
          if (!value || value->observed_ms <= histories.cleared_ms) continue;
          if (!item->read_ms && value->used_percent)
            times.last_passive = std::max(times.last_passive, value->observed_ms);
          if (!supersedes(*value, current)) continue;
          if (item->full_snapshot && !item->probe_failed) current = value;
          else if (!merge_partial(current, *value))
            histories.reset_lost_ms = std::max(histories.reset_lost_ms, value->observed_ms);
          if (value->resets_ms || !current->resets_ms) reset_observed = value->observed_ms;
          if (value->observed_ms >= loaded) loaded = 0;
        }
        if (old.has_value() != current.has_value() ||
            (old && current && (old->id != current->id || old->used_percent != current->used_percent ||
              old->resets_ms != current->resets_ms || old->observed_ms != current->observed_ms))) {
          const auto meter = account_meter(provider);
          usage_dirty |= meter == AccountMeter::codex_limits || meter == AccountMeter::claude_limits;
        }
      };
      merge_slot(&AccountTelemetry::short_window, &AccountTelemetry::short_times,
                 times.short_reset_observed, times.short_loaded);
      merge_slot(&AccountTelemetry::weekly_window, &AccountTelemetry::weekly_times,
                 times.weekly_reset_observed, times.weekly_loaded);
      for (const auto* item : updates) {
        known.balance_cleared_ms = std::max(known.balance_cleared_ms, item->balance_cleared_ms);
        if (item->full_snapshot && !item->probe_failed && !item->balance_observed_ms)
          known.balance_cleared_ms = std::max(known.balance_cleared_ms, item->read_ms);
        if (item->probe_failed) times.last_failed = std::max(times.last_failed, item->read_ms);
        if (item->read_ms > times.last_read) {
          times.last_read = item->read_ms;
          times.problem = redact(item->problem, keys);
          times.failed = item->probe_failed;
        }
      }
      if (known.balance_observed_ms <= known.balance_cleared_ms) {
        known.balance_observed_ms = 0;
        known.balance_available.reset();
        known.balances.clear();
        known.note.clear();
      }
      for (auto* item : updates) {
        if (item->balance_observed_ms <= known.balance_cleared_ms ||
            item->balance_observed_ms < known.balance_observed_ms) continue;
        known.balance_observed_ms = item->balance_observed_ms;
        known.balance_available = item->balance_available;
        known.balances = std::move(item->balances);
        known.note = redact(std::move(item->note), keys);
      }
      known.problem = times.last_passive > times.last_read ? std::string() : times.problem;
      known.probe_failed = times.failed && times.last_passive <= times.last_read;
      known.read_ms = times.last_read;
    }
  }

  void poll_account() {
    if (options.demo) return;
    auto items = account_runner ? account_runner->poll_account() : std::vector<AccountTelemetry>();
    if (runner) {
      for (auto& item : runner->poll_account()) {
        if (runner_generation >= account_generation[item.provider]) items.push_back(std::move(item));
      }
    }
    merge_account(std::move(items));
    const auto now = options.now_ms();
    for (auto& item : account) {
      auto& times = account_times[item.provider];
      const auto update = [&](auto& window, std::int64_t loaded) {
        if (window) {
          window->state = MeterState::fresh;
          if (usage_stale(*window, now) || window->observed_ms <= times.last_failed ||
              window->observed_ms == loaded) window->state = MeterState::stale;
        }
      };
      update(item.short_window, times.short_loaded);
      update(item.weekly_window, times.weekly_loaded);
      item.balance_state = !item.balance_observed_ms ? MeterState::unavailable :
          item.balance_observed_ms <= times.last_failed || item.balance_observed_ms < now - usage_fresh_ms
          ? MeterState::stale : MeterState::fresh;
      const auto provider = std::ranges::find(config.providers, item.provider, &ProviderConfig::id);
      if (provider != config.providers.end() && account_meter(*provider) == AccountMeter::codex_limits &&
          now - times.requested >= usage_fresh_ms &&
          (item.probe_failed || (item.short_window && item.short_window->state == MeterState::stale) ||
           (item.weekly_window && item.weekly_window->state == MeterState::stale) ||
           item.short_times.reset_lost_ms > item.short_times.answered_ms ||
           item.weekly_times.reset_lost_ms > item.weekly_times.answered_ms))
        refresh_account(item.provider);
    }
    save_usage();
  }

  std::vector<SavedRun>& saved_runs() {
    if (!history) history = read_history(runs_folder());
    return *history;
  }

  SavedRun live_info() const {
    SavedRun saved = *live;
    auto& info = saved.info;
    info.latest_prompt = info.prompt = first_line(run.prompt);
    info.workspace = run.workspace;
    info.started_ms = run.started_ms;
    info.status = run.status;
    saved.parent = run.parent;
    return saved;
  }

  // Index only readable runs. Parent ids never become paths during this walk.
  struct Chat {
    RunInfo info;
    std::vector<std::string> ids;  // head first
    bool incomplete = false;
  };

  std::vector<Chat> chats() {
    auto saved = saved_runs();
    if (live && saving) saved.insert(saved.begin(), live_info());
    std::ranges::sort(saved, [](const auto& a, const auto& b) {
      if (a.info.started_ms != b.info.started_ms) return a.info.started_ms > b.info.started_ms;
      return a.info.id > b.info.id;
    });
    std::map<std::string, const SavedRun*> by_id;
    std::set<std::string> parents, visited;
    for (const auto& item : saved) {
      by_id.emplace(item.info.id, &item);
      if (!item.parent.empty()) parents.insert(item.parent);
    }
    std::vector<Chat> result;
    const auto append = [&](const SavedRun& head) {
      Chat chat;
      chat.info = head.info;
      std::set<std::string> chain;
      for (auto item = &head; item && chain.insert(item->info.id).second;) {
        if (chat.ids.size() < kMaxChatRuns) {
          chat.ids.push_back(item->info.id);
          chat.info.prompt = item->info.prompt;
          chat.incomplete = !item->parent.empty();
        }
        // Once an already explored chain extends beyond the visible limit, all
        // of its remaining members are already accounted for.
        if (!visited.insert(item->info.id).second && chat.ids.size() == kMaxChatRuns) break;
        const auto next = by_id.find(item->parent);
        item = next == by_id.end() ? nullptr : next->second;
      }
      chat.info.runs = static_cast<int>(chat.ids.size());
      result.push_back(std::move(chat));
    };
    for (const auto& item : saved) {
      if (!parents.contains(item.info.id)) append(item);
    }
    // A pure cycle has no natural head. Keep an entry rooted at its newest run.
    for (const auto& item : saved) {
      if (!visited.contains(item.info.id)) append(item);
    }
    std::ranges::sort(result, [&](const Chat& a, const Chat& b) {
      if (a.info.started_ms != b.info.started_ms) return a.info.started_ms > b.info.started_ms;
      return a.info.id > b.info.id;
    });
    return result;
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
      live.emplace().info.id = id;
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
    const auto clean_model = [&](ModelInfo& model) {
      for (auto* value : {&model.model, &model.effort}) {
        auto safe = redact(std::move(*value), keys);
        *value = cut_text(std::string(first_line(safe)), 128);
      }
    };
    if (event.model) clean_model(*event.model);
    for (auto& [id, model] : event.models) clean_model(model);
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
    if (event.prompt) {
      clean(event.prompt->text);
      clean(event.prompt->cwd);
    }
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
      if (event.kind == EventKind::run_started) {
        if (live) run.id = live->info.id;
        if (incomplete_chat) run.notices.emplace_back(kEarlierUnavailable);
      }
    }
    for (const auto& provider : completed) {
      if (active_providers[provider] == 0) refresh_account(provider);
    }
    save(events);
    if (busy()) return;

    file = std::ofstream();
    if (live && saving) saved_runs().insert(saved_runs().begin(), live_info());
    live.reset();
    saving = false;
    next = get_continuation();
  }

  bool submit(const SubmitRequest& request, std::string& error) {
    const auto refuse = [&](std::string reason) {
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
      next = get_continuation();
      const auto target = get_continuation(request.lead, request.fresh_session);
      if (target.mode == ContinueMode::none) {
        std::string reason = "This conversation cannot be continued";
        if (!target.reason.empty()) reason += ": " + target.reason;
        return refuse(reason);
      }
      const auto& lead = *run.agent("lead");
      folder = target.workspace;
      start.lead_provider = target.provider;
      start.parent = run.id;
      start.context = chat_context(run, earlier, keys);
      if (target.mode == ContinueMode::replay) start.replay_notice = target.reason;
      else start.lead_session = lead.session;
      if (run.status != RunStatus::done) {
        start.resume_note = prefix_utf8("The previous run ended as " +
            std::string(to_string(run.status)) + ".\n" + task_context(run, keys), 16 * 1024);
      }
    }
    for (const auto& provider : config.providers) {
      if (!provider.enabled) continue;
      start.models.emplace(provider.id, options.demo ? ModelInfo{"demo-" + provider.id, "medium"} :
          ModelInfo{redact(provider.model, keys), redact(provider.effort, keys)});
    }
    if (!options.demo) {
      folder = canonical_workspace(folder);
      if (folder.empty()) return refuse("Choose a workspace folder");
    }
    start.workspace = path_from_utf8(folder);

    engine.reset();
    if (!runner || runner_generation != settings_generation) {
      runner = options.demo ? std::make_unique<ScriptedRunner>(demo_script, options.now_ms)
                            : make_runner();
      runner_generation = settings_generation;
    }
    EngineDeps deps;
    deps.now_ms = options.now_ms;
    deps.runner = runner.get();
    if (!options.demo) {
      deps.role_text = [this](std::string_view role) { return role_text(options.host.home, role); };
      deps.redact = [this](std::string_view text) { return redact(std::string(text), keys); };
    }
    engine = std::make_unique<Engine>(std::move(deps));
    if (!engine->start(start, providers, config.limits, error)) return false;

    if (request.continue_conversation && !options.demo) {
      earlier.push_back(std::make_shared<const RunState>(std::move(run)));
      if (earlier.size() >= kMaxChatRuns) {
        earlier.erase(earlier.begin());
        incomplete_chat = true;
      }
    } else {
      earlier.clear();
      incomplete_chat = false;
    }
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
  bool migrated = false;
  impl_->config = impl_->options.demo ? Config::defaults()
      : load_config(impl_->options.host, impl_->config_error, &migrated);
  if (migrated && impl_->config_error.empty()) {
    std::string detail;
    if (!nexus::save_config(impl_->options.host, impl_->config, detail))
      impl_->config_error = std::move(detail);
  }
  if (!impl_->options.demo) {
    impl_->keys = known_keys(impl_->config, impl_->options.host);
    impl_->workspace = canonical_workspace(impl_->config.last_workspace);
    if (impl_->workspace.empty() && !impl_->config.last_workspace.empty()) {
      impl_->workspace_error = "Last workspace is unavailable";
    }
  }
  if (!impl_->options.demo) {
    impl_->account = load_account_usage(impl_->options.host, impl_->config, impl_->options.now_ms());
    for (const auto& item : impl_->account) {
      auto& times = impl_->account_times[item.provider];
      if (item.short_window) times.short_reset_observed = times.short_loaded = item.short_window->observed_ms;
      if (item.weekly_window) times.weekly_reset_observed = times.weekly_loaded = item.weekly_window->observed_ms;
    }
  }
  impl_->find_providers();
  impl_->reset_account_runner();
}

Session::~Session() { impl_->save_usage(true); }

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

bool Session::respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                                std::string& error) {
  // The caller can hold views into RunState, which pull() may change.
  const std::string prompt_id(id), response(answer);
  impl_->pull();
  if (!impl_->engine || impl_->run.viewing_history) {
    error = "No active run";
    return false;
  }
  if (!impl_->engine->respond_to_prompt(prompt_id, action, response, error)) return false;
  impl_->pull();
  return true;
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

Continuation Session::continuation() const {
  return busy() ? Continuation{} : impl_->next;
}
bool Session::can_continue() const { return continuation().mode != ContinueMode::none; }
const std::vector<std::shared_ptr<const RunState>>& Session::earlier_runs() const {
  return impl_->earlier;
}
const std::string& Session::target_workspace() const {
  if (busy()) return impl_->run_workspace;
  if (impl_->run.agent("lead") && !impl_->options.demo) return impl_->run.workspace;
  return impl_->workspace;
}
bool Session::new_chat(std::string& error) {
  if (busy()) {
    error = "A run is active";
    return false;
  }
  error.clear();
  impl_->run = RunState{};
  impl_->earlier.clear();
  impl_->next = Continuation{};
  impl_->incomplete_chat = false;
  return true;
}

const Config& Session::config() const { return impl_->config; }
const std::string& Session::config_error() const { return impl_->config_error; }

bool Session::save_config(const Config& config, std::string& error) {
  error.clear();
  if (impl_->options.demo) {
    error = "Not available in demo mode";
    return false;
  }
  Config draft = config;
  const auto current_keys = known_keys(draft, impl_->options.host);
  for (auto& provider : draft.providers) {
    provider.model = redact(redact(std::move(provider.model), current_keys), impl_->keys);
    provider.effort = redact(redact(std::move(provider.effort), current_keys), impl_->keys);
  }
  draft.last_workspace = impl_->config.last_workspace;
  if (!nexus::save_config(impl_->options.host, draft, error,
                          impl_->config_error == kSettingsLocked)) return false;
  impl_->save_usage(true);
  // Read back, because numbers out of range were clamped on the way.
  auto previous = std::exchange(impl_->config, load_config(impl_->options.host, impl_->config_error));
  for (const auto& provider : previous.providers) {
    const auto next = std::ranges::find(impl_->config.providers, provider.id, &ProviderConfig::id);
    if (next != impl_->config.providers.end() && provider.enabled == next->enabled &&
        provider.kind == next->kind && provider.base_url == next->base_url &&
        provider.api_key_env == next->api_key_env) continue;
    std::erase_if(impl_->account, [&](const auto& item) { return item.provider == provider.id; });
    impl_->account_times.erase(provider.id);
    impl_->account_generation[provider.id] = impl_->settings_generation + 1;
    impl_->usage_dirty = true;
  }
  for (const auto& provider : impl_->config.providers) {
    if (std::ranges::find(previous.providers, provider.id, &ProviderConfig::id) ==
        previous.providers.end())
      impl_->account_generation[provider.id] = impl_->settings_generation + 1;
  }
  impl_->save_usage(true);
  impl_->find_providers();
  impl_->reset_account_runner();
  impl_->next = impl_->get_continuation();
  return true;
}

const std::vector<ProviderStatus>& Session::providers() const { return impl_->providers; }
void Session::refresh_providers() {
  impl_->find_providers();
  impl_->next = impl_->get_continuation();
  impl_->refresh_account();
}

std::vector<RunInfo> Session::history() const {
  if (impl_->options.demo) return {};
  std::vector<RunInfo> history;
  for (auto& chat : impl_->chats()) history.push_back(std::move(chat.info));
  return history;
}

bool Session::open_run(const std::string& id, std::string& error) {
  error.clear();
  if (busy()) {
    error = "A run is active";
    return false;
  }
  if (!impl_->options.demo && valid_run_id(id)) {
    impl_->history.reset();
    for (const auto& chat : impl_->chats()) {
      if (std::ranges::find(chat.ids, id) == chat.ids.end()) continue;
      auto head = read_run(impl_->runs_folder() / chat.info.id);
      if (!head) continue;
      std::vector<std::shared_ptr<const RunState>> earlier;
      bool incomplete = chat.incomplete;
      for (const auto& member : chat.ids | std::views::drop(1)) {
        auto state = read_run(impl_->runs_folder() / member);
        if (!state) {
          incomplete = true;
          break;
        }
        earlier.push_back(std::make_shared<const RunState>(std::move(*state)));
      }
      if (incomplete) head->notices.emplace_back(kEarlierUnavailable);
      std::ranges::reverse(earlier);
      impl_->earlier = std::move(earlier);
      impl_->run = std::move(*head);
      impl_->incomplete_chat = incomplete;
      impl_->next = impl_->get_continuation();
      return true;
    }
    // A readable older run can fall beyond the history walk's fifty-run limit.
    if (auto state = read_run(impl_->runs_folder() / id)) {
      if (!state->parent.empty()) state->notices.emplace_back(kEarlierUnavailable);
      impl_->earlier.clear();
      impl_->run = std::move(*state);
      impl_->incomplete_chat = !impl_->run.parent.empty();
      impl_->next = impl_->get_continuation();
      return true;
    }
  }
  error = "Run not found";
  return false;
}

}  // namespace nexus
