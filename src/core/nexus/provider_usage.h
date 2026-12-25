#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

struct TokenSnapshot {
  std::optional<std::int64_t> input_tokens, output_tokens;
  bool final = false;
};

enum class MeterState { unavailable, fresh, stale };

struct UsageWindow {
  std::string id, label;
  std::optional<double> used_percent;
  std::optional<std::int64_t> resets_ms;
  std::int64_t observed_ms = 0;
  MeterState state = MeterState::unavailable;
};

struct BalanceAmount { std::string currency, total; };

struct AccountSlotTimes {
  std::int64_t reset_lost_ms = 0, answered_ms = 0, cleared_ms = 0;
};

struct AccountTelemetry {
  std::string provider;
  std::optional<UsageWindow> short_window, weekly_window;
  std::vector<BalanceAmount> balances;
  std::optional<bool> balance_available;
  MeterState balance_state = MeterState::unavailable;
  std::int64_t balance_observed_ms = 0;
  std::string note;
  bool full_snapshot = false;
  bool probe_failed = false;
  std::string problem;
  std::int64_t read_ms = 0;
  AccountSlotTimes short_times, weekly_times;
  std::int64_t balance_cleared_ms = 0;
};

inline constexpr std::int64_t usage_fresh_ms = 300'000;
bool usage_stale(const UsageWindow&, std::int64_t now_ms);
std::string usage_window_label(std::string_view id);
bool is_weekly_window(std::string_view id);
bool supersedes(const UsageWindow&, const std::optional<UsageWindow>&);
bool merge_partial(std::optional<UsageWindow>&, UsageWindow);

}
