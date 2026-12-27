#include <app/agent_windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <tuple>

#include <nexus/cli_runner.h>
#include <nexus/session.h>

namespace nexus::app {
namespace {

struct Brand {
  std::string_view id, label;
  ProviderMark mark;
  std::uint32_t colour;
};

constexpr std::array brands{
    Brand{"claude", "Claude", ProviderMark::claude, 0xF08A5D},
    Brand{"codex", "Codex", ProviderMark::codex, 0xE8E8E8},
    Brand{"gemini", "Gemini", ProviderMark::gemini, 0xB18CFF},
    Brand{"deepseek", "DeepSeek", ProviderMark::deepseek, 0x4D7CFE},
};
constexpr std::array<std::uint32_t, 3> other_colours{0x7BD88F, 0xFF9EC4, 0xB0B8C8};

const Brand* brand_for(std::string_view id) {
  const auto found = std::ranges::find(brands, id, &Brand::id);
  return found == brands.end() ? nullptr : &*found;
}

std::string tokens_text(const TokenTotals& totals) {
  if (!totals.input_tokens && !totals.output_tokens) {
    return totals.awaiting ? "Updates on completion" : "Unavailable";
  }
  const auto count = [](const std::optional<std::int64_t>& value) {
    return value ? std::to_string(*value) : "\xE2\x80\x94";
  };
  return count(totals.input_tokens) + " in, " + count(totals.output_tokens) + " out" +
         ((totals.input_partial || totals.output_partial) ? " (Partial)" : "") +
         (totals.awaiting ? " · Updates on completion" : "");
}

bool meter_stale(MeterState state, std::int64_t observed_ms, std::int64_t now_ms) {
  return state == MeterState::stale ||
         (observed_ms > 0 && now_ms > observed_ms && now_ms - observed_ms > usage_fresh_ms);
}

std::string meter_freshness(std::int64_t observed_ms, bool stale) {
  const std::string observed = observed_ms > 0 ? local_time(observed_ms) : "";
  if (stale) return observed.empty() ? "Stale" : "Stale · " + observed;
  return observed.empty() ? "" : "Updated " + observed;
}

UsageMeterView meter_view(const std::optional<UsageWindow>& window, std::string_view fallback,
                          std::int64_t now_ms, bool read_failed) {
  UsageMeterView view;
  if (!window) {
    view.title = std::string(fallback) + " usage unavailable";
    return view;
  }
  view.title = window->label;
  view.stale = read_failed || usage_stale(*window, now_ms);
  view.reset = usage_reset_text(*window, now_ms);
  view.freshness = meter_freshness(window->observed_ms, view.stale);
  if (window->used_percent) {
    const double percent = *window->used_percent;
    char value[32];
    std::snprintf(value, sizeof value, "%.1f%% used", percent);
    view.value = value;
    view.fraction = static_cast<float>(std::clamp(percent / 100, 0.0, 1.0));
    view.over_limit = percent >= 100;
  } else {
    view.value = "Usage unavailable";
  }
  return view;
}

}

std::string_view provider_mark_glyph(ProviderMark mark) {
  switch (mark) {
    case ProviderMark::claude: return "\xEE\x80\x81";
    case ProviderMark::codex: return "\xEE\x80\x82";
    case ProviderMark::deepseek: return "\xEE\x80\x83";
    case ProviderMark::gemini: return "\xEE\x80\x84";
    case ProviderMark::other:
    case ProviderMark::unassigned: return {};
  }
  return {};
}

ProviderIdentity provider_identity(const Config& config, std::string_view id) {
  if (id.empty()) {
    return {ProviderMark::unassigned, other_colours.back(), "Unassigned", "Provider not assigned yet", {}};
  }
  const Brand* brand = brand_for(id);
  ProviderIdentity identity;
  identity.mark = brand ? brand->mark : ProviderMark::other;
  identity.colour = brand ? brand->colour : other_colours.back();
  identity.label = brand ? brand->label : id;

  std::size_t other_index = 0;
  for (const ProviderConfig& provider : config.providers) {
    if (provider.id == id) {
      if (!brand) identity.colour = other_colours[other_index % other_colours.size()];
      if (!provider.label.empty()) identity.label = provider.label;
      identity.model = provider.model;
      break;
    }
    if (!brand_for(provider.id)) ++other_index;
  }

  identity.accessible_name = "Provider: " + identity.label;
  if (!brand) identity.accessible_name += " (other provider)";
  else if (identity.label != brand->label) identity.accessible_name += " (" + std::string(brand->label) + ")";
  return identity;
}

std::vector<OutputEntry> output_feed(const RunState& run, std::string_view agent_id) {
  std::vector<OutputEntry> feed;
  for (std::size_t i = 0; i < run.agents.size(); ++i) {
    const AgentState& agent = run.agents[i];
    if (!agent_id.empty() && agent.id != agent_id) continue;
    for (std::size_t j = 0; j < agent.transcript.size(); ++j) {
      feed.push_back({i, j, &agent, &agent.transcript[j]});
    }
  }
  std::ranges::sort(feed, {}, [](const OutputEntry& row) {
    return std::tuple(row.entry->seq, row.entry->time_ms, row.agent_index, row.entry_index);
  });
  return feed;
}

std::string provider_work_text(const RunState& run, std::string_view provider) {
  if (!run.live || run.viewing_history || provider.empty()) return {};
  return std::ranges::any_of(run.agents, [provider](const AgentState& agent) {
    return agent.provider == provider && agent.turn_active;
  }) ? "Working" : "";
}

std::string local_time(std::int64_t ms, const char* format) {
  const auto seconds = static_cast<std::time_t>(ms / 1000);
  std::tm local{};
#ifdef _WIN32
  if (localtime_s(&local, &seconds) != 0) return "";
#else
  if (!localtime_r(&seconds, &local)) return "";
#endif
  char text[32];
  if (!std::strftime(text, sizeof text, format, &local)) return "";
  return text;
}

std::string refresh_text(const ProviderRefresh& refresh, const Config& config, std::string_view clock) {
  if (refresh.running) return "Refreshing...";
  if (!refresh.finished_ms) return {};
  const auto labels = [&](const std::vector<std::string>& providers) {
    std::string text;
    for (const auto& id : providers) {
      if (!text.empty()) text += ", ";
      text += provider_identity(config, id).label;
    }
    return text;
  };
  std::string text = "Checked " + std::string(clock) + ".";
  if (!refresh.ready.empty())
    text += " " + labels(refresh.ready) + (refresh.ready.size() == 1 ? " is" : " are") + " ready now.";
  if (!refresh.lost.empty())
    text += " " + labels(refresh.lost) + (refresh.lost.size() == 1 ? " is" : " are") + " not available any more.";
  if (!refresh.failed.empty()) text += " Could not read the usage of " + labels(refresh.failed) + ".";
  return text;
}

std::string usage_reset_text(const UsageWindow& window, std::int64_t now_ms) {
  if (!window.resets_ms) return "Reset unavailable";
  if (*window.resets_ms <= now_ms) return "Awaiting reset update";
  const auto remaining = static_cast<std::uint64_t>(*window.resets_ms) -
                         static_cast<std::uint64_t>(now_ms);
  const auto seconds = remaining / 1000 + (remaining % 1000 != 0);
  char text[64];
  std::snprintf(text, sizeof text, "Resets in %lluh %02um %02us",
                static_cast<unsigned long long>(seconds / 3600),
                static_cast<unsigned>(seconds / 60 % 60), static_cast<unsigned>(seconds % 60));
  return text;
}

AccountView account_view(const ProviderConfig& provider, bool available, const AccountTelemetry* account,
                         std::int64_t now_ms) {
  AccountView view;
  if (!provider.enabled) return view;
  const AccountMeter meter = account_meter(provider);
  if (meter == AccountMeter::none) {
    view.messages.emplace_back("Account usage is not available for this provider");
    return view;
  }
  if (meter == AccountMeter::deepseek_balance) {
    view.heading = "Remaining balance";
    if (account) {
      for (const BalanceAmount& balance : account->balances) {
        view.balances.push_back(balance.currency + " " + balance.total);
      }
      if (!view.balances.empty()) {
        view.freshness = meter_freshness(account->balance_observed_ms,
            account->probe_failed || meter_stale(account->balance_state, account->balance_observed_ms, now_ms));
      }
    }
    if (view.balances.empty()) view.messages.emplace_back("Unavailable");
    if (account && !account->note.empty()) view.messages.push_back(account->note);
  } else {
    view.heading = "Account usage";
    if (account && (account->short_window || account->weekly_window)) {
      // Google AI plans may have a weekly limit only.
      if (account->short_window || meter != AccountMeter::antigravity_limits)
        view.meters.push_back(meter_view(account->short_window, "Short-window", now_ms, account->probe_failed));
      view.meters.push_back(meter_view(account->weekly_window, "Weekly", now_ms, account->probe_failed));
    } else if (!account || account->problem.empty()) {
      view.messages.emplace_back(reads_usage(meter) ? "Reading usage..."
          : available ? "Updates when Claude reports usage" : "Unavailable");
    }
  }
  if (account && !account->problem.empty()) view.messages.push_back(account->problem);
  return view;
}

ModelText model_text(const std::optional<ModelInfo>& info) {
  if (!info) return {"Unknown", "Unknown"};
  const auto field = [](const std::string& value, bool reported) {
    if (value.empty()) return std::string("Provider default");
    return reported ? value : value + " (configured)";
  };
  return {field(info->model, info->model_reported), field(info->effort, info->effort_reported)};
}

std::optional<ModelInfo> turn_model(const AgentState& agent, std::uint64_t turn) {
  const auto found = agent.turn_models.find(turn);
  if (found == agent.turn_models.end()) return std::nullopt;
  return found->second;
}

std::string agent_tokens_text(const AgentState& agent) {
  return tokens_text(token_totals(agent));
}

std::string provider_tokens_text(const RunState& run, std::string_view provider) {
  return tokens_text(token_totals(run, provider));
}

bool select_activity_view(std::string_view agent, const RunState& run, std::string& selected) {
  if (agent.empty() || !run.agent(agent)) return false;
  selected = agent;
  return true;
}

std::string_view steering_state_text(SteeringState state) {
  switch (state) {
    case SteeringState::queued: return "Queued";
    case SteeringState::delivered: return "Delivered";
    case SteeringState::acknowledged: return "Acknowledged";
    case SteeringState::dropped: return "Dropped";
    case SteeringState::uncertain: return "Delivery uncertain";
    case SteeringState::unacknowledged: return "Unacknowledged";
  }
  return {};
}

const SteeringEntry* steering_for_entry(const RunState& run, std::string_view agent,
                                        const TranscriptEntry& entry) {
  if (agent != "lead" || entry.kind != EntryKind::notice || entry.ref.empty()) return nullptr;
  const auto steering = std::ranges::find(run.steering, entry.ref, &SteeringEntry::id);
  return steering == run.steering.end() ? nullptr : &*steering;
}

std::string output_empty_text(const RunState& run, std::string_view agent_id) {
  if (!agent_id.empty()) {
    const AgentState* agent = run.agent(agent_id);
    if (!agent) return "This agent is no longer in the run.";
    if (!agent->transcript.empty()) return {};
    return agent->status == TaskStatus::pending ? "Waiting for its turn." : "No output from this agent yet.";
  }
  if (std::ranges::any_of(run.agents, [](const AgentState& agent) { return !agent.transcript.empty(); })) {
    return {};
  }
  if (run.status == RunStatus::idle) return "Start a run to see its output.";
  if (run.status == RunStatus::planning) return "Waiting for the lead's output.";
  return "No output yet.";
}

SubagentsView running_subagents(const RunState& run, std::int64_t now_ms) {
  SubagentsView view;
  for (std::size_t i = 0; i < run.agents.size(); ++i) {
    const AgentState& agent = run.agents[i];
    if (agent.id == "lead") continue;
    switch (agent.status) {
      case TaskStatus::pending:
      case TaskStatus::running:
      case TaskStatus::waiting:
        view.active.push_back({i, &agent, now_ms > agent.status_since_ms ? now_ms - agent.status_since_ms : 0});
        ++view.counts.active;
        break;
      case TaskStatus::done: ++view.counts.done; break;
      case TaskStatus::failed: ++view.counts.failed; break;
      case TaskStatus::cancelled: ++view.counts.cancelled; break;
      case TaskStatus::skipped: ++view.counts.skipped; break;
    }
  }
  if (view.active.empty()) {
    if (run.status == RunStatus::idle) view.empty_text = "Start a run to see its subagents.";
    else if (run.status == RunStatus::planning) view.empty_text = "Waiting for the lead to plan.";
    else view.empty_text = "No active subagents.";
  }
  return view;
}

std::string subagent_detail(const AgentState& agent) {
  if (agent.status == TaskStatus::pending) return "Queued";
  std::string_view detail;
  const char* fallback = "";
  if (agent.status == TaskStatus::running) {
    detail = agent.activity;
    fallback = "Starting";
  } else if (agent.status == TaskStatus::waiting) {
    detail = agent.summary;
    fallback = "Waiting for a reply";
  }
  const std::size_t start = detail.find_first_not_of(" \t\r\n");
  if (start == std::string_view::npos) return fallback;
  detail.remove_prefix(start);
  return std::string(detail.substr(0, detail.find_first_of("\r\n")));
}
}
