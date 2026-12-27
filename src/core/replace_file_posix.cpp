#include "replace_file.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>

#include "spawn_posix.h"

namespace nexus {

bool replace_file(const std::filesystem::path& file, std::string_view text, std::string& detail) {
  detail.clear();
  std::filesystem::path temporary = file;
  // Several threads may write the same file.
  static std::atomic<unsigned> serial{0};
  temporary += "." + std::to_string(getpid()) + "-" + std::to_string(++serial) + ".tmp";
  struct stat old {};
  const bool replaces = stat(file.c_str(), &old) == 0;
  // An existing file keeps its mode. Until then nobody else can read the new one.
  Fd handle(open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                 replaces ? 0600 : 0666));
  if (!handle) {
    detail = "cannot create temporary file";
    return false;
  }
  const auto fail_clean = [&](const char* reason) {
    unlink(temporary.c_str());
    detail = reason;
    return false;
  };
  const bool flushed = write_all(handle.get(), text) &&
                       (!replaces || fchmod(handle.get(), old.st_mode & 07777) == 0) &&
                       fsync(handle.get()) == 0;
  if (close(handle.release()) != 0 || !flushed) return fail_clean("cannot write temporary file");
  if (rename(temporary.c_str(), file.c_str()) != 0) return fail_clean("cannot replace the file");
  // Else a power cut could bring the old file back. The new one is there in any case.
  const auto parent = file.has_parent_path() ? file.parent_path() : std::filesystem::path(".");
  if (const Fd folder(open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)); folder)
    fsync(folder.get());
  return true;
}

}  // namespace nexus
