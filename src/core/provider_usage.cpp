#include <nexus/cli_runner.h>

#include "text_util.h"

#include <algorithm>
#include <cmath>
#include <charconv>
#include <chrono>
#include <limits>

#include <nlohmann/json.hpp>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

namespace nexus {
namespace {
using nlohmann::json;
constexpr std::string_view balance_url = "https://api.deepseek.com/user/balance";
constexpr std::size_t balance_limit = 64 * 1024;
constexpr int weekly_minutes = 10080;

const json& field(const json& obj, std::string_view key) {
  static const json absent;
  if (!obj.is_object()) return absent;
  const auto found = obj.find(key);
  return found == obj.end() ? absent : *found;
}

std::string_view text(const json& value) {
  if (const auto* string = value.get_ptr<const std::string*>()) return *string;
  return {};
}

std::optional<std::int64_t> positive_integer(const json& value, std::int64_t max) {
  if (!value.is_number_integer()) return {};
  if (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(max))
    return {};
  const auto number = value.get<std::int64_t>();
  if (number <= 0 || number > max) return {};
  return number;
}

UsageWindow window(std::string id, std::string label, const json& bucket,
                   bool fraction, std::int64_t now) {
  UsageWindow out;
  out.id = std::move(id);
  out.label = std::move(label);
  const double max = fraction ? 10.0 : 1000.0;
  const auto& percent = field(bucket, fraction ? "utilization" : "usedPercent");
  if (percent.is_number()) {
    const auto value = percent.get<double>();
    if (std::isfinite(value) && value >= 0 && value <= max)
      out.used_percent = fraction ? value * 100 : value;
  }
  // Restrict reset times to timestamps representable through year 9999.
  if (const auto reset = positive_integer(field(bucket, "resetsAt"), 253402300799))
    out.resets_ms = *reset * 1000;
  out.observed_ms = now;
  if (out.used_percent || out.resets_ms)
    out.state = out.resets_ms && *out.resets_ms <= now ? MeterState::stale : MeterState::fresh;
  return out;
}

std::string duration_label(std::int64_t minutes) {
  if (minutes == weekly_minutes) return "Weekly limit";
  if (minutes % 1440 == 0) return std::to_string(minutes / 1440) + "d limit";
  if (minutes % 60 == 0) return std::to_string(minutes / 60) + "h limit";
  return std::to_string(minutes) + "m limit";
}

bool decimal(std::string_view value) {
  if (value.starts_with("-")) value.remove_prefix(1);
  const auto digits = [](std::string_view part) {
    return !part.empty() && std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; });
  };
  const auto point = value.find('.');
  return digits(value.substr(0, point)) &&
         (point == std::string_view::npos || digits(value.substr(point + 1)));
}

class InternetHandle {
 public:
  explicit InternetHandle(HINTERNET value) : value(value) {}
  ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
  InternetHandle(const InternetHandle&) = delete;
  InternetHandle& operator=(const InternetHandle&) = delete;
  HINTERNET value;
};

struct HttpOperation {
  HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE cancelled = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD status = 0;
  DWORD bytes = 0;

  ~HttpOperation() {
    if (ready) CloseHandle(ready);
    if (closed) CloseHandle(closed);
    if (cancelled) CloseHandle(cancelled);
  }

  static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD status, void*, DWORD size) {
    if (context == 0) return;
    auto& operation = *reinterpret_cast<HttpOperation*>(context);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
      SetEvent(operation.closed);
      return;
    }
    operation.status = status;
    operation.bytes = size;
    SetEvent(operation.ready);
  }
};
}

