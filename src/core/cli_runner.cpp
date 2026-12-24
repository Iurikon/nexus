#include <nexus/cli_runner.h>

#include "text_util.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace nexus {
bool official_deepseek_origin(std::string_view url);
HttpReply deepseek_http_get(std::string_view url, std::string_view bearer, std::stop_token);
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;
using Environment = std::map<std::string, std::string>;

std::string ascii_lower(std::string_view text) {
  std::string lower(text);
  for (char& ch : lower)
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  return lower;
}

std::string_view variable(const HostEnv& host, std::string_view name) {
  for (const auto& [key, value] : host.vars)
    if (equal_ignoring_case(key, name)) return value;
  return {};
}

const ProviderConfig* provider_for(const Config& config, std::string_view id) {
  const auto it = std::ranges::find(config.providers, id, &ProviderConfig::id);
  return it == config.providers.end() ? nullptr : &*it;
}

bool uses_claude_login(const ProviderConfig& provider) {
  return provider.kind == CliKind::claude && provider.id == "claude" &&
         provider.base_url.empty() && provider.api_key_env.empty();
}

bool safe_config_folder(std::string_view id) {
  constexpr std::string_view allowed =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";
  if (id.empty() || id.ends_with('.') || id.find_first_not_of(allowed) != id.npos) return false;
  const auto stem = ascii_lower(id.substr(0, id.find('.')));
  return stem != "con" && stem != "prn" && stem != "aux" && stem != "nul" &&
         !(stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
           stem.back() >= '0' && stem.back() <= '9');
}

bool is_file(const fs::path& path) {
  std::error_code error;
  return fs::is_regular_file(path, error);
}

fs::path find_in_path(const HostEnv& host, std::string_view executable) {
  std::string_view path = variable(host, "PATH");
  while (!path.empty()) {
    const auto separator = path.find(';');
    auto part = trim(path.substr(0, separator));
    if (part.size() >= 2 && part.front() == '"' && part.back() == '"')
      part = part.substr(1, part.size() - 2);
    if (!part.empty()) {
      auto candidate = path_from_utf8(part) / executable;
      if (is_file(candidate)) return candidate;
    }
    if (separator == path.npos) break;
    path.remove_prefix(separator + 1);
  }
  return {};
}

// Normalize decimal components so comparisons also work when a component
// exceeds a machine integer's range.
std::vector<std::string_view> version_parts(std::string_view version) {
  std::vector<std::string_view> parts;
  for (;;) {
    const auto dot = version.find('.');
    auto part = version.substr(0, dot);
    if (part.empty() || part.find_first_not_of("0123456789") != part.npos) return {};
    part.remove_prefix(std::min(part.find_first_not_of('0'), part.size() - 1));
    parts.push_back(part);
    if (dot == version.npos) return parts;
    version.remove_prefix(dot + 1);
  }
}

bool newer_version(std::string_view candidate, std::string_view previous) {
  const auto left = version_parts(candidate);
  if (left.empty()) return false;
  const auto right = version_parts(previous);
  return std::lexicographical_compare(right.begin(), right.end(), left.begin(), left.end(),
                                      [](std::string_view a, std::string_view b) {
    return a.size() == b.size() ? a < b : a.size() < b.size();
  });
}

fs::path find_extension(const HostEnv& host, CliKind kind) {
  if (host.home.empty()) return {};
  const std::string_view prefix = kind == CliKind::claude ? "anthropic.claude-code-" :
                                                           "openai.chatgpt-";
  constexpr std::string_view suffix = "-win32-x64";
  const fs::path executable = kind == CliKind::claude ? "resources/native-binary/claude.exe" :
                                                       "bin/windows-x86_64/codex.exe";
  fs::path best;
  std::string best_version;
  std::error_code error;
  for (fs::directory_iterator it(host.home / ".vscode" / "extensions", error), end;
       !error && it != end; it.increment(error)) {
    const auto name = path_to_utf8(it->path().filename());
    if (!name.starts_with(prefix) || !name.ends_with(suffix) ||
        name.size() <= prefix.size() + suffix.size()) continue;
    const auto version = std::string_view(name).substr(
        prefix.size(), name.size() - prefix.size() - suffix.size());
    if (!newer_version(version, best_version)) continue;
    auto candidate = it->path() / executable;
    if (is_file(candidate)) {
      best = std::move(candidate);
      best_version = version;
    }
  }
  return best;
}

fs::path find_local_codex(const HostEnv& host) {
  if (host.local_app_data.empty()) return {};
  fs::path best;
  auto newest = fs::file_time_type::min();
  std::error_code error;
  const auto bin = host.local_app_data / "OpenAI" / "Codex" / "bin";
  for (fs::directory_iterator it(bin, error), end; !error && it != end; it.increment(error)) {
    auto candidate = it->path() / "codex.exe";
    if (!is_file(candidate)) continue;
    std::error_code time_error;
    const auto modified = fs::last_write_time(candidate, time_error);
    if (!time_error && (best.empty() || modified > newest ||
                        (modified == newest && candidate < best))) {
      best = std::move(candidate);
      newest = modified;
    }
  }
  return best;
}

struct ResolvedProvider {
  ProviderStatus status;
  std::optional<Secret> key;
};

ResolvedProvider resolve_provider(const ProviderConfig& config, const HostEnv& host) {
  ResolvedProvider resolved;
  auto& status = resolved.status;
  status.id = config.id;
  status.label = config.label;
  if (!config.enabled) {
    status.reason = "Disabled in settings";
    return resolved;
  }
  const bool claude = config.kind == CliKind::claude;
  if (claude && !uses_claude_login(config)) {
    if (config.base_url.empty()) status.reason = "No service address: set base_url in config.json";
    else if (config.api_key_env.empty())
      status.reason = "No key variable: set api_key_env in the settings";
    else if (!safe_config_folder(config.id)) status.reason = "Invalid Claude provider id";
  } else if (!claude && (!config.base_url.empty() || !config.api_key_env.empty())) {
    status.reason = "Codex providers cannot use base_url or api_key_env";
  }
  if (!status.reason.empty()) return resolved;

  if (!config.exe.empty()) {
    auto candidate = path_from_utf8(config.exe);
    if (!equal_ignoring_case(path_to_utf8(candidate.extension()), ".exe")) {
      status.reason = "Only .exe files can be started";
      return resolved;
    }
    if (!is_file(candidate)) {
      status.reason = "Executable not found: " + config.exe;
      return resolved;
    }
    status.exe = std::move(candidate);
  } else {
    status.exe = find_in_path(host, claude ? "claude.exe" : "codex.exe");
    if (status.exe.empty()) status.exe = find_extension(host, config.kind);
    if (!claude && status.exe.empty()) status.exe = find_local_codex(host);
    if (status.exe.empty()) {
      status.reason = claude ? "Claude CLI not found" : "Codex CLI not found";
      return resolved;
    }
  }
  if (!config.api_key_env.empty()) {
    resolved.key = find_secret(host, config.api_key_env);
    if (!resolved.key) {
      status.reason = "No API key: set " + config.api_key_env;
      return resolved;
    }
    status.key_source = resolved.key->source;
  }
  status.available = true;
  return resolved;
}

Environment make_environment(const Config& config, const ProviderConfig* provider,
                             const HostEnv& host, const std::optional<Secret>& key) {
  const auto is_key = [&](std::string_view name) {
    return std::ranges::any_of(config.providers, [&](const ProviderConfig& other) {
      return !other.api_key_env.empty() && equal_ignoring_case(name, other.api_key_env);
    });
  };
  Environment env;
  for (const auto& [name, value] : host.vars) {
    const auto lower = ascii_lower(name);
    if (lower.starts_with("anthropic_") || lower.starts_with("claude_") ||
        lower.starts_with("codex_") || lower == "claudecode" ||
        lower == "openai_api_key" || is_key(name)) continue;
    env.emplace(name, value);
  }
  if (!provider) return env;
  const auto retain = [&](std::string_view name) {
    const auto value = variable(host, name);
    if (!value.empty() && !is_key(name)) env.emplace(name, value);
  };
  if (provider->kind == CliKind::codex) {
    retain("CODEX_HOME");
    return env;
  }
  if (!safe_config_folder(provider->id)) return env;
  retain("CLAUDE_CODE_GIT_BASH_PATH");
  if (uses_claude_login(*provider)) {
    retain("CLAUDE_CONFIG_DIR");
    retain("CLAUDE_CODE_OAUTH_TOKEN");
    return env;
  }
  env["CLAUDE_CONFIG_DIR"] = path_to_utf8(data_dir(host) / "providers" / provider->id);
  if (!provider->base_url.empty()) env["ANTHROPIC_BASE_URL"] = provider->base_url;
  if (key) env["ANTHROPIC_AUTH_TOKEN"] = key->value;
  if (!provider->model.empty())
    for (const char* name : {"ANTHROPIC_MODEL", "ANTHROPIC_DEFAULT_OPUS_MODEL",
                             "ANTHROPIC_DEFAULT_SONNET_MODEL", "ANTHROPIC_DEFAULT_HAIKU_MODEL",
                             "CLAUDE_CODE_SUBAGENT_MODEL"})
      env[name] = provider->model;
  return env;
}

