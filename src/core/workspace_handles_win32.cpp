#include "workspace_handles.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nexus::app {
namespace {

namespace fs = std::filesystem;

struct CloseHandleOnExit {
  void operator()(void* handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

Handle file_handle(const fs::path& path, DWORD access, DWORD share, DWORD flags) {
  const HANDLE handle = CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr);
  return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

bool equal(std::wstring_view first, std::wstring_view second) {
  return CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(),
                              static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
}

fs::path final_path(HANDLE handle) {
  const DWORD size = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED);
  if (!size) return {};
  std::wstring name(size, L'\0');
  const DWORD written = GetFinalPathNameByHandleW(handle, name.data(), size, FILE_NAME_NORMALIZED);
  if (!written || written >= size) return {};
  name.resize(written);
  return fs::path(name);
}

std::string identity(HANDLE handle) {
  FILE_ID_INFO info{};
  if (!GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof info)) return {};
  return {reinterpret_cast<const char*>(&info), sizeof info};
}

bool regular(HANDLE handle) {
  FILE_ATTRIBUTE_TAG_INFO info{};
  return GetFileType(handle) == FILE_TYPE_DISK &&
         GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof info) &&
         !(info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE));
}

std::optional<fs::path> contained(const fs::path& root, const fs::path& target,
                                 const std::string& root_identity) {
  if (root.empty() || target.empty()) return {};
  const std::wstring_view base = root.native();
  const std::wstring_view candidate = target.native();
  if (candidate.size() < base.size() || !equal(base, candidate.substr(0, base.size()))) return {};
  std::size_t offset = base.size();
  if (candidate.size() > offset && base.back() != L'\\') {
    if (candidate[offset++] != L'\\') return {};
  }
  const auto directory = file_handle(fs::path(candidate.substr(0, base.size())), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    FILE_FLAG_BACKUP_SEMANTICS);
  // Identity also disambiguates case-sensitive Windows directories.
  if (!directory || identity(directory.get()) != root_identity) return {};
  return fs::path(candidate.substr(offset));
}

const char* read_bytes(HANDLE handle, std::string& bytes) {
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(handle, &size)) return kOpenError;
  if (size.QuadPart > WorkspaceFiles::max_file_size) return kOversized;
  bytes.resize(static_cast<std::size_t>(size.QuadPart));
  DWORD count = 0;
  if (!ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
      count != bytes.size()) return kOpenError;
  return nullptr;
}

bool guard_parents(const fs::path& path, const fs::path& workspace, std::vector<Handle>& guards) {
  for (auto dir = path.parent_path(); dir.native().size() >= workspace.native().size();
       dir = dir.parent_path()) {
    auto hold = file_handle(dir, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!hold || !GetFileInformationByHandleEx(hold.get(), FileAttributeTagInfo, &info, sizeof info) ||
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY || dir != final_path(hold.get())) return false;
    guards.push_back(std::move(hold));
    if (dir == workspace) return true;
  }
  return false;
}

const char* replace_file(const fs::path& path, std::string_view bytes,
                         const std::string& expected, std::string& saved_id) {
  static std::atomic_uint serial = 0;
  Handle temporary;
  for (int attempt = 0; attempt < 32; ++attempt) {
    const auto name = path.parent_path() / (L".nexus-save-" + std::to_wstring(GetCurrentProcessId()) +
                                          L"-" + std::to_wstring(++serial) + L".tmp");
    HANDLE file = CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      temporary.reset(file);
      break;
    }
    if (GetLastError() != ERROR_FILE_EXISTS) return kSaveError;
  }
  if (!temporary) return kSaveError;
  const auto id = identity(temporary.get());

  // POSIX rename keeps the verified, write-guarded destination open until
  // after the atomic replacement.
  const auto& destination = path.native();
  const auto length = destination.size() * sizeof(wchar_t);
  const auto size = std::max(sizeof(FILE_RENAME_INFO),
                             offsetof(FILE_RENAME_INFO, FileName) + length + sizeof(wchar_t));
  std::vector<std::byte> storage(size);
  auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
  constexpr DWORD replace_existing = 0x1, posix_semantics = 0x2;
  rename->Flags = replace_existing | posix_semantics;
  rename->FileNameLength = static_cast<DWORD>(length);
  std::memcpy(rename->FileName, destination.c_str(), length + sizeof(wchar_t));
  DWORD written = 0;
  const char* failure = kSaveError;
  if (!id.empty() &&
      WriteFile(temporary.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
      written == bytes.size() && FlushFileBuffers(temporary.get())) {
    // Delete sharing is required by the rename. Verify the name again after
    // flushing, so another process cannot swap it during the write unnoticed.
    const auto current = file_handle(path, FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     FILE_FLAG_OPEN_REPARSE_POINT);
    if (!current || identity(current.get()) != expected) {
      failure = kChanged;
    } else if (SetFileInformationByHandle(temporary.get(), FileRenameInfoEx, rename,
                                          static_cast<DWORD>(size))) {
      saved_id = id;
      return nullptr;
    }
  }
  FILE_DISPOSITION_INFO discard{TRUE};
  SetFileInformationByHandle(temporary.get(), FileDispositionInfo, &discard, sizeof discard);
  return failure;
}

}  // namespace

