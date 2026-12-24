#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <nexus/config.h>
#include <nexus/events.h>

namespace nexus::app {

enum class ProviderMark { unassigned, claude, codex, deepseek, other };

struct ProviderIdentity {
  ProviderMark mark = ProviderMark::other;
  std::uint32_t colour = 0;
  std::string label;
  std::string accessible_name;
  std::string model;
};

ProviderIdentity provider_identity(const Config&, std::string_view provider_id);
std::string provider_work_text(const RunState&, std::string_view provider);
std::string usage_reset_text(const UsageWindow&, std::int64_t now_ms);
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