void sort_secrets(std::vector<std::string>& secrets) {
  std::erase_if(secrets, [](const auto& secret) { return secret.size() < 8; });
  std::ranges::sort(secrets, std::greater<>(), &std::string::size);
}

std::string redact_sorted(std::string text, const std::vector<std::string>& secrets) {
  if (secrets.empty()) return text;
  std::string out;
  std::size_t cursor = 0;
  for (;;) {
    std::size_t first = text.npos;
    std::size_t length = 0;
    for (const auto& secret : secrets) {
      const auto match = text.find(secret, cursor);
      if (match < first) {
        first = match;
        length = secret.size();
      }
    }
    if (first == text.npos) break;
    out.append(text, cursor, first - cursor);
    out += "[redacted]";
    cursor = first + length;
  }
  if (cursor == 0) return text;
  out.append(text, cursor);
  return out;
}

std::vector<std::string> configured_secrets(const Config& config, const HostEnv& host,
                                             const ProviderConfig* selected = nullptr,
                                             const std::optional<Secret>& selected_key = {}) {
  std::vector<std::string> secrets;
  for (const auto& provider : config.providers) {
    if (provider.api_key_env.empty()) continue;
    const auto key = &provider == selected && selected_key ? selected_key :
                                                            find_secret(host, provider.api_key_env);
    if (key) secrets.push_back(key->value);
  }
  sort_secrets(secrets);
  return secrets;
}

}  // namespace

std::optional<Secret> find_secret(const HostEnv& host, std::string_view name) {
  if (name.empty()) return std::nullopt;
  if (const auto value = variable(host, name); !value.empty())
    return Secret{std::string(value), "process"};
  if (host.registry) {
    if (auto value = host.registry(EnvScope::user, name); value && !value->empty())
      return Secret{std::move(*value), "user"};
    if (auto value = host.registry(EnvScope::machine, name); value && !value->empty())
      return Secret{std::move(*value), "machine"};
  }
  return std::nullopt;
}

std::string redact(std::string text, const std::vector<std::string>& secrets) {
  if (secrets.empty()) return text;
  auto sorted = secrets;
  sort_secrets(sorted);
  return redact_sorted(std::move(text), sorted);
}

std::vector<ProviderStatus> discover_providers(const Config& config, const HostEnv& host) {
  std::vector<ProviderStatus> statuses;
  statuses.reserve(config.providers.size());
  for (const auto& provider : config.providers) {
    auto status = resolve_provider(provider, host).status;
    if (!status.reason.empty())
      status.reason = redact_sorted(std::move(status.reason), configured_secrets(config, host));
    statuses.push_back(std::move(status));
  }
  return statuses;
}

std::map<std::string, std::string> child_environment(const Config& config, std::string_view id,
                                                     const HostEnv& host) {
  const auto* provider = provider_for(config, id);
  return make_environment(config, provider, host,
                          provider ? find_secret(host, provider->api_key_env) : std::nullopt);
}

std::vector<std::string> cli_arguments(const Config& config, const TurnRequest& request,
                                       const fs::path& schema_file) {
  const auto* provider = provider_for(config, request.provider);
  if (!provider) return {};
  const bool write = request.access == Access::write;
  const bool claude = provider->kind == CliKind::claude;
  std::vector<std::string> args;
  if (claude) {
    args = {"-p", "--output-format", "stream-json", "--verbose", "--strict-mcp-config",
            "--permission-prompts", "none", "--permission-mode", write ? "acceptEdits" : "dontAsk",
            "--tools", write ? "Read,Glob,Grep,Edit,Write" : "Read,Glob,Grep"};
    if (write && config.allow_shell) {
      args.back() += ",Bash";
      args.insert(args.end(), {"--allowedTools", "Bash"});
    }
    args.insert(args.end(), {"--json-schema", request.schema});
  } else {
    args = {"exec", "--json", "--skip-git-repo-check", "-s",
            write ? "workspace-write" : "read-only", "-C", path_to_utf8(request.workspace),
            "--disable", "multi_agent_v2", "--disable", "apps"};
    if (request.session.empty()) args.push_back("--no-subagents");
  }
  if (!provider->model.empty()) args.insert(args.end(), {claude ? "--model" : "-m", provider->model});
  if (!provider->effort.empty()) args.insert(args.end(), {"--effort", provider->effort});
  if (!claude) args.insert(args.end(), {"--output-schema", path_to_utf8(schema_file)});
  if (!request.session.empty())
    args.insert(args.end(), {claude ? "--resume" : "resume", request.session});
  if (!claude) args.push_back("-");
  return args;
}