std::vector<UsageWindow> parse_claude_windows(std::string_view line, std::int64_t now) {
  const auto root = json::parse(line, nullptr, false);
  if (field(root, "type") != "rate_limit_event") return {};
  const auto& info = field(root, "rate_limit_info");
  std::vector<UsageWindow> windows;
  for (const auto* id : {"five_hour", "seven_day"}) {
    const std::string label = std::string_view(id) == "five_hour" ? "5-hour limit" : "Weekly limit";
    const auto& unified = field(field(info, "unifiedWindows"), id);
    auto value = window(id, label, unified, true, now);
    if (field(info, "rateLimitType") == id) {
      const auto fallback = window(id, label, info, true, now);
      if (!value.used_percent) value.used_percent = fallback.used_percent;
      if (!value.resets_ms) value.resets_ms = fallback.resets_ms;
      if (value.used_percent || value.resets_ms)
        value.state = value.resets_ms && *value.resets_ms <= now ? MeterState::stale : MeterState::fresh;
    }
    if (value.state != MeterState::unavailable) windows.push_back(std::move(value));
  }
  return windows;
}

namespace {

const json& codex_bucket(const json& payload) {
  const auto& grouped = field(field(payload, "rateLimitsByLimitId"), "codex");
  const auto& flat = field(payload, "rateLimits");
  if (grouped.is_object()) return grouped;
  const auto& id = field(flat, "limitId");
  static const json absent;
  return id.is_null() || id == "codex" ? flat : absent;
}

std::vector<UsageWindow> codex_windows(const json& codex, std::int64_t now, bool& unreadable) {
  std::optional<UsageWindow> weekly, short_window;
  auto short_minutes = std::int64_t{weekly_minutes};
  for (const auto* slot : {"primary", "secondary"}) {
    const auto& bucket = field(codex, slot);
    const auto duration = positive_integer(field(bucket, "windowDurationMins"), weekly_minutes);
    if (!duration) { unreadable |= !bucket.is_null(); continue; }
    auto value = window(std::to_string(*duration) + "m", duration_label(*duration), bucket, false, now);
    if (value.state == MeterState::unavailable) { unreadable = true; continue; }
    if (*duration == weekly_minutes) {
      if (!weekly) weekly = std::move(value);
    } else if (*duration < short_minutes) {
      short_window = std::move(value);
      short_minutes = *duration;
    }
  }
  std::vector<UsageWindow> windows;
  if (short_window) windows.push_back(std::move(*short_window));
  if (weekly) windows.push_back(std::move(*weekly));
  return windows;
}

}  // namespace

std::vector<UsageWindow> parse_codex_windows(std::string_view line, std::int64_t now) {
  const auto root = json::parse(line, nullptr, false);
  bool unreadable = false;
  return codex_windows(codex_bucket(field(root, field(root, "method") == "account/rateLimits/updated"
                                             ? "params" : "result")), now, unreadable);
}

AccountReply parse_codex_account(std::string_view line, std::int64_t now) {
  const auto root = json::parse(line, nullptr, false);
  const auto& error = field(root, "error");
  if (error.is_object()) {
    std::string message(text(field(error, "message")));
    for (char& ch : message) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (message.find("authentication required") != message.npos)
      return {{}, true, "Sign in to Codex with ChatGPT to see usage"};
    if (field(error, "code") == -32601 || message.find("unknown variant") != message.npos)
      return {{}, true, "This Codex version does not report usage"};
    return {{}, false, "Codex could not read usage"};
  }
  const auto& bucket = codex_bucket(field(root, "result"));
  bool unreadable = false;
  auto windows = codex_windows(bucket, now, unreadable);
  if (!windows.empty()) return {std::move(windows), !unreadable, {}};
  if (bucket.contains("primary") && bucket["primary"].is_null() &&
      bucket.contains("secondary") && bucket["secondary"].is_null())
    return {{}, true, "No usage limits reported for this account"};
  return {{}, false, "Codex sent usage in an unknown format"};
}

