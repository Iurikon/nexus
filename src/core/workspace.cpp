#include <nexus/workspace.h>

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <nlohmann/json.hpp>
#include <system_error>
#include <utility>

#include <nexus/config.h>
#include <nexus/plan.h>

#include "platform.h"
#include "replace_file.h"
#include "text_util.h"

namespace nexus {
namespace {

using nlohmann::ordered_json;
namespace fs = std::filesystem;

constexpr std::size_t kMaxWorkspaceFileBytes = 1024 * 1024;

bool ascii_equal_ignoring_case(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    unsigned char x = static_cast<unsigned char>(a[i]);
    unsigned char y = static_cast<unsigned char>(b[i]);
    if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y - 'A' + 'a');
    if (x != y) return false;
  }
  return true;
}

// Two parts of paths.
bool same_part(std::string_view a, std::string_view b) {
#ifdef _WIN32
  return ascii_equal_ignoring_case(a, b);
#else
  return a == b;
#endif
}

bool is_ascii_letter(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool is_ascii_space(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
}

std::string strip_trailing_slashes(std::string path) {
  while (path.size() > 1 && (path.back() == '/' || path.back() == std::filesystem::path::preferred_separator)) {
    if (path.size() == 3 && is_ascii_letter(path[0]) && path[1] == ':') break;
    path.pop_back();
  }
  return path;
}

std::string canonical_or_normal(const fs::path& input, bool* exists_dir = nullptr) {
  std::error_code ec;
  const bool is_dir = fs::is_directory(input, ec);
  if (exists_dir) *exists_dir = is_dir;
  if (is_dir) {
    fs::path canon = real_path(input, ec);
    if (!ec) return strip_trailing_slashes(path_to_utf8(canon));
    canon = weakly_real_path(input, ec).lexically_normal();
    return strip_trailing_slashes(path_to_utf8(canon));
  }
  fs::path abs_norm = fs::absolute(input, ec).lexically_normal();
  return strip_trailing_slashes(path_to_utf8(abs_norm));
}

fs::path resolve_against(const fs::path& base, std::string_view raw) {
  fs::path p = path_from_utf8(raw);
  if (p.is_relative()) p = base / p;
  return p;
}

bool same_folder_path(std::string_view a, std::string_view b) {
  return same_path_name(strip_trailing_slashes(forward_slashes(a)),
                        strip_trailing_slashes(forward_slashes(b)));
}

// Splits a forward-slash path into its root (e.g. "C:", "//host/share", or "") and parts.
struct SplitAbs {
  std::string root;
  std::vector<std::string> parts;
  bool absolute = false;
};

SplitAbs split_normalized(std::string_view text) {
  SplitAbs out;
  std::string s = forward_slashes(text);
  std::size_t pos = 0;
  if (s.size() >= 2 && is_ascii_letter(s[0]) && s[1] == ':') {
    out.root = s.substr(0, 2);
    out.absolute = s.size() == 2 || s[2] == '/';
    pos = s.size() > 2 && s[2] == '/' ? 3 : 2;
  } else if (s.starts_with("//")) {
    const std::size_t host_end = s.find('/', 2);
    if (host_end != std::string::npos) {
      const std::size_t share_end = s.find('/', host_end + 1);
      if (share_end != std::string::npos) {
        out.root = s.substr(0, share_end);
        pos = share_end + 1;
      } else {
        out.root = s;
        pos = s.size();
      }
      out.absolute = true;
    } else {
      out.root = s;
      pos = s.size();
      out.absolute = true;
    }
  } else if (s.starts_with('/')) {
    out.root = "/";
    out.absolute = true;
    pos = 1;
  }

  while (pos < s.size()) {
    const std::size_t slash = s.find('/', pos);
    const std::string part = s.substr(pos, slash == std::string::npos ? std::string::npos : slash - pos);
    if (!part.empty() && part != ".") {
      if (part == "..") {
        if (!out.parts.empty() && out.parts.back() != "..") {
          out.parts.pop_back();
        } else if (!out.absolute) {
          out.parts.push_back(part);
        }
      } else {
        out.parts.push_back(part);
      }
    }
    if (slash == std::string::npos) break;
    pos = slash + 1;
  }
  return out;
}

std::string join_split(const SplitAbs& s) {
  std::string out = s.root;
  if (s.absolute && s.root.size() == 2 && s.root[1] == ':') {
    if (s.parts.empty()) return out + "/";
    for (const auto& part : s.parts) {
      out += '/';
      out += part;
    }
    return out;
  }
  for (std::size_t i = 0; i < s.parts.size(); ++i) {
    if (!out.empty() && out.back() != '/') out += '/';
    out += s.parts[i];
  }
  return out;
}

std::string format_entry_path(std::string_view folder_abs, const fs::path& base_dir,
                              bool absolute_paths) {
  const std::string target_norm = canonical_or_normal(path_from_utf8(folder_abs));
  if (absolute_paths) return forward_slashes(target_norm);

  const std::string base_norm = canonical_or_normal(base_dir);
  const SplitAbs target = split_normalized(target_norm);
  const SplitAbs base = split_normalized(base_norm);
  if (!target.absolute || !base.absolute || !ascii_equal_ignoring_case(target.root, base.root)) {
    return forward_slashes(target_norm);
  }
  std::size_t common = 0;
  while (common < base.parts.size() && common < target.parts.size() &&
         same_path_name(base.parts[common], target.parts[common])) {
    ++common;
  }
  if (common == base.parts.size() && common == target.parts.size()) return ".";
  std::string rel;
  for (std::size_t i = common; i < base.parts.size(); ++i) {
    if (!rel.empty()) rel += '/';
    rel += "..";
  }
  for (std::size_t i = common; i < target.parts.size(); ++i) {
    if (!rel.empty()) rel += '/';
    rel += target.parts[i];
  }
  return rel.empty() ? "." : rel;
}

// ---- JSONC scanner ---------------------------------------------------------------------

// Replaces BOM, // and /* */ comments, and trailing commas outside strings with spaces,
// keeping exact byte length so offsets remain valid in `raw`.
bool strip_jsonc(std::string_view raw, std::string& clean) {
  clean.assign(raw);
  if (clean.size() >= 3 && static_cast<unsigned char>(clean[0]) == 0xEF &&
      static_cast<unsigned char>(clean[1]) == 0xBB &&
      static_cast<unsigned char>(clean[2]) == 0xBF) {
    clean[0] = clean[1] = clean[2] = ' ';
  }

  // Pass 1: comments
  for (std::size_t i = 0; i < clean.size();) {
    if (clean[i] == '"') {
      ++i;
      while (i < clean.size()) {
        if (clean[i] == '\\') {
          i += 2;
        } else if (clean[i] == '"') {
          ++i;
          break;
        } else {
          ++i;
        }
      }
    } else if (clean[i] == '/' && i + 1 < clean.size() && clean[i + 1] == '/') {
      while (i < clean.size() && clean[i] != '\n' && clean[i] != '\r') {
        clean[i++] = ' ';
      }
    } else if (clean[i] == '/' && i + 1 < clean.size() && clean[i + 1] == '*') {
      clean[i++] = ' ';
      clean[i++] = ' ';
      bool closed = false;
      while (i < clean.size()) {
        if (clean[i] == '*' && i + 1 < clean.size() && clean[i + 1] == '/') {
          clean[i++] = ' ';
          clean[i++] = ' ';
          closed = true;
          break;
        }
        if (clean[i] != '\n' && clean[i] != '\r') clean[i] = ' ';
        ++i;
      }
      if (!closed) return false;
    } else {
      ++i;
    }
  }

  // Pass 2: trailing commas
  for (std::size_t i = 0; i < clean.size();) {
    if (clean[i] == '"') {
      ++i;
      while (i < clean.size()) {
        if (clean[i] == '\\') {
          i += 2;
        } else if (clean[i] == '"') {
          ++i;
          break;
        } else {
          ++i;
        }
      }
    } else if (clean[i] == ',') {
      std::size_t j = i + 1;
      while (j < clean.size() && is_ascii_space(clean[j])) ++j;
      if (j < clean.size() && (clean[j] == ']' || clean[j] == '}')) {
        clean[i] = ' ';
      }
      ++i;
    } else {
      ++i;
    }
  }
  return true;
}

void skip_ws(std::string_view s, std::size_t& i) {
  while (i < s.size() && is_ascii_space(s[i])) ++i;
}

bool skip_string(std::string_view s, std::size_t& i) {
  if (i >= s.size() || s[i] != '"') return false;
  ++i;
  while (i < s.size()) {
    if (s[i] == '\\') {
      i += 2;
    } else if (s[i] == '"') {
      ++i;
      return true;
    } else {
      ++i;
    }
  }
  return false;
}

bool skip_value(std::string_view s, std::size_t& i) {
  skip_ws(s, i);
  if (i >= s.size()) return false;
  if (s[i] == '"') return skip_string(s, i);
  if (s[i] == '{' || s[i] == '[') {
    int depth = 0;
    while (i < s.size()) {
      if (s[i] == '"') {
        if (!skip_string(s, i)) return false;
      } else if (s[i] == '{' || s[i] == '[') {
        ++depth;
        ++i;
      } else if (s[i] == '}' || s[i] == ']') {
        --depth;
        ++i;
        if (depth == 0) return true;
      } else {
        ++i;
      }
    }
    return false;
  }
  while (i < s.size() && !is_ascii_space(s[i]) && s[i] != ',' && s[i] != '}' && s[i] != ']') {
    ++i;
  }
  return true;
}

struct FoldersSpan {
  std::size_t begin = 0;
  std::size_t end = 0;
};

std::optional<FoldersSpan> find_last_folders_span(std::string_view clean) {
  std::size_t i = 0;
  skip_ws(clean, i);
  if (i >= clean.size() || clean[i] != '{') return std::nullopt;
  ++i;
  std::optional<FoldersSpan> found;
  while (i < clean.size()) {
    skip_ws(clean, i);
    if (i >= clean.size() || clean[i] == '}') break;
    const std::size_t key_start = i;
    if (!skip_string(clean, i)) return std::nullopt;
    const std::string_view key_raw = clean.substr(key_start, i - key_start);
    const ordered_json key_json = ordered_json::parse(key_raw, nullptr, false);
    const bool is_folders = key_json.is_string() && key_json.get_ref<const std::string&>() == "folders";
    skip_ws(clean, i);
    if (i >= clean.size() || clean[i] != ':') return std::nullopt;
    ++i;
    skip_ws(clean, i);
    const std::size_t val_start = i;
    if (!skip_value(clean, i)) return std::nullopt;
    const std::size_t val_end = i;
    if (is_folders) found = FoldersSpan{val_start, val_end};
    skip_ws(clean, i);
    if (i < clean.size() && clean[i] == ',') ++i;
  }
  return found;
}

struct ParsedWorkspaceFile {
  std::string raw;
  ordered_json doc;
  FoldersSpan folders_span;
};

std::optional<ParsedWorkspaceFile> read_workspace_file(const fs::path& file, std::string& error) {
  error.clear();
  const std::string file_utf8 = path_to_utf8(file);
  const auto read_fail = [&](std::string_view detail) -> std::optional<ParsedWorkspaceFile> {
    error = "The workspace file cannot be read: " + file_utf8 + ". " + std::string(detail);
    return std::nullopt;
  };

  std::error_code ec;
  const fs::file_status st = fs::status(file, ec);
  if (st.type() == fs::file_type::not_found) {
    error = "The workspace file does not exist: " + file_utf8;
    return std::nullopt;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in.is_open()) return read_fail("It cannot be opened.");

  std::string raw;
  raw.resize(kMaxWorkspaceFileBytes + 1);
  in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
  const std::streamsize got = in.gcount();
  if (in.bad()) return read_fail("It cannot be opened.");
  raw.resize(static_cast<std::size_t>(got));
  if (raw.size() > kMaxWorkspaceFileBytes) return read_fail("It is larger than 1 MiB.");

  std::string clean;
  if (!strip_jsonc(raw, clean)) return read_fail("It is not valid JSON.");

  ordered_json doc = ordered_json::parse(clean, nullptr, false);
  if (!doc.is_object()) return read_fail("It is not valid JSON.");

  const auto folders_it = doc.find("folders");
  if (folders_it == doc.end() || !folders_it->is_array()) {
    return read_fail("It has no list of folders.");
  }

  const auto span = find_last_folders_span(clean);
  if (!span) return read_fail("It has no list of folders.");

  return ParsedWorkspaceFile{std::move(raw), std::move(doc), *span};
}

std::string format_folders_array(const ordered_json& arr, std::string_view eol) {
  const std::string dumped = arr.dump(1, '\t', false, ordered_json::error_handler_t::replace);
  std::string out;
  out.reserve(dumped.size() + 32);
  for (char ch : dumped) {
    if (ch == '\n') {
      out += eol;
      out += '\t';
    } else {
      out += ch;
    }
  }
  return out;
}

std::string clean_folder_name(std::string_view raw) {
  std::string s(raw);
  for (char& ch : s) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (u < 0x20 || u == 0x7f || std::string_view("/\\:*?<>|\"`").find(ch) != std::string_view::npos) {
      ch = '-';
    }
  }
  auto strip_ends = [](std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && is_ascii_space(text[begin])) ++begin;
    text.erase(0, begin);
    while (!text.empty() && (is_ascii_space(text.back()) || text.back() == '.')) {
      text.pop_back();
    }
  };
  strip_ends(s);
  if (s.size() > 64) {
    std::size_t end = 64;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end;
    s.resize(end);
    strip_ends(s);
  }
  if (s.empty() || s == "..") return "folder";
  return s;
}