namespace {

const json& field(const json& object, std::string_view name) {
  static const json missing;
  const auto it = object.find(name);
  return it == object.end() ? missing : *it;
}

std::string_view string_value(const json& value) {
  const auto* text = value.get_ptr<const std::string*>();
  return text ? std::string_view(*text) : std::string_view{};
}

std::string_view string_field(const json& object, std::string_view name) {
  return string_value(field(object, name));
}

bool flag(const json& object, std::string_view name) {
  const auto& value = field(object, name);
  return value.is_boolean() && value.get<bool>();
}

std::int64_t token_count(const json& object, std::string_view name) {
  constexpr auto max_tokens = std::numeric_limits<std::int64_t>::max();
  const auto& value = field(object, name);
  if (value.is_number_unsigned())
    return static_cast<std::int64_t>(std::min<std::uint64_t>(value.get<std::uint64_t>(), max_tokens));
  if (value.is_number_integer()) return std::max<std::int64_t>(0, value.get<std::int64_t>());
  return 0;
}

using Count = std::optional<std::int64_t>;

Count counter(const json& object, std::string_view name) {
  const auto& value = field(object, name);
  if (!value.is_number_integer()) return {};
  if (value.is_number_unsigned()) {
    if (value.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
      return {};
  }
  const auto count = value.get<std::int64_t>();
  return count < 0 ? Count{} : Count{count};
}

Count add_counts(Count left, Count right) {
  if (!left || !right || *right > std::numeric_limits<std::int64_t>::max() - *left) return {};
  return *left + *right;
}

TokenSnapshot wire_tokens(const json& usage, CliKind kind) {
  TokenSnapshot tokens{counter(usage, "input_tokens"), counter(usage, "output_tokens")};
  if (kind == CliKind::claude) {
    for (const auto* key : {"cache_creation_input_tokens", "cache_read_input_tokens"})
      if (usage.contains(key)) tokens.input_tokens = add_counts(tokens.input_tokens, counter(usage, key));
  }
  return tokens;
}

TurnEvent event_with_text(TurnEventKind kind, std::string_view text, std::string_view ref = {}) {
  TurnEvent event;
  event.kind = kind;
  event.text = text;
  event.ref = ref;
  return event;
}

TurnEvent finished(TurnOutcome outcome, std::string_view reason = {}) {
  auto event = event_with_text(TurnEventKind::finished, reason);
  event.outcome = outcome;
  return event;
}

TurnEvent answer(std::string result) {
  auto event = finished(TurnOutcome::ok);
  event.result = std::move(result);
  return event;
}

TurnEvent token_event(TokenSnapshot tokens) {
  TurnEvent event;
  event.kind = TurnEventKind::tokens;
  event.tokens = std::move(tokens);
  return event;
}

bool same_counts(const TokenSnapshot& a, const TokenSnapshot& b) {
  return a.input_tokens == b.input_tokens && a.output_tokens == b.output_tokens;
}

// Keep a possible key prefix private across stream event boundaries. The full
// canonical message is independently redacted when it arrives.
std::string safe_delta(std::string& pending, std::string_view delta,
                       const std::vector<std::string>& secrets) {
  pending.append(delta);
  pending = redact_sorted(std::move(pending), secrets);
  std::size_t hold = 0;
  for (const auto& secret : secrets) {
    for (auto size = std::min(pending.size(), secret.size() - 1); size > hold; --size) {
      if (pending.ends_with(std::string_view(secret).substr(0, size))) {
        hold = size;
        break;
      }
    }
  }
  auto emit = pending.substr(0, pending.size() - hold);
  pending.erase(0, emit.size());
  return emit;
}

TurnEvent usage_event(const json& line, CliKind kind) {
  TurnEvent event;
  event.kind = TurnEventKind::usage;
  const auto& usage = field(line, "usage");
  event.usage.input_tokens = token_count(usage, "input_tokens");
  event.usage.output_tokens = token_count(usage, "output_tokens");
  if (kind == CliKind::claude) {
    for (const char* key : {"cache_creation_input_tokens", "cache_read_input_tokens"}) {
      const auto remaining = std::numeric_limits<std::int64_t>::max() - event.usage.input_tokens;
      event.usage.input_tokens += std::min(token_count(usage, key), remaining);
    }
    const auto& cost = field(line, "total_cost_usd");
    if (cost.is_number()) event.usage.cost_usd = cost.get<double>();
  }
  return event;
}

std::string label(std::string_view verb, std::string_view detail) {
  auto text = std::string(verb);
  const auto line = first_line(detail);
  if (!line.empty()) {
    text += ' ';
    text += line;
  }
  return cut_text(std::move(text), 160);
}

std::string claude_tool_label(std::string_view name, const json& input) {
  for (const char* key : {"file_path", "path", "pattern", "command"}) {
    const auto value = string_field(input, key);
    if (!value.empty()) return label(name, value);
  }
  return label(name, {});
}

std::string claude_tool_result(const json& content) {
  if (!content.is_array()) return std::string(string_value(content));
  std::string text;
  for (const auto& block : content) {
    if (string_field(block, "type") != "text") continue;
    const auto part = string_field(block, "text");
    if (part.empty()) continue;
    if (!text.empty()) text += '\n';
    text += part;
  }
  return text;
}

std::string codex_tool_label(std::string_view type, const json& item) {
  if (type == "command_execution") return label("Shell", string_field(item, "command"));
  if (type == "mcp_tool_call") return label("Tool", string_field(item, "tool"));
  if (type == "web_search") return label("Search", string_field(item, "query"));
  if (type != "file_change") return {};
  const auto& changes = field(item, "changes");
  if (!changes.is_array() || changes.empty()) return "Edit";
  std::string detail(first_line(string_field(changes.front(), "path")));
  if (changes.size() > 1) detail += " +" + std::to_string(changes.size() - 1) + " more";
  return label("Edit", detail);
}

std::string codex_error(std::string_view message) {
  const auto parsed = json::parse(message, nullptr, false);
  const auto inner = string_field(field(parsed, "error"), "message");
  return std::string(inner.empty() ? message : inner);
}

TurnOutcome codex_error_outcome(std::string_view message) {
  const auto lower = ascii_lower(message);
  if (lower.find("usage limit") != lower.npos || lower.find("rate limit") != lower.npos ||
      lower.find("429") != lower.npos) return TurnOutcome::limited;
  if (lower.find("401") != lower.npos || lower.find("not logged in") != lower.npos ||
      lower.find("unauthorized") != lower.npos) return TurnOutcome::unavailable;
  return TurnOutcome::failed;
}

void redact_json_strings(json& value, const std::vector<std::string>& secrets) {
  if (auto* text = value.get_ptr<std::string*>()) {
    *text = redact_sorted(std::move(*text), secrets);
  } else if (value.is_array() || value.is_object()) {
    for (auto& child : value) redact_json_strings(child, secrets);
  }
}

class Parser {
 public:
  explicit Parser(CliKind kind, bool live = false) : kind_(kind), live_(live) {}
  std::vector<TurnEvent> feed(std::string_view line, const std::vector<std::string>& secrets = {});
  TurnEvent finish(const ProcessExit& exit);

 private:
  CliKind kind_;
  bool live_;
  std::set<std::string, std::less<>> tools_;
  std::set<std::string, std::less<>> completed_tools_;
  bool claude_limited_ = false;
  bool codex_completed_ = false;
  std::optional<json> claude_result_;
  std::optional<std::string> codex_answer_;
  std::string codex_failure_, codex_last_error_;
  struct ClaudeBlock {
    std::string pending;
    std::string streamed;
    std::string tool_input;
    json tool;
    bool text = false;
    bool canonical = false;
  };
  struct ClaudeMessage {
    std::map<std::int64_t, ClaudeBlock> blocks;
    json usage = json::object();
    std::set<std::string, std::less<>> canonical_texts;
  };
  std::map<std::string, ClaudeMessage, std::less<>> messages_;
  std::string current_message_;
  TokenSnapshot provisional_;
  bool token_final_ = false;

  std::vector<TurnEvent> claude(const json& line, const std::vector<std::string>& secrets);
  void claude_stream(const json&, const std::vector<std::string>&, std::vector<TurnEvent>&);
  void claude_usage(ClaudeMessage&, const json&, std::vector<TurnEvent>&);
  void claude_tool(const json&, const json&, std::vector<TurnEvent>&);
  std::vector<TurnEvent> codex(const json& line, std::string_view raw);
};

void Parser::claude_tool(const json& block, const json& input, std::vector<TurnEvent>& events) {
  const auto name = string_field(block, "name");
  const auto id = string_field(block, "id");
  if (name.empty() || name == "StructuredOutput" || id.empty() || !tools_.emplace(id).second) return;
  events.push_back(event_with_text(TurnEventKind::tool_started, claude_tool_label(name, input), id));
}

void Parser::claude_usage(ClaudeMessage& message, const json& usage,
                          std::vector<TurnEvent>& events) {
  if (token_final_) return;
  if (usage.is_object()) {
    for (const auto* key : {"input_tokens", "cache_creation_input_tokens",
                            "cache_read_input_tokens", "output_tokens"}) {
      if (!usage.contains(key)) continue;
      const auto previous = counter(message.usage, key);
      const auto next = counter(usage, key);
      if (previous && (!next || *next < *previous)) continue;
      message.usage[key] = usage[key];
    }
  }
  TokenSnapshot total{0, 0};
  for (const auto& [id, message_state] : messages_) {
    const auto tokens = wire_tokens(message_state.usage, kind_);
    total.input_tokens = add_counts(total.input_tokens, tokens.input_tokens);
    total.output_tokens = add_counts(total.output_tokens, tokens.output_tokens);
  }
  if (!same_counts(total, provisional_)) {
    provisional_ = total;
    events.push_back(token_event(total));
  }
}

void Parser::claude_stream(const json& event, const std::vector<std::string>& secrets,
                           std::vector<TurnEvent>& events) {
  const auto type = string_field(event, "type");
  if (type == "message_start") {
    const auto& message = field(event, "message");
    current_message_ = string_field(message, "id");
    if (!current_message_.empty())
      claude_usage(messages_[current_message_], field(message, "usage"), events);
    return;
  }
  if (current_message_.empty()) return;
  auto& message = messages_[current_message_];
  if (type == "message_delta") {
    claude_usage(message, field(event, "usage"), events);
    return;
  }
  const auto index = counter(event, "index");
  if (!index) return;
  auto& block = message.blocks[*index];
  if (block.canonical) return;
  std::string_view delta;
  if (type == "content_block_start") {
    const auto& content = field(event, "content_block");
    block.text = string_field(content, "type") == "text";
    if (block.text) delta = string_field(content, "text");
    if (string_field(content, "type") == "tool_use") block.tool = content;
  } else if (type == "content_block_delta") {
    const auto& change = field(event, "delta");
    if (block.text && string_field(change, "type") == "text_delta") delta = string_field(change, "text");
    if (block.tool.is_object() && string_field(change, "type") == "input_json_delta" &&
        block.tool_input.size() < 64 * 1024) block.tool_input += string_field(change, "partial_json");
  } else if (type == "content_block_stop" && block.tool.is_object()) {
    auto input = block.tool_input.empty() ? field(block.tool, "input") :
                 json::parse(block.tool_input, nullptr, false);
    redact_json_strings(input, secrets);
    claude_tool(block.tool, input, events);
    block.tool_input.clear();
    block.tool = nullptr;
  }
  auto safe = safe_delta(block.pending, delta, secrets);
  if (!safe.empty()) {
    constexpr std::size_t match_bytes = 4096;
    if (block.streamed.size() < match_bytes)
      block.streamed.append(safe, 0, match_bytes - block.streamed.size());
    events.push_back(event_with_text(TurnEventKind::text_delta, safe,
                                     current_message_ + ":" + std::to_string(*index)));
  }
}

std::vector<TurnEvent> Parser::claude(const json& line, const std::vector<std::string>& secrets) {
  std::vector<TurnEvent> events;
  if (!field(line, "parent_tool_use_id").is_null()) return events;
  const auto type = string_field(line, "type");
  if (type == "system" && string_field(line, "subtype") == "init") {
    const auto session = string_field(line, "session_id");
    if (!session.empty()) events.push_back(event_with_text(TurnEventKind::session, {}, session));
  } else if (type == "rate_limit_event") {
    claude_limited_ |= string_field(field(line, "rate_limit_info"), "status") == "rejected";
  } else if (live_ && type == "stream_event") {
    claude_stream(field(line, "event"), secrets, events);
  } else if (type == "result" && field(line, "is_error").is_boolean()) {
    if (live_ && !token_final_) {
      auto tokens = field(line, "usage").is_object() ? wire_tokens(line["usage"], kind_) : provisional_;
      tokens.final = !flag(line, "is_error") && string_field(line, "subtype") != "error_during_execution";
      events.push_back(token_event(tokens));
      token_final_ = true;
    }
    events.push_back(usage_event(line, kind_));
    claude_result_ = line;
  } else if (type == "assistant" || type == "user") {
    const auto& message = field(line, "message");
    const auto message_id = string_field(message, "id");
    auto* state = live_ && type == "assistant" && !message_id.empty()
                      ? &messages_[std::string(message_id)] : nullptr;
    if (state) claude_usage(*state, field(message, "usage"), events);
    const auto& content = field(message, "content");
    if (!content.is_array()) return events;
    for (std::size_t index = 0; index < content.size(); ++index) {
      const auto& block = content[index];
      const auto block_type = string_field(block, "type");
      if (type == "assistant" && block_type == "text") {
        const auto text = string_field(block, "text");
        auto ref_index = static_cast<std::int64_t>(index);
        if (state) {
          if (content.size() == 1) {
            // Claude also sends envelopes containing a single block of a
            // multi-block message. Reattach it to its original streamed index.
            const auto match = std::ranges::find_if(state->blocks, [&](const auto& entry) {
              const auto& candidate = entry.second;
              return candidate.text && !candidate.canonical && !candidate.streamed.empty() &&
                     text.starts_with(candidate.streamed);
            });
            if (match != state->blocks.end()) {
              ref_index = match->first;
            } else {
              if (state->canonical_texts.contains(text)) continue;
              while (state->blocks.contains(ref_index) &&
                     (state->blocks[ref_index].canonical || !state->blocks[ref_index].text))
                ++ref_index;
            }
          }
          auto& block_state = state->blocks[ref_index];
          if (block_state.canonical) continue;
          block_state.canonical = true;
          block_state.pending.clear();
          block_state.streamed.clear();
          state->canonical_texts.emplace(text);
        }
        if (!text.empty())
          events.push_back(event_with_text(TurnEventKind::text, text,
              state ? std::string(message_id) + ":" + std::to_string(ref_index) : std::string{}));
      } else if (type == "assistant" && block_type == "tool_use") {
        claude_tool(block, field(block, "input"), events);
      } else if (type == "user" && block_type == "tool_result") {
        const auto id = string_field(block, "tool_use_id");
        if (!tools_.contains(id) || !completed_tools_.emplace(id).second) continue;
        auto event = event_with_text(TurnEventKind::tool_finished,
                                     claude_tool_result(field(block, "content")), id);
        event.error = flag(block, "is_error");
        events.push_back(std::move(event));
      }
    }
  }
  return events;
}

std::vector<TurnEvent> Parser::codex(const json& line, std::string_view raw) {
  std::vector<TurnEvent> events;
  const auto type = string_field(line, "type");
  if (type == "thread.started") {
    const auto session = string_field(line, "thread_id");
    if (!session.empty()) events.push_back(event_with_text(TurnEventKind::session, {}, session));
  } else if (type == "turn.completed") {
    if (live_ && !codex_completed_) {
      auto tokens = wire_tokens(field(line, "usage"), kind_);
      tokens.final = true;
      events.push_back(token_event(tokens));
    }
    codex_completed_ = true;
    events.push_back(usage_event(line, kind_));
  } else if (type == "turn.failed") {
    codex_failure_ = codex_error(string_field(field(line, "error"), "message"));
  } else if (type == "error") {
    const auto message = string_field(line, "message");
    codex_last_error_ = codex_error(message.empty() ? raw : message);
    events.push_back(event_with_text(TurnEventKind::notice, codex_last_error_));
  } else if (type == "item.started" || type == "item.completed") {
    const auto& item = field(line, "item");
    const auto item_type = string_field(item, "type");
    const bool completed = type == "item.completed";
    if (item_type == "agent_message") {
      const auto& value = field(item, "text");
      if (!completed || !value.is_string()) return events;
      const auto text = string_value(value);
      if (string_field(item, "phase") == "commentary") {
        if (!text.empty()) events.push_back(event_with_text(TurnEventKind::text, text));
      } else {
        if (codex_answer_) events.push_back(event_with_text(TurnEventKind::text, *codex_answer_));
        codex_answer_ = text;
      }
      return events;
    }
    const auto id = string_field(item, "id");
    if (id.empty()) return events;
    auto text = codex_tool_label(item_type, item);
    if (text.empty()) return events;
    if (tools_.emplace(id).second)
      events.push_back(event_with_text(TurnEventKind::tool_started, text, id));
    if (completed && completed_tools_.emplace(id).second) {
      auto event = event_with_text(TurnEventKind::tool_finished,
                                   string_field(item, "aggregated_output"), id);
      const auto& code = field(item, "exit_code");
      event.error = string_field(item, "status") == "failed" ||
                    (code.is_number() && code.get<double>() != 0);
      events.push_back(std::move(event));
    }
  }
  return events;
}

std::vector<TurnEvent> Parser::feed(std::string_view line, const std::vector<std::string>& secrets) {
  auto parsed = json::parse(line, nullptr, false);
  if (!parsed.is_object()) return {};
  if (!secrets.empty()) redact_json_strings(parsed, secrets);
  if (kind_ == CliKind::claude) return claude(parsed, secrets);
  return codex(parsed, line);
}

TurnEvent Parser::finish(const ProcessExit& exit) {
  using Reason = ProcessExit::Reason;
  switch (exit.reason) {
    case Reason::cancelled: return finished(TurnOutcome::cancelled, "Cancelled");
    case Reason::idle_timeout: return finished(TurnOutcome::timed_out, "No output");
    case Reason::total_timeout: return finished(TurnOutcome::timed_out, "Stopped");
    case Reason::start_failed: return finished(TurnOutcome::unavailable, exit.error);
    case Reason::exited: break;
  }
  if (kind_ == CliKind::claude && claude_result_) {
    const auto& result = *claude_result_;
    if (!flag(result, "is_error")) {
      const auto& structured = field(result, "structured_output");
      return answer(structured.is_null() ? std::string(string_field(result, "result")) :
                                          structured.dump());
    }
    auto reason = string_field(result, "result");
    const auto& errors = field(result, "errors");
    if (reason.empty() && errors.is_array() && !errors.empty()) reason = string_value(errors.front());
    const auto& status = field(result, "api_error_status");
    if (status == 429 || claude_limited_) return finished(TurnOutcome::limited, reason);
    if (status == 401 || status == 403) return finished(TurnOutcome::unavailable, reason);
    return finished(TurnOutcome::failed, reason);
  }
  if (kind_ == CliKind::codex) {
    if (codex_completed_ && codex_answer_) return answer(*codex_answer_);
    const auto& reason = codex_failure_.empty() ? codex_last_error_ : codex_failure_;
    if (!reason.empty()) return finished(codex_error_outcome(reason), reason);
  }
  const auto tail = trim(exit.stderr_tail);
  const auto last_line = tail.substr(tail.find_last_of("\r\n") + 1);
  std::string why = "Exited with code " + std::to_string(exit.code);
  if (!last_line.empty()) {
    why += ": ";
    why += last_line;
  }
  return finished(TurnOutcome::failed, why);
}

}  // namespace

struct StreamParser::Impl {
  explicit Impl(CliKind kind) : parser(kind) {}
  Parser parser;
};

StreamParser::StreamParser(CliKind kind) : impl_(std::make_unique<Impl>(kind)) {}
StreamParser::~StreamParser() = default;

std::vector<TurnEvent> StreamParser::feed(std::string_view line) { return impl_->parser.feed(line); }
TurnEvent StreamParser::finish(const ProcessExit& exit) { return impl_->parser.finish(exit); }

namespace {

std::vector<std::string> escaped_secrets(const std::vector<std::string>& secrets) {
  auto out = secrets;
  for (const auto& secret : secrets) {
    for (const bool ascii : {false, true}) {
      auto quoted = json(secret).dump(-1, ' ', ascii, json::error_handler_t::replace);
      auto escaped = quoted.substr(1, quoted.size() - 2);
      if (escaped != secret) out.push_back(std::move(escaped));
    }
  }
  sort_secrets(out);
  return out;
}

TurnEvent redact_event(TurnEvent event, const std::vector<std::string>& secrets) {
  event.text = redact_sorted(std::move(event.text), secrets);
  event.ref = redact_sorted(std::move(event.ref), secrets);
  event.result = redact_sorted(std::move(event.result), secrets);
  return event;
}

// An 8 KiB tail can start in a key. Drop the fragment before using its last line.
std::string redact_stderr(std::string tail, const std::vector<std::string>& secrets) {
  constexpr std::size_t tail_bytes = 8 * 1024;
  const bool may_be_partial = tail.size() >= tail_bytes - 3;
  tail = redact_sorted(std::move(tail), secrets);
  if (!secrets.empty() && may_be_partial) {
    auto drop = std::min(tail.size(), secrets.front().size());
    while (drop < tail.size() && (static_cast<unsigned char>(tail[drop]) & 0xC0) == 0x80) ++drop;
    tail.erase(0, drop);
  }
  return tail;
}

bool valid_option(std::string_view value) {
  return !value.starts_with('-') && value.find('\0') == value.npos;
}

// A schema belongs to one turn. Create it exclusively so overlapping runners
// cannot overwrite or delete each other's input.
class SchemaFile {
 public:
  ~SchemaFile() {
    if (created_) DeleteFileW(path.c_str());
  }

