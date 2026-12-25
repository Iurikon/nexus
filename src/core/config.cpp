#include <nexus/config.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <system_error>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "text_util.h"

namespace nexus {
namespace {

using nlohmann::json;
using nlohmann::ordered_json;
namespace fs = std::filesystem;

// ---- The machine -----------------------------------------------------------------------

std::map<std::string, std::string> process_variables() {
  std::map<std::string, std::string> vars;
  wchar_t* const block = GetEnvironmentStringsW();
  if (!block) return vars;
  for (const wchar_t* at = block; *at != L'\0';) {
    const std::wstring_view entry(at);
    // Names such as "=C:" hold the current folder of each drive.
    const std::size_t equals = entry.find(L'=', 1);
    if (entry[0] != L'=' && equals != std::wstring_view::npos) {
      vars[utf8_from_wide(entry.substr(0, equals))] = utf8_from_wide(entry.substr(equals + 1));
    }
    at += entry.size() + 1;
  }
  FreeEnvironmentStringsW(block);
  return vars;
}

std::optional<std::string> registry_variable(EnvScope scope, std::string_view name) {
  const bool user = scope == EnvScope::user;
  const HKEY root = user ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
  const wchar_t* const key =
      user ? L"Environment" : L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
  const std::wstring value_name = wide_from_utf8(name);
  if (value_name.empty()) return std::nullopt;   // would be the default value of the key
  // Expands REG_EXPAND_SZ too. The value can grow between two calls, so try again then.
  std::wstring value(256, L'\0');
  for (;;) {
    DWORD bytes = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    const LSTATUS status = RegGetValueW(root, key, value_name.c_str(), RRF_RT_REG_SZ, nullptr,
                                        value.data(), &bytes);
    if (status == ERROR_MORE_DATA) {
      value.resize(std::max<std::size_t>(value.size() * 2, bytes / sizeof(wchar_t) + 1));
      continue;
    }
    if (status != ERROR_SUCCESS) return std::nullopt;
    return utf8_from_wide(value.c_str());
  }
}

fs::path folder_variable(const std::map<std::string, std::string>& vars, std::string_view name) {
  for (const auto& [key, value] : vars) {
    if (equal_ignoring_case(key, name)) return path_from_utf8(value);
  }
  return {};
}

// ---- Values ------------------------------------------------------------------------------

struct LimitRule {
  const char* key;
  int Limits::*field;
  int low, high;
};
constexpr LimitRule kLimits[] = {
    {"max_parallel", &Limits::max_parallel, 1, 8},
    {"max_tasks", &Limits::max_tasks, 1, 16},
    {"max_reviews", &Limits::max_reviews, 1, 5},
    {"max_questions", &Limits::max_questions, 0, 5},
    {"idle_minutes", &Limits::idle_minutes, 1, 120},
    {"turn_minutes", &Limits::turn_minutes, 1, 480},
};

bool valid_variable_name(std::string_view name) {
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  return name.empty() || (letter(name[0]) && std::all_of(name.begin(), name.end(), [&](char c) {
                            return letter(c) || digit(c);
                          }));
}

// Never holds the value: it may be a key.
std::string variable_name_error(const ProviderConfig& provider) {
  return (provider.label.empty() ? provider.id : provider.label) +
         ": enter the name of an environment variable, not a key";
}

// A missing key or a value of the wrong type changes nothing.
void read(const json& object, const char* key, std::string& out) {
  const auto it = object.find(key);
  if (it != object.end() && it->is_string()) out = it->get<std::string>();
}

void read_limit(const json& object, const LimitRule& rule, Limits& out) {
  const auto it = object.find(rule.key);
  if (it == object.end() || !it->is_number()) return;
  out.*rule.field = static_cast<int>(std::clamp<double>(it->get<double>(), rule.low, rule.high));
}

bool valid_compaction(int value) {
  return value == 0 || (value >= kMinAutoCompact && value <= kMaxAutoCompact);
}

ProviderConfig read_provider(const json& entry, const std::string& id,
                             const std::vector<ProviderConfig>& known) {
  ProviderConfig out;
  for (const ProviderConfig& row : known) {
    if (row.id == id) out = row;
  }
  out.id = id;
  read(entry, "label", out.label);
  std::string kind;
  read(entry, "kind", kind);
  if (kind == "claude") out.kind = CliKind::claude;
  if (kind == "codex") out.kind = CliKind::codex;
  if (kind == "antigravity") out.kind = CliKind::antigravity;
  // Somebody who wrote anything else here tried to switch it off.
  if (const auto it = entry.find("enabled"); it != entry.end()) out.enabled = *it == json(true);
  read(entry, "exe", out.exe);
  read(entry, "model", out.model);
  read(entry, "effort", out.effort);
  read(entry, "api_key_env", out.api_key_env);
  read(entry, "base_url", out.base_url);
  if (const auto it = entry.find("auto_compact_tokens");
      it != entry.end() && it->is_number_integer() && *it >= 0 && *it <= kMaxAutoCompact) {
    const auto value = it->get<int>();
    if (valid_compaction(value)) out.auto_compact_tokens = value;
  }
  return out;
}

std::vector<ProviderConfig> read_providers(const json& list,
                                           const std::vector<ProviderConfig>& known) {
  std::vector<ProviderConfig> out;
  for (const json& entry : list) {
    if (!entry.is_object()) continue;
    std::string id;
    read(entry, "id", id);
    const bool seen = std::any_of(out.begin(), out.end(),
                                  [&](const ProviderConfig& other) { return other.id == id; });
    if (!id.empty() && !seen) out.push_back(read_provider(entry, id, known));
  }
  return out;
}

const char* kind_text(CliKind kind) {
  switch (kind) {
    case CliKind::codex: return "codex";
    case CliKind::antigravity: return "antigravity";
    case CliKind::claude: break;
  }
  return "claude";
}

// Revision 2 added Gemini. A list the user has shortened or rebuilt is left alone.
void add_gemini(std::vector<ProviderConfig>& providers, const std::vector<ProviderConfig>& defaults) {
  const auto find = [](auto& rows, std::string_view id) {
    return std::ranges::find(rows, id, &ProviderConfig::id);
  };
  if (find(providers, "gemini") != providers.end()) return;
  for (const auto& row : defaults) {
    if (row.id == "gemini") continue;
    const auto known = find(providers, row.id);
    if (known == providers.end() || known->kind != row.kind) return;
  }
  providers.insert(std::next(find(providers, "codex")), *find(defaults, "gemini"));
}

std::string to_text(const Config& config) {
  ordered_json limits = ordered_json::object();
  for (const LimitRule& rule : kLimits) {
    limits[rule.key] = std::clamp(config.limits.*rule.field, rule.low, rule.high);
  }
  ordered_json providers = ordered_json::array();
  // Empty values are written too, or loading would fill them from the defaults.
  const auto defaults = Config::defaults();
  for (const ProviderConfig& p : config.providers) {
    const auto row = std::ranges::find(defaults.providers, p.id, &ProviderConfig::id);
    const int compact = valid_compaction(p.auto_compact_tokens) ? p.auto_compact_tokens :
                        row != defaults.providers.end() ? row->auto_compact_tokens : 0;
    providers.push_back({{"id", p.id},
                         {"label", p.label},
                         {"kind", kind_text(p.kind)},
                         {"enabled", p.enabled},
                         {"exe", p.exe},
                         {"model", p.model},
                         {"effort", p.effort},
                         {"auto_compact_tokens", compact},
                         {"api_key_env", p.api_key_env},
                         {"base_url", p.base_url}});
  }
  const ordered_json doc = {{"schema", 1},
                            {"revision", config.revision},
                            {"lead", config.lead},
                            {"last_workspace", config.last_workspace},
                            {"allow_shell", config.allow_shell},
                            {"limits", std::move(limits)},
                            {"providers", std::move(providers)}};
  return doc.dump(2, ' ', false, ordered_json::error_handler_t::replace) + "\n";
}

// ---- The file ------------------------------------------------------------------------------

struct SettingsFile {
  json doc;              // an object with a known schema, else null
  std::string reason;    // why it cannot be used. Never quotes the file: it may hold a key
};

fs::path settings_path(const HostEnv& host) { return data_dir(host) / "config.json"; }

SettingsFile read_settings(const fs::path& path) {
  SettingsFile file;
  std::error_code error;
  const fs::file_status status = fs::status(path, error);
  if (status.type() == fs::file_type::not_found) return file;
  std::ifstream in(path, std::ios::binary);
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (!in.is_open() || in.bad()) {
    file.reason = "the file cannot be opened";
    return file;
  }
  json doc = json::parse(text, nullptr, false);
  if (!doc.is_object()) {
    file.reason = "not valid JSON";
  } else if (doc.contains("schema") && doc["schema"] != 1) {
    file.reason = "unsupported schema";
  } else {
    file.doc = std::move(doc);
  }
  return file;
}

}  // namespace

std::filesystem::path path_from_utf8(std::string_view text) { return wide_from_utf8(text); }
std::string path_to_utf8(const std::filesystem::path& path) {
  return utf8_from_wide(path.native());
}

HostEnv HostEnv::system() {
  HostEnv host;
  host.vars = process_variables();
  host.registry = registry_variable;
  host.home = folder_variable(host.vars, "USERPROFILE");
  host.local_app_data = folder_variable(host.vars, "LOCALAPPDATA");
  if (host.local_app_data.empty() && !host.home.empty()) {
    host.local_app_data = host.home / "AppData" / "Local";
  }
  return host;
}

Config Config::defaults() {
  Config config;
  ProviderConfig claude;
  claude.id = "claude";
  claude.label = "Claude";
  claude.model = "claude-opus-5-6";
  claude.effort = "medium";
  claude.auto_compact_tokens = 300'000;
  ProviderConfig codex;
  codex.id = "codex";
  codex.label = "Codex";
  codex.kind = CliKind::codex;
  codex.model = "gpt-6.2-sol";
  codex.effort = "medium";
  codex.auto_compact_tokens = 300'000;
  ProviderConfig gemini;
  gemini.id = "gemini";
  gemini.label = "Gemini";
  gemini.kind = CliKind::antigravity;
  gemini.model = "gemini-helium";
  gemini.effort = "medium";
  ProviderConfig deepseek;
  deepseek.id = "deepseek";
  deepseek.label = "DeepSeek";
  deepseek.model = "deepseek-flash";
  deepseek.effort = "max";
  deepseek.auto_compact_tokens = kMaxAutoCompact;
  deepseek.api_key_env = "DEEPSEEK_API_KEY";
  deepseek.base_url = "https://api.deepseek.com/anthropic";
  config.providers = {claude, codex, gemini, deepseek};
  return config;
}

std::filesystem::path data_dir(const HostEnv& host) { return host.local_app_data / "Nexus"; }

int effective_auto_compact(const ProviderConfig& provider) {
  return provider.id == "deepseek" ? kMaxAutoCompact : provider.auto_compact_tokens;
}

Config load_config(const HostEnv& host, std::string& error) {
  return load_config(host, error, nullptr);
}

Config load_config(const HostEnv& host, std::string& error, bool* migrated) {
  if (migrated) *migrated = false;
  error.clear();
  Config config = Config::defaults();
  if (host.local_app_data.empty()) return config;
  const SettingsFile file = read_settings(settings_path(host));
  if (!file.reason.empty()) error = "Settings could not be read: " + file.reason;
  if (!file.doc.is_object()) return config;

  const json& doc = file.doc;
  int revision = 0;
  if (const auto it = doc.find("revision"); it != doc.end() && it->is_number_integer()) {
    if (*it > std::numeric_limits<int>::max()) revision = std::numeric_limits<int>::max();
    else if (*it > 0) revision = it->get<int>();
  }
  read(doc, "lead", config.lead);
  read(doc, "last_workspace", config.last_workspace);
  if (const auto it = doc.find("allow_shell"); it != doc.end() && it->is_boolean()) {
    config.allow_shell = it->get<bool>();
  }
  if (const auto it = doc.find("limits"); it != doc.end() && it->is_object()) {
    for (const LimitRule& rule : kLimits) read_limit(*it, rule, config.limits);
  }
  if (const auto it = doc.find("providers"); it != doc.end() && it->is_array()) {
    config.providers = read_providers(*it, config.providers);
  }
  if (revision < kConfigRevision) {
    const auto defaults = Config::defaults();
    for (auto& provider : config.providers) {
      if (revision >= 1) continue;  // the values are the user's since revision 1
      const auto row = std::ranges::find(defaults.providers, provider.id, &ProviderConfig::id);
      if (row == defaults.providers.end() || provider.kind != row->kind) continue;
      provider.model = row->model;
      provider.effort = row->effort;
      provider.auto_compact_tokens = row->auto_compact_tokens;
    }
    add_gemini(config.providers, defaults.providers);
    if (migrated) *migrated = true;
  }
  config.revision = std::max(revision, kConfigRevision);
  for (ProviderConfig& provider : config.providers) {
    if (valid_variable_name(provider.api_key_env)) continue;
    provider.api_key_env.clear();
    if (error.empty()) error = variable_name_error(provider);
  }
  return config;
}

bool save_config(const HostEnv& host, const Config& config, std::string& error, bool keep_old) {
  error.clear();
  const auto fail = [&](const std::string& reason) {
    error = "Settings could not be saved: " + reason;
    return false;
  };
  for (const ProviderConfig& provider : config.providers) {
    if (valid_variable_name(provider.api_key_env)) continue;
    error = variable_name_error(provider);
    return false;
  }
  if (host.local_app_data.empty()) return fail("the folder for application data is unknown");

  const fs::path path = settings_path(host);
  const fs::path folder = path.parent_path();
  std::error_code code;
  fs::create_directories(folder, code);
  if (!fs::is_directory(folder, code)) {
    return fail("cannot create the folder " + path_to_utf8(folder));
  }
  const SettingsFile old = read_settings(path);
  if (keep_old || !old.reason.empty()) {
    fs::path kept = path;
    kept += ".bad";
    if (!fs::copy_file(path, kept, fs::copy_options::overwrite_existing, code)) {
      return fail("cannot keep the old file as " + path_to_utf8(kept));
    }
  }

  const std::string text = to_text(config);
  fs::path temporary = path;
  temporary += "." + std::to_string(GetCurrentProcessId()) + ".tmp";
  const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return fail("cannot write in " + path_to_utf8(folder));
  const auto fail_clean = [&](const std::string& reason) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return fail(reason);
  };
  DWORD written = 0;
  const bool flushed = text.size() <= std::numeric_limits<DWORD>::max() &&
                       WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                       written == text.size() && FlushFileBuffers(file);
  const bool closed = CloseHandle(file);
  if (!flushed || !closed) {
    return fail_clean("cannot write in " + path_to_utf8(folder));
  }
  if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return fail_clean("cannot replace " + path_to_utf8(path));
  }
  return true;
}

}  // namespace nexus