std::string base_name_from_path(std::string_view path) {
  std::string s = forward_slashes(path);
  while (!s.empty() && s.back() == '/') s.pop_back();
  if (s.size() == 2 && is_ascii_letter(s[0]) && s[1] == ':') {
    return std::string(1, s[0]);
  }
  const std::size_t slash = s.rfind('/');
  if (slash != std::string::npos) return s.substr(slash + 1);
  return s;
}

void add_folder(Workspace& ws, const ordered_json& entry, const std::string& path, bool exists) {
  if (std::any_of(ws.folders.begin(), ws.folders.end(), [&](const WorkspaceFolder& existing) {
        return same_folder_path(existing.path, path);
      })) return;
  WorkspaceFolder folder;
  if (const auto name = entry.find("name"); name != entry.end() && name->is_string()) {
    folder.name = name->get<std::string>();
  }
  folder.path = path;
  folder.missing = !exists;
  ws.folders.push_back(std::move(folder));
}

bool check_folders(const Workspace& ws, const std::string& file, std::string& error) {
  if (ws.folders.size() > kMaxWorkspaceFolders) {
    error = "The workspace file cannot be read: " + file + ". It has more than 16 folders.";
    return false;
  }
  if (std::all_of(ws.folders.begin(), ws.folders.end(),
                  [](const WorkspaceFolder& folder) { return folder.missing; })) {
    error = "None of the folders of this workspace exist: " + file;
    return false;
  }
  return true;
}