  bool write(const fs::path& directory, std::uint64_t id, std::string_view schema) {
    std::error_code error;
    fs::create_directories(directory, error);
    if (error || schema.size() > std::numeric_limits<DWORD>::max()) return false;
    path = directory / (std::to_string(GetCurrentProcessId()) + "-" + std::to_string(id) + ".json");
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    created_ = true;
    DWORD written = 0;
    const bool success = WriteFile(file, schema.data(), static_cast<DWORD>(schema.size()),
                                   &written, nullptr);
    CloseHandle(file);
    return success && written == schema.size();
  }

  fs::path path;

 private:
  bool created_ = false;
};

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

std::int64_t wall_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
}

void attach_windows(AccountTelemetry& value, std::vector<UsageWindow> windows) {
  for (auto& window : windows) {
    auto& target = window.label == "Weekly limit" ? value.weekly_window : value.short_window;
    target = std::move(window);
  }
}

void app_server_args(ProcessSpec& process) {
  process.args = {"--disable", "multi_agent_v2", "--disable", "apps", "-c",
                  "agents.enabled=false", "app-server", "--listen", "stdio://"};
  process.stdin_text.clear();
}

class RpcProcess {
 public:
  explicit RpcProcess(const ProcessSpec& spec) : worker_([this, &spec](std::stop_token stop) {
    ProcessExit exit;
    try {
      exit = run_process(spec, stop, [&](std::string_view line) {
        auto value = json::parse(line, nullptr, false);
        if (!value.is_object()) return;
        std::unique_lock lock(mutex_);
        available_.wait(lock, stop, [&] {
          return messages_.empty() ||
                 (messages_.size() < 128 && queued_bytes_ + line.size() <= 16 * 1024 * 1024);
        });
        if (stop.stop_requested()) return;
        messages_.push_back({std::move(value), line.size()});
        queued_bytes_ += line.size();
        available_.notify_all();
      }, input_);
    } catch (const std::exception&) {
      exit.reason = ProcessExit::Reason::start_failed;
      exit.error = "Could not run the Codex App Server";
    }
    const std::lock_guard lock(mutex_);
    exit_ = std::move(exit);
    available_.notify_all();
  }) {}

