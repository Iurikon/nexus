#include "lock_file.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <limits.h>
#endif

#include <cerrno>
#include <string>
#include <system_error>

#include "spawn_posix.h"

namespace nexus {

namespace fs = std::filesystem;

std::shared_ptr<void> lock_file_for_reading(const fs::path& path, fs::path& locked) {
  auto file = std::make_shared<Fd>(open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
  struct stat info {};
  if (!*file || fstat(file->get(), &info) != 0 || !S_ISREG(info.st_mode)) return {};
  // Some network drives have no locks.
  if (flock(file->get(), LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK) return {};
#ifdef __APPLE__
  char name[PATH_MAX];
  if (fcntl(file->get(), F_GETPATH, name) != 0) return {};
  const fs::path real = name;
#else
  std::error_code error;
  const fs::path real = fs::read_symlink("/proc/self/fd/" + std::to_string(file->get()), error);
  if (error) return {};
#endif
  // Not if the file was deleted or replaced meanwhile.
  struct stat now {};
  if (lstat(real.c_str(), &now) != 0 || now.st_dev != info.st_dev || now.st_ino != info.st_ino) return {};
  locked = real;
  return file;
}

}  // namespace nexus
