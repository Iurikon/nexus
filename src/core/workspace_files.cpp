#include <nexus/workspace_files.h>

#include <algorithm>
#include <map>
#include <utility>

#include <nexus/config.h>

#include "text_util.h"
#include "workspace_handles.h"

namespace nexus::app {
namespace {

namespace fs = std::filesystem;
constexpr std::string_view bom = "\xEF\xBB\xBF";
constexpr auto kInvalidText = "File is not editable UTF-8 text";

bool valid_text(std::string_view text) { return text.find('\0') == text.npos && is_utf8(text); }

std::optional<fs::path> safe_relative(std::string_view text) {
  if (text.empty() || !valid_text(text) || text.find_first_of(":<>|\"?*") != text.npos) return {};
#ifndef _WIN32
  // Nexus writes it as a separator, so the name could stand for another file.
  if (text.find('\\') != text.npos) return {};
#endif
  fs::path path = path_from_utf8(text);
  path.make_preferred();
  if (path.has_root_path()) return {};
  for (const auto& component : path) {
    const auto name = path_to_utf8(component);
    if (name.empty() || name.back() == '.' || name.back() == ' ' ||
        std::ranges::any_of(name, [](unsigned char c) { return c < 32; })) return {};
  }
  return path;
}

// Refused on every system, so that a workspace works on all of them.
bool device_name(const fs::path& path) {
  for (const auto& component : path) {
    const auto name = path_to_utf8(component);
    auto device = std::string_view(name).substr(0, name.find('.'));
    const auto last = device.find_last_not_of(' ');
    device = device.substr(0, last == device.npos ? 0 : last + 1);
    for (const auto* reserved : {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"}) {
      if (equal_ignoring_case(device, reserved)) return true;
    }
    const auto port = device.substr(0, 3);
    if (!equal_ignoring_case(port, "COM") && !equal_ignoring_case(port, "LPT")) continue;
    const auto number = device.substr(3);
    if (number.size() == 1 && number.front() >= '0' && number.front() <= '9') return true;
    for (const auto* digit : {"\xC2\xB9", "\xC2\xB2", "\xC2\xB3"}) {   // superscript 1, 2, 3
      if (number == digit) return true;
    }
  }
  return false;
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

}  // namespace

bool WorkspaceFiles::set_workspace(const fs::path& path) {
  return set_workspace(prepare_workspace_root(path));
}

bool WorkspaceFiles::set_workspace(const PreparedWorkspaceRoot& prepared) {
  if (prepared.root == workspace_ && prepared.identity == workspace_identity_) return false;
  workspace_ = prepared.root;
  workspace_identity_ = prepared.identity;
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
  const auto place = find_place(prepared_root(), *relative);
  if (!place) return {};
  for (std::size_t i = 0; i < documents_.size(); ++i) {
    if (place->final == snapshots_[i].final ||
        (!place->identity.empty() && place->identity == snapshots_[i].identity)) return i;
  }
  return {};
}

ToolResult WorkspaceFiles::open_file(std::string_view input, std::string& error) {
  error.clear();
  auto relative = safe_relative(input);
  if (!relative) return report_error(error, kOutside);
  if (device_name(*relative)) return report_error(error, kInvalidText);
  if (workspace_.empty()) return report_error(error, kOpenError);
  OpenedFile file;
  if (const auto* failure = open_place(prepared_root(), *relative, file)) return report_error(error, failure);
  auto& place = file.place;
  if (place.identity.empty()) return report_error(error, kOpenError);
  for (std::size_t i = 0; i < snapshots_.size(); ++i) {
    if (snapshots_[i].final == place.final || snapshots_[i].identity == place.identity) {
      opened_path_ = documents_[i].path;
      return ToolResult::ok;
    }
  }
  std::string bytes;
  if (const auto* failure = file.read(bytes)) return report_error(error, failure);
  if (!valid_text(bytes)) return report_error(error, kInvalidText);

  auto display = display_path(place.relative);
  if (display.empty()) return report_error(error, kOpenError);
  opened_path_ = std::move(display);
  auto normal = normalized(bytes);
  documents_.push_back({opened_path_, normal});
  snapshots_.push_back({std::move(*relative), std::move(place.final), std::move(bytes), std::move(normal),
                        std::move(place.identity)});
  return ToolResult::ok;
}

bool WorkspaceFiles::edit_file(std::string_view input, std::string_view text) {
  const auto index = find_document(input);
  if (!index || text.size() > max_file_size || !valid_text(text)) return false;
  auto& document = documents_[*index];
  document.text = text.find('\r') == text.npos ? std::string(text) : normalized(text, false);
  document.dirty = document.text != snapshots_[*index].normal;
  return true;
}

ToolResult WorkspaceFiles::save_file(std::string_view input, std::string& error) {
  error.clear();
  const auto index = find_document(input);
  if (!index) return report_error(error, kSaveError);
  auto& doc = documents_[*index];
  auto& snapshot = snapshots_[*index];
  if (!doc.dirty) return ToolResult::ok;
  const auto conflict = [&] {
    snapshot.conflicted = true;
    return report_error(error, kChanged);
  };
  if (snapshot.conflicted) return conflict();
  auto bytes = restore_endings(snapshot.bytes, doc.text);
  if (bytes.size() > max_file_size) return report_error(error, kOversized);

  std::string id;
  if (const auto* failure = save_place(prepared_root(), snapshot.relative,
                                       {{}, snapshot.final, snapshot.identity}, snapshot.bytes, bytes, id)) {
    if (failure == kChanged) return conflict();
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
  if (!index) return report_error(error, kOpenError);
  auto& snapshot = snapshots_[*index];
  OpenedFile file;
  if (const auto* failure = open_place(prepared_root(), snapshot.relative, file)) return report_error(error, failure);
  if (file.place.identity.empty() || file.place.final != snapshot.final) return report_error(error, kOutside);
  std::string bytes;
  if (const auto* failure = file.read(bytes)) return report_error(error, failure);
  if (!valid_text(bytes)) return report_error(error, kInvalidText);
  snapshot.identity = std::move(file.place.identity);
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
  if (!index) return report_error(error, kOpenError);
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
  return list_directory(prepared_root(), input, error);
}

std::vector<WorkspaceFiles::Entry> list_directory(const PreparedWorkspaceRoot& root,
                                                  std::string_view input, std::string& error) {
  using Entry = WorkspaceFiles::Entry;
  error.clear();
  std::vector<Entry> entries;
  const auto relative = input.empty() ? std::optional<fs::path>{fs::path{}} : safe_relative(input);
  if (!relative || device_name(*relative) || root.root.empty()) {
    error = kOutside;
    return entries;
  }
  const char* failure = list_place(root, *relative, [&](std::string name, bool directory) {
    auto path = input.empty() ? name : std::string(input) + '/' + name;
    entries.push_back({std::move(name), std::move(path), directory});
  });
  if (failure) error = failure;
  std::ranges::sort(entries, [](const Entry& a, const Entry& b) {
    return a.directory != b.directory ? a.directory : a.name < b.name;
  });
  return entries;
}

}  // namespace nexus::app
