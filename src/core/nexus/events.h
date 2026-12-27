#pragma once
#include <cstdint>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include <nexus/plan.h>
#include <nexus/provider_usage.h>
#include <nexus/workspace.h>

namespace nexus {

enum class TaskStatus { pending, running, waiting, done, failed, cancelled, skipped };
enum class RunStatus { idle, planning, running, summarizing, done, failed, cancelled };
enum class TurnPurpose { plan, work, continue_, reply, fix, review, repair, summary, steer };
enum class Archetype { designer, tester, implementer, reviewer, artist, lead };

Archetype archetype_for(std::string_view role);
std::string_view to_string(TaskStatus);
std::string_view to_string(RunStatus);
std::string_view to_string(TurnPurpose);   // continue_ gives "continue"
std::string_view to_string(Archetype);
std::string_view to_string(MessageKind);

struct Usage {
  std::int64_t input_tokens = 0;           // cached tokens included
  std::int64_t output_tokens = 0;
  double cost_usd = 0;                     // 0 when unknown
};

struct Message {
  std::string id;                          // "m1", "m2", ... within the run
  std::string from, to;                    // "lead" or a task id
  MessageKind kind = MessageKind::info;
  std::string body;
  std::string steering_id;
};

enum class PromptKind { command, file_change, question, read };
enum class PromptAction { approve_once, deny, answer };
enum class PromptState {
  pending, submitted, approved, denied, answered, timed_out, cancelled, withdrawn,
  uncertain, interrupted
};

struct UserPrompt {
  std::string id, agent, provider, text, cwd;
  std::uint64_t turn = 0;
  PromptKind kind = PromptKind::question;
  PromptState state = PromptState::pending;
  std::int64_t deadline_ms = 0;
};

struct ModelInfo {
  std::string model, effort;
  bool model_reported = false, effort_reported = false;
};

enum class EventKind {
  run_started, run_status, plan_ready, task_status, turn_started, turn_finished,
  session, text, tool_started, tool_finished, message_sent, message_delivered,
  message_dropped, usage, notice, run_finished,
  steering_queued, steering_delivered, steering_acknowledged, steering_dropped,
  steering_uncertain, steering_unacknowledged, agent_report, text_delta, tokens,
  prompt_opened, prompt_changed, model
};

enum class SteeringState { queued, delivered, acknowledged, dropped, uncertain, unacknowledged };

struct SteeringEntry {
  std::string id, body, provider, detail;
  SteeringState state = SteeringState::queued;
  std::uint64_t turn = 0;
};

struct AgentReport {
  std::uint64_t turn = 0;
  std::string provider;
  Report report;
};

struct Event {
  std::int64_t seq = 0;                    // 1, 2, 3 ... within the run
  std::int64_t time_ms = 0;                // Unix time
  EventKind kind = EventKind::notice;
  std::string agent, provider, text, ref;
  bool error = false;
  std::optional<TaskStatus> status;
  std::optional<RunStatus> run_status;
  std::optional<Usage> usage;
  std::optional<Message> message;
  std::optional<Plan> plan;
  std::uint64_t turn = 0;
  std::optional<TokenSnapshot> tokens;
  std::optional<Report> report;
  std::optional<UserPrompt> prompt;
  std::optional<ModelInfo> model;
  std::string parent;
  std::map<std::string, ModelInfo> models;
  std::vector<WorkspaceFolder> folders;
  std::string workspace_file;
};

std::string to_line(const Event&);                       // one JSON object, no newline
std::optional<Event> event_from_line(std::string_view);  // nullopt if not an event

enum class EntryKind { text, tool, message_in, message_out, notice, error };
struct TranscriptEntry {
  std::int64_t time_ms = 0;
  EntryKind kind = EntryKind::text;
  std::string text;
  std::string ref;                         // tool call id or message id
  std::string detail;                      // result of a tool
  bool finished = true;                    // false while a tool runs
  bool error = false;
  std::int64_t seq = 0;
  std::uint64_t turn = 0;
};

struct AgentState {
  std::string id, title, role, provider, session;
  TaskStatus status = TaskStatus::pending;
  std::int64_t status_since_ms = 0;
  std::int64_t last_talk_ms = 0;           // 0: never
  bool turn_active = false;
  int turns = 0;
  std::string activity;                    // what it is doing now, "" if nothing
  std::optional<std::string> activity_before_permission;
  std::string summary;                     // text of its last task_status
  Usage usage;
  std::vector<TranscriptEntry> transcript;
  std::vector<AgentReport> reports;
  std::map<std::uint64_t, TokenSnapshot> turn_tokens;
  std::map<std::uint64_t, ModelInfo> turn_models;
  std::map<std::uint64_t, std::string> turn_providers;
  std::map<std::uint64_t, Usage> turn_legacy_usage;
  std::set<std::uint64_t> provisional_input_turns, provisional_output_turns;
  std::uint64_t latest_turn = 0;
  // A legacy start has no wire id, so replay assigns one within this agent.
  std::uint64_t legacy_turns = 0;
};

struct MessageState {
  Message message;
  std::int64_t sent_ms = 0;
  enum class State { sent, delivered, dropped } state = State::sent;
  std::string reason;                      // why it was dropped
};

struct RunState {
  RunStatus status = RunStatus::idle;
  std::int64_t started_ms = 0, finished_ms = 0;
  std::string prompt, workspace, summary;
  Plan plan;
  std::vector<AgentState> agents;          // lead first, then plan order
  std::vector<MessageState> messages;
  std::vector<std::string> notices;        // notices that belong to no agent
  Usage usage;                             // sum over agents

  std::vector<SteeringEntry> steering;
  std::vector<UserPrompt> prompts;
  bool live = false, viewing_history = false;

  std::string id, parent;
  std::map<std::string, ModelInfo> configured_models;
  std::vector<WorkspaceFolder> folders;
  std::string workspace_file;

  const AgentState* agent(std::string_view id) const;   // nullptr if unknown
};

struct TokenTotals {
  std::optional<std::int64_t> input_tokens, output_tokens;
  bool input_partial = false, output_partial = false, awaiting = false;
};

std::optional<ModelInfo> current_model(const AgentState&);
std::optional<ModelInfo> current_model(const RunState&, const AgentState&);

TokenTotals token_totals(const AgentState&, std::string_view provider = {});
TokenTotals token_totals(const RunState&, std::string_view provider = {});

void apply(RunState&, const Event&);       // run_started resets the state first
}