namespace {

// "2027-01-01T23:02:27Z", also with a fraction or an offset.
std::optional<std::int64_t> parse_rfc3339(std::string_view text) {
  const auto digits = [&](std::size_t at, std::size_t count) -> std::optional<int> {
    int value = 0;
    if (at + count > text.size()) return {};
    const auto [end, error] = std::from_chars(text.data() + at, text.data() + at + count, value);
    if (error != std::errc{} || end != text.data() + at + count || value < 0) return {};
    return value;
  };
  const auto year = digits(0, 4), month = digits(5, 2), day = digits(8, 2), hour = digits(11, 2),
             minute = digits(14, 2), second = digits(17, 2);
  if (!year || !month || !day || !hour || !minute || !second || text[4] != '-' || text[7] != '-' ||
      (text[10] != 'T' && text[10] != 't') || text[13] != ':' || text[16] != ':' ||
      *hour > 23 || *minute > 59 || *second > 60) return {};
  const std::chrono::year_month_day date{std::chrono::year(*year),
                                         std::chrono::month(static_cast<unsigned>(*month)),
                                         std::chrono::day(static_cast<unsigned>(*day))};
  if (!date.ok()) return {};
  std::size_t at = 19;
  if (at < text.size() && text[at] == '.') {
    at = text.find_first_not_of("0123456789", at + 1);
    if (at == text.npos) return {};
  }
  std::int64_t offset = 0;
  const auto zone = text.substr(std::min(at, text.size()));
  if (zone.size() == 6 && (zone[0] == '+' || zone[0] == '-') && zone[3] == ':') {
    const auto hours = digits(at + 1, 2), minutes = digits(at + 4, 2);
    if (!hours || !minutes) return {};
    offset = (*hours * 60 + *minutes) * (zone[0] == '-' ? -60 : 60);
  } else if (zone != "Z" && zone != "z") {
    return {};
  }
  const std::int64_t days = std::chrono::sys_days(date).time_since_epoch().count();
  return ((days * 24 + *hour) * 60 + *minute) * 60'000 + (*second - offset) * 1000;
}

}  // namespace

AccountReply parse_antigravity_account(std::string_view output, std::int64_t now) {
  const auto start = output.find('{');
  const auto root = json::parse(start == output.npos ? std::string_view{} : output.substr(start),
                                nullptr, false);
  const AccountReply unknown{{}, false, "Antigravity sent usage in an unknown format"};
  if (!root.is_object()) return unknown;
  if (field(root, "status") != "SUCCESS") {
    std::string message = root.dump(-1, ' ', false, json::error_handler_t::replace);
    for (char& ch : message) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    for (const auto* part : {"authentication required", "not logged in", "not signed in",
                             "unauthenticated", "sign in", "log in"})
      if (message.find(part) != message.npos)
        return {{}, true, "Sign in to Gemini to see usage: run agy in a terminal"};
    return {{}, false, "Antigravity could not read usage"};
  }
  const auto& groups = field(field(field(root, "command"), "data"), "groups");
  if (!groups.is_array()) return unknown;
  // Other groups count models of other vendors, which Nexus does not start.
  const json* gemini = nullptr;
  for (const auto& group : groups) {
    std::string name(text(field(group, "name")));
    for (char& ch : name) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (name.find("gemini") != name.npos && !gemini) gemini = &group;
  }
  if (!gemini) return {{}, true, "No usage limits reported for this account"};
  const auto& buckets = field(*gemini, "buckets");
  if (!buckets.is_array()) return unknown;
  std::optional<UsageWindow> short_window, weekly;
  bool unreadable = false;
  for (const auto& bucket : buckets) {
    std::string kind = std::string(text(field(bucket, "window"))) + " " +
                       std::string(text(field(bucket, "id")));
    for (char& ch : kind) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    const bool week = kind.find("week") != kind.npos;
    const bool hours = !week && (kind.find("5h") != kind.npos || kind.find("five") != kind.npos ||
                                 kind.find("5-h") != kind.npos || kind.find("5_h") != kind.npos);
    const auto& remaining = field(bucket, "remaining_fraction");
    if ((!week && !hours) || !remaining.is_number()) { unreadable = true; continue; }
    const auto left = remaining.get<double>();
    if (!std::isfinite(left) || left < 0 || left > 1) { unreadable = true; continue; }
    UsageWindow value;
    value.id = week ? "10080m" : "300m";
    value.label = usage_window_label(value.id);
    value.used_percent = (1 - left) * 100;
    value.resets_ms = parse_rfc3339(text(field(bucket, "reset_time")));
    value.observed_ms = now;
    value.state = value.resets_ms && *value.resets_ms <= now ? MeterState::stale : MeterState::fresh;
    auto& slot = week ? weekly : short_window;
    if (!slot || *value.used_percent > *slot->used_percent) slot = std::move(value);
  }
  AccountReply reply;
  if (short_window) reply.windows.push_back(std::move(*short_window));
  if (weekly) reply.windows.push_back(std::move(*weekly));
  if (reply.windows.empty())
    return unreadable ? unknown : AccountReply{{}, true, "No usage limits reported for this account"};
  reply.complete = !unreadable;
  return reply;
}