  bool send(const json& message) {
    return input_.write(message.dump(-1, ' ', false, json::error_handler_t::replace) + '\n');
  }

  bool initialize() {
    return send({{"id", 1}, {"method", "initialize"},
                 {"params", {{"clientInfo", {{"name", "nexus"}, {"title", "The Nexus"},
                                            {"version", "1"}}}}}});
  }

  std::optional<json> next(Clock::time_point deadline, std::stop_token stop) {
    std::unique_lock lock(mutex_);
    available_.wait_until(lock, stop, deadline, [&] { return exit_ || !messages_.empty(); });
    if (messages_.empty()) return {};
    auto [value, bytes] = std::move(messages_.front());
    messages_.pop_front();
    queued_bytes_ -= bytes;
    available_.notify_all();
    return std::optional<json>(std::move(value));
  }

  // Keep the worker's stop and join after the pipe state has been created,
  // and before any of it is destroyed.
  std::optional<ProcessExit> exit() {
    const std::lock_guard lock(mutex_);
    return messages_.empty() ? exit_ : std::nullopt;
  }

  void close(std::chrono::milliseconds grace) {
    input_.close();
    const auto until = Clock::now() + grace;
    while (Clock::now() < until && !exit()) next(until, {});
  }

 private:
  ProcessInput input_;
  std::mutex mutex_;
  std::condition_variable_any available_;
  std::deque<std::pair<json, std::size_t>> messages_;
  std::size_t queued_bytes_ = 0;
  std::optional<ProcessExit> exit_;
  std::jthread worker_;
};

struct LiveSteering {
  struct Offer { std::string id, text; };
  std::mutex mutex;
  bool supported = true;
  bool ready = false;
  std::optional<Offer> offer;

  void set_ready(bool value) {
    const std::lock_guard lock(mutex);
    ready = value;
  }

  void unsupported() {
    const std::lock_guard lock(mutex);
    supported = false;
    ready = false;
  }

  std::optional<Offer> take(bool ending = false) {
    const std::lock_guard lock(mutex);
    if (ending) ready = false;
    return std::exchange(offer, std::nullopt);
  }

  SteerOffer submit(std::string_view id, std::string_view text) {
    const std::lock_guard lock(mutex);
    if (!supported) return SteerOffer::unsupported;
    if (!ready) return SteerOffer::not_ready;
    offer = Offer{std::string(id), std::string(text)};
    ready = false;
    return SteerOffer::submitted;
  }
};

bool server_request(RpcProcess& rpc, const json& message) {
  const auto method = string_field(message, "method");
  if (!message.contains("id") || method.empty()) return false;
  const auto& id = message["id"];
  if (method == "item/commandExecution/requestApproval" || method == "item/fileChange/requestApproval")
    rpc.send({{"id", id}, {"result", {{"decision", "decline"}}}});
  else
    rpc.send({{"id", id}, {"error", {{"code", -32601}, {"message", "Unsupported request"}}}});
  return true;
}

json text_input(std::string_view text) {
  return json::array({{{"type", "text"}, {"text", text}}});
}

struct AppTurn {
  using Emit = std::function<void(TurnEvent)>;
  using Observe = std::function<void(std::vector<UsageWindow>)>;
  using LoadBaseline = std::function<TokenSnapshot(std::string_view)>;
  using SaveBaseline = std::function<void(std::string_view, TokenSnapshot)>;

  LiveSteering* steering;
  const std::vector<std::string>& secrets;
  Emit emit;
  Observe observe;
  LoadBaseline load;
  SaveBaseline save;
  TokenSnapshot baseline, total, snapshot;
  bool usage_seen = false;
  std::string thread, turn;
  std::optional<std::string> final_text;
  std::optional<std::string> last_text;
  std::map<std::string, std::string, std::less<>> pending_text;
  std::set<std::string, std::less<>> messages, tools, completed_tools;

  void usage(const json& data) {
    const auto& value = field(field(data, "tokenUsage"), "total");
    const auto update = [](Count incoming, Count base, Count& previous) -> Count {
      if (incoming && (!previous || *incoming >= *previous) && (!base || *incoming >= *base))
        previous = incoming;
      if (base && previous) return *previous - *base;
      return {};
    };
    const TokenSnapshot next{
        update(counter(value, "inputTokens"), baseline.input_tokens, total.input_tokens),
        update(counter(value, "outputTokens"), baseline.output_tokens, total.output_tokens)};
    if (!usage_seen || !same_counts(next, snapshot)) emit(token_event(next));
    usage_seen = true;
    snapshot = next;
  }

  void item(const json& item, bool completed) {
    const auto id = string_field(item, "id");
    const auto type = string_field(item, "type");
    if (id.empty()) return;
    if (type == "agentMessage") {
      const auto& value = field(item, "text");
      if (!completed || !value.is_string() || !messages.emplace(id).second) return;
      pending_text.erase(std::string(id));
      const auto text = string_value(value);
      if (!text.empty()) emit(event_with_text(TurnEventKind::text, text, id));
      const auto phase = string_field(item, "phase");
      if (phase != "commentary") last_text = text;
      if (phase == "final_answer" || phase == "finalAnswer") final_text = text;
      return;
    }
    std::string_view tool_kind;
    if (type == "commandExecution") tool_kind = "command_execution";
    else if (type == "fileChange") tool_kind = "file_change";
    else if (type == "webSearch") tool_kind = "web_search";
    else if (type == "mcpToolCall" || type == "dynamicToolCall" || type == "collabAgentToolCall")
      tool_kind = "mcp_tool_call";
    if (tool_kind.empty()) return;
    auto display = item;
    redact_json_strings(display, secrets);
    auto label_text = codex_tool_label(tool_kind, display);
    if (label_text.empty()) return;
    if (tools.emplace(id).second) emit(event_with_text(TurnEventKind::tool_started, label_text, id));
    if (!completed || !completed_tools.emplace(id).second) return;
    const auto status = string_field(item, "status");
    const auto& output = field(item, "aggregatedOutput");
    const auto& result = field(item, "result");
    const auto& content = field(item, "contentItems");
    const auto& error = field(item, "error");
    const auto& detail = !output.is_null() ? output : !result.is_null() ? result :
                         !content.is_null() ? content : error;
    auto event = event_with_text(TurnEventKind::tool_finished,
                                 detail.is_string() ? std::string(string_value(detail)) :
                                 detail.is_null() ? std::string{} : detail.dump(), id);
    const auto& code = field(item, "exitCode");
    event.error = !error.is_null() || status == "failed" || status == "declined" ||
                  (code.is_number() && code != 0) || field(item, "success") == false ||
                  flag(result, "isError");
    emit(std::move(event));
  }

