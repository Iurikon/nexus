#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

std::filesystem::path path_from_utf8(std::string_view);
std::string path_to_utf8(const std::filesystem::path&);

enum class EnvScope { user, machine };

// Everything read from the machine. Tests build their own; only system() touches
// the real one.
struct HostEnv {
  std::map<std::string, std::string> vars;     // process environment
  std::function<std::optional<std::string>(EnvScope, std::string_view name)> registry;
  std::filesystem::path home, local_app_data;
  std::function<HostEnv()> reload;
  static HostEnv system();
};

inline constexpr int kConfigRevision = 2, kMinAutoCompact = 100'000, kMaxAutoCompact = 1'000'000;

enum class CliKind { claude, codex, antigravity };

struct ProviderConfig {
  std::string id, label;
  CliKind kind = CliKind::claude;
  bool enabled = true;
  std::string exe;                         // empty: find it
  std::string model, effort;               // empty: the CLI's own default
  std::string api_key_env;                 // name of a variable, never a key
  std::string base_url;                    // set: a Claude-compatible service
  int auto_compact_tokens = 0;
};

struct Limits {
  int max_parallel = 4;                    // 1 to 8
  int max_tasks = 8;                       // 1 to 16
  int max_reviews = 3;                     // 1 to 5
  int max_questions = 3;                   // 0 to 5
  int idle_minutes = 15;                   // 1 to 120
  int turn_minutes = 60;                   // 1 to 480
};

int effective_auto_compact(const ProviderConfig&);

struct Config {
  std::string lead = "claude";
  std::string last_workspace;
  bool allow_shell = false;                // Claude and Gemini writers may run commands without asking
  Limits limits;
  std::vector<ProviderConfig> providers;
  int revision = kConfigRevision;
  std::string theme = "nexus";
  std::vector<std::string> recent_workspaces;   // newest first, up to 10
  bool winner_leads = true;
  bool setup_done = false;
  static Config defaults();
};

enum class ProviderProblem { none, off, settings, program_missing, key_missing };

struct ProviderStatus {
  std::string id, label;
  bool available = false;
  std::string reason;                      // empty when available
  std::filesystem::path exe;
  std::string key_source;                  // "", "process", "user" or "machine"
  ProviderProblem problem = ProviderProblem::none;
};

std::filesystem::path data_dir(const HostEnv&);              // <local_app_data>/Nexus
Config load_config(const HostEnv&, std::string& error);  // defaults if absent
Config load_config(const HostEnv&, std::string& error, bool* migrated);
// keep_old: config.json.bad gets the old file even if it is usable.
bool save_config(const HostEnv&, const Config&, std::string& error, bool keep_old = false);
}