// Before a file is written in it.
bool make_parent(const fs::path& file, std::string& error) {
  const fs::path parent = file.parent_path();
  if (parent.empty()) return true;
  std::error_code ec;
  fs::create_directories(parent, ec);
  if (fs::is_directory(parent, ec)) return true;
  error = "The workspace could not be saved: " + path_to_utf8(file) + ". cannot create folder";
  return false;
}

bool write_text(const fs::path& file, std::string_view text, std::string& error) {
  std::string detail;
  if (replace_file(file, text, detail)) return true;
  error = "The workspace could not be saved: " + path_to_utf8(file) + ". " + detail;
  return false;
}

std::string new_file_text(const std::vector<std::string>& folders, const fs::path& base_dir,
                          bool absolute_paths) {
  ordered_json arr = ordered_json::array();
  for (const std::string& folder : folders) {
    arr.push_back(ordered_json{{"path", format_entry_path(folder, base_dir, absolute_paths)}});
  }
  return "{\n\t\"folders\": " + format_folders_array(arr, "\n") + "\n}\n";
}

}  // namespace

bool is_workspace_file(std::string_view path) {
  if (path.size() < kWorkspaceExtension.size()) return false;
  return ascii_equal_ignoring_case(path.substr(path.size() - kWorkspaceExtension.size()),
                                   kWorkspaceExtension);
}