std::string usage_window_label(std::string_view id) {
  if (id == "five_hour") return "5-hour limit";
  if (id == "seven_day") return "Weekly limit";
  if (!id.ends_with('m')) return {};
  id.remove_suffix(1);
  if (id.empty() || id.front() == '0') return {};
  int duration = 0;
  const auto [end, error] = std::from_chars(id.data(), id.data() + id.size(), duration);
  if (error != std::errc{} || end != id.data() + id.size() || duration < 1 ||
      duration > weekly_minutes) return {};
  return duration_label(duration);
}

bool is_weekly_window(std::string_view id) { return id == "seven_day" || id == "10080m"; }

bool usage_stale(const UsageWindow& window, std::int64_t now) {
  return window.state == MeterState::stale || window.observed_ms < now - usage_fresh_ms ||
         (window.resets_ms && *window.resets_ms <= now);
}

bool supersedes(const UsageWindow& incoming, const std::optional<UsageWindow>& prior) {
  if (!prior) return true;
  if (incoming.observed_ms < prior->observed_ms) return false;
  return incoming.used_percent || !prior->used_percent || incoming.id != prior->id ||
         !incoming.resets_ms || !prior->resets_ms ||
         std::abs(*incoming.resets_ms - *prior->resets_ms) > 60'000;
}

bool merge_partial(std::optional<UsageWindow>& known, UsageWindow incoming) {
  if (!supersedes(incoming, known)) return true;
  bool matched = true;
  if (known && known->id == incoming.id && known->resets_ms && !incoming.resets_ms) {
    matched = *known->resets_ms > incoming.observed_ms && known->used_percent &&
              incoming.used_percent && *incoming.used_percent >= *known->used_percent;
    if (matched) incoming.resets_ms = known->resets_ms;
  }
  known = std::move(incoming);
  return matched;
}

std::optional<AccountTelemetry> parse_deepseek_balance(std::string_view body, std::int64_t now) {
  if (body.size() > balance_limit) return {};
  const auto root = json::parse(body, nullptr, false);
  const auto& available = field(root, "is_available");
  const auto& balances = field(root, "balance_infos");
  if (!available.is_boolean() || !balances.is_array()) return {};
  AccountTelemetry out;
  out.provider = "deepseek";
  out.full_snapshot = true;
  out.balance_available = available.get<bool>();
  out.balance_state = MeterState::fresh;
  out.balance_observed_ms = now;
  if (!*out.balance_available) out.note = "Balance insufficient for API calls";
  for (const auto& entry : balances) {
    const auto currency = text(field(entry, "currency"));
    const auto total = text(field(entry, "total_balance"));
    if ((currency == "USD" || currency == "CNY") && decimal(total))
      out.balances.push_back({std::string(currency), std::string(total)});
  }
  return out;
}

