#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <nexus/workspace_files.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>

namespace nexus::app {
namespace {

namespace fs = std::filesystem;
constexpr std::string_view bom = "\xEF\xBB\xBF";
constexpr auto outside = "File is outside the workspace";
constexpr auto open_error = "Could not open file";
constexpr auto save_error = "Could not save file";
constexpr auto changed = "File changed on disk";
constexpr auto invalid_text = "File is not editable UTF-8 text";
constexpr auto oversized = "File exceeds 2 MiB";

struct CloseHandleOnExit {
  void operator()(void* handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

Handle file_handle(const fs::path& path, DWORD access, DWORD share, DWORD flags) {
  const HANDLE handle = CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr);
  return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

bool valid_utf8(std::string_view text) {
  return text.find('\0') == std::string_view::npos &&
         (text.empty() || (text.size() <= INT_MAX &&
          MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                              static_cast<int>(text.size()), nullptr, 0) > 0));
}

std::string utf8(const fs::path& path) {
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

bool equal(std::wstring_view first, std::wstring_view second) {
  return CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(),
                              static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
}

std::optional<fs::path> safe_relative(std::string_view text) {
  if (text.empty() || !valid_utf8(text) || text.find_first_of(":<>|\"?*") != text.npos)
    return {};
  fs::path path(std::u8string(text.begin(), text.end()));
  path.make_preferred();
  if (path.has_root_path()) return {};
  for (const auto& component : path) {
    const auto& name = component.native();
    if (name.empty() || name.back() == L'.' || name.back() == L' ' ||
        std::ranges::any_of(name, [](wchar_t c) { return c < 32; })) return {};
  }
  return path;
}

bool device_name(const fs::path& path) {
  for (const auto& component : path) {
    const auto& name = component.native();
    auto device = std::wstring_view(name).substr(0, name.find(L'.'));
    const auto last = device.find_last_not_of(L' ');
    device = device.substr(0, last == device.npos ? 0 : last + 1);
    for (const auto* reserved : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"}) {
      if (equal(device, reserved)) return true;
    }
    if (device.size() == 4 && (equal(device.substr(0, 3), L"COM") ||
                              equal(device.substr(0, 3), L"LPT")) &&
        std::wstring_view(L"0123456789¹²³").find(device.back()) != device.npos) return true;
  }
  return false;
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
  if (!GetFileSizeEx(handle, &size)) return open_error;
  if (size.QuadPart > WorkspaceFiles::max_file_size) return oversized;
  bytes.resize(static_cast<std::size_t>(size.QuadPart));
  DWORD count = 0;
  if (!ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
      count != bytes.size()) return open_error;
  return nullptr;
}

struct Line { std::string_view text, end; };

std::vector<Line> lines(std::string_view bytes) {
  std::vector<Line> result;
  while (!bytes.empty()) {
    const auto end = bytes.find_first_of("\r\n");
    if (end == bytes.npos) {
      result.push_back({bytes, {}});
      break;
    }
    const auto size = bytes.substr(end).starts_with("\r\n") ? 2 : 1;
    result.push_back({bytes.substr(0, end), bytes.substr(end, size)});
    bytes.remove_prefix(end + size);
  }
  return result;
}

std::string normalized(std::string_view bytes, bool strip_bom = true) {
  if (strip_bom && bytes.starts_with(bom)) bytes.remove_prefix(bom.size());
  std::string result;
  result.reserve(bytes.size());
  for (const auto& line : lines(bytes)) {
    result += line.text;
    if (!line.end.empty()) result += '\n';
  }
  return result;
}

std::string restore_endings(std::string_view original, std::string_view text) {
  std::string result;
  if (original.starts_with(bom)) {
    result += bom;
    original.remove_prefix(bom.size());
  }
  const auto old = lines(original);
  const auto edited = lines(text);
  std::string_view preferred = "\n";
  const auto first_ending = std::ranges::find_if(old, [](const auto& line) { return !line.end.empty(); });
  if (first_ending != old.end()) preferred = first_ending->end;

  // Anchor unchanged ends before matching lines in the modified region.
  std::size_t prefix = 0, suffix = 0;
  const auto shared = std::min(old.size(), edited.size());
  while (prefix < shared && old[prefix].text == edited[prefix].text) ++prefix;
  while (suffix < shared - prefix && old[old.size() - 1 - suffix].text ==
                                    edited[edited.size() - 1 - suffix].text) ++suffix;
  std::map<std::string_view, std::vector<std::size_t>> positions;
  const auto old_count = old.size() - prefix - suffix;
  const auto new_count = edited.size() - prefix - suffix;
  std::vector<std::size_t> aligned;
  // Match a small edit region by longest common subsequence. That keeps an
  // inserted copy from consuming a later unchanged line's original ending.
  constexpr std::size_t match_budget = 256 * 1024;
  if (old_count && new_count && old_count <= match_budget / new_count) {
    const auto stride = new_count + 1;
    std::vector<std::size_t> counts((old_count + 1) * stride);
    for (std::size_t i = old_count; i-- > 0;) {
      for (std::size_t j = new_count; j-- > 0;) {
        counts[i * stride + j] = old[prefix + i].text == edited[prefix + j].text
            ? 1 + counts[(i + 1) * stride + j + 1]
            : std::max(counts[(i + 1) * stride + j], counts[i * stride + j + 1]);
      }
    }
    aligned.assign(new_count, old.size());
    for (std::size_t i = 0, j = 0; i < old_count && j < new_count;) {
      if (old[prefix + i].text == edited[prefix + j].text) aligned[j++] = prefix + i++;
      else if (counts[(i + 1) * stride + j] > counts[i * stride + j + 1]) ++i;
      else ++j;
    }
  } else if (new_count) {
    for (std::size_t i = prefix; i < old.size() - suffix; ++i) positions[old[i].text].push_back(i);
  }

  std::size_t next = prefix;
  for (std::size_t i = 0; i < edited.size(); ++i) {
    auto ending = preferred;
    if (i < prefix) ending = old[i].end;
    else if (i >= edited.size() - suffix) ending = old[old.size() - (edited.size() - i)].end;
    else if (!aligned.empty()) {
      if (const auto match = aligned[i - prefix]; match < old.size()) ending = old[match].end;
    } else if (auto match = positions.find(edited[i].text); match != positions.end()) {
      const auto at = std::ranges::lower_bound(match->second, next);
      if (at != match->second.end()) {
        ending = old[*at].end;
        next = *at + 1;
      }
    }
    result += edited[i].text;
    if (!edited[i].end.empty()) result += ending.empty() ? preferred : ending;
  }
  return result;
}

ToolResult report_error(std::string& error, const char* message) {
  error = message;
  return ToolResult::error;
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
    if (GetLastError() != ERROR_FILE_EXISTS) return save_error;
  }
  if (!temporary) return save_error;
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
  const char* failure = save_error;
  if (!id.empty() &&
      WriteFile(temporary.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
      written == bytes.size() && FlushFileBuffers(temporary.get())) {
    // Delete sharing is required by the rename. Verify the name again after
    // flushing, so another process cannot swap it during the write unnoticed.
    const auto current = file_handle(path, FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     FILE_FLAG_OPEN_REPARSE_POINT);
    if (!current || identity(current.get()) != expected) {
      failure = changed;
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

bool WorkspaceFiles::set_workspace(const fs::path& path) {
  fs::path root;
  std::string root_id;
  if (!path.empty()) {
    auto handle = file_handle(path, FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_FLAG_BACKUP_SEMANTICS);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (handle && GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof info) &&
        (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
      root = final_path(handle.get());
      root_id = identity(handle.get());
    }
  }
  if (root == workspace_ && root_id == workspace_identity_) return false;
  workspace_ = std::move(root);
  workspace_identity_ = std::move(root_id);
  documents_.clear();
  snapshots_.clear();
  opened_path_.clear();
  return true;
}

std::optional<std::size_t> WorkspaceFiles::find_document(std::string_view input) const {
  if (documents_.empty()) return {};
  auto relative = safe_relative(input);
  if (!relative || device_name(*relative)) return {};
  for (std::size_t i = 0; i < documents_.size(); ++i) {
    if (input == documents_[i].path || *relative == snapshots_[i].relative) return i;
  }
  const auto handle = file_handle(workspace_ / *relative, FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
  if (!handle) return {};
  const auto final = final_path(handle.get());
  if (!contained(workspace_, final, workspace_identity_)) return {};
  const auto id = identity(handle.get());
  for (std::size_t i = 0; i < documents_.size(); ++i) {
    if (final == snapshots_[i].final || (!id.empty() && id == snapshots_[i].identity)) return i;
  }
  return {};
}

ToolResult WorkspaceFiles::open_file(std::string_view input, std::string& error) {
  error.clear();
  auto relative = safe_relative(input);
  if (!relative) return report_error(error, outside);
  if (device_name(*relative)) return report_error(error, invalid_text);
  if (workspace_.empty()) return report_error(error, open_error);
  const auto file = file_handle(workspace_ / *relative, GENERIC_READ, FILE_SHARE_READ, 0);
  if (!file || !regular(file.get())) return report_error(error, open_error);
  auto final = final_path(file.get());
  auto canonical_relative = contained(workspace_, final, workspace_identity_);
  if (!canonical_relative || canonical_relative->empty()) return report_error(error, outside);
  const auto id = identity(file.get());
  if (id.empty()) return report_error(error, open_error);
  for (std::size_t i = 0; i < snapshots_.size(); ++i) {
    if (snapshots_[i].final == final || snapshots_[i].identity == id) {
      opened_path_ = documents_[i].path;
      return ToolResult::ok;
    }
  }
  std::string bytes;
  if (const auto* failure = read_bytes(file.get(), bytes)) return report_error(error, failure);
  if (!valid_utf8(bytes)) return report_error(error, invalid_text);

  auto display = utf8(*canonical_relative);
  if (display.empty()) return report_error(error, open_error);
  opened_path_ = std::move(display);
  auto normal = normalized(bytes);
  documents_.push_back({opened_path_, normal});
  snapshots_.push_back({std::move(*relative), std::move(final), std::move(bytes), std::move(normal), id});
  return ToolResult::ok;
}

bool WorkspaceFiles::edit_file(std::string_view input, std::string_view text) {
  const auto index = find_document(input);
  if (!index || text.size() > max_file_size || !valid_utf8(text)) return false;
  auto& document = documents_[*index];
  document.text = text.find('\r') == text.npos ? std::string(text) : normalized(text, false);
  document.dirty = document.text != snapshots_[*index].normal;
  return true;
}

ToolResult WorkspaceFiles::save_file(std::string_view input, std::string& error) {
  error.clear();
  const auto index = find_document(input);
  if (!index) return report_error(error, save_error);
  auto& doc = documents_[*index];
  auto& snapshot = snapshots_[*index];
  if (!doc.dirty) return ToolResult::ok;
  const auto conflict = [&] {
    snapshot.conflicted = true;
    return report_error(error, changed);
  };
  if (snapshot.conflicted) return conflict();
  auto bytes = restore_endings(snapshot.bytes, doc.text);
  if (bytes.size() > max_file_size) return report_error(error, oversized);

  std::vector<Handle> guards;
  if (!guard_parents(snapshot.final, workspace_, guards)) return conflict();
  auto file = file_handle(workspace_ / snapshot.relative, GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_DELETE, 0);
  if (!file) {
    const DWORD failure = GetLastError();
    if (failure == ERROR_FILE_NOT_FOUND || failure == ERROR_PATH_NOT_FOUND) return conflict();
    return report_error(error, save_error);
  }
  const auto final = final_path(file.get());
  if (!regular(file.get()) || final != snapshot.final ||
      !contained(workspace_, final, workspace_identity_) ||
      identity(file.get()) != snapshot.identity) return conflict();
  std::string disk;
  if (const auto* failure = read_bytes(file.get(), disk)) {
    if (failure == oversized) return conflict();
    return report_error(error, save_error);
  }
  if (disk != snapshot.bytes) return conflict();

  std::string id;
  if (const auto* failure = replace_file(final, bytes, snapshot.identity, id)) {
    if (failure == changed) return conflict();
    return report_error(error, failure);
  }
  snapshot.identity = std::move(id);
  snapshot.bytes = std::move(bytes);
  snapshot.normal = doc.text;
  doc.dirty = false;
  return ToolResult::ok;
}

ToolResult WorkspaceFiles::reload_file(std::string_view input, std::string& error) {
  error.clear();
  const auto index = find_document(input);
  if (!index) return report_error(error, open_error);
  auto& snapshot = snapshots_[*index];
  auto file = file_handle(workspace_ / snapshot.relative, GENERIC_READ, FILE_SHARE_READ, 0);
  if (!file || !regular(file.get())) return report_error(error, open_error);
  const auto final = final_path(file.get());
  const auto id = identity(file.get());
  if (id.empty() || !contained(workspace_, final, workspace_identity_) || final != snapshot.final)
    return report_error(error, outside);
  std::string bytes;
  if (const auto* failure = read_bytes(file.get(), bytes)) return report_error(error, failure);
  if (!valid_utf8(bytes)) return report_error(error, invalid_text);
  snapshot.identity = id;
  snapshot.normal = normalized(bytes);
  snapshot.bytes = std::move(bytes);
  documents_[*index].text = snapshot.normal;
  documents_[*index].dirty = false;
  snapshot.conflicted = false;
  return ToolResult::ok;
}

bool WorkspaceFiles::has_dirty() const {
  return std::ranges::any_of(documents_, &EditorDocument::dirty);
}

ToolResult WorkspaceFiles::resolve_dirty(DirtyChoice choice, std::string& error) {
  error.clear();
  if (choice == DirtyChoice::cancel) return ToolResult::cancelled;
  if (choice == DirtyChoice::save_all) {
    for (const auto& doc : documents_) {
      if (doc.dirty && save_file(doc.path, error) == ToolResult::error) return ToolResult::error;
    }
  }
  return ToolResult::ok;
}

ToolResult WorkspaceFiles::close_file(std::string_view input, std::optional<DirtyChoice> choice,
                                      std::string& error) {
  error.clear();
  const auto index = find_document(input);
  if (!index) return report_error(error, open_error);
  if (documents_[*index].dirty) {
    if (!choice) return ToolResult::needs_decision;
    if (*choice == DirtyChoice::cancel) return ToolResult::cancelled;
    if (*choice == DirtyChoice::save_all && save_file(input, error) == ToolResult::error)
      return ToolResult::error;
  }
  documents_.erase(documents_.begin() + *index);
  snapshots_.erase(snapshots_.begin() + *index);
  return ToolResult::ok;
}

std::vector<WorkspaceFiles::Entry> WorkspaceFiles::list(std::string_view input, std::string& error) const {
  error.clear();
  std::vector<Entry> entries;
  const auto relative = input.empty() ? std::optional<fs::path>{fs::path{}} : safe_relative(input);
  if (!relative || device_name(*relative) || workspace_.empty()) {
    error = outside;
    return entries;
  }
  const auto directory = relative->empty() ? workspace_ : workspace_ / *relative;
  auto handle = file_handle(directory, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
  FILE_ATTRIBUTE_TAG_INFO info{};
  if (!handle || !GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof info) ||
      (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
          FILE_ATTRIBUTE_DIRECTORY ||
      !contained(workspace_, final_path(handle.get()), workspace_identity_)) {
    error = open_error;
    return entries;
  }

  std::error_code ec;
  for (auto it = fs::directory_iterator(directory, ec); !ec && it != fs::directory_iterator();
       it.increment(ec)) {
    const auto name = utf8(it->path().filename());
    const auto attributes = GetFileAttributesW(it->path().c_str());
    if (name.empty() || attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
    entries.push_back({name, input.empty() ? name : std::string(input) + '/' + name,
                       (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
  }
  if (ec) error = "Could not list folder";
  std::ranges::sort(entries, [](const Entry& a, const Entry& b) {
    return a.directory != b.directory ? a.directory : a.name < b.name;
  });
  return entries;
}

}  // namespace nexus::app
