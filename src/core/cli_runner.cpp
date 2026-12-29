#include <nexus/cli_runner.h>

#include "https.h"
#include "platform.h"
#include "replace_file.h"
#include "text_util.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <iterator>
#include <limits>
#include <list>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

namespace nexus {
bool official_deepseek_origin(std::string_view url);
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
    if (same_variable_name(key, name)) return value;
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

#ifdef _WIN32
bool is_file(const fs::path& path) {
  std::error_code error;
  return fs::is_regular_file(path, error);
}
#endif

fs::path find_in_path(const HostEnv& host, std::string_view name) {
  const auto executable = program_name(name);
  std::string_view path = variable(host, "PATH");
  while (!path.empty()) {
    const auto separator = path.find(kPathListSeparator);
    auto part = trim(path.substr(0, separator));
    if (part.size() >= 2 && part.front() == '"' && part.back() == '"')
      part = part.substr(1, part.size() - 2);
    if (!part.empty()) {
      auto candidate = path_from_utf8(part) / executable;
#ifndef _WIN32
      if (!candidate.is_absolute()) candidate.clear();   // "." would be whatever folder we are in
#endif
      if (is_program(candidate)) return candidate;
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

// The parts of a VS Code extension that depend on the system. The Codex folders of macOS and
// Linux are not verified; with a wrong one Codex is only not found there.
#if defined(_WIN32)
constexpr std::string_view kExtensionSuffix = "-win32-x64", kCodexFolder = "windows-x86_64";
#elif defined(__APPLE__) && defined(__aarch64__)
constexpr std::string_view kExtensionSuffix = "-darwin-arm64", kCodexFolder = "macos-aarch64";
#elif defined(__APPLE__)
constexpr std::string_view kExtensionSuffix = "-darwin-x64", kCodexFolder = "macos-x86_64";
#elif defined(__aarch64__)
constexpr std::string_view kExtensionSuffix = "-linux-arm64", kCodexFolder = "linux-aarch64";
#else
constexpr std::string_view kExtensionSuffix = "-linux-x64", kCodexFolder = "linux-x86_64";
#endif

fs::path find_extension(const HostEnv& host, CliKind kind) {
  if (host.home.empty()) return {};
  const std::string_view prefix = kind == CliKind::claude ? "anthropic.claude-code-" :
                                                           "openai.chatgpt-";
  constexpr std::string_view suffix = kExtensionSuffix;
  const fs::path executable = kind == CliKind::claude
                                  ? fs::path("resources/native-binary") / program_name("claude")
                                  : fs::path("bin") / kCodexFolder / program_name("codex");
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
    if (is_program(candidate)) {
      best = std::move(candidate);
      best_version = version;
    }
  }
  return best;
}

#ifdef _WIN32
fs::path find_local_antigravity(const HostEnv& host) {
  if (host.local_app_data.empty()) return {};
  auto candidate = host.local_app_data / "agy" / "bin" / "agy.exe";
  return is_file(candidate) ? candidate : fs::path{};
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
#else
// These places are only known on Windows.
fs::path find_local_antigravity(const HostEnv&) { return {}; }
fs::path find_local_codex(const HostEnv&) { return {}; }
#endif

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
    status.problem = ProviderProblem::off;
    status.reason = "Disabled in settings";
    return resolved;
  }
  const bool claude = config.kind == CliKind::claude;
  const bool antigravity = config.kind == CliKind::antigravity;
  if (antigravity) {
    if (!config.base_url.empty() || !config.api_key_env.empty())
      status.reason = "Gemini uses the account of the Antigravity CLI: remove base_url and api_key_env";
    else if (!safe_config_folder(config.id)) status.reason = "Invalid Gemini provider id";
  } else if (claude && !uses_claude_login(config)) {
    if (config.base_url.empty()) status.reason = "No service address: set base_url in config.json";
    else if (config.api_key_env.empty())
      status.reason = "No key variable: set api_key_env in the settings";
    else if (!safe_config_folder(config.id)) status.reason = "Invalid Claude provider id";
  } else if (!claude && (!config.base_url.empty() || !config.api_key_env.empty())) {
    status.reason = "Codex providers cannot use base_url or api_key_env";
  }
  if (!status.reason.empty()) {
    status.problem = ProviderProblem::settings;
    return resolved;
  }

  status.problem = ProviderProblem::program_missing;
  if (!config.exe.empty()) {
    auto candidate = path_from_utf8(config.exe);
#ifdef _WIN32
    if (!equal_ignoring_case(path_to_utf8(candidate.extension()), ".exe")) {
      status.reason = "Only .exe files can be started";
      return resolved;
    }
#endif
    std::error_code error;
    if (fs::status(candidate, error).type() == fs::file_type::not_found) {
      status.reason = "Executable not found: " + config.exe;
      return resolved;
    }
    if (!is_program(candidate)) {
#ifdef _WIN32
      status.reason = "Executable not found: " + config.exe;
#else
      status.reason = "This file cannot be started: " + config.exe;
#endif
      return resolved;
    }
    status.exe = std::move(candidate);
  } else if (antigravity) {
    status.exe = find_in_path(host, "agy");
    if (status.exe.empty()) status.exe = find_local_antigravity(host);
    if (status.exe.empty()) {
      status.reason = "Antigravity CLI not found";
      return resolved;
    }
  } else {
    status.exe = find_in_path(host, claude ? "claude" : "codex");
    if (status.exe.empty()) status.exe = find_extension(host, config.kind);
    if (!claude && status.exe.empty()) status.exe = find_local_codex(host);
#ifdef _WIN32
    if (status.exe.empty()) {
      fs::path candidate;
      if (claude && !host.home.empty()) candidate = host.home / ".local/bin/claude.exe";
      if (!claude && !host.local_app_data.empty())
        candidate = host.local_app_data / "Programs/OpenAI/Codex/bin/codex.exe";
      if (!candidate.empty() && is_program(candidate)) status.exe = std::move(candidate);
    }
#endif
    if (status.exe.empty()) {
      status.reason = claude ? "Claude CLI not found" : "Codex CLI not found";
      return resolved;
    }
  }
  if (!config.api_key_env.empty()) {
    resolved.key = find_secret(host, config.api_key_env);
    if (!resolved.key) {
      status.problem = ProviderProblem::key_missing;
      status.reason = "No API key: set " + config.api_key_env;
      return resolved;
    }
    status.key_source = resolved.key->source;
  }
  status.available = true;
  status.problem = ProviderProblem::none;
  return resolved;
}

Environment make_environment(const Config& config, const ProviderConfig* provider,
                             const HostEnv& host, const std::optional<Secret>& key) {
  const auto is_key = [&](std::string_view name) {
    return std::ranges::any_of(config.providers, [&](const ProviderConfig& other) {
      return !other.api_key_env.empty() && same_variable_name(name, other.api_key_env);
    });
  };
  Environment env;
  for (const auto& [name, value] : host.vars) {
    const auto lower = ascii_lower(name);
    if (lower.starts_with("anthropic_") || lower.starts_with("claude_") ||
        lower.starts_with("codex_") || lower == "claudecode" ||
        lower == "openai_api_key" || is_key(name)) continue;
    // A key or another project here would replace the signed-in Google account.
    if (provider && provider->kind == CliKind::antigravity &&
        (lower.starts_with("gemini_") || lower.starts_with("google_") ||
         lower.starts_with("antigravity_") || lower.starts_with("agy_"))) continue;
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
  if (provider->kind == CliKind::antigravity) return env;
  if (!safe_config_folder(provider->id)) return env;
  retain("CLAUDE_CODE_GIT_BASH_PATH");
  if (const int tokens = effective_auto_compact(*provider); tokens > 0)
    env["CLAUDE_CODE_AUTO_COMPACT_WINDOW"] = std::to_string(tokens);
  if (provider->id == "deepseek")
    env["CLAUDE_CODE_MAX_CONTEXT_TOKENS"] = std::to_string(kMaxAutoCompact);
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

AccountMeter account_meter(const ProviderConfig& provider) {
  if (!provider.enabled) return AccountMeter::none;
  if (provider.kind == CliKind::codex && provider.base_url.empty() && provider.api_key_env.empty())
    return AccountMeter::codex_limits;
  if (provider.kind == CliKind::antigravity && provider.base_url.empty() && provider.api_key_env.empty())
    return AccountMeter::antigravity_limits;
  if (uses_claude_login(provider)) return AccountMeter::claude_limits;
  if (provider.id == "deepseek" && official_deepseek_origin(provider.base_url))
    return AccountMeter::deepseek_balance;
  return AccountMeter::none;
}

bool reads_usage(AccountMeter meter) {
  return meter == AccountMeter::codex_limits || meter == AccountMeter::antigravity_limits ||
         meter == AccountMeter::deepseek_balance;
}

bool program_on_path(const HostEnv& host, std::string_view name, const fs::path& exe) {
  std::error_code error;
  return fs::equivalent(find_in_path(host, name), exe, error);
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

namespace {

bool same_folder_path(const fs::path& a, const fs::path& b) {
  auto norm = [](const fs::path& p) {
    std::string s = forward_slashes(path_to_utf8(p.lexically_normal()));
    while (s.size() > 1 && s.back() == '/') {
      if (s.size() == 3 && ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z')) &&
          s[1] == ':') {
        break;
      }
      s.pop_back();
    }
    return s;
  };
  return same_path_name(norm(a), norm(b));
}

std::vector<WorkspaceFolder> other_folders(const TurnRequest& request) {
  std::vector<WorkspaceFolder> out;
  if (request.folders.empty()) return out;
  for (const WorkspaceFolder& folder : request.folders) {
    if (!same_folder_path(path_from_utf8(folder.path), request.workspace)) {
      out.push_back(folder);
    }
  }
  return out;
}

std::vector<WorkspaceFolder> writable_other_folders(const TurnRequest& request) {
  std::vector<WorkspaceFolder> others = other_folders(request);
  if (request.paths.empty()) return others;
  std::vector<WorkspaceFolder> out;
  for (const WorkspaceFolder& folder : others) {
    if (scopes_overlap(request.folders, request.paths, {folder.name})) {
      out.push_back(folder);
    }
  }
  return out;
}

}  // namespace

std::vector<std::string> cli_arguments(const Config& config, const TurnRequest& request,
                                       const fs::path& schema_file, PermissionChannel channel) {
  const auto* provider = provider_for(config, request.provider);
  if (!provider) return {};
  if (provider->kind == CliKind::antigravity) return {"acp"};
  const bool write = request.access == Access::write;
  const bool claude = provider->kind == CliKind::claude;
  std::vector<std::string> args;
  if (claude) {
    args = {"-p", "--output-format", "stream-json"};
    if (channel == PermissionChannel::host) {
      args.insert(args.end(), {"--input-format", "stream-json", "--verbose", "--strict-mcp-config",
          "--permission-prompts", "host", "--permission-prompt-tool", "stdio",
          "--permission-mode", "manual",
          "--tools", write ? "Read,Glob,Grep,Edit,Write,Bash" : "Read,Glob,Grep"});
    } else {
      args.insert(args.end(), {"--verbose", "--strict-mcp-config", "--permission-prompts", "none",
          "--permission-mode", write ? "acceptEdits" : "dontAsk",
          "--tools", write ? "Read,Glob,Grep,Edit,Write" : "Read,Glob,Grep"});
    }
    if (write && config.allow_shell) {
      if (channel == PermissionChannel::refuse) args.back() += ",Bash";
      args.insert(args.end(), {"--allowedTools", "Bash"});
    }
    if (const auto others = other_folders(request); !others.empty()) {
      args.push_back("--add-dir");
      for (const WorkspaceFolder& folder : others) args.push_back(folder.path);
    }
    args.insert(args.end(), {"--json-schema", request.schema});
  } else {
    args = {"exec", "--json", "--skip-git-repo-check", "-s",
            write ? "workspace-write" : "read-only", "-C", path_to_utf8(request.workspace)};
    if (write) {
      for (const WorkspaceFolder& folder : writable_other_folders(request)) {
        args.push_back("--add-dir");
        args.push_back(folder.path);
      }
    }
    args.insert(args.end(), {"--disable", "multi_agent_v2", "--disable", "apps"});
    if (const int tokens = effective_auto_compact(*provider); tokens > 0)
      args.insert(args.end(), {"-c", "model_auto_compact_token_limit=" + std::to_string(tokens)});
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
  if (event.kind != TurnEventKind::approval_opened && event.kind != TurnEventKind::approval_closed)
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

std::uint64_t next_temp_serial() {
  static std::atomic<std::uint64_t> serial{0};
  return serial.fetch_add(1, std::memory_order_relaxed) + 1;
}

// A schema belongs to one turn. Create it exclusively so overlapping runners
// cannot overwrite or delete each other's input.
class SchemaFile {
 public:
  ~SchemaFile() {
    std::error_code ignored;
    if (created_) fs::remove(path, ignored);
  }

  bool write(const fs::path& directory, std::uint64_t id, std::string_view schema) {
    std::error_code error;
    fs::create_directories(directory, error);
    if (error) return false;
    path = directory / (std::to_string(process_id()) + "-" + std::to_string(id) + "-" +
                        std::to_string(next_temp_serial()) + ".json");
    created_ = write_new_file(path, schema);
    return created_;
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
    auto& target = is_weekly_window(window.id) ? value.weekly_window : value.short_window;
    target = std::move(window);
  }
}

void app_server_args(ProcessSpec& process, int auto_compact = 0) {
  process.args = {"--disable", "multi_agent_v2", "--disable", "apps", "-c",
                  "agents.enabled=false", "app-server", "--listen", "stdio://"};
  if (auto_compact > 0)
    process.args.insert(process.args.begin() + 6,
                        {"-c", "model_auto_compact_token_limit=" + std::to_string(auto_compact)});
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
      exit.error = "Could not run the provider connection";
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

bool approval_method(std::string_view method) {
  return method == "item/commandExecution/requestApproval" ||
         method == "item/fileChange/requestApproval";
}

bool approval_reply(RpcProcess& rpc, const json& id, bool accepts) {
  return rpc.send({{"id", id}, {"result", {{"decision", accepts ? "accept" : "decline"}}}});
}

bool approval_id(const json& id) {
  return id.is_number_integer() || (id.is_string() && !string_value(id).empty() &&
                                    string_value(id).size() <= 1024);
}

constexpr auto kApprovalTimeout = 300s;
constexpr std::string_view kEarlierTimedOut = "No one answered an earlier request in this turn";

std::string approval_handle() {
  static std::atomic_uint64_t handles{0};
  return "a" + std::to_string(handles.fetch_add(1, std::memory_order_relaxed) + 1);
}

struct ApprovalMailbox {
  struct Entry {
    Clock::time_point deadline;
    std::optional<ApprovalDecision> decision;
  };
  std::mutex mutex;
  std::map<std::string, Entry, std::less<>> entries;
  bool stopping = false;

  void stop(std::jthread& worker) {
    const std::lock_guard lock(mutex);
    stopping = true;
    worker.request_stop();
  }

  template<class Send>
  std::optional<bool> send_accept(Send&& send, Clock::time_point deadline, std::stop_token stop) {
    const std::lock_guard lock(mutex);
    // Linearize cancellation with the provider worker's enqueue of accept.
    if (stopping || stop.stop_requested() || Clock::now() >= deadline) return {};
    return send();
  }

  bool waiting() {
    const std::lock_guard lock(mutex);
    return !entries.empty() && !stopping;
  }

  void open(const std::string& handle, Clock::time_point deadline) {
    const std::lock_guard lock(mutex);
    entries.emplace(handle, Entry{deadline, {}});
  }

  bool submit(std::string_view handle, ApprovalDecision decision) {
    const std::lock_guard lock(mutex);
    const auto it = entries.find(handle);
    if (stopping || it == entries.end() || it->second.decision || Clock::now() >= it->second.deadline)
      return false;
    it->second.decision = decision;
    return true;
  }

  std::optional<ApprovalDecision> take(const std::string& handle, bool close = false) {
    const std::lock_guard lock(mutex);
    const auto it = entries.find(handle);
    if (it == entries.end()) return {};
    auto decision = it->second.decision;
    if (close || decision) entries.erase(it);
    return decision;
  }
};

bool host_allows(const NativeApprovalPolicy& policy, const TurnRequest& request,
                 const NativeApprovalOperation* operation = nullptr) {
  if (!policy) return false;
  try {
    return policy(request, operation);
  } catch (const std::exception&) {
    return false;
  }
}

bool within(const fs::path& root, const fs::path& path) {
  auto part = path.begin();
  for (const auto& parent : root) {
    if (part == path.end() || !same_path_part(parent, *part++))
      return false;
  }
  return true;
}

#ifdef _WIN32
// Only an absolute path with a drive letter, or a relative one. No network and no device.
bool local_root(const fs::path& path) {
  if (!path.has_root_name()) return !path.has_root_directory();
  return path.is_absolute() && path.root_name().native().size() == 2 && path.root_name().native().back() == L':';
}
#endif

// normalize_path reads a backslash as a separator. Where it is part of a name, the checked file
// would not be the used one.
bool foreign_separator(std::string_view path) {
  return fs::path::preferred_separator != '\\' && path.find('\\') != path.npos;
}

bool goes_up(const fs::path& path) {
  return std::ranges::any_of(path, [](const fs::path& part) { return part == ".."; });
}

// Windows removes `folder/..` from the text of a path. Other systems go into the folder first, so
// after a link `..` is somewhere else, and the text must stay as the provider uses it.
fs::path normal_form(const fs::path& path) {
#ifndef _WIN32
  if (goes_up(path)) return path;
#endif
  return path.lexically_normal();
}

bool within_scope(const TurnRequest& request, std::string_view path, bool file) {
  if (foreign_separator(path)) return false;
  if (path.empty() || path.find_first_of("*?<>|\"") != path.npos ||
      std::ranges::any_of(path, [](unsigned char ch) { return ch < 0x20; })) return false;
  auto source = path_from_utf8(std::string(path));
  if (source.has_root_directory() && !source.is_absolute()) return false;
#ifdef _WIN32
  if (source.has_root_name() &&
      (source.root_name().native().size() != 2 || source.root_name().native().back() != L':'))
    return false;
#endif
  if (!source.has_root_name() && path.find(':') != path.npos) return false;
  for (const auto& part : source.relative_path()) {
    const auto text = path_to_utf8(part);
    if (text.empty() || text == ".") continue;
    if (text == ".." || !normalize_path(text)) return false;   // so removing "." below is safe
    const auto stem = ascii_lower(text.substr(0, text.find('.')));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
        stem == "conin$" || stem == "conout$" ||
        ((stem.starts_with("com") || stem.starts_with("lpt")) && stem.size() == 4 &&
         stem.back() >= '0' && stem.back() <= '9')) return false;
  }
  std::error_code error;
  const auto main_root = real_path(request.workspace, error);
  if (error || !main_root.is_absolute()) return false;
  source = source.lexically_normal();

  struct CanonicalRoot {
    fs::path canon;
    fs::path requested;
    std::string name;
  };
  std::vector<CanonicalRoot> roots;
  if (request.folders.empty()) {
    roots.push_back({main_root, normal_form(request.workspace), {}});
  } else {
    for (const WorkspaceFolder& folder : request.folders) {
      std::error_code ec;
      const fs::path req = normal_form(path_from_utf8(folder.path));
      const fs::path canon = real_path(req, ec);
      if (!ec && canon.is_absolute()) roots.push_back({canon, req, folder.name});
    }
    if (roots.empty()) return false;
  }

  fs::path matched_root = main_root;
  if (source.is_absolute()) {
    const CanonicalRoot* best = nullptr;
    fs::path best_base;
    std::ptrdiff_t best_depth = -1;
    for (const CanonicalRoot& entry : roots) {
      const fs::path* base = nullptr;
      if (within(entry.canon, source)) base = &entry.canon;
      else if (within(entry.requested, source)) base = &entry.requested;
      if (!base) continue;
      const std::ptrdiff_t depth = std::distance(base->begin(), base->end());
      if (depth > best_depth) {
        best_depth = depth;
        best = &entry;
        best_base = *base;
      }
    }
    if (!best) return false;
    matched_root = best->canon;
    auto part = source.begin();
    std::advance(part, best_depth);
    fs::path relative;
    for (; part != source.end(); ++part) relative /= *part;
    source = std::move(relative);
  } else if (!file || source.has_root_name()) {
    return false;
  }
  if (file && (source.empty() || source == "." || !source.has_filename())) return false;

  // Inspect from the matched folder root down, so new files can be validated even if
  // unrelated ancestors cannot be enumerated.
  auto current = matched_root;
  for (auto part = source.begin(); part != source.end(); ++part) {
    current /= *part;
    std::error_code failure;
    const auto type = fs::symlink_status(current, failure).type();
    if (file && type == fs::file_type::not_found) break;
    if (is_link(current)) return false;
    const bool folder = type == fs::file_type::directory;
    if (!folder && (!file || std::next(part) != source.end() || type != fs::file_type::regular))
      return false;
  }
  if (!file || request.paths.empty()) return true;
  if (request.folders.empty()) {
    return std::ranges::any_of(request.paths, [&](const std::string& scope) {
      const auto normalized = normalize_path(scope);
      return normalized && !normalized->empty() && within(path_from_utf8(*normalized), source);
    });
  }
  const fs::path target_abs = (matched_root / source).lexically_normal();
  return std::ranges::any_of(request.paths, [&](const std::string& scope) {
    const auto normalized = normalize_path(scope);
    if (!normalized || normalized->empty()) return false;
    const std::size_t slash = normalized->find('/');
    const std::string_view first = slash == std::string_view::npos
                                       ? std::string_view(*normalized)
                                       : std::string_view(*normalized).substr(0, slash);
    const std::string_view rest = slash == std::string_view::npos
                                      ? std::string_view{}
                                      : std::string_view(*normalized).substr(slash + 1);
    for (const CanonicalRoot& entry : roots) {
      if (!equal_ignoring_case(entry.name, first)) continue;
      const fs::path scope_abs =
          rest.empty() ? entry.canon : (entry.canon / path_from_utf8(rest)).lexically_normal();
      if (within(scope_abs, target_abs)) return true;
    }
    return false;
  });
}

bool preview_text(std::string_view text) {
  return text.size() <= 16 * 1024 && std::ranges::none_of(text, [](unsigned char ch) {
    return (ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n') || ch == 0x7f;
  });
}

bool local_tool_path(std::string_view text) {
  if (text.empty() || !preview_text(text) || text.find_first_of("*?<>|\"") != text.npos)
    return false;
  if (foreign_separator(text)) return false;
  const auto path = path_from_utf8(text);
#ifdef _WIN32
  if (!local_root(path)) return false;
#endif
  for (const auto& part : path.relative_path()) {
    const auto name = path_to_utf8(part);
    if (name.empty() || name == "." || name == "..") continue;
    if (!normalize_path(name) || name.back() == '.' || name.back() == ' ') return false;
    const auto stem = ascii_lower(name.substr(0, name.find('.')));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
        stem == "conin$" || stem == "conout$" ||
        ((stem.starts_with("com") || stem.starts_with("lpt")) && stem.size() == 4 &&
         stem.back() >= '0' && stem.back() <= '9')) return false;
  }
  return !std::ranges::any_of(text, [](unsigned char ch) { return ch < 0x20; });
}

PermissionCheck claude_permission(const Config& config, const TurnRequest& turn, std::string_view tool,
                                  const json& input, const std::vector<std::string>& secrets) {
  const auto deny = [](std::string reason) {
    return PermissionCheck{PermissionVerdict::deny, std::move(reason), {}};
  };
  if (!input.is_object()) return deny("invalid input");
  auto copy = input;
  redact_json_strings(copy, secrets);
  if (copy != input || redact_sorted(input.dump(), secrets) != input.dump())
    return deny("request contained a secret");
  if (tool == "StructuredOutput") return {PermissionVerdict::allow, {}, {}};
  if (tool == "Bash") {
    if (turn.access != Access::write) return deny("the task is read-only");
    if (input.contains("dangerouslyDisableSandbox") && field(input, "dangerouslyDisableSandbox") != false)
      return deny("commands cannot disable the sandbox");
    const auto command = string_field(input, "command");
    if (trim(command).empty() || !preview_text(command)) return deny("invalid or oversized command");
    if (config.allow_shell) return {PermissionVerdict::allow, {}, {}};
    const auto cwd = path_to_utf8(turn.workspace);
    if (!local_tool_path(cwd)) return deny("invalid, network or device folder");
    if (redact_sorted(cwd, secrets) != cwd) return deny("request contained a secret");
    return {PermissionVerdict::ask, {}, {PromptKind::command, std::string(command), cwd, {}}};
  }
  const bool write = tool == "Edit" || tool == "Write";
  const bool search = tool == "Glob" || tool == "Grep";
  if (!write && !search && tool != "Read") return deny("unsupported tool");
  if (write && turn.access != Access::write) return deny("the task is read-only");
  const auto path_key = search ? "path" : "file_path";
  const std::string_view pattern = search ? string_field(input, "pattern") : std::string_view{};
  if (search && (pattern.empty() || !preview_text(pattern))) return deny("invalid search pattern");
  if (tool == "Glob") {
    const auto glob = path_from_utf8(pattern);
    if (glob.has_root_path() || std::ranges::any_of(glob, [](const fs::path& part) {
          return part == "..";
        })) return deny("search pattern escapes its folder");
  }
  const auto path = search && !input.contains(path_key) ? path_to_utf8(turn.workspace)
                                                        : std::string(string_field(input, path_key));
  if (!local_tool_path(path)) return deny("invalid, network or device path");
  auto absolute = path_from_utf8(path);
  if (!absolute.is_absolute()) absolute = turn.workspace / absolute;
  const auto shown_path = path_to_utf8(absolute);
  if (!preview_text(shown_path)) return deny("oversized path");
  if (redact_sorted(shown_path, secrets) != shown_path) return deny("request contained a secret");
  if (write) {
    return within_scope(turn, shown_path, true) ? PermissionCheck{PermissionVerdict::allow, {}, {}}
                                               : deny("outside the task's folders");
  }
  // Existing files and directories both use the same canonical comparison.
  std::error_code ec;
  const auto root = real_path(turn.workspace, ec);
  if (ec) return deny("workspace is unavailable");
  const auto resolved = weakly_real_path(absolute, ec);
  if (!ec && !local_tool_path(path_to_utf8(resolved))) return deny("invalid, network or device path");
  if (!ec && within(root, resolved)) return {PermissionVerdict::allow, {}, {}};
  if (!ec && !turn.folders.empty()) {
    for (const WorkspaceFolder& folder : turn.folders) {
      std::error_code folder_ec;
      const auto folder_root = real_path(path_from_utf8(folder.path), folder_ec);
      if (!folder_ec && within(folder_root, resolved)) return {PermissionVerdict::allow, {}, {}};
    }
  }
  std::string preview = std::string(tool) + " " + shown_path;
  if (search) preview += "\nPattern: " + std::string(pattern);
  if (!preview_text(preview)) return deny("oversized preview");
  return {PermissionVerdict::ask, {},
          {PromptKind::read, std::move(preview), path_to_utf8(turn.workspace), {shown_path}}};
}

// ---- Antigravity CLI (Gemini) --------------------------------------------------------------
// `agy acp` speaks the Agent Client Protocol: JSON-RPC 2.0 over stdio.

constexpr std::string_view kGeminiSignIn =
    "Sign in to Gemini: run agy in a terminal, then try again";

// agy writes this form of a Windows path: /C:/folder/file
std::string_view windows_path(std::string_view path) {
#ifdef _WIN32
  const auto letter = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); };
  if (path.size() >= 3 && path[0] == '/' && letter(path[1]) && path[2] == ':') path.remove_prefix(1);
#endif
  return path;
}

// Every path a file request names. agy repeats the one from its input in the
// locations and the diff, and an edit can hold several changes.
std::vector<std::string> antigravity_paths(const json& call, const json& input) {
  std::vector<std::string> paths;
  const auto add = [&](const json& value) {
    if (value.is_null()) return;
    auto path = path_to_utf8(normal_form(path_from_utf8(windows_path(string_value(value)))));
    if (std::ranges::find(paths, path) == paths.end()) paths.push_back(std::move(path));
  };
  paths.push_back(path_to_utf8(
      normal_form(path_from_utf8(windows_path(string_field(input, "Path"))))));
  for (const auto& [list, key] : {std::pair{&field(input, "Edits"), "Path"},
                                  std::pair{&field(call, "locations"), "path"},
                                  std::pair{&field(call, "content"), "path"}})
    if (list->is_array())
      for (const auto& entry : *list)
        if (entry.is_object()) add(field(entry, key));
  return paths;
}

// Gives agy's tools the same rules as Claude's.
PermissionCheck antigravity_permission(const Config& config, const TurnRequest& turn,
                                       std::string_view tool, const json& call, const json& input,
                                       const std::vector<std::string>& secrets) {
  const auto deny = [](std::string reason) {
    return PermissionCheck{PermissionVerdict::deny, std::move(reason), {}};
  };
  if (!input.is_object()) return deny("invalid input");
  auto copy = input;
  redact_json_strings(copy, secrets);
  if (copy != input) return deny("request contained a secret");
  if (tool == "run_command") {
    auto check = claude_permission(config, turn, "Bash",
                                   {{"command", string_field(input, "CommandLine")}}, secrets);
    const auto& folder = field(input, "Cwd");
    if (check.verdict == PermissionVerdict::deny || folder.is_null() || folder == "") return check;
    const std::string cwd(windows_path(string_value(folder)));
    if (!local_tool_path(cwd)) return deny("invalid, network or device folder");
    check.operation.cwd = cwd;
    return check;
  }
  const std::string_view known = tool == "read_file" ? "Read" : tool == "write_file" ? "Write" :
                                 tool == "edit_file" ? "Edit" : "";
  if (known.empty()) return deny("unsupported tool");
  std::optional<PermissionCheck> ask;
  for (const auto& path : antigravity_paths(call, input)) {
    auto check = claude_permission(config, turn, known, {{"file_path", path}}, secrets);
    if (check.verdict == PermissionVerdict::deny) return check;
    if (check.verdict != PermissionVerdict::ask) continue;
    if (ask && ask->operation.text != check.operation.text) return deny("more than one path");
    ask = std::move(check);
  }
  return ask ? *ask : PermissionCheck{PermissionVerdict::allow, {}, {}};
}

}  // namespace

PermissionCheck check_permission(const Config& config, const TurnRequest& turn, std::string_view tool,
                                 std::string_view input_json,
                                 const std::vector<std::string>& secrets) {
  const auto* provider = provider_for(config, turn.provider);
  if (!provider || provider->kind == CliKind::codex)
    return {PermissionVerdict::deny, "unsupported provider", {}};
  auto sorted = secrets;
  sort_secrets(sorted);
  const auto input = json::parse(input_json, nullptr, false);
  if (provider->kind == CliKind::antigravity)
    return antigravity_permission(config, turn, tool, json::object(), input, sorted);
  return claude_permission(config, turn, tool, input, sorted);
}

namespace {

class ClaudeApprovals {
 public:
  using Emit = std::function<void(TurnEvent)>;
  ClaudeApprovals(ProcessInput& input, ApprovalMailbox& mailbox, const Config& config,
                  const TurnRequest& turn, const std::vector<std::string>& secrets,
                  const Emit& emit, std::stop_token stop)
      : input_(input), mailbox_(mailbox), config_(config), turn_(turn), secrets_(secrets),
        emit_(emit), stop_(stop) {}

  ~ClaudeApprovals() { close(stop_.stop_requested() ? PromptState::cancelled : PromptState::withdrawn); }

  bool receive(const json& message) {
    const auto type = string_field(message, "type");
    if (type != "control_request" && type != "control_cancel_request") return false;
    const auto id = std::string(string_field(message, "request_id"));
    if (id.empty() || id.size() > 1024 || redact_sorted(id, secrets_) != id) {
      if (type == "control_request") {
        refusal("permission request", "invalid request id");
        close(PromptState::withdrawn);
        input_.close();
      }
      return true;
    }
    if (type == "control_cancel_request") {
      if (auto item = pending_.find(id); item != pending_.end()) finish(item, PromptState::withdrawn);
      return true;
    }
    if (seen_.size() >= 256 || !seen_.insert(id).second) {
      if (auto item = pending_.find(id); item != pending_.end()) {
        finish(item, PromptState::withdrawn);
        send(id, "deny", "Permission request withdrawn because its id was reused");
      }
      send(id, "deny", "Repeated or excessive permission request");
      refusal("permission request", "repeated or excessive request");
      return true;
    }
    const auto& request = field(message, "request");
    if (string_field(request, "subtype") != "can_use_tool") {
      send(id, "error", "Unsupported control request");
      return true;
    }
    if (stop_.stop_requested() || finished_) {
      send(id, "deny", "Turn ended");
      return true;
    }
    if (timed_out_) {
      send(id, "deny", kEarlierTimedOut);
      emit_(event_with_text(TurnEventKind::notice, kEarlierTimedOut));
      return true;
    }

    const auto tool = string_field(request, "tool_name");
    const auto& input = field(request, "input");
    const auto check = claude_permission(config_, turn_, tool, input, secrets_);
    switch (check.verdict) {
      case PermissionVerdict::allow:
        if (!mailbox_.send_accept([&] { return send(id, "allow", {}, input); },
                                  Clock::time_point::max(), stop_))
          send(id, "deny", "Turn cancelled");
        break;
      case PermissionVerdict::deny: {
        const auto label = tool == "Read" || tool == "Edit" || tool == "Write" ||
                           tool == "Grep" || tool == "Glob" || tool == "Bash" ?
                           tool : std::string_view("tool request");
        send(id, "deny", check.reason);
        refusal(label, check.reason);
        break;
      }
      case PermissionVerdict::ask: {
        Pending pending{approval_handle(), check.operation.kind, std::string(tool), input,
                        Clock::now() + kApprovalTimeout};
        UserPrompt prompt;
        prompt.kind = pending.kind;
        prompt.text = check.operation.text;
        prompt.cwd = check.operation.cwd;
        prompt.deadline_ms = wall_ms() +
            std::chrono::duration_cast<std::chrono::milliseconds>(kApprovalTimeout).count();
        mailbox_.open(pending.handle, pending.deadline);
        auto event = event_with_text(TurnEventKind::approval_opened, {}, pending.handle);
        event.prompt = std::move(prompt);
        pending_.emplace(id, std::move(pending));
        emit_(std::move(event));
        break;
      }
    }
    return true;
  }

  bool waiting() {
    for (auto it = pending_.begin(); it != pending_.end();) {
      const auto& [id, request] = *it;
      if (Clock::now() >= request.deadline) {
        timed_out_ = true;
        send(id, "deny", "Permission request timed out");
        it = finish(it, PromptState::timed_out);
      } else if (const auto decision = mailbox_.take(request.handle)) {
        const bool still_allowed = *decision == ApprovalDecision::approve_once &&
            claude_permission(config_, turn_, request.tool, request.input, secrets_).verdict !=
                PermissionVerdict::deny;
        const auto accepted = still_allowed ?
            mailbox_.send_accept([&] { return send(id, "allow", {}, request.input); },
                                 request.deadline, stop_) : std::nullopt;
        if (!accepted) {
          if (stop_.stop_requested()) {
            it = finish(it, PromptState::cancelled);
            continue;
          }
          if (Clock::now() >= request.deadline) {
            timed_out_ = true;
            send(id, "deny", "Permission request timed out");
            it = finish(it, PromptState::timed_out);
            continue;
          }
          send(id, "deny", "Permission denied");
        }
        it = finish(it, accepted ? (*accepted ? PromptState::approved : PromptState::withdrawn) :
                                    PromptState::denied);
      } else {
        ++it;
      }
    }
    return !pending_.empty();
  }

  void close(PromptState state) {
    finished_ = true;
    while (!pending_.empty()) finish(pending_.begin(), state);
  }

 private:
  struct Pending {
    std::string handle;
    PromptKind kind;
    std::string tool;
    json input;
    Clock::time_point deadline;
  };

  bool send(const std::string& id, std::string_view behavior, std::string_view reason,
            const json& input = nullptr) {
    json response{{"request_id", id}, {"subtype", behavior == "error" ? "error" : "success"}};
    if (behavior == "error") response["error"] = reason;
    else if (behavior == "allow") response["response"] = {{"behavior", behavior}, {"updatedInput", input}};
    else response["response"] = {{"behavior", behavior}, {"message", reason}};
    return input_.write(json{{"type", "control_response"}, {"response", std::move(response)}}.dump() + '\n');
  }

  void refusal(std::string_view label, std::string_view reason) {
    auto message = "Refused without asking: " + std::string(label) + ": " + std::string(reason);
    if (refusals_.insert(message).second) emit_(event_with_text(TurnEventKind::notice, message));
  }

  std::map<std::string, Pending>::iterator finish(std::map<std::string, Pending>::iterator it,
                                                   PromptState state) {
    mailbox_.take(it->second.handle, true);
    auto event = event_with_text(TurnEventKind::approval_closed, {}, it->second.handle);
    event.prompt.emplace();
    event.prompt->kind = it->second.kind;
    event.prompt->state = state;
    emit_(std::move(event));
    return pending_.erase(it);
  }

  ProcessInput& input_;
  ApprovalMailbox& mailbox_;
  const Config& config_;
  const TurnRequest& turn_;
  const std::vector<std::string>& secrets_;
  Emit emit_;
  std::stop_token stop_;
  std::map<std::string, Pending> pending_;
  std::set<std::string> seen_, refusals_;
  bool timed_out_ = false, finished_ = false;
};

bool missing_codex_session(std::string_view message) {
  const auto lower = ascii_lower(message);
  auto detail = trim(lower);
  if (detail.starts_with("error:")) detail = trim(detail.substr(6));
  return detail.starts_with("thread not found") || detail.starts_with("unknown thread") ||
         detail.starts_with("no rollout found") || detail.starts_with("no session found") ||
         detail.starts_with("no saved session found") ||
         (detail.starts_with("thread ") && detail.ends_with(" not found"));
}

std::optional<NativeApprovalOperation> approval_operation(
    const TurnRequest& request, bool command, const json& params,
    const json& item, const std::vector<std::string>& secrets) {
  const auto& decisions = field(params, "availableDecisions");
  if ((!decisions.is_null() && (!decisions.is_array() ||
       std::ranges::find(decisions, "accept") == decisions.end())) ||
      !field(params, "grantRoot").is_null() ||
      !field(params, "additionalPermissions").is_null() ||
      !field(params, "networkApprovalContext").is_null() ||
      !field(params, "proposedExecpolicyAmendment").is_null() ||
      !field(params, "proposedNetworkPolicyAmendments").is_null()) return {};

  constexpr std::size_t preview_limit = 16 * 1024;
  const auto displayable = [](std::string_view text) {
    return std::ranges::none_of(text, [](unsigned char ch) {
      return (ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n') || ch == 0x7f;
    });
  };
  NativeApprovalOperation op{command ? PromptKind::command : PromptKind::file_change};
  if (command) {
    if (string_field(item, "type") != "commandExecution") return {};
    op.text = string_field(params, "command");
    op.cwd = string_field(params, "cwd");
    if (trim(op.text).empty() || op.text.size() > preview_limit ||
        op.text != string_field(item, "command") || op.cwd != string_field(item, "cwd") ||
        !within_scope(request, op.cwd, false)) return {};
  } else {
    if (string_field(item, "type") != "fileChange") return {};
    const auto& changes = field(item, "changes");
    const auto& proposed = field(params, "changes");
    if (!changes.is_array() || changes.empty() || (!proposed.is_null() && proposed != changes))
      return {};
    for (const auto& change : changes) {
      const auto path = string_field(change, "path");
      const auto& patch_kind = field(change, "kind");
      const auto action = string_field(patch_kind, "type");
      const auto& diff = field(change, "diff");
      if ((action != "add" && action != "update" && action != "delete") ||
          !diff.is_string() ||
          (action == "update" && string_value(diff).empty()) ||
          !within_scope(request, path, true)) return {};
      // The preview and scope check cover one path per change. Reject metadata
      // that could describe a second path or an operation we cannot display.
      for (const auto& [key, value] : patch_kind.items()) {
        if (key == "type") continue;
        if ((key != "move_path" && key != "movePath") || !value.is_null()) return {};
      }
      op.paths.emplace_back(path);
      if (!op.text.empty()) op.text += "\n\n";
      op.text += std::string(path) + " (" + std::string(action) + ")\n";
      op.text += string_value(diff);
      if (op.text.size() > preview_limit) return {};
    }
  }
  if (op.text.size() > preview_limit || op.cwd.size() > preview_limit || !displayable(op.text) ||
      redact_sorted(op.text, secrets) != op.text || redact_sorted(op.cwd, secrets) != op.cwd)
    return {};
  return op;
}

class AppApprovals {
 public:
  using Emit = std::function<void(TurnEvent)>;
  AppApprovals(RpcProcess& rpc, ApprovalMailbox& mailbox, const NativeApprovalPolicy& policy,
               const TurnRequest& request, const std::vector<std::string>& secrets,
               const Emit& emit)
      : rpc_(rpc), mailbox_(mailbox), policy_(policy), request_(request),
        secrets_(secrets), emit_(emit) {}

  ~AppApprovals() { close(PromptState::withdrawn); }

  // A typed ID stays scoped to this process and turn, including after closure.
  bool receive(const json& message, bool eligible, bool confirmed,
               std::string_view thread, std::string_view turn) {
    const auto& id = field(message, "id");
    if (!approval_id(id)) return false;
    const auto key = id.dump();
    if (seen_.size() >= 256 || !seen_.insert(key).second) return false;
    if (timed_out_) {
      approval_reply(rpc_, id, false);
      emit_(event_with_text(TurnEventKind::notice, kEarlierTimedOut));
      return true;
    }
    const auto& params = field(message, "params");
    const auto item_id = string_field(params, "itemId");
    if (!eligible || thread.empty() || string_field(params, "threadId") != thread ||
        item_id.empty() || (confirmed && string_field(params, "turnId") != turn)) {
      approval_reply(rpc_, id, false);
      refusal(string_field(message, "method"), "outside the turn's allowed approvals");
      return true;
    }
    Pending pending;
    pending.id = id;
    pending.params = params;
    pending.command = string_field(message, "method") == "item/commandExecution/requestApproval";
    pending.deadline = Clock::now() + 500ms;  // bound the wait for ACK and a correlated item
    pending.handle = approval_handle();
    if (std::ranges::any_of(pending_, [&](const Pending& active) {
          return string_field(active.params, "itemId") == item_id;
        })) return false;
    pending_.push_back(std::move(pending));
    return true;
  }

  void item_started(const json& item) {
    const auto id = string_field(item, "id");
    if (id.empty() || items_.size() >= 256) return;
    const auto [saved, first] = items_.try_emplace(std::string(id), item);
    if (!first && saved->second != item) {
      // An item identity cannot change the operation behind an open preview.
      saved->second = nullptr;
      for (auto it = pending_.begin(); it != pending_.end();) {
        if (!it->sent && string_field(it->params, "itemId") == id) {
          approval_reply(rpc_, it->id, false);
          it = finish(it, PromptState::withdrawn);
        } else {
          ++it;
        }
      }
    }
  }

  void item_completed(const json& item) {
    const auto id = std::string(string_field(item, "id"));
    items_.erase(id);
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (!it->sent && string_field(it->params, "itemId") == id) {
        it = finish(it, PromptState::withdrawn);
      } else {
        ++it;
      }
    }
  }

  void resolved(const json& id) {
    if (!approval_id(id)) return;
    const auto it = std::ranges::find(pending_, id, &Pending::id);
    if (it != pending_.end()) {
      finish(it, it->sent.value_or(PromptState::withdrawn));
    }
  }

  void process(std::string_view turn, bool ready, bool send_decisions, std::stop_token stop) {
    for (auto it = pending_.begin(); it != pending_.end();) {
      auto& p = *it;
      const auto now = Clock::now();
      if (now >= p.deadline) {
        if (!p.sent) {
          approval_reply(rpc_, p.id, false);
          if (p.operation) timed_out_ = true;
        }
        it = finish(it, p.sent == PromptState::approved ? PromptState::uncertain
                       : p.sent.value_or(PromptState::timed_out));
        continue;
      }
      if (!p.operation && ready) {
        const auto item = items_.find(string_field(p.params, "itemId"));
        if (string_field(p.params, "turnId") != turn ||
            (item != items_.end() && !open(p, item->second, now))) {
          approval_reply(rpc_, p.id, false);
          refusal(p.command ? "item/commandExecution/requestApproval" : "item/fileChange/requestApproval",
                  "operation is outside policy or could not be verified");
          it = finish(it, PromptState::denied);
          continue;
        }
      }
      if (p.operation && !p.sent && send_decisions) {
        if (const auto decision = mailbox_.take(p.handle)) {
          const auto accepted = *decision == ApprovalDecision::approve_once && revalidate(p)
                                    ? mailbox_.send_accept([&] { return approval_reply(rpc_, p.id, true); },
                                                           p.deadline, stop)
                                    : std::nullopt;
          if (accepted && !*accepted) {
            it = finish(it, PromptState::uncertain);
            continue;
          }
          if (!accepted) {
            approval_reply(rpc_, p.id, false);
            if (stop.stop_requested() || Clock::now() >= p.deadline) {
              if (!stop.stop_requested()) timed_out_ = true;
              it = finish(it, stop.stop_requested() ? PromptState::cancelled : PromptState::timed_out);
              continue;
            }
          }
          p.sent = accepted ? PromptState::approved : PromptState::denied;
          p.deadline = Clock::now() + 2s;
        }
      }
      ++it;
    }
  }

  void close(PromptState reason, bool decline = false) {
    while (!pending_.empty()) {
      const auto it = pending_.begin();
      if (decline && !it->sent) approval_reply(rpc_, it->id, false);
      finish(it, it->sent == PromptState::approved ? PromptState::uncertain : it->sent.value_or(reason));
    }
  }

 private:
  struct Pending {
    json id, params;
    bool command = false;
    Clock::time_point deadline;
    std::string handle;
    std::optional<NativeApprovalOperation> operation;
    std::optional<PromptState> sent;
  };

  void refusal(std::string_view method, std::string_view reason) {
    const auto tool = method == "item/commandExecution/requestApproval" ? "Codex command" : "Codex file change";
    auto text = "Refused without asking: " + std::string(tool) + ": " + std::string(reason);
    if (refusals_.insert(text).second) emit_(event_with_text(TurnEventKind::notice, text));
  }

  bool revalidate(const Pending& pending) {
    const auto item = items_.find(string_field(pending.params, "itemId"));
    if (item == items_.end() || !host_allows(policy_, request_)) return false;
    const auto op = approval_operation(request_, pending.command,
                                       pending.params, item->second, secrets_);
    return op && host_allows(policy_, request_, &*op);
  }

  bool open(Pending& pending, const json& item, Clock::time_point now) {
    if (!host_allows(policy_, request_)) return false;
    auto op = approval_operation(request_, pending.command, pending.params, item, secrets_);
    if (!op || !host_allows(policy_, request_, &*op)) return false;
    constexpr auto timeout = kApprovalTimeout;
    UserPrompt prompt;
    prompt.kind = op->kind;
    prompt.text = op->text;
    prompt.cwd = op->cwd;
    prompt.deadline_ms = wall_ms() + std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count();
    pending.operation = std::move(op);
    pending.deadline = now + timeout;
    mailbox_.open(pending.handle, pending.deadline);
    auto event = event_with_text(TurnEventKind::approval_opened, {}, pending.handle);
    event.prompt = std::move(prompt);
    emit_(std::move(event));
    return true;
  }

  std::list<Pending>::iterator finish(std::list<Pending>::iterator it, PromptState state) {
    if (it->operation) {
      mailbox_.take(it->handle, true);
      auto event = event_with_text(TurnEventKind::approval_closed, {}, it->handle);
      event.prompt.emplace();
      event.prompt->kind = it->operation->kind;
      event.prompt->state = state;
      emit_(std::move(event));
    }
    return pending_.erase(it);
  }

  RpcProcess& rpc_;
  ApprovalMailbox& mailbox_;
  const NativeApprovalPolicy& policy_;
  const TurnRequest& request_;
  bool timed_out_ = false;
  const std::vector<std::string>& secrets_;
  const Emit& emit_;
  std::set<std::string> seen_, refusals_;
  std::map<std::string, json, std::less<>> items_;
  std::list<Pending> pending_;
};

bool server_request(RpcProcess& rpc, const json& message) {
  const auto method = string_field(message, "method");
  if (!message.contains("id") || method.empty()) return false;
  const auto& id = message["id"];
  if (method == "item/permissions/requestApproval") {
    if (approval_id(id))
      rpc.send({{"id", id}, {"result", {{"permissions", json::object()}, {"scope", "turn"}}}});
  } else if (approval_method(method)) {
    if (approval_id(id)) approval_reply(rpc, id, false);
  }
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

  std::function<void(std::string_view, std::string_view)> report_model;
  LiveSteering* steering;
  ApprovalMailbox& mailbox;
  const NativeApprovalPolicy& approval_policy;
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

// If `reported` is a list of folders that are all in `allowed`. The system follows links before
// "..", so the folders are compared and not their texts. One that cannot be found is refused.
bool only_allowed_roots(const json& reported, const std::vector<std::string>& allowed) {
  const auto resolve = [](std::string_view text) -> std::optional<std::string> {
    const auto path = path_from_utf8(text);
    if (text.find('\0') != std::string_view::npos || !path.is_absolute()) return std::nullopt;
    std::error_code error;
    const auto resolved = real_path(path, error);
    if (error) return std::nullopt;
    return path_to_utf8(resolved);
  };
  if (!reported.is_array()) return false;
  std::vector<std::string> approved;
  for (const std::string& root : allowed) {
    auto resolved = resolve(root);
    if (!resolved) return false;
    approved.push_back(std::move(*resolved));
  }
  return std::ranges::all_of(reported, [&](const json& root) {
    if (!root.is_string()) return false;
    const auto resolved = resolve(string_value(root));
    return resolved && std::ranges::any_of(approved, [&](const std::string& path) {
      return same_path_name(*resolved, path);
    });
  });
}

std::optional<TurnEvent> AppTurn::run(ProcessSpec process, const TurnRequest& request,
                                     const ProviderConfig& provider, std::stop_token stop) {
  const auto prompt = std::move(process.stdin_text);
  const auto schema = json::parse(request.schema, nullptr, false);
  if (!schema.is_object()) return finished(TurnOutcome::failed, "Invalid Codex output schema");
  app_server_args(process, effective_auto_compact(provider));
  process.waiting = [&] { return mailbox.waiting(); };
  RpcProcess rpc(process);
  const bool write = request.access == Access::write;
  const bool consent = write && host_allows(approval_policy, request);
  const char* policy = consent ? "on-request" : "never";
  AppApprovals approvals(rpc, mailbox, approval_policy, request, secrets, emit);
  const auto cwd = path_to_utf8(request.workspace);
  json thread_params{{"cwd", cwd}, {"approvalPolicy", policy},
                     {"sandbox", write ? "workspace-write" : "read-only"}};
  if (consent) thread_params["approvalsReviewer"] = "user";
  if (!provider.model.empty()) thread_params["model"] = provider.model;
  if (!request.session.empty()) thread_params["threadId"] = request.session;
  json sandbox{{"type", write ? "workspaceWrite" : "readOnly"}, {"networkAccess", false}};
  std::vector<std::string> allowed_roots;
  if (write) {
    allowed_roots.push_back(cwd);
    for (const WorkspaceFolder& folder : writable_other_folders(request)) {
      allowed_roots.push_back(folder.path);
    }
    sandbox["writableRoots"] = allowed_roots;
  }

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
  bool rerouted = false;
  std::string thread_model, thread_effort;
  bool interrupt_sent = false;
  bool interrupt_queued = false;
  bool steering_supported = true;
  bool mentioned_permission_refusal = false;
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
    if (string_field(data, "threadId") != thread) return;
    if (method == "serverRequest/resolved") {
      const auto& turn_id = field(data, "turnId");
      if (turn_id.is_null() || turn_id == turn) approvals.resolved(field(data, "requestId"));
      return;
    }
    if (terminal) return;
    if (method == "thread/settings/updated") {
      const auto& settings = field(data, "threadSettings");
      report_model(rerouted ? std::string_view() : string_field(settings, "model"),
                   string_field(settings, "effort"));
      return;
    }
    if (method == "model/rerouted" && string_field(data, "turnId") == turn) {
      const auto model = string_field(data, "toModel");
      if (!model.empty()) {
        rerouted = true;
        report_model(model, {});
      }
      return;
    }
    const auto& info = field(data, "turn");
    if (method == "turn/completed" && string_field(info, "id") == turn) {
      close_steering();
      terminal = complete(info);
      completed_until = Clock::now() + 2s;
    } else if (string_field(data, "turnId") == turn) {
      const auto& tool = field(data, "item");
      const auto type = string_field(tool, "type");
      if (consent && (type == "commandExecution" || type == "fileChange")) {
        if (method == "item/started") {
          approvals.item_started(tool);
          return;
        }
        if (method == "item/completed") approvals.item_completed(tool);
      }
      notification(method, data);
    }
  };

  for (;;) {
    const auto now = Clock::now();
    if (stop.stop_requested() && !interrupt_sent) {
      interrupt_sent = true;
      cancel_until = now + 500ms;
      approvals.close(PromptState::cancelled, true);
      close_steering();
      if (!start_sent) return fallback();
      interrupt();
    }
    if (!terminal && !interrupt_sent && !rpc.exit()) approvals.process(turn, confirmed, false, stop);
    if (now >= offer_until || now >= completed_until) resolve_offer(TurnEventKind::steer_uncertain);
    if (terminal && !offered) {
      approvals.close(PromptState::withdrawn);
      close_steering();
      rpc.close(stop.stop_requested() ? 0ms : 500ms);
      return stop.stop_requested() ? finished(TurnOutcome::cancelled, "Cancelled")
                                    : std::move(*terminal);
    }
    const auto exit = rpc.exit();
    if (exit || now >= cancel_until) {
      const bool timed_out = exit && (exit->reason == ProcessExit::Reason::idle_timeout ||
                                     exit->reason == ProcessExit::Reason::total_timeout);
      approvals.close(timed_out ? PromptState::timed_out : PromptState::withdrawn);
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
    if (!message) {
      if (!interrupt_sent && !terminal && !rpc.exit())
        approvals.process(turn, confirmed, true, stop);
      continue;
    }
    if (message->contains("id") && approval_method(string_field(*message, "method"))) {
      if (!approvals.receive(*message, consent && start_sent && !interrupt_sent && !terminal,
                             confirmed, thread, turn))
        return finished(TurnOutcome::failed, "Invalid Codex approval request");
      continue;
    }
    if (!mentioned_permission_refusal && message->contains("id") &&
        string_field(*message, "method") == "item/permissions/requestApproval") {
      mentioned_permission_refusal = true;
      emit(event_with_text(TurnEventKind::notice,
          "Refused without asking: Codex permissions request: only a single command or file change can be approved"));
    }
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
      if (!request.session.empty() && error.is_object()) {
        const auto reason = string_field(error, "message");
        const bool lost = missing_codex_session(reason);
        if (lost || field(error, "code") != -32601) {
          auto end = finished(TurnOutcome::failed, reason);
          end.session_lost = lost;
          return end;
        }
      }
      thread = string_field(field(result, "thread"), "id");
      const auto& effective = field(result, "sandbox");
      if (thread.empty() || (!request.session.empty() && thread != request.session) ||
          field(result, "approvalPolicy") != policy ||
          (consent && field(result, "approvalsReviewer") != "user") ||
          field(effective, "type") != sandbox["type"] ||
          field(effective, "networkAccess") != false) return fallback();
      if (write) {
        const auto& roots = field(effective, "writableRoots");
        if (!roots.is_null() && !only_allowed_roots(roots, allowed_roots)) return fallback();
      }
      const auto named_model = string_field(result, "model");
      if (provider.model.empty() || provider.model == named_model) thread_model = named_model;
      if (provider.effort.empty()) thread_effort = string_field(result, "reasoningEffort");
      json params{{"threadId", thread}, {"cwd", cwd}, {"approvalPolicy", policy},
                  {"input", text_input(prompt)}, {"outputSchema", schema}, {"sandboxPolicy", sandbox}};
      if (consent) params["approvalsReviewer"] = "user";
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
      report_model(thread_model, thread_effort);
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

AccountReply read_codex_account(ProcessSpec process, std::stop_token stop) {
  app_server_args(process);
  process.total_timeout = 8s;
  process.idle_timeout = 8s;
  RpcProcess rpc(process);
  if (!rpc.initialize()) return {{}, false, "Could not start Codex"};
  const auto until = Clock::now() + 8s;
  while (!stop.stop_requested() && Clock::now() < until) {
    const auto message = rpc.next(until, stop);
    if (!message) break;
    if (server_request(rpc, *message)) continue;
    if (field(*message, "id") == 1) {
      if (!field(*message, "result").is_object() || !rpc.send({{"method", "initialized"}}) ||
          !rpc.send({{"id", 2}, {"method", "account/rateLimits/read"}}))
        return {{}, false, "Codex sent usage in an unknown format"};
    } else if (field(*message, "id") == 2) {
      auto reply = parse_codex_account(message->dump(), wall_ms());
      rpc.close(250ms);
      return reply;
    }
  }
  const auto exit = rpc.exit();
  if (exit && exit->reason == ProcessExit::Reason::start_failed)
    return {{}, false, "Could not start Codex"};
  if (!exit || exit->reason == ProcessExit::Reason::idle_timeout ||
      exit->reason == ProcessExit::Reason::total_timeout)
    return {{}, false, "Codex did not answer in time"};
  return {{}, false, "Codex closed before reporting usage"};
}

// agy has no tool that lists a folder, and commands need the user. Broad folders come
// first, so that a big workspace is cut at its depths.
void append_folder_listing(const fs::path& root, std::string_view root_prefix, std::size_t limit,
                           Clock::time_point until, std::string& out, bool& cut) {
  static const std::set<std::string, std::less<>> skipped{
      ".git", ".hg", ".svn", ".vs", ".idea", ".cache", ".nexus", ".venv", "venv", "node_modules",
      "__pycache__", "build", "dist", "out", "target", "bin", "obj"};
  std::deque<fs::path> folders{fs::path{}};
  const std::size_t start_size = out.size();
  while (!folders.empty()) {
    const auto folder = std::move(folders.front());
    folders.pop_front();
    std::vector<fs::path> files, inner;
    std::error_code error;
    for (fs::directory_iterator it(root / folder, fs::directory_options::skip_permission_denied, error),
         end; !error && it != end; it.increment(error)) {
      if (Clock::now() >= until || files.size() + inner.size() >= 4000) {
        cut = true;
        return;
      }
      std::error_code ignored;
      const auto type = it->symlink_status(ignored).type();
      if (is_link(it->path()) || (type != fs::file_type::regular && type != fs::file_type::directory))
        continue;
      const auto name = it->path().filename();
      if (type == fs::file_type::regular) files.push_back(name);
      else if (!skipped.contains(ascii_lower(path_to_utf8(name)))) inner.push_back(folder / name);
    }
    std::ranges::sort(files);
    std::ranges::sort(inner);
    std::move(inner.begin(), inner.end(), std::back_inserter(folders));
    if (files.empty()) continue;
    std::string line;
    if (root_prefix.empty()) {
      line = folder.empty() ? std::string("./") : forward_slashes(path_to_utf8(folder)) + "/";
    } else {
      line = std::string(root_prefix);
      if (!folder.empty()) line += forward_slashes(path_to_utf8(folder)) + "/";
    }
    line += ": ";
    for (std::size_t i = 0; i < files.size(); ++i) {
      const auto name = path_to_utf8(files[i]);
      if ((out.size() - start_size) + line.size() + name.size() + 2 > limit) {
        cut = true;
        out += line + "\n";
        return;
      }
      if (i) line += ", ";
      line += name;
    }
    out += line + "\n";
  }
}

std::string workspace_listing(const TurnRequest& request) {
  constexpr std::size_t limit = 32 * 1024;
  const auto until = Clock::now() + 2s;
  std::string text;
  bool cut = false;
  if (request.folders.empty()) {
    append_folder_listing(request.workspace, {}, limit, until, text, cut);
    if (text.empty()) return {};
    return "\n\nYou have no tool that lists folders. These are the files of the workspace, "
           "without build and dependency folders" +
           std::string(cut ? ", and the list is not complete" : "") + ":\n" + text;
  }
  std::size_t remaining = limit;
  for (std::size_t i = 0; i < request.folders.size(); ++i) {
    const std::size_t left = request.folders.size() - i;
    const std::size_t budget = remaining / left;
    const std::size_t before = text.size();
    append_folder_listing(path_from_utf8(request.folders[i].path),
                          request.folders[i].name + "/", budget, until, text, cut);
    const std::size_t used = text.size() - before;
    remaining = used >= remaining ? 0 : remaining - used;
  }
  if (text.empty()) return {};
  return "\n\nYou have no tool that lists folders. These are the files of the workspace folders, "
         "without build and dependency folders" +
         std::string(cut ? ", and the list is not complete" : "") + ":\n" + text;
}

// Rules that agy enforces itself. Without them it writes files without asking anyone.
std::string antigravity_settings(bool write) {
  const auto ask = write ? json::array({"write_file(*)", "read_file(*)", "command(*)"})
                         : json::array({"read_file(*)"});
  auto deny = json::array({"read_url(*)", "execute_url(*)", "mcp(*)"});
  if (!write) deny.insert(deny.end(), {"write_file(*)", "command(*)"});
  return json{{"permissions", {{"ask", ask}, {"deny", deny}}}}.dump(2) + "\n";
}

// Other turns may be reading the file, so it is replaced only when it differs.
bool write_antigravity_settings(const fs::path& path, const std::string& text) {
  const auto current = [&] {
    std::ifstream in(path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()} == text;
  };
  if (current()) return true;
  std::error_code error;
  fs::create_directories(path.parent_path(), error);
  if (error) return false;
  std::string detail;
  return replace_file(path, text, detail) || current();
}

TurnEvent antigravity_failure(const json& error) {
  std::string message(string_field(error, "message"));
  const auto lower = ascii_lower(error.dump(-1, ' ', false, json::error_handler_t::replace));
  const auto says = [&](std::string_view part) { return lower.find(part) != lower.npos; };
  if (field(error, "code") == -32000 || says("authentication required") || says("unauthenticated"))
    return finished(TurnOutcome::unavailable, kGeminiSignIn);
  if (message.empty()) message = "Gemini could not run the turn";
  if (says("quota") || says("resource_exhausted") || says("resource exhausted") || says("429") ||
      says("rate limit") || says("usage limit")) return finished(TurnOutcome::limited, message);
  return finished(TurnOutcome::failed, message);
}

bool missing_antigravity_session(const json& error) {
  const auto lower = ascii_lower(string_field(error, "message"));
  return field(error, "code") == -32002 || lower.starts_with("session not found") ||
         lower.starts_with("failed to read session");
}

class AcpApprovals {
 public:
  using Emit = std::function<void(TurnEvent)>;
  AcpApprovals(RpcProcess& rpc, ApprovalMailbox& mailbox, const Config& config,
               const TurnRequest& turn, fs::path skills, const std::vector<std::string>& secrets,
               const Emit& emit, std::stop_token stop)
      : rpc_(rpc), mailbox_(mailbox), config_(config), turn_(turn), skills_(std::move(skills)),
        secrets_(secrets), emit_(emit), stop_(stop) {}

  ~AcpApprovals() { close(stop_.stop_requested() ? PromptState::cancelled : PromptState::withdrawn); }

  void receive(const json& message, bool active) {
    const auto& id = field(message, "id");
    const auto& params = field(message, "params");
    Pending pending;
    pending.id = id;
    pending.call = field(params, "toolCall");
    pending.tool = string_field(pending.call, "name");
    pending.call_id = string_field(pending.call, "toolCallId");
    pending.deadline = Clock::now() + kApprovalTimeout;
    const auto& options = field(params, "options");
    if (options.is_array())
      for (const auto& option : options) {
        if (field(option, "kind") == "allow_once") pending.allow = string_field(option, "optionId");
        if (field(option, "kind") == "reject_once") pending.reject = string_field(option, "optionId");
      }
    if (!approval_id(id) || seen_.size() >= 1024 || !seen_.insert(id.dump()).second)
      return refuse(pending, "invalid, repeated or excessive request");
    if (!active || stop_.stop_requested()) {
      answer(pending, {});
      return;
    }
    if (timed_out_) {
      answer(pending, pending.reject);
      refusals_.emplace_back(kEarlierTimedOut);
      emit_(event_with_text(TurnEventKind::notice, kEarlierTimedOut));
      return;
    }
    auto check = verify(pending);
    if (pending.allow.empty()) check = {PermissionVerdict::deny, "it cannot be approved once", {}};
    if (check.verdict == PermissionVerdict::deny) return refuse(pending, check.reason);
    if (check.verdict == PermissionVerdict::allow) {
      accept(pending, Clock::time_point::max());
      return;
    }
    pending.handle = approval_handle();
    pending.kind = check.operation.kind;
    UserPrompt prompt;
    prompt.kind = check.operation.kind;
    prompt.text = std::move(check.operation.text);
    prompt.cwd = std::move(check.operation.cwd);
    prompt.deadline_ms = wall_ms() +
        std::chrono::duration_cast<std::chrono::milliseconds>(kApprovalTimeout).count();
    mailbox_.open(pending.handle, pending.deadline);
    auto event = event_with_text(TurnEventKind::approval_opened, {}, pending.handle);
    event.prompt = std::move(prompt);
    pending_.push_back(std::move(pending));
    emit_(std::move(event));
  }

  void process() {
    for (auto it = pending_.begin(); it != pending_.end();) {
      const auto decision = mailbox_.take(it->handle);
      if (!decision && Clock::now() < it->deadline) {
        ++it;
        continue;
      }
      auto state = PromptState::denied;
      if (!decision) state = PromptState::timed_out;
      else if (*decision == ApprovalDecision::approve_once &&
               verify(*it).verdict != PermissionVerdict::deny) {
        if (accept(*it, it->deadline)) state = PromptState::approved;
        else state = stop_.stop_requested() ? PromptState::cancelled : PromptState::timed_out;
      }
      if (state == PromptState::timed_out) timed_out_ = true;
      if (state != PromptState::approved) {
        answer(*it, state == PromptState::cancelled ? std::string{} : it->reject);
        refusals_.push_back(state == PromptState::timed_out ? "Nobody answered the request"
                                                            : "The user refused the request");
      }
      it = finish(it, state);
    }
  }

  void close(PromptState state) {
    while (!pending_.empty()) {
      answer(pending_.front(), {});
      finish(pending_.begin(), state);
    }
  }

  bool approved(std::string_view call) const { return approved_.contains(call); }
  bool refused() const { return !refusals_.empty(); }
  std::vector<std::string> take_refusals() { return std::exchange(refusals_, {}); }

 private:
  struct Pending {
    json id, call;
    std::string tool, call_id, allow, reject, handle;
    PromptKind kind = PromptKind::command;
    Clock::time_point deadline;
  };

  PermissionCheck verify(const Pending& pending) const {
    const auto& input = field(pending.call, "rawInput");
    auto check = antigravity_permission(config_, turn_, pending.tool, pending.call, input, secrets_);
    // The model reads the manuals of its own tools, which come with agy.
    if (check.verdict == PermissionVerdict::ask && pending.tool == "read_file" &&
        std::ranges::all_of(antigravity_paths(pending.call, input), [&](const std::string& path) {
          std::error_code error;
          const auto resolved = weakly_real_path(path_from_utf8(path), error);
          if (error) return false;
          const auto root = weakly_real_path(skills_, error);
          return !error && within(root, resolved);
        })) return {PermissionVerdict::allow, {}, {}};
    return check;
  }

  // An empty option cancels the request.
  bool answer(const Pending& pending, const std::string& option) {
    json outcome{{"outcome", option.empty() ? "cancelled" : "selected"}};
    if (!option.empty()) outcome["optionId"] = option;
    return rpc_.send({{"jsonrpc", "2.0"}, {"id", pending.id}, {"result", {{"outcome", outcome}}}});
  }

  bool accept(const Pending& pending, Clock::time_point deadline) {
    const auto sent = mailbox_.send_accept([&] { return answer(pending, pending.allow); },
                                           deadline, stop_);
    if (sent.value_or(false)) approved_.insert(pending.call_id);
    return sent.value_or(false);
  }

  void refuse(const Pending& pending, std::string_view reason) {
    answer(pending, pending.reject);
    const auto label = pending.tool == "read_file" || pending.tool == "write_file" ||
                       pending.tool == "edit_file" || pending.tool == "run_command"
                           ? pending.tool : std::string("tool request");
    auto text = "Refused without asking: " + label + ": " + std::string(reason);
    refusals_.push_back(label + ": " + std::string(reason));
    if (noted_.insert(text).second) emit_(event_with_text(TurnEventKind::notice, text));
  }

  std::list<Pending>::iterator finish(std::list<Pending>::iterator it, PromptState state) {
    mailbox_.take(it->handle, true);
    auto event = event_with_text(TurnEventKind::approval_closed, {}, it->handle);
    event.prompt.emplace();
    event.prompt->kind = it->kind;
    event.prompt->state = state;
    emit_(std::move(event));
    return pending_.erase(it);
  }

  RpcProcess& rpc_;
  ApprovalMailbox& mailbox_;
  const Config& config_;
  const TurnRequest& turn_;
  const fs::path skills_;
  const std::vector<std::string>& secrets_;
  const Emit& emit_;
  std::stop_token stop_;
  std::list<Pending> pending_;
  std::set<std::string> seen_, noted_;
  std::set<std::string, std::less<>> approved_;
  std::vector<std::string> refusals_;
  bool timed_out_ = false;
};

class AcpTurn {
 public:
  using Emit = std::function<void(TurnEvent)>;
  AcpTurn(const Config& config, const TurnRequest& request, const ProviderConfig& provider,
          ApprovalMailbox& mailbox, const std::vector<std::string>& secrets,
          const std::vector<std::string>& stream_secrets,
          std::function<void(std::string_view, std::string_view)> report_model, Emit emit,
          std::stop_token stop)
      : config_(config), request_(request), provider_(provider), mailbox_(mailbox),
        secrets_(secrets), stream_secrets_(stream_secrets), report_model_(std::move(report_model)),
        emit_(std::move(emit)), stop_(stop) {}

  // `folder` is private to Nexus: it holds the rules and agy's own copy of the sessions.
  TurnEvent run(ProcessSpec process, const fs::path& folder) {
    const bool write = request_.access == Access::write;
    const std::string rules = write ? "write" : "read";
    const auto home = folder / "antigravity-cli";
    if (!write_antigravity_settings(home / rules / "settings.json", antigravity_settings(write)))
      return finished(TurnOutcome::unavailable, "Could not write the Gemini permission rules");
    auto prompt = std::move(process.stdin_text);
    process.stdin_text.clear();
    prompt += instructions();
    process.args.insert(process.args.end(),
                        {"--gemini-dir", path_to_utf8(folder), "--cli_dir_name", rules});
    process.waiting = [this] { return mailbox_.waiting(); };
    RpcProcess rpc(process);
    AcpApprovals approvals(rpc, mailbox_, config_, request_, home / "builtin", secrets_, emit_, stop_);
    rpc_ = &rpc;
    approvals_ = &approvals;
    auto end = converse(std::move(prompt));
    approvals.close(stop_.stop_requested() ? PromptState::cancelled : PromptState::withdrawn);
    const bool exited = rpc.exit().has_value();
    if (!exited) rpc.close(stop_.stop_requested() || violation_ ? 0ms : 2000ms);
    if (stop_.stop_requested()) return finished(TurnOutcome::cancelled, "Cancelled");
    return end;
  }

 private:
  static constexpr int kFollowUps = 5;

  std::string instructions() const {
    std::string text;
    const bool write = request_.access == Access::write;
    if (request_.session.empty()) text += workspace_listing(request_);
    if (!write)
      text += "\n\nThis turn is read-only. Commands and changes to files are refused. Read files "
              "with read_file.";
    else if (!config_.allow_shell)
      text += "\n\nEach shell command waits for the user's approval. Run only the commands you need, "
              "do not use commands to list, read or change files, and say which checks you could "
              "not run.";
    if (!trim(request_.schema).empty())
      text += "\n\nYour final message must be one JSON value that matches this JSON Schema, without "
              "any other text and without a code fence:\n" + request_.schema;
    return redact_sorted(std::move(text), secrets_);
  }

  TurnEvent converse(std::string prompt) {
    auto reply = call("initialize", {{"protocolVersion", 1}, {"clientCapabilities", json::object()},
                                     {"clientInfo", {{"name", "nexus"}, {"title", "The Nexus"},
                                                     {"version", "1"}}}});
    if (!reply) return broken();
    if (const auto& error = field(*reply, "error"); error.is_object()) return antigravity_failure(error);

    const auto& init_result = field(*reply, "result");
    const bool supports_additional =
        field(field(field(init_result, "agentCapabilities"), "sessionCapabilities"),
              "additionalDirectories")
            .is_object();

    const bool resume = !request_.session.empty();
    const char* method = resume ? "session/resume" : "session/new";
    json params{{"cwd", path_to_utf8(request_.workspace)}, {"mcpServers", json::array()}};
    if (resume) params["sessionId"] = request_.session;
    const auto others = other_folders(request_);
    bool sent_additional = false;
    if (!others.empty()) {
      if (supports_additional) {
        json dirs = json::array();
        for (const WorkspaceFolder& folder : others) dirs.push_back(folder.path);
        params["additionalDirectories"] = std::move(dirs);
        sent_additional = true;
      } else {
        emit_(event_with_text(TurnEventKind::notice,
                              "Gemini was not told about the other folders of this workspace"));
      }
    }
    reply = call(method, params);
    if (!reply) return broken();
    if (const auto& error = field(*reply, "error");
        error.is_object() && sent_additional && field(error, "code") == -32602) {
      params.erase("additionalDirectories");
      emit_(event_with_text(TurnEventKind::notice,
                            "Gemini was not told about the other folders of this workspace"));
      reply = call(method, params);
      if (!reply) return broken();
    }
    if (const auto& error = field(*reply, "error"); error.is_object()) {
      auto end = antigravity_failure(error);
      end.session_lost = resume && missing_antigravity_session(error);
      return end;
    }
    const auto& result = field(*reply, "result");
    session_ = resume ? request_.session : std::string(string_field(result, "sessionId"));
    if (session_.empty()) return finished(TurnOutcome::failed, "Gemini did not start a session");
    options_ = field(result, "configOptions");

    // In this mode agy asks about everything the rules name.
    for (const auto& [option, value, name] :
         {std::tuple<const char*, std::string, const char*>{"model", provider_.model, "model"},
          {"mode", "default", "permission mode"}, {"thought_level", provider_.effort, "effort"}}) {
      if (value.empty()) continue;
      if (auto problem = choose(option, value, name)) return std::move(*problem);
    }
    report_options();
    emit_(event_with_text(TurnEventKind::session, {}, session_));

    for (int follow_ups = 0;; ++follow_ups) {
      prompting_ = true;
      reply = call("session/prompt", {{"sessionId", session_}, {"prompt", text_input(prompt)}}, true);
      prompting_ = false;
      if (violation_)
        return finished(TurnOutcome::failed,
                        "Stopped: Gemini used " + *violation_ + " without permission from Nexus");
      if (!reply) return broken();
      flush();
      if (const auto& error = field(*reply, "error"); error.is_object()) return antigravity_failure(error);
      const auto& done = field(*reply, "result");
      count(field(done, "usage"));
      done_ = tokens_;
      const auto reason = string_field(done, "stopReason");
      if (reason != "end_turn")
        return finished(TurnOutcome::failed, "Gemini stopped early: " +
                        std::string(reason.empty() ? "no reason given" : reason));
      if (last_text_) break;
      if (follow_ups == kFollowUps)
        return finished(TurnOutcome::failed, "Gemini completed without a final answer");
      // A refusal ends agy's turn at once. Claude and Codex would go on with the rest.
      prompt.clear();
      for (const auto& refusal : approvals_->take_refusals()) prompt += "Refused: " + refusal + "\n";
      prompt += prompt.empty() ? "Finish the task and give the final message in the required form."
                               : "This is final: do not try it again or work around it. Continue without "
                                 "it, then give the final message in the required form and say in it "
                                 "what you could not do.";
      prompt = redact_sorted(std::move(prompt), secrets_);
    }

    auto tokens = tokens_;
    tokens.final = true;
    emit_(token_event(tokens));
    if (tokens.input_tokens && tokens.output_tokens) {
      TurnEvent billed;
      billed.kind = TurnEventKind::usage;
      billed.usage.input_tokens = *tokens.input_tokens;
      billed.usage.output_tokens = *tokens.output_tokens;
      emit_(std::move(billed));
    }
    return answer(*last_text_);
  }

  bool notify(std::string_view method, json params) {
    return rpc_->send({{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
  }

  // Sends one request and handles everything else until its reply. No value: the
  // process ended, the turn was cancelled, or a setup request took too long.
  std::optional<json> call(std::string_view method, json params, bool prompt = false) {
    if (stop_.stop_requested()) return {};
    const int id = next_id_++;
    if (!rpc_->send({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}}))
      return {};
    const auto until = prompt ? Clock::time_point::max() : Clock::now() + 60s;
    auto cancel_until = Clock::time_point::max();
    bool cancelling = false;
    for (;;) {
      if ((stop_.stop_requested() || violation_) && !cancelling) {
        if (!prompt) return {};
        cancelling = true;
        cancel_until = Clock::now() + 1s;
        approvals_->close(PromptState::cancelled);
        notify("session/cancel", {{"sessionId", session_}});
      }
      if (rpc_->exit() || Clock::now() >= std::min(until, cancel_until)) return {};
      if (!cancelling) approvals_->process();
      auto message = rpc_->next(Clock::now() + 20ms, cancelling ? std::stop_token{} : stop_);
      if (!message) continue;
      if (message->contains("method")) {
        const auto name = string_field(*message, "method");
        if (name == "session/request_permission" && message->contains("id")) {
          flush();
          approvals_->receive(*message, prompting_ && !cancelling);
          if (approvals_->refused()) last_text_.reset();
        } else if (message->contains("id")) {
          rpc_->send({{"jsonrpc", "2.0"}, {"id", field(*message, "id")},
                      {"error", {{"code", -32601}, {"message", "Unsupported request"}}}});
        } else if (name == "session/update" && !cancelling) {
          const auto& data = field(*message, "params");
          if (string_field(data, "sessionId") == session_) update(field(data, "update"));
        }
      } else if (field(*message, "id") == id) {
        return message;
      }
    }
  }

  TurnEvent broken() {
    if (stop_.stop_requested()) return finished(TurnOutcome::cancelled, "Cancelled");
    // A refused write can come just before the end of the process is known.
    const auto until = Clock::now() + 500ms;
    while (!rpc_->exit() && Clock::now() < until) rpc_->next(until, stop_);
    const auto exit = rpc_->exit();
    if (!exit) return finished(TurnOutcome::failed, "The Antigravity CLI did not answer in time");
    if (exit->reason == ProcessExit::Reason::idle_timeout)
      return finished(TurnOutcome::timed_out,
                      "No output for " + std::to_string(config_.limits.idle_minutes) + " minutes");
    if (exit->reason == ProcessExit::Reason::total_timeout)
      return finished(TurnOutcome::timed_out,
                      "Stopped after " + std::to_string(config_.limits.turn_minutes) + " minutes");
    if (exit->reason == ProcessExit::Reason::exited && exit->code == 0)
      return finished(TurnOutcome::failed, "The Antigravity CLI disconnected");
    auto copy = *exit;
    copy.stderr_tail = redact_stderr(std::move(copy.stderr_tail), stream_secrets_);
    return Parser(CliKind::antigravity).finish(copy);
  }

  std::string_view current(std::string_view option) const {
    if (options_.is_array())
      for (const auto& entry : options_)
        if (string_field(entry, "id") == option) return string_field(entry, "currentValue");
    return {};
  }

  void report_options() { report_model_(current("model"), current("thought_level")); }

  std::optional<TurnEvent> choose(std::string_view option, const std::string& value,
                                  std::string_view name) {
    if (current(option) == value) return {};
    const auto reply = call("session/set_config_option",
                            {{"sessionId", session_}, {"configId", option}, {"value", value}});
    if (!reply) return broken();
    const auto refused = "Gemini did not accept the " + std::string(name) + " \"" + value + "\"";
    if (const auto& error = field(*reply, "error"); error.is_object()) {
      auto end = antigravity_failure(error);
      if (end.outcome == TurnOutcome::failed) end.text = refused + ": " + end.text;
      return end;
    }
    options_ = field(field(*reply, "result"), "configOptions");
    if (current(option) == value) return {};
    return finished(TurnOutcome::failed, refused);
  }

  void update(const json& data) {
    const auto type = string_field(data, "sessionUpdate");
    if (type == "config_option_update") {
      // Replies are authoritative during setup; an older update can arrive before them.
      if (!prompting_ || !field(data, "configOptions").is_array()) return;
      options_ = field(data, "configOptions");
      report_options();
    } else if (!prompting_) {
      return;
    } else if (type == "agent_message_chunk") {
      chunk(string_field(data, "messageId"), string_field(field(data, "content"), "text"));
    } else if (type == "tool_call" || type == "tool_call_update") {
      tool(data);
    } else if (type == "usage_update") {
      count(field(field(field(data, "_meta"), "antigravity"), "turnUsage"));
    }
  }

  void chunk(std::string_view id, std::string_view text) {
    if (id != message_id_) flush();
    if (message_.empty()) {
      const auto start = text.find_first_not_of(" \t\r\n");
      if (start == text.npos) return;
      text.remove_prefix(start);
      message_id_ = id;
      ref_ = "m" + std::to_string(++messages_);
    }
    message_ += text;
    const auto delta = safe_delta(held_, text, stream_secrets_);
    if (!delta.empty()) emit_(event_with_text(TurnEventKind::text_delta, delta, ref_));
  }

  void flush() {
    if (message_.empty()) return;
    emit_(event_with_text(TurnEventKind::text, message_, ref_));
    last_text_ = std::exchange(message_, {});
    held_.clear();
  }

  void tool(const json& data) {
    flush();
    const auto id = string_field(data, "toolCallId");
    if (id.empty()) return;
    const auto name = string_field(data, "name"), status = string_field(data, "status"),
               kind = string_field(data, "kind");
    if (tools_.emplace(id).second) {
      auto input = field(data, "rawInput");
      redact_json_strings(input, stream_secrets_);
      emit_(event_with_text(TurnEventKind::tool_started, tool_label(name, input), id));
    }
    if (status != "completed" && status != "failed") return;
    const bool changes = name == "write_file" || name == "edit_file" || name == "run_command" ||
                         name == "call_mcp_tool" || kind == "edit" || kind == "delete" || kind == "move";
    if (status == "completed" && changes && !approvals_->approved(id))
      violation_ = name.empty() ? "a tool" : std::string(name);
    if (!done_tools_.emplace(id).second) return;
    const auto& output = field(data, "rawOutput");
    const auto& code = field(output, "exit_code");
    auto event = event_with_text(TurnEventKind::tool_finished,
        output.is_string() ? string_value(output) : string_field(output, "output"), id);
    event.error = status == "failed" || (code.is_number() && code != 0);
    emit_(std::move(event));
  }

  static std::string tool_label(std::string_view name, const json& input) {
    if (name == "read_file") return label("Read", windows_path(string_field(input, "Path")));
    if (name == "write_file") return label("Write", windows_path(string_field(input, "Path")));
    if (name == "edit_file") return label("Edit", windows_path(string_field(input, "Path")));
    if (name == "run_command") return label("Shell", string_field(input, "CommandLine"));
    if (name == "search_web") return label("Search", string_field(input, "Query"));
    std::string words(name.empty() ? std::string_view("tool") : name);
    std::ranges::replace(words, '_', ' ');
    if (words.front() >= 'a' && words.front() <= 'z') words.front() -= 'a' - 'A';
    return label(words, {});
  }

  // The counts of agy start again with each prompt; `done_` holds the earlier ones.
  void count(const json& usage) {
    if (!usage.is_object()) return;
    auto input = counter(usage, "inputTokens");
    for (const auto* key : {"cachedReadTokens", "cachedWriteTokens"})
      if (usage.contains(key)) input = add_counts(input, counter(usage, key));
    const TokenSnapshot next{add_counts(done_.input_tokens, input),
                             add_counts(done_.output_tokens, counter(usage, "outputTokens"))};
    if (same_counts(next, tokens_)) return;
    tokens_ = next;
    emit_(token_event(tokens_));
  }

  const Config& config_;
  const TurnRequest& request_;
  const ProviderConfig& provider_;
  ApprovalMailbox& mailbox_;
  const std::vector<std::string>& secrets_;
  const std::vector<std::string>& stream_secrets_;
  std::function<void(std::string_view, std::string_view)> report_model_;
  Emit emit_;
  std::stop_token stop_;

  RpcProcess* rpc_ = nullptr;
  AcpApprovals* approvals_ = nullptr;
  int next_id_ = 1, messages_ = 0;
  bool prompting_ = false;
  std::string session_, message_id_, message_, held_, ref_;
  json options_;
  std::optional<std::string> last_text_, violation_;
  std::set<std::string, std::less<>> tools_, done_tools_;
  TokenSnapshot tokens_, done_{0, 0};
};

AccountReply read_antigravity_account(ProcessSpec process, std::stop_token stop) {
  constexpr std::size_t limit = 256 * 1024;
  process.args = {"usage", "--json"};
  process.total_timeout = 30s;
  process.idle_timeout = 30s;
  std::string output;
  const auto exit = run_process(process, stop, [&](std::string_view line) {
    if (output.size() + line.size() < limit) (output += line) += '\n';
  });
  if (exit.reason == ProcessExit::Reason::start_failed) return {{}, false, "Could not start Antigravity"};
  if (exit.reason != ProcessExit::Reason::exited)
    return {{}, false, "Antigravity did not answer in time"};
  if (trim(output).empty()) return {{}, false, "Antigravity closed before reporting usage"};
  return parse_antigravity_account(output, wall_ms());
}

}  // namespace

struct CliTurnRunner::Impl {
  Impl(Config config, HostEnv host, AccountHttpGet http, NativeApprovalPolicy policy)
      : config(std::move(config)), host(std::move(host)),
        http(http ? std::move(http) : AccountHttpGet(deepseek_http_get)), approval_policy(std::move(policy)) {}

  const Config config;
  const HostEnv host;
  const AccountHttpGet http;
  const NativeApprovalPolicy approval_policy;
  std::mutex mutex;
  std::set<fs::path> claude_refuse;
  std::vector<TurnEvent> events;
  struct ActiveTurn {
    std::shared_ptr<LiveSteering> steering;
    ApprovalMailbox approvals;
    std::jthread worker;
  };
  std::map<std::uint64_t, ActiveTurn> turns;
  std::map<std::pair<std::string, std::string>, TokenSnapshot> baselines;
  struct AccountJob {
    std::mutex mutex;
    std::condition_variable_any wake;
    bool requested = false, urgent = false;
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
  void request_account(std::string_view provider, bool urgent);
  void probe_loop(const ProviderConfig&, AccountJob&, std::stop_token);
  AccountTelemetry probe(const ProviderConfig&, std::stop_token);
  TurnEvent run(std::uint64_t id, const TurnRequest&, LiveSteering*, ApprovalMailbox&, std::stop_token);
};

void CliTurnRunner::Impl::publish_account(AccountTelemetry update) {
  const std::lock_guard lock(mutex);
  auto& entry = accounts[update.provider];
  const auto& prior = entry.snapshot;
  const auto merge = [&](auto& value, AccountSlotTimes& times, const auto& known,
                         AccountSlotTimes old) {
    const bool answered = update.read_ms && !update.probe_failed &&
                          (update.full_snapshot || value.has_value());
    if (answered) {
      old.answered_ms = std::max(old.answered_ms, update.read_ms);
      if (!value) old.cleared_ms = std::max(old.cleared_ms, update.read_ms);
    }
    if (value && value->observed_ms <= old.cleared_ms) value.reset();
    if (!update.full_snapshot || (known && known->observed_ms > update.read_ms)) {
      auto merged = known;
      if (value) {
        const auto observed = value->observed_ms;
        if (!merge_partial(merged, std::move(*value)))
          old.reset_lost_ms = std::max(old.reset_lost_ms, observed);
      }
      value = std::move(merged);
    }
    if (value && value->observed_ms <= old.cleared_ms) value.reset();
    if (value && update.probe_failed && value->observed_ms <= update.read_ms)
      value->state = MeterState::stale;
    times = old;
  };
  if (!update.read_ms &&
      (!update.short_window || update.short_window->observed_ms <= prior.short_times.cleared_ms) &&
      (!update.weekly_window || update.weekly_window->observed_ms <= prior.weekly_times.cleared_ms) &&
      !update.balance_observed_ms) return;
  merge(update.short_window, update.short_times, prior.short_window, prior.short_times);
  merge(update.weekly_window, update.weekly_times, prior.weekly_window, prior.weekly_times);
  update.balance_cleared_ms = prior.balance_cleared_ms;
  if (update.full_snapshot && !update.balance_observed_ms)
    update.balance_cleared_ms = std::max(update.balance_cleared_ms, update.read_ms);
  if (prior.balance_observed_ms > update.balance_cleared_ms &&
      prior.balance_observed_ms > update.balance_observed_ms) {
    update.balances = prior.balances;
    update.balance_available = prior.balance_available;
    update.balance_observed_ms = prior.balance_observed_ms;
    update.balance_state = update.probe_failed ? MeterState::stale : prior.balance_state;
    update.note = prior.note;
  }
  entry.snapshot = std::move(update);
  entry.dirty = true;
}

AccountTelemetry CliTurnRunner::Impl::probe(const ProviderConfig& provider, std::stop_token stop) {
  AccountTelemetry result;
  result.provider = provider.id;
  result.full_snapshot = true;
  const auto failure = [&](std::string problem) {
    result.problem = std::move(problem);
    result.probe_failed = true;
    result.full_snapshot = false;
    return result;
  };
  switch (account_meter(provider)) {
    case AccountMeter::codex_limits:
    case AccountMeter::antigravity_limits: {
      const bool codex = provider.kind == CliKind::codex;
      const std::string name = codex ? "Codex" : "Antigravity";
      const auto resolved = resolve_provider(provider, host);
      if (!resolved.status.available) return failure(name + " is not available");
      ProcessSpec process;
      process.exe = resolved.status.exe;
      process.cwd = data_dir(host);
      if (!make_private_folder(process.cwd)) return failure("Could not start " + name);
      process.env = make_environment(config, &provider, host, resolved.key);
      auto reply = codex ? read_codex_account(std::move(process), stop)
                         : read_antigravity_account(std::move(process), stop);
      if (!reply.complete && reply.windows.empty()) return failure(std::move(reply.problem));
      attach_windows(result, std::move(reply.windows));
      result.full_snapshot = reply.complete;
      result.problem = std::move(reply.problem);
      return result;
    }
    case AccountMeter::deepseek_balance: {
      const auto key = provider.api_key_env.empty() ? std::nullopt : find_secret(host, provider.api_key_env);
      if (!key) {
        result.problem = "No API key for the balance";
        return result;
      }
      const auto reply = http("https://api.deepseek.com/user/balance", key->value, stop);
      if (reply.status == 0) return failure("DeepSeek could not be reached");
      if (reply.status == 401 || reply.status == 403) return failure("DeepSeek rejected the API key");
      if (reply.status != 200)
        return failure("DeepSeek answered with HTTP " + std::to_string(reply.status));
      if (auto parsed = parse_deepseek_balance(reply.body, wall_ms())) {
        std::erase_if(parsed->balances, [&](const BalanceAmount& amount) {
          return amount.total == key->value ||
                 (key->value.size() >= 8 && amount.total.find(key->value) != amount.total.npos);
        });
        return *parsed;
      }
      return failure("DeepSeek sent the balance in an unknown format");
    }
    default: return result;
  }
}

void CliTurnRunner::Impl::probe_loop(const ProviderConfig& provider, AccountJob& job,
                                     std::stop_token stop) {
  auto next = Clock::time_point::min();
  std::unique_lock lock(job.mutex);
  while (job.wake.wait(lock, stop, [&] { return job.requested; }) && !stop.stop_requested()) {
    if (Clock::now() < next) job.wake.wait_until(lock, stop, next, [&] { return job.urgent; });
    if (stop.stop_requested()) break;
    job.requested = job.urgent = false;
    next = Clock::now() + 10s;
    lock.unlock();
    AccountTelemetry result;
    try {
      result = probe(provider, stop);
    } catch (const std::exception&) {
      result.provider = provider.id;
      const auto meter = account_meter(provider);
      result.problem = meter == AccountMeter::codex_limits ? "Codex could not read usage" :
                       meter == AccountMeter::antigravity_limits ? "Antigravity could not read usage" :
                                                                   "DeepSeek could not be reached";
      result.probe_failed = true;
    }
    result.read_ms = wall_ms();
    if (!stop.stop_requested()) publish_account(std::move(result));
    lock.lock();
  }
}

TurnEvent CliTurnRunner::Impl::run(std::uint64_t id, const TurnRequest& request,
                                 LiveSteering* steering, ApprovalMailbox& mailbox, std::stop_token stop) {
  if (stop.stop_requested()) return finished(TurnOutcome::cancelled, "Cancelled");
  const auto* provider = provider_for(config, request.provider);
  if (!provider) return finished(TurnOutcome::unavailable, "Provider is not configured");
  auto resolved = resolve_provider(*provider, host);
  const auto secrets = configured_secrets(config, host, provider, resolved.key);
  ModelInfo model{provider->model, provider->effort};
  const auto emit_model = [&] {
    TurnEvent event;
    event.kind = TurnEventKind::model;
    event.model = model;
    event.model.model = redact_sorted(std::move(event.model.model), secrets);
    event.model.effort = redact_sorted(std::move(event.model.effort), secrets);
    push(id, std::move(event));
  };
  emit_model();
  const auto report_model = [&](std::string_view name, std::string_view effort) {
    bool changed = false;
    if (!name.empty() && name != "<synthetic>" && (!model.model_reported || model.model != name)) {
      model.model = name;
      model.model_reported = changed = true;
    }
    if (!effort.empty() && (!model.effort_reported || model.effort != effort)) {
      model.effort = effort;
      model.effort_reported = changed = true;
    }
    if (changed) emit_model();
  };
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
  make_private_folder(data_dir(host));   // if this fails, so do the folders in it
  if (provider->kind == CliKind::antigravity) {
    process.args = cli_arguments(config, request, {});
    AcpTurn acp(config, request, *provider, mailbox, secrets, stream_secrets, report_model, emit, stop);
    return redact_event(acp.run(std::move(process), data_dir(host) / "providers" / provider->id),
                        stream_secrets);
  }
  if (provider->kind == CliKind::codex) {
    AppTurn app{report_model, steering, mailbox, approval_policy, stream_secrets, emit, observe,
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
    if (request.access == Access::write)
      emit(event_with_text(TurnEventKind::notice,
          "This Codex connection cannot ask for permission. Requests beyond the sandbox are refused."));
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
  }

  const bool claude = provider->kind == CliKind::claude;
  bool host_channel = claude;
  if (claude) {
    const std::lock_guard lock(mutex);
    host_channel = !claude_refuse.contains(process.exe);
  }
  const auto prompt = process.stdin_text;
  ProcessExit exit;
  TurnEvent end;
  for (;;) {
    const auto channel = host_channel ? PermissionChannel::host : PermissionChannel::refuse;
    process.args = cli_arguments(config, request, schema.path, channel);
    process.stdin_text = prompt;
    process.waiting = {};
    if (claude) process.args.push_back("--include-partial-messages");
    if (host_channel) {
      // Explicit ask rules keep settings allow rules from pre-approving operations
      // whose inputs Nexus must inspect. The host allows in-scope operations itself.
      auto ask = json::array({"Read", "Glob", "Grep", "Edit", "Write"});
      if (!config.allow_shell) ask.push_back("Bash");
      process.args.insert(process.args.end(),
          {"--settings", json{{"permissions", {{"ask", std::move(ask)}}}}.dump()});
      process.stdin_text = json{{"type", "user"},
          {"message", {{"role", "user"}, {"content", text_input(prompt +
             (request.purpose == TurnPurpose::work && request.access == Access::write && !config.allow_shell
              ? "\n\nEach shell command waits for the user's approval. Run only the commands you need, "
                "and say which checks you could not run." : ""))}}}}
          .dump(-1, ' ', false, json::error_handler_t::replace) + '\n';
    } else if (claude && request.access == Access::write) {
      // A CLI without the host channel cannot enforce per-task write paths.
      // Keep explicitly pre-approved shell access and remove Edit and Write.
      *std::next(std::ranges::find(process.args, "--tools")) =
          config.allow_shell ? "Read,Glob,Grep,Bash" : "Read,Glob,Grep";
      *std::next(std::ranges::find(process.args, "--permission-mode")) = "dontAsk";
      if (request.purpose == TurnPurpose::work && !config.allow_shell)
        process.stdin_text += "\n\nShell commands are unavailable. Say which checks you could not run.";
    }

    Parser parser(provider->kind, true);
    ProcessInput input;
    const ClaudeApprovals::Emit emit_turn = emit;
    ClaudeApprovals approvals(input, mailbox, config, request, secrets, emit_turn, stop);
    if (host_channel) process.waiting = [&] { return approvals.waiting(); };
    bool saw_event = false, saw_text_or_tool = false, claude_session_missing = false;
    const auto on_line = [&](std::string_view line) {
      if (uses_claude_login(*provider) && line.find("rate_limit_event") != line.npos)
        observe(parse_claude_windows(line, wall_ms()));
      if (claude) {
        const auto wire = json::parse(line, nullptr, false);
        saw_event = saw_event || wire.is_object();
        if (host_channel && approvals.receive(wire)) return;
        const auto type = string_field(wire, "type");
        if (type == "result" && flag(wire, "is_error")) {
          const auto& errors = field(wire, "errors");
          claude_session_missing = errors.is_array() && std::ranges::any_of(errors, [](const json& error) {
            return string_value(error).starts_with("No conversation found");
          });
        }
        if (host_channel && type == "result") {
          approvals.close(PromptState::withdrawn);
          input.close();
        }
        if (field(wire, "parent_tool_use_id").is_null()) {
          if (type == "system" && field(wire, "subtype") == "init")
            report_model(string_field(wire, "model"), {});
          if (type == "assistant") report_model(string_field(field(wire, "message"), "model"), {});
          if (type == "stream_event") {
            const auto& stream = field(wire, "event");
            if (field(stream, "type") == "message_start")
              report_model(string_field(field(stream, "message"), "model"), {});
          }
        }
      }
      for (auto& event : parser.feed(redact_sorted(std::string(line), stream_secrets), stream_secrets)) {
        saw_text_or_tool = saw_text_or_tool || event.kind == TurnEventKind::text ||
            event.kind == TurnEventKind::text_delta || event.kind == TurnEventKind::tool_started ||
            event.kind == TurnEventKind::tool_finished;
        emit(std::move(event));
      }
    };

    exit = host_channel ? run_process(process, stop, on_line, input) : run_process(process, stop, on_line);
    if (host_channel && !saw_event && exit.reason == ProcessExit::Reason::exited && exit.code != 0) {
      const auto diagnostic = ascii_lower(exit.stderr_tail);
      if ((diagnostic.find("unknown option") != diagnostic.npos || diagnostic.find("unknown argument") != diagnostic.npos ||
           diagnostic.find("invalid value") != diagnostic.npos) &&
          (diagnostic.find("permission-prompt") != diagnostic.npos || diagnostic.find("input-format") != diagnostic.npos ||
           diagnostic.find("permission-mode") != diagnostic.npos || diagnostic.find("--settings") != diagnostic.npos)) {
        {
          const std::lock_guard lock(mutex);
          claude_refuse.insert(process.exe);
        }
        emit(event_with_text(TurnEventKind::notice,
            "This Claude version cannot ask for permission. Requests beyond the task's rights are refused."));
        host_channel = false;
        continue;
      }
    }
    exit.error = redact_sorted(std::move(exit.error), stream_secrets);
    exit.stderr_tail = redact_stderr(std::move(exit.stderr_tail), stream_secrets);
    end = parser.finish(exit);
    auto detail = trim(end.text);
    const auto tail = trim(exit.stderr_tail);
    const auto last_line = tail.substr(tail.find_last_of("\r\n") + 1);
    if (!request.session.empty() && !saw_text_or_tool && end.outcome == TurnOutcome::failed) {
      if (claude) {
        end.session_lost = claude_session_missing || detail.starts_with("No conversation found") ||
                           tail.starts_with("No conversation found") ||
                           last_line.starts_with("No conversation found");
      } else {
        end.session_lost = missing_codex_session(detail) || missing_codex_session(tail) ||
                           missing_codex_session(last_line);
      }
    }
    break;
  }
  if (exit.reason == ProcessExit::Reason::idle_timeout)
    end.text = "No output for " + std::to_string(config.limits.idle_minutes) + " minutes";
  if (exit.reason == ProcessExit::Reason::total_timeout)
    end.text = "Stopped after " + std::to_string(config.limits.turn_minutes) + " minutes";
  return redact_event(std::move(end), stream_secrets);
}

CliTurnRunner::CliTurnRunner(Config config, HostEnv host, AccountHttpGet http,
                             NativeApprovalPolicy approval)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(host), std::move(http),
                                   std::move(approval))) {}

CliTurnRunner::~CliTurnRunner() {
  for (auto& [id, turn] : impl_->turns) {
    turn.approvals.stop(turn.worker);
  }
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
    active.worker = std::jthread([impl, id, request, steering, mailbox = &active.approvals](std::stop_token stop) {
      TurnEvent end;
      try {
        end = impl->run(id, request, steering.get(), *mailbox, stop);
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
  if (const auto it = impl_->turns.find(id); it != impl_->turns.end()) {
    it->second.approvals.stop(it->second.worker);
  }
}

bool CliTurnRunner::respond_to_approval(std::uint64_t turn, std::string_view handle,
                                        ApprovalDecision decision) {
  const auto it = impl_->turns.find(turn);
  return it != impl_->turns.end() && !it->second.worker.get_stop_token().stop_requested() &&
         it->second.approvals.submit(handle, decision);
}

SteerOffer CliTurnRunner::steer(std::uint64_t turn, std::string_view id, std::string_view text) {
  const auto it = impl_->turns.find(turn);
  if (it == impl_->turns.end()) return SteerOffer::not_ready;
  return it->second.steering ? it->second.steering->submit(id, text) : SteerOffer::unsupported;
}

void CliTurnRunner::refresh_account(std::string_view provider) {
  impl_->request_account(provider, false);
}

void CliTurnRunner::refresh_account_now(std::string_view provider) {
  impl_->request_account(provider, true);
}

void CliTurnRunner::Impl::request_account(std::string_view provider, bool urgent) {
  const auto* settings = provider_for(config, provider);
  if (!settings || !reads_usage(account_meter(*settings))) return;
  auto& job = account_jobs[settings->id];
  try {
    if (!job) {
      job = std::make_unique<Impl::AccountJob>();
      job->worker = std::jthread([this, settings, work = job.get()](std::stop_token stop) {
        probe_loop(*settings, *work, stop);
      });
    }
    const std::lock_guard lock(job->mutex);
    job->requested = true;
    job->urgent |= urgent;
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
