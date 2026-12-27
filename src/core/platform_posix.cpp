#include "platform.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <limits.h>
#endif

#include <algorithm>
#include <cerrno>

#include "spawn_posix.h"

namespace nexus {

namespace fs = std::filesystem;

unsigned long process_id() { return static_cast<unsigned long>(getpid()); }

std::string program_name(std::string_view name) { return std::string(name); }

bool is_program(const fs::path& path) {
  std::error_code error;
  return fs::is_regular_file(path, error) && access(path.c_str(), X_OK) == 0;
}

bool same_path_name(std::string_view a, std::string_view b) { return a == b; }
bool same_variable_name(std::string_view a, std::string_view b) { return a == b; }
bool same_path_part(const fs::path& a, const fs::path& b) { return a.native() == b.native(); }

fs::path real_path(const fs::path& path, std::error_code& error) {
#ifdef __APPLE__
  // Drives of macOS ignore case, but only the system knows the case a name was made with.
  if (const Fd file(open(path.c_str(), O_EVTONLY | O_NONBLOCK | O_CLOEXEC)); file) {
    char name[PATH_MAX];
    if (fcntl(file.get(), F_GETPATH, name) == 0) {
      error.clear();
      return name;
    }
  }
#endif
  return fs::canonical(path, error);
}

fs::path weakly_real_path(const fs::path& path, std::error_code& error) {
  fs::path head = fs::absolute(path, error);
  if (error) return {};
  fs::path rest;
  bool upwards = false;
  for (;;) {
    std::error_code missing;
    const auto status = fs::symlink_status(head, missing);
    if (fs::exists(status)) break;
    if (status.type() != fs::file_type::not_found || !head.has_relative_path()) {
      error = missing ? missing : std::make_error_code(std::errc::no_such_file_or_directory);
      return {};
    }
    const fs::path name = head.filename();
    upwards = upwards || name == "..";
    if (!name.empty()) rest = rest.empty() ? name : name / rest;
    head = head.parent_path();
  }
  // Fails for a link that leads nowhere: a file made through it would be somewhere else.
  head = real_path(head, error);
  if (error || rest.empty()) return head;
  const fs::path joined = (head / rest).lexically_normal();
  // `missing/../link`: only now it shows that a link is in it.
  return upwards ? weakly_real_path(joined, error) : joined;
}

bool is_link(const fs::path& path) {
  std::error_code error;
  const auto type = fs::symlink_status(path, error).type();
  return error || type == fs::file_type::symlink || type == fs::file_type::not_found ||
         type == fs::file_type::none;
}

bool write_new_file(const fs::path& path, std::string_view text) {
  Fd file(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  if (!file) return false;
  const bool written = write_all(file.get(), text);
  if (close(file.release()) == 0 && written) return true;
  unlink(path.c_str());
  return false;
}

bool make_private_folder(const fs::path& path) {
  std::error_code error;
  fs::path folder = path;
  if (!folder.has_filename()) folder = folder.parent_path();
  if (folder.has_parent_path()) fs::create_directories(folder.parent_path(), error);
  if (mkdir(folder.c_str(), 0700) == 0) return true;
  return fs::is_directory(folder, error);
}

bool start_detached(const fs::path& exe, const std::vector<std::string>& args) {
  if (!is_program(exe)) return false;
  const Fd nothing(open("/dev/null", O_RDWR | O_CLOEXEC));
  if (!nothing) return false;
  ChildStart start;
  start.exe = exe;
  start.args = args;
  start.env = own_environment();
  start.in = start.out = start.err = nothing.get();
  start.detached = true;
  std::string ignored;
  return start_process(start, ignored) >= 0;
}

std::string forward_slashes(std::string_view path) { return std::string(path); }

}  // namespace nexus