std::optional<Workspace> load_workspace(const std::filesystem::path& file, std::string& error) {
  auto parsed = read_workspace_file(file, error);
  if (!parsed) return std::nullopt;

  const std::string file_utf8 = path_to_utf8(file);
  std::error_code ec;
  fs::path canon_file = real_path(file, ec);
  if (ec) canon_file = fs::absolute(file, ec).lexically_normal();
  const fs::path base_dir = canon_file.parent_path();

  Workspace ws;
  ws.file = path_to_utf8(canon_file);
  ws.untitled = false;

  for (const ordered_json& entry : parsed->doc["folders"]) {
    if (!entry.is_object()) continue;
    const auto path_it = entry.find("path");
    if (path_it == entry.end() || !path_it->is_string()) continue;

    bool exists_dir = false;
    const fs::path resolved = resolve_against(base_dir, path_it->get_ref<const std::string&>());
    const std::string full_path = canonical_or_normal(resolved, &exists_dir);

    add_folder(ws, entry, full_path, exists_dir);
  }
  if (!check_folders(ws, file_utf8, error)) return std::nullopt;

  name_folders(ws.folders);
  return ws;
}

bool write_workspace_file(const std::filesystem::path& file,
                          const std::vector<std::string>& folders, bool absolute_paths,
                          bool overwrite, std::string& error) {
  error.clear();
  std::error_code ec;
  if (!overwrite && fs::exists(file, ec)) {
    error = "The workspace could not be saved: " + path_to_utf8(file) + ". the file already exists";
    return false;
  }
  if (!make_parent(file, error)) return false;
  const fs::path parent = file.parent_path();
  return write_text(file, new_file_text(folders, parent.empty() ? fs::current_path(ec) : parent, absolute_paths),
                    error);
}