  TurnEvent complete(const json& value) {
    const auto status = string_field(value, "status");
    if (status == "interrupted") return finished(TurnOutcome::cancelled, "Cancelled");
    if (status != "completed") {
      const auto problem = string_field(field(value, "error"), "message");
      return finished(codex_error_outcome(problem), problem.empty() ? status : problem);
    }
    const auto& items = field(value, "items");
    if (items.is_array())
      for (const auto& entry : items) item(entry, true);
    snapshot.final = true;
    emit(token_event(snapshot));
    if (snapshot.input_tokens && snapshot.output_tokens) {
      TurnEvent billed;
      billed.kind = TurnEventKind::usage;
      billed.usage.input_tokens = *snapshot.input_tokens;
      billed.usage.output_tokens = *snapshot.output_tokens;
      emit(std::move(billed));
    }
    save(thread, total);
    if (final_text) return answer(*final_text);
    if (last_text) return answer(*last_text);
    return finished(TurnOutcome::failed, "Codex completed without a final answer");
  }

  void notification(std::string_view method, const json& data) {
    if (method == "thread/tokenUsage/updated") {
      usage(data);
    } else if (method == "item/started" || method == "item/completed") {
      item(field(data, "item"), method == "item/completed");
    } else if (method == "item/agentMessage/delta") {
      const auto id = string_field(data, "itemId");
      if (id.empty() || messages.contains(id)) return;
      auto delta = safe_delta(pending_text[std::string(id)], string_field(data, "delta"), secrets);
      if (!delta.empty()) emit(event_with_text(TurnEventKind::text_delta, delta, id));
    }
  }

  std::optional<TurnEvent> run(ProcessSpec process, const TurnRequest& request,
                               const ProviderConfig& provider, std::stop_token stop);
};

std::optional<TurnEvent> AppTurn::run(ProcessSpec process, const TurnRequest& request,
                                     const ProviderConfig& provider, std::stop_token stop) {
  const auto prompt = std::move(process.stdin_text);
  const auto schema = json::parse(request.schema, nullptr, false);
  if (!schema.is_object()) return finished(TurnOutcome::failed, "Invalid Codex output schema");
  app_server_args(process);
  RpcProcess rpc(process);
  const bool write = request.access == Access::write;
  const auto cwd = path_to_utf8(request.workspace);
  json thread_params{{"cwd", cwd}, {"approvalPolicy", "never"},
                     {"sandbox", write ? "workspace-write" : "read-only"}};
  if (!provider.model.empty()) thread_params["model"] = provider.model;
  if (!request.session.empty()) thread_params["threadId"] = request.session;
  json sandbox{{"type", write ? "workspaceWrite" : "readOnly"}, {"networkAccess", false}};
  if (write) sandbox["writableRoots"] = json::array({cwd});

  const auto fallback = [&]() -> std::optional<TurnEvent> {
    if (steering) steering->unsupported();
    if (stop.stop_requested()) return finished(TurnOutcome::cancelled, "Cancelled");
    return std::nullopt;
  };
  if (!rpc.initialize()) return fallback();
  const auto startup_until = Clock::now() + 5s;
  bool start_sent = false;
  bool initialized = false;
  bool confirmed = false;
  bool session_emitted = false;
  bool interrupt_sent = false;
  bool interrupt_queued = false;
  bool steering_supported = true;
  std::optional<TurnEvent> terminal;
  std::optional<LiveSteering::Offer> offered;
  std::deque<json> before_confirmation;
  auto offer_until = Clock::time_point::max();
  auto cancel_until = Clock::time_point::max();
  auto completed_until = Clock::time_point::max();
  int next_id = 4;
  int offer_id = 0;
  const auto resolve_offer = [&](TurnEventKind kind) {
    if (!offered) return;
    emit(event_with_text(kind, {}, offered->id));
    offered.reset();
    offer_until = Clock::time_point::max();
    if (steering && steering_supported && confirmed && !terminal && !stop.stop_requested())
      steering->set_ready(true);
  };
  const auto close_steering = [&] {
    if (!steering) return;
    if (auto unsent = steering->take(true))
      emit(event_with_text(TurnEventKind::steer_retry, {}, unsent->id));
  };
  const auto publish_session = [&] {
    if (session_emitted) return;
    emit(event_with_text(TurnEventKind::session, {}, thread));
    session_emitted = true;
  };
  const auto interrupt = [&] {
    if (interrupt_queued || terminal || turn.empty()) return;
    interrupt_queued = rpc.send({{"id", next_id++}, {"method", "turn/interrupt"},
                                 {"params", {{"threadId", thread}, {"turnId", turn}}}});
  };
  const auto handle_notification = [&](const json& message) {
    const auto method = string_field(message, "method");
    const auto& data = field(message, "params");
    if (terminal || string_field(data, "threadId") != thread) return;
    const auto& info = field(data, "turn");
    if (method == "turn/completed" && string_field(info, "id") == turn) {
      close_steering();
      terminal = complete(info);
      completed_until = Clock::now() + 2s;
    } else if (string_field(data, "turnId") == turn) {
      notification(method, data);
    }
  };

  for (;;) {
    const auto now = Clock::now();
    if (stop.stop_requested() && !interrupt_sent) {
      interrupt_sent = true;
      cancel_until = now + 500ms;
      close_steering();
      if (!start_sent) return fallback();
      interrupt();
    }
    if (now >= offer_until || now >= completed_until) resolve_offer(TurnEventKind::steer_uncertain);
    if (terminal && !offered) {
      close_steering();
      rpc.close(stop.stop_requested() ? 0ms : 500ms);
      return stop.stop_requested() ? finished(TurnOutcome::cancelled, "Cancelled")
                                    : std::move(*terminal);
    }
    const auto exit = rpc.exit();
    if (exit || now >= cancel_until) {
      close_steering();
      resolve_offer(TurnEventKind::steer_uncertain);
      if (stop.stop_requested()) return finished(TurnOutcome::cancelled, "Cancelled");
      if (!start_sent) return fallback();
      if (terminal) return terminal;
      publish_session();
      Parser errors(CliKind::codex);
      if (exit->reason == ProcessExit::Reason::exited && exit->code == 0)
        return finished(TurnOutcome::failed, "Codex App Server disconnected");
      return errors.finish(*exit);
    }
    if (!start_sent && now >= startup_until) return fallback();
    if (steering && !terminal && !interrupt_sent && !offered) {
      if (auto queued = steering->take()) {
        offer_id = next_id++;
        if (rpc.send({{"id", offer_id}, {"method", "turn/steer"},
                      {"params", {{"threadId", thread}, {"expectedTurnId", turn},
                                  {"input", text_input(redact_sorted(queued->text, secrets))}}}})) {
          offered = std::move(queued);
          offer_until = now + 2s;
        } else {
          emit(event_with_text(TurnEventKind::steer_retry, {}, queued->id));
        }
      }
    }

    const auto message = rpc.next(now + 20ms, interrupt_sent ? std::stop_token{} : stop);
    if (!message) continue;
    if (server_request(rpc, *message)) continue;
    const auto& id = field(*message, "id");
    const auto& result = field(*message, "result");
    const auto& error = field(*message, "error");
    if (id == 1 && !initialized) {
      if (!result.is_object() || !rpc.send({{"method", "initialized"}}) ||
          !rpc.send({{"id", 2}, {"method", request.session.empty() ? "thread/start" : "thread/resume"},
                     {"params", thread_params}})) return fallback();
      initialized = true;
    } else if (id == 2 && !start_sent && thread.empty()) {
      thread = string_field(field(result, "thread"), "id");
      const auto& effective = field(result, "sandbox");
      if (thread.empty() || (!request.session.empty() && thread != request.session) ||
          field(result, "approvalPolicy") != "never" || field(effective, "type") != sandbox["type"] ||
          field(effective, "networkAccess") != false) return fallback();
      if (write) {
        const auto& roots = field(effective, "writableRoots");
        if (!roots.is_null() && (!roots.is_array() ||
            std::ranges::any_of(roots, [&](const json& root) {
              if (!root.is_string()) return true;
              return !equal_ignoring_case(
                  path_to_utf8(path_from_utf8(string_value(root)).lexically_normal()),
                  path_to_utf8(request.workspace.lexically_normal()));
            }))) return fallback();
      }
      json params{{"threadId", thread}, {"cwd", cwd}, {"approvalPolicy", "never"},
                  {"input", text_input(prompt)}, {"outputSchema", schema}, {"sandboxPolicy", sandbox}};
      if (!provider.model.empty()) params["model"] = provider.model;
      if (!provider.effort.empty()) params["effort"] = provider.effort;
      if (stop.stop_requested()) return fallback();
      if (!rpc.send({{"id", 3}, {"method", "turn/start"}, {"params", params}})) return fallback();
      start_sent = true;
      const auto retained = load(thread);
      baseline = request.session.empty() ? TokenSnapshot{0, 0} : retained;
    } else if (id == 3 && start_sent && !confirmed && !terminal) {
      const auto acknowledged = string_field(field(result, "turn"), "id");
      if (acknowledged.empty()) {
        if (field(error, "code") == -32601) return fallback();
        const auto reason = string_field(error, "message");
        return finished(codex_error_outcome(reason),
                        reason.empty() ? "Codex did not confirm the requested turn" : reason);
      }
      turn = acknowledged;
      confirmed = true;
      publish_session();
      for (const auto& early : before_confirmation) handle_notification(early);
      before_confirmation.clear();
      if (steering && !interrupt_sent && !terminal) steering->set_ready(true);
      if (interrupt_sent) interrupt();
    } else if (offered && id == offer_id) {
      const auto response_turn = string_field(result, "turnId");
      const auto reason = ascii_lower(string_field(error, "message"));
      if (!response_turn.empty() && response_turn == turn && error.is_null()) {
        resolve_offer(TurnEventKind::steer_accepted);
      } else if (field(error, "code") == -32601) {
        steering_supported = false;
        steering->unsupported();
        resolve_offer(TurnEventKind::steer_retry);
      } else if (error.is_object() &&
                 (reason.find("stale") != reason.npos || reason.find("no active turn") != reason.npos ||
                  reason.find("no append") != reason.npos || reason.find("expected turn id") != reason.npos ||
                  reason.find("expected active turn id") != reason.npos ||
                  reason.find("turn id mismatch") != reason.npos ||
                  field(error, "code") == -32602)) {
        resolve_offer(TurnEventKind::steer_retry);
      } else {
        resolve_offer(TurnEventKind::steer_uncertain);
      }
    } else if (id.is_null()) {
      const auto method = string_field(*message, "method");
      if (method == "account/rateLimits/updated") {
        observe(parse_codex_windows(message->dump(), wall_ms()));
        continue;
      }
      const auto& data = field(*message, "params");
      if (!start_sent || terminal || string_field(data, "threadId") != thread) continue;
      if (confirmed) handle_notification(*message);
      else if (before_confirmation.size() < 16) before_confirmation.push_back(std::move(*message));
    }
  }
}

std::optional<std::vector<UsageWindow>> read_codex_account(ProcessSpec process, std::stop_token stop) {
  app_server_args(process);
  process.total_timeout = 8s;
  process.idle_timeout = 8s;
  RpcProcess rpc(process);
  if (!rpc.initialize()) return {};
  const auto until = Clock::now() + 8s;
  while (!stop.stop_requested() && Clock::now() < until) {
    const auto message = rpc.next(until, stop);
    if (!message) break;
    if (server_request(rpc, *message)) continue;
    const auto& result = field(*message, "result");
    if (field(*message, "id") == 1) {
      if (!result.is_object() || !rpc.send({{"method", "initialized"}}) ||
          !rpc.send({{"id", 2}, {"method", "account/rateLimits/read"}})) break;
    } else if (field(*message, "id") == 2) {
      const auto bucket_shape = [&](std::string_view key) {
        return result.contains(key) && (result[key].is_object() || result[key].is_null());
      };
      if (bucket_shape("rateLimits") || bucket_shape("rateLimitsByLimitId") ||
          (message->contains("result") && result.is_null()) ||
          field(field(*message, "error"), "code") == -32601) {
        auto windows = parse_codex_windows(message->dump(), wall_ms());
        rpc.close(250ms);
        return windows;
      }
      break;
    }
  }
  return {};
}

}  // namespace

