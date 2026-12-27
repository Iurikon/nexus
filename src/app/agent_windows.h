#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <nexus/config.h>
#include <nexus/events.h>

namespace nexus { struct ProviderRefresh; }

namespace nexus::app {

enum class ProviderMark { unassigned, claude, codex, gemini, deepseek, other };

// UTF-8 of the glyph in the marks font; empty for other and unassigned.
std::string_view provider_mark_glyph(ProviderMark);

struct ProviderIdentity {
  ProviderMark mark = ProviderMark::other;
  std::uint32_t colour = 0;
  std::string label;
  std::string accessible_name;
  std::string model;
};

ProviderIdentity provider_identity(const Config&, std::string_view provider_id);
std::string provider_work_text(const RunState&, std::string_view provider);
std::string local_time(std::int64_t ms, const char* format = "%Y-%m-%d %H:%M");
std::string refresh_text(const ProviderRefresh&, const Config&, std::string_view clock);
std::string usage_reset_text(const UsageWindow&, std::int64_t now_ms);
struct UsageMeterView {
  std::string title, value, reset, freshness;
  std::optional<float> fraction;
  bool over_limit = false;
  bool stale = false;
};
struct AccountView {
  std::string heading;
  std::vector<UsageMeterView> meters;
  std::vector<std::string> balances;
  std::string freshness;
  std::vector<std::string> messages;
};
AccountView account_view(const ProviderConfig&, bool available, const AccountTelemetry*, std::int64_t now_ms);

struct ModelText { std::string model, effort; };
ModelText model_text(const std::optional<ModelInfo>&);
std::optional<ModelInfo> turn_model(const AgentState&, std::uint64_t turn);

std::string agent_tokens_text(const AgentState&);
std::string provider_tokens_text(const RunState&, std::string_view provider);
bool select_activity_view(std::string_view agent, const RunState&, std::string& selected);
std::string_view steering_state_text(SteeringState);
const SteeringEntry* steering_for_entry(const RunState&, std::string_view agent,
                                        const TranscriptEntry&);

struct OutputEntry {
  std::size_t agent_index = 0;
  std::size_t entry_index = 0;
  const AgentState* agent = nullptr;
  const TranscriptEntry* entry = nullptr;
};

// The pointers remain valid only until the run is updated.
// Order is by sequence, with legacy rows first in time, agent and transcript order.
// An empty id includes all agents.
std::vector<OutputEntry> output_feed(const RunState&, std::string_view agent_id = {});
std::string output_empty_text(const RunState&, std::string_view agent_id = {});

struct SubagentRow {
  std::size_t agent_index = 0;
  const AgentState* agent = nullptr;
  std::int64_t elapsed_ms = 0;
};

struct SubagentCounts {
  int active = 0;
  int done = 0;
  int failed = 0;
  int cancelled = 0;
  int skipped = 0;
};

struct SubagentsView {
  std::vector<SubagentRow> active;
  SubagentCounts counts;
  std::string empty_text;
};

SubagentsView running_subagents(const RunState&, std::int64_t now_ms);
std::string subagent_detail(const AgentState&);
}
