#include <nexus/events.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <nlohmann/json.hpp>
#include <utility>

#include "text_util.h"

namespace nexus {
namespace {

using nlohmann::json;
using nlohmann::ordered_json;

// ---- Names, in the order of the enumerators ------------------------------------------

constexpr std::array<std::string_view, 7> kTaskStatus = {
    "pending", "running", "waiting", "done", "failed", "cancelled", "skipped"};
constexpr std::array<std::string_view, 7> kRunStatus = {
    "idle", "planning", "running", "summarizing", "done", "failed", "cancelled"};
constexpr std::array<std::string_view, 9> kTurnPurpose = {
    "plan", "work", "continue", "reply", "fix", "review", "repair", "summary", "steer"};
constexpr std::array<std::string_view, 6> kArchetype = {
    "designer", "tester", "implementer", "reviewer", "artist", "lead"};
constexpr std::array<std::string_view, 4> kMessageKind = {"info", "question", "answer",
                                                          "findings"};
constexpr std::array<std::string_view, 2> kAccess = {"read", "write"};
constexpr std::array<std::string_view, 28> kEventKind = {
    "run_started",   "run_status",   "plan_ready",        "task_status",
    "turn_started",  "turn_finished", "session",          "text",
    "tool_started",  "tool_finished", "message_sent",     "message_delivered",
    "message_dropped", "usage",      "notice",            "run_finished",
    "steering_queued", "steering_delivered", "steering_acknowledged", "steering_dropped",
    "steering_uncertain", "steering_unacknowledged", "agent_report", "text_delta", "tokens",
    "prompt_opened", "prompt_changed", "model"};
constexpr std::array<std::string_view, 4> kPromptKind = {"command", "file_change", "question", "read"};
constexpr std::array<std::string_view, 10> kPromptState = {
    "pending", "submitted", "approved", "denied", "answered", "timed_out", "cancelled",
    "withdrawn", "uncertain", "interrupted"};
constexpr std::array<std::string_view, 3> kReportStatus = {"done", "waiting", "failed"};
constexpr std::array<std::string_view, 3> kVerdict = {"none", "approved", "changes_requested"};

template <class E, std::size_t N>
std::string_view name_of(const std::array<std::string_view, N>& names, E value) {
  const auto index = static_cast<std::size_t>(value);
  return index < N ? names[index] : std::string_view();
}

// ---- Reading. Each read is false for a value of the wrong type; a missing key is fine. ----

bool read_value(const json& value, std::string& out) {
  if (!value.is_string()) return false;
  out = value.get<std::string>();
  return true;
}
bool read_value(const json& value, bool& out) {
  if (!value.is_boolean()) return false;
  out = value.get<bool>();
  return true;
}
bool read_value(const json& value, std::int64_t& out) {
  if (!value.is_number_integer()) return false;
  out = value.get<std::int64_t>();
  return true;
}
bool read_value(const json& value, double& out) {
  if (!value.is_number()) return false;
  out = value.get<double>();
  return true;
}
bool read_value(const json& value, std::vector<std::string>& out) {
  if (!value.is_array()) return false;
  for (const json& item : value) {
    if (!read_value(item, out.emplace_back())) return false;
  }
  return true;
}

bool read_value(const json& value, std::uint64_t& out) {
  if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0))
    return false;
  out = value.get<std::uint64_t>();
  return true;
}

