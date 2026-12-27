#include "delete_file.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>

#include "spawn_posix.h"

namespace nexus {

DeleteResult delete_file(const std::filesystem::path& root, std::string_view name) {
  if (name.find('\0') != name.npos) return {.changed = true};
  Fd folder(open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  for (;;) {
    if (!folder) return {.changed = true};
    const std::size_t end = name.find('/');
    const std::string part(name.substr(0, end));
    if (part.empty() || part == "." || part == "..") return {.changed = true};
    if (end == name.npos) {
      // A link is deleted itself, not what it leads to.
      if (unlinkat(folder.get(), part.c_str(), 0) == 0) return {};
      return {.error = system_error_text(errno)};
    }
    folder = Fd(openat(folder.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    name.remove_prefix(end + 1);
  }
}

}  // namespace nexus
