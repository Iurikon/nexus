#pragma once
#include <cstdint>
#include <optional>
#include <string>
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
};

}