std::string workspace_text(const std::vector<std::string>& folders) {
  return new_file_text(folders, {}, true);
}

bool write_workspace_text(const std::filesystem::path& file, std::string_view text, std::string& error) {
  error.clear();
  return make_parent(file, error) && write_text(file, text, error);
}

bool create_workspace(const std::filesystem::path& file, const std::vector<std::string>& folders,
                      bool absolute_paths, std::string& error) {
  return write_workspace_file(file, folders, absolute_paths, false, error);
}

bool change_workspace(const std::filesystem::path& file, const WorkspaceChange& change,
                      std::string& error) {
  return change_workspace_file(file, change, {}, error).has_value();
}

std::optional<Workspace> change_workspace_file(const std::filesystem::path& file,
                                               const WorkspaceChange& change,
                                               const std::vector<std::string>& keep, std::string& error) {
  auto parsed = read_workspace_file(file, error);
  if (!parsed) return std::nullopt;

  std::error_code ec;
  fs::path canon_source = real_path(file, ec);
  if (ec) canon_source = fs::absolute(file, ec).lexically_normal();
  const fs::path source_dir = canon_source.parent_path();

  const fs::path target_file = change.save_as.empty() ? file : change.save_as;
  const fs::path target_dir = target_file.parent_path();

  const std::string remove_norm =
      change.remove.empty() ? std::string{} : canonical_or_normal(path_from_utf8(change.remove));

  ordered_json updated_folders = ordered_json::array();
  Workspace result;
  for (const ordered_json& entry : parsed->doc["folders"]) {
    if (!entry.is_object() || !entry.contains("path") || !entry["path"].is_string()) {
      updated_folders.push_back(entry);
      continue;
    }
    bool exists_dir = false;
    const std::string resolved = canonical_or_normal(
        resolve_against(source_dir, entry["path"].get_ref<const std::string&>()), &exists_dir);
    if (!remove_norm.empty() && same_folder_path(resolved, remove_norm)) {
      continue;
    }
    add_folder(result, entry, resolved, exists_dir);
    ordered_json copy = entry;
    if (!change.save_as.empty()) {
      copy["path"] = format_entry_path(resolved, target_dir, change.absolute_paths);
    }
    updated_folders.push_back(std::move(copy));
  }

  if (!change.add.empty()) {
    updated_folders.push_back(
        ordered_json{{"path", format_entry_path(change.add, target_dir, change.absolute_paths)}});
    bool exists_dir = false;
    const std::string added = canonical_or_normal(path_from_utf8(change.add), &exists_dir);
    add_folder(result, updated_folders.back(), added, exists_dir);
  }

  const auto exists = [&](const std::string& path) {
    return std::any_of(result.folders.begin(), result.folders.end(), [&](const WorkspaceFolder& folder) {
      return !folder.missing && same_folder_path(folder.path, path);
    });
  };
  if (!change.remove.empty() && std::all_of(result.folders.begin(), result.folders.end(),
                                            [](const WorkspaceFolder& folder) { return folder.missing; })) {
    error = "A workspace needs at least one folder that exists";
    return std::nullopt;
  }
  if (!std::all_of(keep.begin(), keep.end(), exists)) {
    error = kWorkspaceChanged;
    return std::nullopt;
  }
  if (!check_folders(result, path_to_utf8(file), error)) return std::nullopt;
  name_folders(result.folders);

  const std::string_view eol =
      parsed->raw.find("\r\n") != std::string::npos ? std::string_view("\r\n") : std::string_view("\n");
  const std::string formatted = format_folders_array(updated_folders, eol);

  std::string updated;
  updated.reserve(parsed->raw.size() + formatted.size());
  updated.append(parsed->raw, 0, parsed->folders_span.begin);
  updated.append(formatted);
  updated.append(parsed->raw, parsed->folders_span.end, std::string::npos);

  if (!make_parent(target_file, error) || !write_text(target_file, updated, error)) return std::nullopt;
  fs::path written = real_path(target_file, ec);
  if (ec) written = fs::absolute(target_file, ec).lexically_normal();
  result.file = path_to_utf8(written);
  return result;
}

