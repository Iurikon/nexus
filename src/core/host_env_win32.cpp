#include <nexus/config.h>

#include <algorithm>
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

namespace fs = std::filesystem;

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

}  // namespace

HostEnv HostEnv::system() {
  HostEnv host;
  host.vars = process_variables();
  host.registry = registry_variable;
  host.home = folder_variable(host.vars, "USERPROFILE");
  host.local_app_data = folder_variable(host.vars, "LOCALAPPDATA");
  if (host.local_app_data.empty() && !host.home.empty()) {
    host.local_app_data = host.home / "AppData" / "Local";
  }
  host.reload = [] {
    auto updated = HostEnv::system();
    auto entry = std::ranges::find_if(updated.vars, [](const auto& pair) {
      return equal_ignoring_case(pair.first, "PATH");
    });
    std::string path = entry == updated.vars.end() ? "" : entry->second;
    const auto folders = [](std::string_view list) {
      std::vector<std::string_view> result;
      while (!list.empty()) {
        const auto end = list.find(';');
        if (end != 0) result.push_back(list.substr(0, end));
        if (end == list.npos) break;
        list.remove_prefix(end + 1);
      }
      return result;
    };
    for (const auto scope : {EnvScope::machine, EnvScope::user}) {
      const auto extra = updated.registry(scope, "Path");
      if (!extra) continue;
      for (const auto folder : folders(*extra)) {
        const auto current = folders(path);
        if (std::ranges::any_of(current, [&](auto part) { return equal_ignoring_case(part, folder); }))
          continue;
        if (!path.empty() && !path.ends_with(';')) path += ';';
        path += folder;
      }
    }
    if (entry != updated.vars.end()) entry->second = std::move(path);
    else if (!path.empty()) updated.vars.emplace("PATH", std::move(path));
    return updated;
  };
  return host;
}

}  // namespace nexus
