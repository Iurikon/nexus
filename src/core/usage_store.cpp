#include <nexus/usage_store.h>
#include <nexus/cli_runner.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace nexus {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

AccountMeter meter_for(const Config& config, std::string_view id) {
  auto provider = std::ranges::find(config.providers, id, &ProviderConfig::id);
  return provider == config.providers.end() ? AccountMeter::none : account_meter(*provider);
}

bool accepts(AccountMeter meter, std::string_view id) {
  if (meter == AccountMeter::claude_limits) return id == "five_hour" || id == "seven_day";
  return (meter == AccountMeter::codex_limits || meter == AccountMeter::antigravity_limits) &&
         id.ends_with('m') && !usage_window_label(id).empty();
}

const json& field(const json& value, std::string_view name) {
  static const json missing;
  if (!value.is_object()) return missing;
  auto found = value.find(name);
  return found == value.end() ? missing : *found;
}

std::string string_field(const json& value, std::string_view name) {
  const auto& member = field(value, name);
  return member.is_string() ? member.get<std::string>() : std::string();
}

std::optional<std::int64_t> time_field(const json& value, const char* name, std::int64_t max) {
  const auto& member = field(value, name);
  if (!member.is_number_integer() ||
      (member.is_number_unsigned() && member.get<std::uint64_t>() > static_cast<std::uint64_t>(max)))
    return {};
  auto time = member.get<std::int64_t>();
  return time > 0 && time <= max ? std::optional(time) : std::nullopt;
}

bool valid_percent(double percent) {
  return std::isfinite(percent) && percent >= 0 && percent <= 1000;
}

constexpr std::int64_t last_reset_ms = 253402300799999;
constexpr std::size_t file_limit = 64 * 1024;
}

std::vector<AccountTelemetry> load_account_usage(const HostEnv& host, const Config& config,
                                                 std::int64_t now) {
  if (host.local_app_data.empty() || now <= 0) return {};
  std::ifstream file(data_dir(host) / "account-usage.json", std::ios::binary);
  if (!file) return {};
  std::string bytes(file_limit + 1, '\0');
  file.read(bytes.data(), bytes.size());
  bytes.resize(static_cast<std::size_t>(file.gcount()));
  if (bytes.size() > file_limit || file.bad()) return {};
  const auto root = json::parse(bytes, nullptr, false);
  const auto& schema = field(root, "schema");
  if (!schema.is_number_integer() || schema != 1) return {};
  const auto& accounts = field(root, "accounts");
  if (!accounts.is_array()) return {};
  std::vector<AccountTelemetry> result;
  for (const auto& saved : accounts) {
    AccountTelemetry item;
    item.provider = string_field(saved, "provider");
    const auto meter = meter_for(config, item.provider);
    const auto& windows = field(saved, "windows");
    if (!windows.is_array()) continue;
    for (const auto& window : windows) {
      auto id = string_field(window, "id");
      auto observed = time_field(window, "observed_ms", now);
      if (!accepts(meter, id) || !observed || now - *observed > 604'800'000) continue;
      auto& slot = is_weekly_window(id) ? item.weekly_window : item.short_window;
      if (slot) continue;
      std::optional<double> percent;
      const auto& value = field(window, "used_percent");
      if (value.is_number() && valid_percent(value.get<double>())) percent = value.get<double>();
      const auto reset = time_field(window, "resets_ms", last_reset_ms);
      if (percent || reset)
        slot = UsageWindow{id, usage_window_label(id), percent, reset, *observed, MeterState::stale};
    }
    if ((item.short_window || item.weekly_window) &&
        std::ranges::find(result, item.provider, &AccountTelemetry::provider) == result.end())
      result.push_back(std::move(item));
  }
  return result;
}

bool save_account_usage(const HostEnv& host, const Config& config,
                        const std::vector<AccountTelemetry>& items) {
  if (host.local_app_data.empty()) return false;
  auto accounts = json::array();
  for (const auto& item : items) {
    auto windows = json::array();
    const auto meter = meter_for(config, item.provider);
    for (const auto* slot : {&item.short_window, &item.weekly_window}) {
      if (!*slot || !accepts(meter, (*slot)->id) || (*slot)->observed_ms <= 0) continue;
      const auto& window = **slot;
      json value{{"id", window.id}, {"observed_ms", window.observed_ms}};
      if (window.used_percent && valid_percent(*window.used_percent))
        value["used_percent"] = *window.used_percent;
      if (window.resets_ms && *window.resets_ms > 0 && *window.resets_ms <= last_reset_ms)
        value["resets_ms"] = *window.resets_ms;
      if (value.size() > 2) windows.push_back(std::move(value));
    }
    if (!windows.empty()) accounts.push_back({{"provider", item.provider}, {"windows", windows}});
  }
  auto bytes = json{{"schema", 1}, {"accounts", accounts}}.dump(-1, ' ', false,
                                                              json::error_handler_t::replace);
  if (bytes.size() > file_limit) return false;
  const auto folder = data_dir(host);
  const auto target = folder / "account-usage.json";
  std::error_code error;
  fs::create_directories(folder, error);
  if (error) return false;
  wchar_t temporary[MAX_PATH];
  if (!GetTempFileNameW(folder.c_str(), L"nua", 0, temporary)) return false;
  std::ofstream out(fs::path(temporary), std::ios::binary);
  out.write(bytes.data(), bytes.size());
  out.close();
  if (out && MoveFileExW(temporary, target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return true;
  DeleteFileW(temporary);
  return false;
}

}