void name_folders(std::vector<WorkspaceFolder>& folders) {
  std::vector<std::string> used;
  used.reserve(folders.size());
  for (WorkspaceFolder& folder : folders) {
    const std::string raw =
        !trim(folder.name).empty() ? folder.name : base_name_from_path(folder.path);
    const std::string base = clean_folder_name(raw);
    std::string candidate = base;
    int suffix = 2;
    while (std::any_of(used.begin(), used.end(), [&](const std::string& existing) {
             return ascii_equal_ignoring_case(existing, candidate);
           })) {
      candidate = base + "-" + std::to_string(suffix++);
    }
    folder.name = candidate;
    used.push_back(candidate);
  }
}

std::optional<std::string> folder_path(const std::vector<WorkspaceFolder>& folders,
                                       std::string_view named) {
  const auto normal = normalize_path(named);
  if (!normal || normal->empty()) return std::nullopt;

  const std::size_t slash = normal->find('/');
  const std::string_view first =
      slash == std::string::npos ? std::string_view(*normal) : std::string_view(*normal).substr(0, slash);
  const std::string_view rest =
      slash == std::string::npos ? std::string_view{} : std::string_view(*normal).substr(slash + 1);

  for (const WorkspaceFolder& folder : folders) {
    if (!ascii_equal_ignoring_case(folder.name, first)) continue;
    std::string base = strip_trailing_slashes(forward_slashes(folder.path));
    if (rest.empty()) return base;
    if (base.ends_with('/')) return base + std::string(rest);
    return base + "/" + std::string(rest);
  }
  return std::nullopt;
}

std::string name_path(const std::vector<WorkspaceFolder>& folders, std::string_view file) {
  std::string s = forward_slashes(file);
  SplitAbs target = split_normalized(s);
  if (!target.absolute) {
    const auto resolved = folder_path(folders, s);
    if (!resolved) return s;
    s = *resolved;
    target = split_normalized(s);
    if (!target.absolute) return s;
  }

  const WorkspaceFolder* best = nullptr;
  std::size_t best_depth = 0;
  for (const WorkspaceFolder& folder : folders) {
    const SplitAbs root = split_normalized(folder.path);
    if (!root.absolute || !ascii_equal_ignoring_case(root.root, target.root)) continue;
    if (root.parts.size() > target.parts.size()) continue;
    bool match = true;
    for (std::size_t i = 0; i < root.parts.size(); ++i) {
      if (!same_part(root.parts[i], target.parts[i])) {
        match = false;
        break;
      }
    }
    if (!match) continue;
    const std::size_t depth = root.parts.size() + 1;
    if (depth > best_depth) {
      best_depth = depth;
      best = &folder;
    }
  }

  if (!best) return join_split(target);
  const std::size_t root_parts = best_depth - 1;
  std::string out = best->name;
  for (std::size_t i = root_parts; i < target.parts.size(); ++i) {
    out += '/';
    out += target.parts[i];
  }
  return out;
}

bool scopes_overlap(const std::vector<WorkspaceFolder>& folders, const std::vector<std::string>& a,
                    const std::vector<std::string>& b) {
  if (folders.empty()) return paths_overlap(a, b);
  if (a.empty() || b.empty()) return true;

  std::vector<std::string> abs_a;
  abs_a.reserve(a.size());
  for (const std::string& item : a) {
    const auto resolved = folder_path(folders, item);
    if (!resolved) return true;
    abs_a.push_back(*resolved);
  }
  std::vector<std::string> abs_b;
  abs_b.reserve(b.size());
  for (const std::string& item : b) {
    const auto resolved = folder_path(folders, item);
    if (!resolved) return true;
    abs_b.push_back(*resolved);
  }
  return paths_overlap(abs_a, abs_b);
}

std::string folders_title(const std::vector<WorkspaceFolder>& folders) {
  if (folders.empty()) return {};
  if (folders.size() == 1) return folders[0].name;
  if (folders.size() == 2) return folders[0].name + " + " + folders[1].name;
  return folders[0].name + " + " + std::to_string(folders.size() - 1) + " more";
}

}  // namespace nexus