struct CliTurnRunner::Impl {
  Impl(Config config, HostEnv host, AccountHttpGet http)
      : config(std::move(config)), host(std::move(host)),
        http(http ? std::move(http) : AccountHttpGet(deepseek_http_get)) {}

  const Config config;
  const HostEnv host;
  const AccountHttpGet http;
  std::mutex mutex;
  std::vector<TurnEvent> events;
  struct ActiveTurn {
    std::shared_ptr<LiveSteering> steering;
    std::jthread worker;
  };
  std::map<std::uint64_t, ActiveTurn> turns;
  std::map<std::pair<std::string, std::string>, TokenSnapshot> baselines;
  struct AccountJob {
    std::mutex mutex;
    std::condition_variable_any wake;
    bool requested = false;
    std::jthread worker;
  };
  struct AccountEntry {
    AccountTelemetry snapshot;
    bool dirty = false;
  };
  std::map<std::string, std::unique_ptr<AccountJob>, std::less<>> account_jobs;
  std::map<std::string, AccountEntry, std::less<>> accounts;

  void push(std::uint64_t id, TurnEvent event) {
    event.turn = id;
    const std::lock_guard lock(mutex);
    events.push_back(std::move(event));
  }

  void publish_account(AccountTelemetry);
  void probe_loop(const ProviderConfig&, AccountJob&, std::stop_token);
  AccountTelemetry probe(const ProviderConfig&, std::stop_token);
  TurnEvent run(std::uint64_t id, const TurnRequest&, LiveSteering*, std::stop_token);
};

void CliTurnRunner::Impl::publish_account(AccountTelemetry update) {
  const std::lock_guard lock(mutex);
  auto& entry = accounts[update.provider];
  if (update.probe_failed) {
    auto& previous = entry.snapshot;
    update.short_window = previous.short_window;
    update.weekly_window = previous.weekly_window;
    for (auto* window : {&update.short_window, &update.weekly_window})
      if (*window) (*window)->state = MeterState::stale;
    update.balances = previous.balances;
    update.balance_available = previous.balance_available;
    update.balance_observed_ms = previous.balance_observed_ms;
    if (update.balance_observed_ms) {
      update.balance_state = MeterState::stale;
      update.note = previous.note;
    }
  } else if (!update.full_snapshot) {
    if (!update.short_window) update.short_window = entry.snapshot.short_window;
    if (!update.weekly_window) update.weekly_window = entry.snapshot.weekly_window;
  }
  entry.snapshot = std::move(update);
  entry.dirty = true;
}

AccountTelemetry CliTurnRunner::Impl::probe(const ProviderConfig& provider, std::stop_token stop) {
  AccountTelemetry result;
  result.provider = provider.id;
  result.full_snapshot = true;
  result.note = "Unavailable";
  if (!provider.enabled) return result;
  if (provider.kind == CliKind::codex) {
    const auto resolved = resolve_provider(provider, host);
    if (!resolved.status.available) return result;
    ProcessSpec process;
    process.exe = resolved.status.exe;
    // Account context is inherited from the configured provider, independently of
    // any project folder or project config.
    process.cwd = data_dir(host);
    std::error_code error;
    fs::create_directories(process.cwd, error);
    process.env = make_environment(config, &provider, host, resolved.key);
    if (!error) {
      if (auto windows = read_codex_account(std::move(process), stop)) {
        attach_windows(result, std::move(*windows));
        if (result.short_window || result.weekly_window) result.note.clear();
        return result;
      }
    }
  } else if (uses_claude_login(provider)) {
    result.note = "Updates when Claude reports usage";
    result.full_snapshot = false;
    return result;
  } else if (provider.id == "deepseek" && official_deepseek_origin(provider.base_url)) {
    const auto key = provider.api_key_env.empty() ? std::nullopt : find_secret(host, provider.api_key_env);
    if (!key) return result;
    const auto reply = http("https://api.deepseek.com/user/balance", key->value, stop);
    if (reply.status == 200) {
      if (auto parsed = parse_deepseek_balance(reply.body, wall_ms())) {
        std::erase_if(parsed->balances, [&](const BalanceAmount& amount) {
          return amount.total == key->value ||
                 (key->value.size() >= 8 && amount.total.find(key->value) != amount.total.npos);
        });
        return *parsed;
      }
    }
  } else {
    return result;
  }
  result.probe_failed = true;
  result.full_snapshot = false;
  return result;
}