bool official_deepseek_origin(std::string_view url) {
  // Match the complete authority before any path, query or fragment.
  const auto insensitive_match = [](std::string_view left, std::string_view right) {
    return std::ranges::equal(left, right, [](char a, char b) {
      return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
    });
  };
  const auto separator = url.find("://");
  if (separator == std::string_view::npos ||
      !insensitive_match(url.substr(0, separator), "https")) return false;
  url.remove_prefix(separator + 3);
  const auto authority = url.substr(0, url.find_first_of("/?#"));
  return insensitive_match(authority, "api.deepseek.com") ||
         insensitive_match(authority, "api.deepseek.com:443");
}

HttpReply deepseek_http_get(std::string_view url, std::string_view bearer, std::stop_token stop) {
  using namespace std::chrono;
  if (url != balance_url || bearer.empty() ||
      std::ranges::any_of(bearer, [](unsigned char ch) { return ch <= 32 || ch >= 127; }))
    return {};
  const auto until = steady_clock::now() + seconds(10);
  InternetHandle session(WinHttpOpen(L"Nexus/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                      nullptr, nullptr, WINHTTP_FLAG_ASYNC));
  if (!session.value) return {};
  InternetHandle connection(WinHttpConnect(session.value, L"api.deepseek.com",
                                              INTERNET_DEFAULT_HTTPS_PORT, 0));
  if (!connection.value) return {};

  HttpOperation operation;
  auto context = reinterpret_cast<DWORD_PTR>(&operation);
  if (!operation.ready || !operation.closed || !operation.cancelled || stop.stop_requested()) return {};
  char buffer[8192];
  const std::wstring authorization = L"Authorization: Bearer " + wide_from_utf8(bearer);
  const std::stop_callback cancel(stop, [&] { SetEvent(operation.cancelled); });
  InternetHandle request(WinHttpOpenRequest(connection.value, L"GET", L"/user/balance",
                                             nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE));
  if (!request.value) return {};
  DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)) ||
      !WinHttpSetOption(request.value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)))
    return {};
  if (WinHttpSetStatusCallback(request.value, HttpOperation::notify,
                               WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                               0) == WINHTTP_INVALID_STATUS_CALLBACK) return {};
  struct CloseRequest {
    InternetHandle& request;
    HANDLE closed;
    ~CloseRequest() {
      WinHttpCloseHandle(request.value);
      request.value = nullptr;
      // The final callback releases the context and pending read buffer.
      WaitForSingleObject(closed, INFINITE);
    }
  } close{request, operation.closed};
  const auto wait = [&](BOOL started, DWORD expected) {
    if (!started && GetLastError() != ERROR_IO_PENDING) return false;
    const auto remaining = ceil<milliseconds>(until - steady_clock::now()).count();
    if (remaining <= 0) return false;
    const HANDLE events[]{operation.cancelled, operation.ready};
    return WaitForMultipleObjects(2, events, FALSE, static_cast<DWORD>(remaining)) ==
               WAIT_OBJECT_0 + 1 && operation.status == expected;
  };
  if (!wait(WinHttpSendRequest(request.value, authorization.c_str(),
                               static_cast<DWORD>(authorization.size()), nullptr, 0, 0, context),
            WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) ||
      !wait(WinHttpReceiveResponse(request.value, nullptr), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE))
    return {};
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           nullptr, &status, &size, nullptr)) return {};
  HttpReply result{static_cast<int>(status), {}};
  if (status != 200) return result;
  do {
    if (!wait(WinHttpReadData(request.value, buffer, sizeof(buffer), nullptr),
              WINHTTP_CALLBACK_STATUS_READ_COMPLETE) ||
        operation.bytes > balance_limit - result.body.size()) return {};
    result.body.append(buffer, operation.bytes);
  } while (operation.bytes != 0);
  return result;
}

}
