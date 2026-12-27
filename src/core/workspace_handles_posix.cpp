#include "workspace_handles.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <memory>
#include <utility>

#include "platform.h"
#include "spawn_posix.h"
#include "text_util.h"

namespace nexus::app {
namespace {

namespace fs = std::filesystem;

std::string identity(const struct stat& info) {
  return std::to_string(info.st_dev) + ':' + std::to_string(info.st_ino);
}

std::string identity(int fd) {
  struct stat info {};
  return fstat(fd, &info) == 0 ? identity(info) : std::string();
}

// `target` from the root; both without links. Empty for the root itself.
std::optional<fs::path> contained(const fs::path& root, const fs::path& target) {
  if (root.empty() || target.empty()) return {};
  auto part = target.begin();
  for (const auto& base : root) {
    if (part == target.end() || part->native() != base.native()) return {};
    ++part;
  }
  fs::path inside;
  for (; part != target.end(); ++part) inside /= *part;
  return inside;
}

Fd open_root(const PreparedWorkspaceRoot& root) {
  if (root.root.empty() || root.identity.empty()) return {};
  Fd folder(open(root.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (!folder || identity(folder.get()) != root.identity) return {};
  return folder;
}

// Goes down from the root part by part and follows no link. So a folder that was swapped for a link
// after the check cannot lead outside.
Fd open_folder(const PreparedWorkspaceRoot& root, const fs::path& inside) {
  Fd folder = open_root(root);
  for (const auto& part : inside) {
    if (!folder) return {};
    if (part == "." || part == "..") return {};
    folder = Fd(openat(folder.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  }
  return folder;
}

const char* read_bytes(int fd, std::string& bytes) {
  struct stat info {};
  if (fstat(fd, &info) != 0) return kOpenError;
  if (info.st_size > static_cast<off_t>(WorkspaceFiles::max_file_size)) return kOversized;
  // One byte more than there is shows that others write to it.
  bytes.resize(static_cast<std::size_t>(info.st_size) + 1);
  std::size_t size = 0;
  while (size < bytes.size()) {
    const auto count = pread(fd, bytes.data() + size, bytes.size() - size, static_cast<off_t>(size));
    if (count < 0 && errno == EINTR) continue;
    if (count < 0) return kOpenError;
    if (count == 0) break;
    size += static_cast<std::size_t>(count);
  }
  if (size != static_cast<std::size_t>(info.st_size)) return kOpenError;
  bytes.resize(size);
  return nullptr;
}

const char* replace_in(int folder, const std::string& name, const struct stat& old,
                       std::string_view bytes, std::string& saved_id) {
  static std::atomic<unsigned> serial{0};
  std::string temporary;
  Fd file;
  for (int attempt = 0; attempt < 32 && !file; ++attempt) {
    temporary = ".nexus-save-" + std::to_string(getpid()) + "-" + std::to_string(++serial) + ".tmp";
    file = Fd(openat(folder, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!file && errno != EEXIST) return kSaveError;
  }
  if (!file) return kSaveError;
  const char* failure = kSaveError;
  // Keeps the owner if it may; only an administrator can give a file to another user.
  struct stat now {};
  if (fstat(file.get(), &now) == 0 && (now.st_uid != old.st_uid || now.st_gid != old.st_gid)) {
    [[maybe_unused]] const int ignored = fchown(file.get(), old.st_uid, old.st_gid);
  }
  const auto id = identity(file.get());
  if (!id.empty() && write_all(file.get(), bytes) && fchmod(file.get(), old.st_mode & 07777) == 0 &&
      fsync(file.get()) == 0) {
    // Again right before the replacement, so that a file that was swapped meanwhile is not lost.
    struct stat current {};
    if (fstatat(folder, name.c_str(), &current, AT_SYMLINK_NOFOLLOW) != 0 ||
        identity(current) != identity(old) || current.st_size != old.st_size) {
      failure = kChanged;
    } else if (renameat(folder, temporary.c_str(), folder, name.c_str()) == 0) {
      fsync(folder);
      saved_id = id;
      return nullptr;
    }
  }
  unlinkat(folder, temporary.c_str(), 0);
  return failure;
}

}  // namespace

std::string display_path(const fs::path& path) {
  return is_utf8(path.native()) ? path.generic_string() : std::string();
}

PreparedWorkspaceRoot prepare_workspace_root(const fs::path& path) {
  PreparedWorkspaceRoot prepared{path, {}, {}};
  if (path.empty()) return prepared;
  std::error_code error;
  const auto root = real_path(path, error);
  if (error) return prepared;
  const Fd folder(open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  if (!folder) return prepared;
  prepared.identity = identity(folder.get());
  if (!prepared.identity.empty()) prepared.root = root;
  return prepared;
}

std::optional<FilePlace> find_place(const PreparedWorkspaceRoot& root, const fs::path& relative) {
  std::error_code error;
  FilePlace place;
  place.final = real_path(root.root / relative, error);
  if (error) return {};
  auto inside = contained(root.root, place.final);
  if (!inside || inside->empty()) return {};
  const Fd folder = open_folder(root, inside->parent_path());
  struct stat info {};
  if (!folder || fstatat(folder.get(), inside->filename().c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0 ||
      !S_ISREG(info.st_mode)) return {};
  place.relative = std::move(*inside);
  place.identity = identity(info);
  return place;
}

const char* open_place(const PreparedWorkspaceRoot& root, const fs::path& relative, OpenedFile& file) {
  std::error_code error;
  const auto final = real_path(root.root / relative, error);
  if (error || !fs::is_regular_file(final, error)) return kOpenError;
  const auto inside = contained(root.root, final);
  if (!inside || inside->empty()) return kOutside;
  const Fd folder = open_folder(root, inside->parent_path());
  if (!folder) return kOutside;
  // Without blocking, because it could be a pipe by now.
  const auto handle = std::make_shared<Fd>(openat(folder.get(), inside->filename().c_str(),
                                                  O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  struct stat info {};
  if (!*handle || fstat(handle->get(), &info) != 0 || !S_ISREG(info.st_mode)) return kOpenError;
  file.place = {*inside, final, identity(info)};
  file.read = [handle](std::string& bytes) { return read_bytes(handle->get(), bytes); };
  return nullptr;
}

const char* save_place(const PreparedWorkspaceRoot& root, const fs::path& requested, const FilePlace& old,
                       std::string_view old_bytes, std::string_view bytes, std::string& new_identity) {
  std::error_code error;
  const auto final = real_path(root.root / requested, error);
  if (error || final != old.final) return kChanged;
  const auto inside = contained(root.root, final);
  if (!inside || inside->empty()) return kChanged;
  const Fd folder = open_folder(root, inside->parent_path());
  if (!folder) return kChanged;
  const std::string name = inside->filename().native();
  // For writing too, although it is replaced: a file that may not be written stays as it is.
  const Fd file(openat(folder.get(), name.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (!file) return errno == ENOENT || errno == ELOOP ? kChanged : kSaveError;
  struct stat info {};
  if (fstat(file.get(), &info) != 0 || !S_ISREG(info.st_mode) || identity(info) != old.identity)
    return kChanged;
  std::string disk;
  if (const auto* failure = read_bytes(file.get(), disk)) return failure == kOversized ? kChanged : kSaveError;
  if (disk != old_bytes) return kChanged;
  return replace_in(folder.get(), name, info, bytes, new_identity);
}

const char* list_place(const PreparedWorkspaceRoot& root, const fs::path& relative,
                       const std::function<void(std::string name, bool directory)>& found) {
  const auto directory = relative.empty() ? root.root : root.root / relative;
  if (is_link(directory)) return kOpenError;
  std::error_code error;
  const auto inside = contained(root.root, real_path(directory, error));
  if (error || !inside) return kOpenError;
  Fd folder = open_folder(root, *inside);
  if (!folder) return kOpenError;
  const std::unique_ptr<DIR, int (*)(DIR*)> entries(fdopendir(folder.get()), closedir);
  if (!entries) return kListError;
  folder.release();   // closed with `entries`
  for (;;) {
    errno = 0;
    const dirent* const entry = readdir(entries.get());
    if (!entry) return errno ? kListError : nullptr;
    const std::string_view name(entry->d_name);
    struct stat info {};
    if (name == "." || name == ".." || !is_utf8(name) ||
        fstatat(dirfd(entries.get()), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0 ||
        (!S_ISREG(info.st_mode) && !S_ISDIR(info.st_mode))) continue;
    found(std::string(name), S_ISDIR(info.st_mode));
  }
}

}  // namespace nexus::app