void CliTurnRunner::Impl::probe_loop(const ProviderConfig& provider, AccountJob& job,
                                     std::stop_token stop) {
  auto next = Clock::time_point::min();
  std::unique_lock lock(job.mutex);
  while (job.wake.wait(lock, stop, [&] { return job.requested; }) && !stop.stop_requested()) {
    if (Clock::now() < next) job.wake.wait_until(lock, stop, next, [] { return false; });
    if (stop.stop_requested()) break;
    job.requested = false;
    next = Clock::now() + 10s;
    lock.unlock();
    AccountTelemetry result;
    try {
      result = probe(provider, stop);
    } catch (const std::exception&) {
      result.provider = provider.id;
      result.note = "Unavailable";
      result.probe_failed = true;
    }
    if (!stop.stop_requested()) publish_account(std::move(result));
    lock.lock();
  }
}

TurnEvent CliTurnRunner::Impl::run(std::uint64_t id, const TurnRequest& request,
                                 LiveSteering* steering, std::stop_token stop) {
  if (stop.stop_requested()) return finished(TurnOutcome::cancelled, "Cancelled");
  const auto* provider = provider_for(config, request.provider);
  if (!provider) return finished(TurnOutcome::unavailable, "Provider is not configured");
  auto resolved = resolve_provider(*provider, host);
  const auto secrets = configured_secrets(config, host, provider, resolved.key);
  if (!resolved.status.available)
    return finished(TurnOutcome::unavailable, redact_sorted(std::move(resolved.status.reason), secrets));
  if (!valid_option(request.session) || !valid_option(provider->model) || !valid_option(provider->effort))
    return finished(TurnOutcome::failed, "Invalid model, effort or session value");

  SchemaFile schema;
  ProcessSpec process;
  process.exe = std::move(resolved.status.exe);
  process.cwd = request.workspace;
  process.env = make_environment(config, provider, host, resolved.key);
  process.stdin_text = redact_sorted(request.prompt, secrets);
  process.idle_timeout = std::chrono::minutes(config.limits.idle_minutes);
  process.total_timeout = std::chrono::minutes(config.limits.turn_minutes);
  const auto stream_secrets = escaped_secrets(secrets);
  const auto emit = [&](TurnEvent event) {
    if (!provider->base_url.empty()) event.usage.cost_usd = 0;
    push(id, redact_event(std::move(event), stream_secrets));
  };
  const auto observe = [&](std::vector<UsageWindow> windows) {
    if (windows.empty()) return;
    AccountTelemetry value;
    value.provider = provider->id;
    attach_windows(value, std::move(windows));
    publish_account(std::move(value));
  };
  if (provider->kind == CliKind::codex) {
    AppTurn app{steering, stream_secrets, emit, observe,
                [&](std::string_view thread) {
                  const std::lock_guard lock(mutex);
                  auto node = baselines.extract({provider->id, std::string(thread)});
                  return node.empty() ? TokenSnapshot{} : node.mapped();
                },
                [&](std::string_view thread, TokenSnapshot total) {
                  const std::lock_guard lock(mutex);
                  baselines[{provider->id, std::string(thread)}] = total;
                }};
    if (auto end = app.run(process, request, *provider, stop)) {
      if (end->outcome == TurnOutcome::timed_out)
        end->text = "Codex App Server timed out";
      return redact_event(std::move(*end), stream_secrets);
    }
    if (!schema.write(data_dir(host) / "tmp", id, request.schema))
      return finished(TurnOutcome::failed, "Could not write the Codex output schema");
    if (!request.session.empty()) {
      const std::lock_guard lock(mutex);
      baselines.erase({provider->id, request.session});
    }
  } else {
    if (!uses_claude_login(*provider)) {
      std::error_code error;
      fs::create_directories(path_from_utf8(process.env.at("CLAUDE_CONFIG_DIR")), error);
      if (error) return finished(TurnOutcome::unavailable, "Could not create the provider settings folder");
    }
    if (request.purpose == TurnPurpose::work && request.access == Access::write && !config.allow_shell)
      process.stdin_text += "\n\nShell commands are unavailable. Say which checks you could not run.";
  }
  process.args = cli_arguments(config, request, schema.path);
  if (provider->kind == CliKind::claude) process.args.push_back("--include-partial-messages");

  Parser parser(provider->kind, true);
  auto exit = run_process(process, stop, [&](std::string_view line) {
    if (uses_claude_login(*provider) && line.find("rate_limit_event") != line.npos)
      observe(parse_claude_windows(line, wall_ms()));
    for (auto& event : parser.feed(redact_sorted(std::string(line), stream_secrets), stream_secrets))
      emit(std::move(event));
  });
  exit.error = redact_sorted(std::move(exit.error), stream_secrets);
  exit.stderr_tail = redact_stderr(std::move(exit.stderr_tail), stream_secrets);
  auto end = parser.finish(exit);
  if (exit.reason == ProcessExit::Reason::idle_timeout)
    end.text = "No output for " + std::to_string(config.limits.idle_minutes) + " minutes";
  if (exit.reason == ProcessExit::Reason::total_timeout)
    end.text = "Stopped after " + std::to_string(config.limits.turn_minutes) + " minutes";
  return redact_event(std::move(end), stream_secrets);
}

CliTurnRunner::CliTurnRunner(Config config, HostEnv host, AccountHttpGet http)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(host), std::move(http))) {}

CliTurnRunner::~CliTurnRunner() {
  for (auto& [id, turn] : impl_->turns) turn.worker.request_stop();
  for (auto& [provider, job] : impl_->account_jobs) job->worker.request_stop();
  impl_->turns.clear();
  impl_->account_jobs.clear();
}

void CliTurnRunner::start(std::uint64_t id, const TurnRequest& request) {
  auto* impl = impl_.get();
  try {
    if (impl->turns.contains(id)) return;
    const auto* provider = provider_for(impl->config, request.provider);
    auto steering = request.live_lead && request.agent == "lead" && provider && provider->enabled &&
                            provider->kind == CliKind::codex
                        ? std::make_shared<LiveSteering>() : nullptr;
    auto& active = impl->turns.try_emplace(id).first->second;
    active.steering = steering;
    active.worker = std::jthread([impl, id, request, steering](std::stop_token stop) {
      TurnEvent end;
      try {
        end = impl->run(id, request, steering.get(), stop);
      } catch (const std::exception&) {
        end = finished(TurnOutcome::failed, "Could not run the provider");
      }
      if (steering)
        if (auto queued = steering->take(true))
          impl->push(id, event_with_text(TurnEventKind::steer_retry, {}, queued->id));
      impl->push(id, std::move(end));
    });
  } catch (const std::exception&) {
    impl->push(id, finished(TurnOutcome::unavailable, "Could not start the provider worker"));
  }
}

void CliTurnRunner::cancel(std::uint64_t id) {
  if (const auto it = impl_->turns.find(id); it != impl_->turns.end()) it->second.worker.request_stop();
}

SteerOffer CliTurnRunner::steer(std::uint64_t turn, std::string_view id, std::string_view text) {
  const auto it = impl_->turns.find(turn);
  if (it == impl_->turns.end()) return SteerOffer::not_ready;
  return it->second.steering ? it->second.steering->submit(id, text) : SteerOffer::unsupported;
}

void CliTurnRunner::refresh_account(std::string_view provider) {
  const auto* config = provider_for(impl_->config, provider);
  if (!config) return;
  auto& job = impl_->account_jobs[config->id];
  try {
    if (!job) {
      job = std::make_unique<Impl::AccountJob>();
      job->worker = std::jthread([impl = impl_.get(), config, work = job.get()](std::stop_token stop) {
        impl->probe_loop(*config, *work, stop);
      });
    }
    const std::lock_guard lock(job->mutex);
    job->requested = true;
    job->wake.notify_one();
  } catch (const std::exception&) {
    job.reset();
  }
}

std::vector<AccountTelemetry> CliTurnRunner::poll_account() {
  const std::lock_guard lock(impl_->mutex);
  const auto now = wall_ms();
  std::vector<AccountTelemetry> updates;
  for (auto& [provider, entry] : impl_->accounts) {
    auto& snapshot = entry.snapshot;
    for (auto* value : {&snapshot.short_window, &snapshot.weekly_window}) {
      if (*value && (*value)->state == MeterState::fresh &&
          (now - (*value)->observed_ms > 300'000 || ((*value)->resets_ms && *(*value)->resets_ms <= now))) {
        (*value)->state = MeterState::stale;
        entry.dirty = true;
      }
    }
    if (snapshot.balance_state == MeterState::fresh && now - snapshot.balance_observed_ms > 300'000) {
      snapshot.balance_state = MeterState::stale;
      entry.dirty = true;
    }
    if (entry.dirty) {
      updates.push_back(snapshot);
      entry.dirty = false;
    }
  }
  return updates;
}

std::vector<TurnEvent> CliTurnRunner::poll() {
  std::vector<TurnEvent> events;
  {
    const std::lock_guard lock(impl_->mutex);
    events.swap(impl_->events);
  }
  for (const auto& event : events)
    if (event.kind == TurnEventKind::finished) impl_->turns.erase(event.turn);
  return events;
}

}  // namespace nexus