std::string display_path(const fs::path& path) {
  const auto wide = path.generic_wstring();
  if (wide.empty() || wide.size() > INT_MAX) return {};
  const int count = static_cast<int>(wide.size());
  const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), count,
                                       nullptr, 0, nullptr, nullptr);
  if (!size) return {};
  std::string text(size, '\0');
  if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), count,
                           text.data(), size, nullptr, nullptr)) return {};
  return text;
}

PreparedWorkspaceRoot prepare_workspace_root(const fs::path& path) {
  PreparedWorkspaceRoot prepared{path, {}, {}};
  if (!path.empty()) {
    auto handle = file_handle(path, FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_FLAG_BACKUP_SEMANTICS);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (handle && GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof info) &&
        (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
      prepared.root = final_path(handle.get());
      prepared.identity = identity(handle.get());
    }
  }
  return prepared;
}

std::optional<FilePlace> find_place(const PreparedWorkspaceRoot& root, const fs::path& relative) {
  const auto handle = file_handle(root.root / relative, FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
  if (!handle) return {};
  FilePlace place;
  place.final = final_path(handle.get());
  auto inside = contained(root.root, place.final, root.identity);
  if (!inside) return {};
  place.relative = std::move(*inside);
  place.identity = identity(handle.get());
  return place;
}

const char* open_place(const PreparedWorkspaceRoot& root, const fs::path& relative, OpenedFile& file) {
  const std::shared_ptr<void> handle = file_handle(root.root / relative, GENERIC_READ, FILE_SHARE_READ, 0);
  if (!handle || !regular(handle.get())) return kOpenError;
  file.place.final = final_path(handle.get());
  auto inside = contained(root.root, file.place.final, root.identity);
  if (!inside || inside->empty()) return kOutside;
  file.place.relative = std::move(*inside);
  file.place.identity = identity(handle.get());
  file.read = [handle](std::string& bytes) { return read_bytes(handle.get(), bytes); };
  return nullptr;
}

const char* save_place(const PreparedWorkspaceRoot& root, const fs::path& requested, const FilePlace& old,
                       std::string_view old_bytes, std::string_view bytes, std::string& new_identity) {
  std::vector<Handle> guards;
  if (!guard_parents(old.final, root.root, guards)) return kChanged;
  auto file = file_handle(root.root / requested, GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_DELETE, 0);
  if (!file) {
    const DWORD failure = GetLastError();
    return failure == ERROR_FILE_NOT_FOUND || failure == ERROR_PATH_NOT_FOUND ? kChanged : kSaveError;
  }
  const auto final = final_path(file.get());
  if (!regular(file.get()) || final != old.final || !contained(root.root, final, root.identity) ||
      identity(file.get()) != old.identity) return kChanged;
  std::string disk;
  if (const auto* failure = read_bytes(file.get(), disk)) {
    return failure == kOversized ? kChanged : kSaveError;
  }
  if (disk != old_bytes) return kChanged;
  return replace_file(final, bytes, old.identity, new_identity);
}

const char* list_place(const PreparedWorkspaceRoot& root, const fs::path& relative,
                       const std::function<void(std::string name, bool directory)>& found) {
  const auto directory = relative.empty() ? root.root : root.root / relative;
  auto handle = file_handle(directory, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
  FILE_ATTRIBUTE_TAG_INFO info{};
  if (!handle || !GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof info) ||
      (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
          FILE_ATTRIBUTE_DIRECTORY ||
      !contained(root.root, final_path(handle.get()), root.identity)) return kOpenError;

  std::error_code ec;
  for (auto it = fs::directory_iterator(directory, ec); !ec && it != fs::directory_iterator();
       it.increment(ec)) {
    auto name = display_path(it->path().filename());
    const auto attributes = GetFileAttributesW(it->path().c_str());
    if (name.empty() || attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
    found(std::move(name), (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
  }
  return ec ? kListError : nullptr;
}

}  // namespace nexus::app