bool read_value(const json& value, std::optional<std::int64_t>& out) {
  if (value.is_null()) {
    out.reset();
    return true;
  }
  std::uint64_t number = 0;
  if (!read_value(value, number) || number > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return false;
  out = static_cast<std::int64_t>(number);
  return true;
}

bool read_value(const json&, ModelInfo&);
bool read_value(const json&, TokenSnapshot&);
bool read_value(const json&, Report&);
bool read_value(const json&, Usage&);
bool read_value(const json&, Message&);
bool read_value(const json&, Plan&);

template <class T>
bool read(const json& object, const char* key, T& out) {
  const auto it = object.find(key);
  return it == object.end() || read_value(*it, out);
}

template <class E, std::size_t N>
bool read_name(const json& object, const char* key, const std::array<std::string_view, N>& names,
               E& out) {
  const auto it = object.find(key);
  if (it == object.end()) return true;
  if (!it->is_string()) return false;
  const auto found = std::find(names.begin(), names.end(), it->get_ref<const std::string&>());
  if (found == names.end()) return false;
  out = static_cast<E>(found - names.begin());
  return true;
}

bool read_value(const json& value, Usage& out) {
  return value.is_object() && read(value, "input_tokens", out.input_tokens) &&
         read(value, "output_tokens", out.output_tokens) && read(value, "cost_usd", out.cost_usd);
}
bool read_value(const json& value, Message& out) {
  return value.is_object() && read(value, "id", out.id) && read(value, "from", out.from) &&
         read(value, "to", out.to) && read_name(value, "kind", kMessageKind, out.kind) &&
         read(value, "body", out.body) && read(value, "steering_id", out.steering_id);
}
bool read_value(const json& value, PlanTask& out) {
  return value.is_object() && read(value, "id", out.id) && read(value, "title", out.title) &&
         read(value, "role", out.role) && read(value, "provider", out.provider) &&
         read(value, "instructions", out.instructions) &&
         read(value, "depends_on", out.depends_on) && read(value, "paths", out.paths) &&
         read(value, "reviews", out.reviews) && read_name(value, "access", kAccess, out.access);
}
bool read_value(const json& value, Plan& out) {
  if (!value.is_object() || !read(value, "reply", out.reply)) return false;
  const auto tasks = value.find("tasks");
  if (tasks == value.end()) return true;
  if (!tasks->is_array()) return false;
  for (const json& task : *tasks) {
    if (!read_value(task, out.tasks.emplace_back())) return false;
  }
  return true;
}

bool read_value(const json& value, ModelInfo& out) {
  return value.is_object() && read(value, "model", out.model) &&
      read(value, "effort", out.effort) && read(value, "model_reported", out.model_reported) &&
      read(value, "effort_reported", out.effort_reported);
}

bool read_value(const json& value, TokenSnapshot& out) {
  return value.is_object() && read(value, "input_tokens", out.input_tokens) &&
         read(value, "output_tokens", out.output_tokens) && read(value, "final", out.final);
}

bool read_value(const json& value, Report& out) {
  if (!value.is_object() || !read_name(value, "status", kReportStatus, out.status) ||
      !read(value, "summary", out.summary) || !read(value, "report", out.report) ||
      !read(value, "files_changed", out.files_changed) ||
      !read_name(value, "verdict", kVerdict, out.verdict)) return false;
  if (const auto messages = value.find("messages"); messages != value.end()) {
    if (!messages->is_array()) return false;
    for (const json& item : *messages) {
      auto& message = out.messages.emplace_back();
      if (!item.is_object() || !read(item, "to", message.to) ||
          !read_name(item, "kind", kMessageKind, message.kind) ||
          !read(item, "body", message.body)) return false;
    }
  }
  if (const auto findings = value.find("findings"); findings != value.end()) {
    if (!findings->is_array()) return false;
    for (const json& item : *findings) {
      auto& finding = out.findings.emplace_back();
      std::string severity;
      if (!item.is_object() || !read(item, "task", finding.task) ||
          !read(item, "severity", severity) || !read(item, "body", finding.body) ||
          (severity != "blocker" && severity != "note")) return false;
      finding.blocker = severity == "blocker";
    }
  }
  return true;
}

template <class T>
bool read_optional(const json& object, const char* key, std::optional<T>& out) {
  return !object.contains(key) || read(object, key, out.emplace());
}
template <class E, std::size_t N>
bool read_optional_name(const json& object, const char* key,
                        const std::array<std::string_view, N>& names, std::optional<E>& out) {
  return !object.contains(key) || read_name(object, key, names, out.emplace());
}

// ---- Folding ---------------------------------------------------------------------------

AgentState* find_agent(RunState& run, std::string_view id) {
  for (AgentState& agent : run.agents) {
    if (agent.id == id) return &agent;
  }
  return nullptr;
}

MessageState* find_message(RunState& run, std::string_view id) {
  for (MessageState& message : run.messages) {
    if (message.message.id == id) return &message;
  }
  return nullptr;
}

TranscriptEntry& add_entry(AgentState& agent, EntryKind kind, const Event& event,
                           const std::string& text) {
  TranscriptEntry& entry = agent.transcript.emplace_back();
  entry.time_ms = event.time_ms;
  entry.seq = event.seq;
  entry.turn = event.turn;
  entry.kind = kind;
  entry.text = text;
  return entry;
}

void add_talk(RunState& run, const std::string& id, EntryKind kind, const Event& event,
              const Message& message) {
  AgentState* agent = find_agent(run, id);
  if (!agent) return;
  add_entry(*agent, kind, event, message.body).ref = message.id;
  agent->last_talk_ms = event.time_ms;
}

void add_usage(Usage& sum, const Usage& more) {
  const auto add = [](std::int64_t a, std::int64_t b) {
    b = std::max<std::int64_t>(b, 0);
    return a + std::min(b, std::numeric_limits<std::int64_t>::max() - a);
  };
  sum.input_tokens = add(sum.input_tokens, more.input_tokens);
  sum.output_tokens = add(sum.output_tokens, more.output_tokens);
  sum.cost_usd += more.cost_usd;
}

void add_agents(RunState& run, const Event& event) {
  if (!event.plan) return;
  run.plan = *event.plan;
  std::erase_if(run.agents, [](const AgentState& agent) { return agent.id != "lead"; });
  for (const PlanTask& task : run.plan.tasks) {
    AgentState& agent = run.agents.emplace_back();
    agent.id = task.id;
    agent.title = task.title;
    agent.role = task.role;
    agent.provider = task.provider;
    agent.status_since_ms = event.time_ms;
  }
}

// Events that belong to one agent.
void apply_to_agent(AgentState& agent, const Event& event) {
  switch (event.kind) {
    case EventKind::task_status:
      if (event.status && *event.status != agent.status) {
        agent.status = *event.status;
        agent.status_since_ms = event.time_ms;
      }
      if (!event.provider.empty()) agent.provider = event.provider;
      agent.summary = event.text;
      break;
    case EventKind::turn_started:
      agent.turn_active = true;
      ++agent.turns;
      agent.latest_turn = event.turn ? event.turn
                                     : std::numeric_limits<std::uint64_t>::max() - agent.legacy_turns++;
      agent.turn_providers[agent.latest_turn] = event.provider.empty() ? agent.provider : event.provider;
      agent.activity_before_permission.reset();
      agent.activity = event.ref;
      if (!event.provider.empty()) agent.provider = event.provider;
      break;
    case EventKind::turn_finished:
      if (event.turn && (!agent.turn_active || event.turn != agent.latest_turn)) break;
      agent.turn_active = false;
      agent.activity_before_permission.reset();
      agent.activity.clear();
      for (TranscriptEntry& entry : agent.transcript) entry.finished = true;
      if (event.error) add_entry(agent, EntryKind::error, event, event.text).error = true;
      break;
    case EventKind::session:
      agent.session = event.ref;
      break;
    case EventKind::text:
    case EventKind::text_delta: {
      const auto existing = std::find_if(agent.transcript.rbegin(), agent.transcript.rend(),
                                        [&](const TranscriptEntry& entry) {
        return !event.ref.empty() && entry.kind == EntryKind::text &&
               entry.turn == event.turn && entry.ref == event.ref;
      });
      if (existing == agent.transcript.rend()) {
        auto& entry = add_entry(agent, EntryKind::text, event, event.text);
        entry.ref = event.ref;
        entry.finished = event.kind == EventKind::text;
        agent.activity = first_line(entry.text);
      } else {
        if (event.kind == EventKind::text) {
          existing->text = event.text;
          existing->finished = true;
        } else if (!existing->finished) {
          existing->text = cut_text(existing->text + event.text, 65'536);
        }
        agent.activity = first_line(existing->text);
      }
      break;
    }
    case EventKind::agent_report:
      if (event.report) agent.reports.push_back({event.turn, event.provider, *event.report});
      break;
    case EventKind::model: {
      if (!event.model || !agent.turn_providers.contains(event.turn) ||
          (!event.provider.empty() && agent.turn_providers.at(event.turn) != event.provider)) break;
      auto& known = agent.turn_models[event.turn];
      const auto merge = [](std::string& value, bool& reported,
                            const std::string& next, bool next_reported) {
        if (!next.empty() && (!reported || next_reported)) {
          value = next;
          reported = next_reported;
        }
      };
      merge(known.model, known.model_reported, event.model->model, event.model->model_reported);
      merge(known.effort, known.effort_reported, event.model->effort, event.model->effort_reported);
      break;
    }
    case EventKind::tokens:
      if (event.tokens && agent.turn_providers.contains(event.turn)) {
        auto& snapshot = agent.turn_tokens[event.turn];
        if (event.tokens->final) {
          if (event.tokens->input_tokens) {
            snapshot.input_tokens = event.tokens->input_tokens;
            agent.provisional_input_turns.erase(event.turn);
          } else if (snapshot.input_tokens && !snapshot.final) {
            agent.provisional_input_turns.insert(event.turn);
          }
          if (event.tokens->output_tokens) {
            snapshot.output_tokens = event.tokens->output_tokens;
            agent.provisional_output_turns.erase(event.turn);
          } else if (snapshot.output_tokens && !snapshot.final) {
            agent.provisional_output_turns.insert(event.turn);
          }
          snapshot.final = true;
        } else if (!snapshot.final) {
          snapshot = *event.tokens;
        }
      }
      break;
    case EventKind::tool_started: {
      TranscriptEntry& entry = add_entry(agent, EntryKind::tool, event, event.text);
      entry.ref = event.ref;
      entry.finished = false;
      agent.activity = event.text;
      break;
    }
    case EventKind::tool_finished: {
      const auto entry =
          std::find_if(agent.transcript.rbegin(), agent.transcript.rend(),
                       [&](const TranscriptEntry& e) {
                         return e.kind == EntryKind::tool && !e.finished && e.ref == event.ref &&
                                (!event.turn || e.turn == event.turn);
                       });
      if (entry == agent.transcript.rend()) break;
      entry->finished = true;
      entry->error = event.error;
      entry->detail = event.text;
      break;
    }
    case EventKind::notice:
      add_entry(agent, EntryKind::notice, event, event.text);
      break;
    default:
      break;
  }
}

void apply_steering(RunState& run, const Event& event, SteeringState state) {
  if (event.agent != "lead" || !run.agent("lead") || event.ref.empty()) return;
  auto entry = std::find_if(run.steering.begin(), run.steering.end(),
                           [&](const SteeringEntry& item) { return item.id == event.ref; });
  if (entry == run.steering.end()) {
    if (state == SteeringState::queued) {
      run.steering.push_back({event.ref, event.text, event.provider, {}, state, event.turn});
    }
    return;
  }
  if (entry->state == SteeringState::acknowledged || entry->state == SteeringState::dropped) return;
  entry->state = state;
  if (!event.provider.empty()) entry->provider = event.provider;
  if (event.turn) entry->turn = event.turn;
  entry->detail = state == SteeringState::queued ? std::string() : event.text;
}

}  // namespace

Archetype archetype_for(std::string_view role) {
  if (role == "lead") return Archetype::lead;
  if (role == "designer") return Archetype::designer;
  if (role == "test-writer") return Archetype::tester;
  if (role == "reviewer") return Archetype::reviewer;
  if (role == "blender-designer" || role == "blender-implementer") return Archetype::artist;
  return Archetype::implementer;
}

std::string_view to_string(TaskStatus value) { return name_of(kTaskStatus, value); }
std::string_view to_string(RunStatus value) { return name_of(kRunStatus, value); }
std::string_view to_string(TurnPurpose value) { return name_of(kTurnPurpose, value); }
std::string_view to_string(Archetype value) { return name_of(kArchetype, value); }
std::string_view to_string(MessageKind value) { return name_of(kMessageKind, value); }

std::string to_line(const Event& event) {
  ordered_json line = {{"seq", event.seq},
                       {"time_ms", event.time_ms},
                       {"kind", name_of(kEventKind, event.kind)}};
  const auto text = [&](const char* key, const std::string& value) {
    if (!value.empty()) line[key] = value;
  };
  text("agent", event.agent);
  text("provider", event.provider);
  if (event.kind == EventKind::prompt_opened || event.kind == EventKind::prompt_changed) {
    if (event.turn) line["turn"] = event.turn;
    if (event.prompt) {
      line["prompt"] = {{"id", event.prompt->id},
                        {"kind", name_of(kPromptKind, event.prompt->kind)},
                        {"state", name_of(kPromptState, event.prompt->state)}};
    }
    return line.dump(-1, ' ', false, ordered_json::error_handler_t::replace);
  }
  text("text", event.text);
  text("ref", event.ref);
  if (event.error) line["error"] = true;
  if (event.turn) line["turn"] = event.turn;
  const auto model_json = [](const ModelInfo& model) -> ordered_json {
    return {{"model", model.model}, {"model_reported", model.model_reported},
            {"effort", model.effort}, {"effort_reported", model.effort_reported}};
  };
  if (event.model) line["model"] = model_json(*event.model);
  if (event.kind == EventKind::run_started) {
    text("parent", event.parent);
    for (const auto& [id, model] : event.models) line["models"][id] = model_json(model);
    if (!event.folders.empty()) {
      ordered_json folders = ordered_json::array();
      for (const WorkspaceFolder& folder : event.folders) {
        folders.push_back({{"name", folder.name}, {"path", folder.path}});
      }
      line["folders"] = std::move(folders);
    }
    text("workspace_file", event.workspace_file);
  }
  if (event.tokens) {
    const auto count = [](const std::optional<std::int64_t>& value) -> ordered_json {
      return value ? ordered_json(*value) : ordered_json(nullptr);
    };
    line["tokens"] = {{"input_tokens", count(event.tokens->input_tokens)},
                      {"output_tokens", count(event.tokens->output_tokens)},
                      {"final", event.tokens->final}};
  }
  if (event.report) {
    const Report& report = *event.report;
    ordered_json messages = ordered_json::array(), findings = ordered_json::array();
    for (const auto& message : report.messages) {
      messages.push_back({{"to", message.to}, {"kind", to_string(message.kind)}, {"body", message.body}});
    }
    for (const auto& finding : report.findings) {
      findings.push_back({{"task", finding.task}, {"severity", finding.blocker ? "blocker" : "note"},
                          {"body", finding.body}});
    }
    line["report"] = {{"status", name_of(kReportStatus, report.status)}, {"summary", report.summary},
                      {"report", report.report}, {"files_changed", report.files_changed},
                      {"messages", std::move(messages)}, {"verdict", name_of(kVerdict, report.verdict)},
                      {"findings", std::move(findings)}};
  }
  if (event.status) line["status"] = to_string(*event.status);
  if (event.run_status) line["run_status"] = to_string(*event.run_status);
  if (event.usage) {
    line["usage"] = {{"input_tokens", event.usage->input_tokens},
                     {"output_tokens", event.usage->output_tokens},
                     {"cost_usd", event.usage->cost_usd}};
  }
  if (event.message) {
    line["message"] = {{"id", event.message->id},
                       {"from", event.message->from},
                       {"to", event.message->to},
                       {"kind", to_string(event.message->kind)},
                       {"body", event.message->body}};
    if (!event.message->steering_id.empty()) line["message"]["steering_id"] = event.message->steering_id;
  }
  if (event.plan) {
    ordered_json tasks = ordered_json::array();
    for (const PlanTask& task : event.plan->tasks) {
      tasks.push_back({{"id", task.id},
                       {"title", task.title},
                       {"role", task.role},
                       {"provider", task.provider},
                       {"instructions", task.instructions},
                       {"depends_on", task.depends_on},
                       {"paths", task.paths},
                       {"reviews", task.reviews},
                       {"access", name_of(kAccess, task.access)}});
    }
    line["plan"] = {{"reply", event.plan->reply}, {"tasks", std::move(tasks)}};
  }
  // Broken UTF-8 becomes U+FFFD, so that this cannot throw.
  return line.dump(-1, ' ', false, ordered_json::error_handler_t::replace);
}

std::optional<Event> event_from_line(std::string_view line) {
  const json object = json::parse(line, nullptr, false);
  if (!object.is_object()) return std::nullopt;
  for (const char* key : {"seq", "time_ms", "kind"}) {
    if (!object.contains(key)) return std::nullopt;
  }
  Event event;
  const bool good = read(object, "seq", event.seq) && read(object, "time_ms", event.time_ms) &&
                    read_name(object, "kind", kEventKind, event.kind) &&
                    read(object, "agent", event.agent) &&
                    read(object, "provider", event.provider) && read(object, "text", event.text) &&
                    read(object, "ref", event.ref) && read(object, "error", event.error) &&
                    read_optional_name(object, "status", kTaskStatus, event.status) &&
                    read_optional_name(object, "run_status", kRunStatus, event.run_status) &&
                    read_optional(object, "usage", event.usage) &&
                    read_optional(object, "message", event.message) &&
                    read_optional(object, "plan", event.plan) &&
                    read(object, "turn", event.turn) &&
                    read_optional(object, "tokens", event.tokens) &&
                    read_optional(object, "report", event.report) &&
                    read_optional(object, "model", event.model);
  if (!good) return std::nullopt;
  if (event.kind == EventKind::run_started) {
    if (!read(object, "parent", event.parent)) return std::nullopt;
    if (const auto models = object.find("models"); models != object.end()) {
      if (!models->is_object()) return std::nullopt;
      for (const auto& [id, value] : models->items()) {
        ModelInfo model;
        if (!read_value(value, model)) return std::nullopt;
        event.models.emplace(id, std::move(model));
      }
    }
    if (const auto folders = object.find("folders"); folders != object.end()) {
      if (!folders->is_array()) return std::nullopt;
      for (const json& item : *folders) {
        if (!item.is_object() || !item.contains("name") || !item.contains("path")) {
          return std::nullopt;
        }
        WorkspaceFolder folder;
        if (!read_value(item["name"], folder.name) || !read_value(item["path"], folder.path)) {
          return std::nullopt;
        }
        event.folders.push_back(std::move(folder));
      }
    }
    if (!read(object, "workspace_file", event.workspace_file)) return std::nullopt;
  }
  const bool opened = event.kind == EventKind::prompt_opened;
  if (opened || event.kind == EventKind::prompt_changed) {
    const auto value = object.find("prompt");
    UserPrompt prompt;
    if (value == object.end() || !value->is_object() ||
        !value->contains("kind") || !value->contains("state") ||
        !read(*value, "id", prompt.id) || prompt.id.empty() ||
        !read_name(*value, "kind", kPromptKind, prompt.kind) ||
        !read_name(*value, "state", kPromptState, prompt.state) ||
        opened != (prompt.state == PromptState::pending) ||
        event.agent.empty() || event.provider.empty() || !event.turn) return std::nullopt;
    prompt.agent = event.agent;
    prompt.provider = event.provider;
    prompt.turn = event.turn;
    event.prompt = std::move(prompt);
    event.text.clear();
    event.ref.clear();
  }
  return event;
}

std::optional<ModelInfo> current_model(const AgentState& agent) {
  const auto provider = agent.turn_providers.find(agent.latest_turn);
  const auto model = agent.turn_models.find(agent.latest_turn);
  if (provider == agent.turn_providers.end() || provider->second != agent.provider ||
      model == agent.turn_models.end()) return {};
  return model->second;
}

std::optional<ModelInfo> current_model(const RunState& run, const AgentState& agent) {
  auto model = current_model(agent);
  const auto configured = run.configured_models.find(agent.provider);
  if (configured == run.configured_models.end()) return model;
  if (!model) return configured->second;
  if (model->model.empty()) {
    model->model = configured->second.model;
    model->model_reported = false;
  }
  if (model->effort.empty()) {
    model->effort = configured->second.effort;
    model->effort_reported = false;
  }
  return model;
}

const AgentState* RunState::agent(std::string_view agent_id) const {
  for (const AgentState& agent : agents) {
    if (agent.id == agent_id) return &agent;
  }
  return nullptr;
}

namespace {

void sum_count(std::optional<std::int64_t>& sum, std::optional<std::int64_t> count) {
  if (!count || *count < 0) return;
  const auto base = sum.value_or(0);
  sum = base + std::min(*count, std::numeric_limits<std::int64_t>::max() - base);
}

void add_attempt(TokenTotals& totals, const AgentState& agent, std::uint64_t turn, bool active) {
  const auto snapshot = agent.turn_tokens.find(turn);
  const auto legacy = agent.turn_legacy_usage.find(turn);
  if (snapshot != agent.turn_tokens.end()) {
    const auto& value = snapshot->second;
    sum_count(totals.input_tokens, value.input_tokens);
    sum_count(totals.output_tokens, value.output_tokens);
    totals.input_partial |= !value.input_tokens || !value.final ||
                            agent.provisional_input_turns.contains(turn);
    totals.output_partial |= !value.output_tokens || !value.final ||
                             agent.provisional_output_turns.contains(turn);
    totals.awaiting |= active && !value.input_tokens && !value.output_tokens;
  } else if (legacy != agent.turn_legacy_usage.end()) {
    sum_count(totals.input_tokens, legacy->second.input_tokens);
    sum_count(totals.output_tokens, legacy->second.output_tokens);
    totals.input_partial |= active;
    totals.output_partial |= active;
  } else {
    totals.input_partial = totals.output_partial = true;
    totals.awaiting |= active;
  }
}

}  // namespace

TokenTotals token_totals(const AgentState& agent, std::string_view provider) {
  TokenTotals totals;
  if (!agent.turn_providers.empty()) {
    for (const auto& [turn, actual] : agent.turn_providers) {
      if (provider.empty() || provider == actual) {
        add_attempt(totals, agent, turn, agent.turn_active && turn == agent.latest_turn);
      }
    }
  } else if (provider.empty() || provider == agent.provider) {
    for (int turn = 1; turn <= agent.turns; ++turn) {
      add_attempt(totals, agent, static_cast<std::uint64_t>(turn),
                  agent.turn_active && turn == agent.turns);
    }
    totals.awaiting |= agent.turn_active && agent.turns == 0;
  }
  if ((provider.empty() || provider == agent.provider) && agent.turn_legacy_usage.contains(0)) {
    add_attempt(totals, agent, 0, false);
  }
  return totals;
}

TokenTotals token_totals(const RunState& run, std::string_view provider) {
  TokenTotals totals;
  for (const AgentState& agent : run.agents) {
    const TokenTotals current = token_totals(agent, provider);
    sum_count(totals.input_tokens, current.input_tokens);
    sum_count(totals.output_tokens, current.output_tokens);
    totals.input_partial |= current.input_partial;
    totals.output_partial |= current.output_partial;
    totals.awaiting |= current.awaiting;
  }
  return totals;
}

// Lines of a damaged file may be missing, so nothing here relies on earlier events.
void apply(RunState& run, const Event& event) {
  switch (event.kind) {
    case EventKind::run_started: {
      run = RunState();
      run.live = true;
      run.started_ms = event.time_ms;
      run.prompt = event.text;
      run.parent = event.parent;
      run.configured_models = event.models;
      run.workspace = event.ref;
      run.folders = event.folders;
      run.workspace_file = event.workspace_file;
      AgentState& lead = run.agents.emplace_back();
      lead.id = "lead";
      lead.title = "Lead";
      lead.role = "lead";
      lead.provider = event.provider;
      lead.status_since_ms = event.time_ms;
      return;
    }
    case EventKind::run_status:
      if (event.run_status) run.status = *event.run_status;
      return;
    case EventKind::plan_ready:
      add_agents(run, event);
      return;
    case EventKind::message_sent: {
      if (!event.message) return;
      MessageState& message = run.messages.emplace_back();
      message.message = *event.message;
      message.sent_ms = event.time_ms;
      add_talk(run, message.message.from, EntryKind::message_out, event, message.message);
      return;
    }
    case EventKind::message_delivered:
      if (MessageState* message = find_message(run, event.ref)) {
        message->state = MessageState::State::delivered;
        add_talk(run, message->message.to, EntryKind::message_in, event, message->message);
      }
      return;
    case EventKind::message_dropped:
      if (MessageState* message = find_message(run, event.ref)) {
        message->state = MessageState::State::dropped;
        message->reason = event.text;
      }
      return;
    case EventKind::usage:
      if (AgentState* agent = find_agent(run, event.agent); agent && event.usage) {
        add_usage(agent->usage, *event.usage);
        const auto turn = event.turn ? event.turn : agent->latest_turn;
        add_usage(agent->turn_legacy_usage[turn], *event.usage);
        add_usage(run.usage, *event.usage);
      }
      return;
    case EventKind::steering_queued: return apply_steering(run, event, SteeringState::queued);
    case EventKind::steering_delivered: return apply_steering(run, event, SteeringState::delivered);
    case EventKind::steering_acknowledged: return apply_steering(run, event, SteeringState::acknowledged);
    case EventKind::steering_dropped: return apply_steering(run, event, SteeringState::dropped);
    case EventKind::steering_uncertain: return apply_steering(run, event, SteeringState::uncertain);
    case EventKind::steering_unacknowledged: return apply_steering(run, event, SteeringState::unacknowledged);
    case EventKind::prompt_opened:
    case EventKind::prompt_changed: {
      if (!event.prompt || event.prompt->id.empty() || event.agent.empty() ||
          event.provider.empty() || !event.turn) return;
      UserPrompt prompt = *event.prompt;
      prompt.agent = event.agent;
      prompt.provider = event.provider;
      prompt.turn = event.turn;
      const auto prior = std::ranges::find(run.prompts, prompt.id, &UserPrompt::id);
      if (event.kind == EventKind::prompt_opened) {
        if (prior == run.prompts.end() && prompt.state == PromptState::pending)
          run.prompts.push_back(std::move(prompt));
      } else if (prior != run.prompts.end() && prior->agent == prompt.agent &&
                 prior->provider == prompt.provider && prior->turn == prompt.turn &&
                 prior->kind == prompt.kind && prompt.state != PromptState::pending &&
                 (prior->state == PromptState::pending ||
                  (prior->state == PromptState::submitted && prompt.state != PromptState::submitted))) {
        prior->state = prompt.state;
        if (prompt.state != PromptState::submitted) {
          prior->text.clear();
          prior->cwd.clear();
          prior->deadline_ms = 0;
        }
      }
      if (auto* agent = find_agent(run, event.agent);
          agent && agent->turn_active && agent->latest_turn == event.turn) {
        const bool waiting = std::ranges::any_of(run.prompts, [&](const UserPrompt& open) {
          return open.agent == event.agent && open.turn == event.turn &&
                 open.kind != PromptKind::question && open.state == PromptState::pending;
        });
        if (waiting && !agent->activity_before_permission) {
          agent->activity_before_permission = std::move(agent->activity);
          agent->activity = "Waiting for your permission";
        } else if (!waiting && agent->activity_before_permission) {
          agent->activity = std::move(*agent->activity_before_permission);
          agent->activity_before_permission.reset();
        }
      }
      return;
    }
    case EventKind::run_finished:
      run.live = false;
      if (event.run_status) run.status = *event.run_status;
      run.summary = event.text;
      run.finished_ms = event.time_ms;
      return;
    default:
      if (AgentState* agent = find_agent(run, event.agent)) {
        if (agent->activity_before_permission) {
          agent->activity = std::move(*agent->activity_before_permission);
          apply_to_agent(*agent, event);
          if (agent->activity_before_permission) {
            agent->activity_before_permission = std::move(agent->activity);
            agent->activity = "Waiting for your permission";
          }
        } else {
          apply_to_agent(*agent, event);
        }
      } else if (event.kind == EventKind::notice) {
        run.notices.push_back(event.text);
      }
      return;
  }
}

}  // namespace nexus
