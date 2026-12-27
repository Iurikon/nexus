#include <nexus/config.h>

#include <pwd.h>
#include <unistd.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "spawn_posix.h"

namespace nexus {
namespace {

namespace fs = std::filesystem;

fs::path home_of_user() {
  std::vector<char> buffer(16 * 1024);
  passwd entry{};
  passwd* found = nullptr;
  if (getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found) != 0 || !found || !entry.pw_dir)
    return {};
  return entry.pw_dir;
}

fs::path folder_variable(const std::map<std::string, std::string>& vars, const char* name) {
  const auto found = vars.find(name);
  if (found == vars.end()) return {};
  fs::path folder = path_from_utf8(found->second);
  return folder.is_absolute() ? folder : fs::path();
}

// A program that the desktop starts gets a short PATH, without the folders of a user's shell.
void add_program_folders(std::string& path, const fs::path& home) {
  std::vector<fs::path> folders;
  if (!home.empty()) folders.push_back(home / ".local" / "bin");
  folders.push_back("/usr/local/bin");
#ifdef __APPLE__
  folders.push_back("/opt/homebrew/bin");
#endif
  for (const fs::path& folder : folders) {
    std::error_code ignored;
    const std::string text = folder.native();
    if (!fs::is_directory(folder, ignored) || (':' + path + ':').find(':' + text + ':') != std::string::npos)
      continue;
    if (!path.empty() && !path.ends_with(':')) path += ':';
    path += text;
  }
}

}  // namespace

HostEnv HostEnv::system() {
  HostEnv host;
  for (const std::string& entry : own_environment()) {
    const std::size_t equals = entry.find('=');
    if (equals != entry.npos && equals != 0) host.vars.emplace(entry.substr(0, equals), entry.substr(equals + 1));
  }
  host.registry = [](EnvScope, std::string_view) { return std::optional<std::string>(); };
  host.home = folder_variable(host.vars, "HOME");
  if (host.home.empty()) host.home = home_of_user();
#ifdef __APPLE__
  if (!host.home.empty()) host.local_app_data = host.home / "Library" / "Application Support";
#else
  host.local_app_data = folder_variable(host.vars, "XDG_DATA_HOME");
  if (host.local_app_data.empty() && !host.home.empty()) host.local_app_data = host.home / ".local" / "share";
#endif
  std::string& path = host.vars["PATH"];
  if (path.empty()) path = "/usr/bin:/bin";
  add_program_folders(path, host.home);
  host.reload = [] { return HostEnv::system(); };
  return host;
}

}  // namespace nexus
