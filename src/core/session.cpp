#include <nexus/usage_store.h>
#include <nexus/session.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <set>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nexus/cli_runner.h>
#include <nexus/provider_order.h>
#include <nexus/engine.h>

#include "demo.h"
#include "lock_file.h"
#include "platform.h"
#include "replace_file.h"
#include "text_util.h"

namespace nexus {
namespace {

namespace fs = std::filesystem;

constexpr const char* kEventsFile = "events.jsonl";
constexpr const char* kSettingsLocked = "Settings could not be read: the file cannot be opened";

std::int64_t system_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// ---- Role text -------------------------------------------------------------------------

std::string without_front_matter(const std::string& text) {
  std::string_view rest = text;
  if (rest.starts_with("\xEF\xBB\xBF")) rest.remove_prefix(3);
  const std::string_view whole = rest;
  const auto next_line = [&] {
    const std::string_view line = rest.substr(0, rest.find('\n'));
    rest.remove_prefix(std::min(line.size() + 1, rest.size()));
    return trim(line);
  };
  if (next_line() != "---") return std::string(trim(whole));
  while (!rest.empty()) {
    if (next_line() == "---") return std::string(trim(rest));
  }
  return std::string(trim(whole));  // never closed, so it is not front matter
}

std::string developer_instructions(const std::string& toml) {
  constexpr std::string_view open = "developer_instructions = \"\"\"";
  const std::size_t found = toml.find(open);
  if (found == std::string::npos) return {};
  const std::size_t begin = found + open.size();
  const std::size_t end = toml.find("\"\"\"", begin);
  if (end == std::string::npos) return {};
  return std::string(trim(std::string_view(toml).substr(begin, end - begin)));
}

// `role` is one of plan_roles(), so it is safe in a path.
std::string role_text(const fs::path& home, std::string_view role) {
  if (home.empty()) return {};
  const std::string name(role);
  std::string text = without_front_matter(read_file(home / ".claude" / "agents" / (name + ".md")));
  if (text.empty()) {
    text = developer_instructions(read_file(home / ".codex" / "agents" / (name + ".toml")));
  }
  if (role.ends_with("-implementer")) {
    const std::string shared = without_front_matter(
        read_file(home / ".claude" / "skills" / "executor-implement" / "SKILL.md"));
    if (!text.empty() && !shared.empty()) text += "\n\n";
    text += shared;
  }
  return text;
}

// ---- Saved runs ------------------------------------------------------------------------

bool has_ended(TaskStatus status) {
  return status != TaskStatus::pending && status != TaskStatus::running &&
         status != TaskStatus::waiting;
}

std::string new_run_id(std::int64_t now_ms) {
  const std::chrono::sys_seconds time{
      std::chrono::floor<std::chrono::seconds>(std::chrono::milliseconds(now_ms))};
  std::random_device random;
  return std::format("{:%Y%m%d-%H%M%S}-{:04x}", time, random() & 0xFFFFu);
}

// Ids come from the app, but they end up in a path.
bool valid_run_id(const std::string& id) {
  return !id.empty() && std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
  });
}

// The start and the end of a file are enough for the list, and files can be large.
struct SavedRun {
  RunInfo info;
  std::string parent;
};

constexpr std::size_t kMaxChatRuns = 50;
constexpr std::string_view kEarlierUnavailable = "Earlier messages are not available";

bool ordinary_entry(const fs::path& path) {
  std::error_code error;
  const auto type = fs::symlink_status(path, error).type();
  return !is_link(path) && (type == fs::file_type::regular || type == fs::file_type::directory);
}

std::optional<SavedRun> read_run_info(const fs::path& folder) {
  if (!valid_run_id(path_to_utf8(folder.filename())) || !ordinary_entry(folder) ||
      !ordinary_entry(folder / kEventsFile)) return std::nullopt;
  std::ifstream in(folder / kEventsFile, std::ios::binary);
  std::optional<Event> start;
  for (std::string line; !start && std::getline(in, line);) {
    start = event_from_line(line);
    if (start && start->kind != EventKind::run_started) start.reset();
  }
  if (!start) return std::nullopt;
  RunInfo info;
  info.id = path_to_utf8(folder.filename());
  info.latest_prompt = info.prompt = first_line(start->text);
  info.workspace = start->ref;
  info.started_ms = start->time_ms;
  info.status = RunStatus::cancelled;  // unless its end is there
  info.folders = start->folders;

  constexpr std::streamoff tail = 512 * 1024;  // more than the longest summary, escaped
  in.clear();
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(std::max<std::streamoff>(size - tail, 0));
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  std::string_view last = trim(text);
  if (const std::size_t newline = last.rfind('\n'); newline != std::string_view::npos) {
    last.remove_prefix(newline + 1);
  }
  const std::optional<Event> end = event_from_line(last);
  if (end && end->kind == EventKind::run_finished && end->run_status) {
    info.status = *end->run_status;
  }
  return SavedRun{std::move(info), start->parent};
}

std::vector<SavedRun> read_history(const fs::path& runs) {
  std::vector<SavedRun> history;
  std::error_code error;
  for (fs::directory_iterator it(runs, error), end; !error && it != end; it.increment(error)) {
    if (std::optional<SavedRun> info = read_run_info(it->path())) {
      history.push_back(std::move(*info));
    }
  }
  std::sort(history.begin(), history.end(), [](const SavedRun& a, const SavedRun& b) {
    return a.info.started_ms != b.info.started_ms ? a.info.started_ms > b.info.started_ms : a.info.id > b.info.id;
  });
  return history;
}

std::string canonical_workspace(std::string_view text) {
  if (text.empty() || text.find('\0') != text.npos) return {};
  const fs::path path = path_from_utf8(text);
  std::error_code error;
  if (!path.is_absolute() || !fs::is_directory(path, error)) return {};
  const fs::path resolved = real_path(path, error);
  return error ? std::string() : path_to_utf8(resolved);
}

std::string normalize_path_key(std::string_view text) {
  std::string s = forward_slashes(text);
  while (s.size() > 1 && s.back() == '/') {
    if (s.size() == 3 && ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z')) &&
        s[1] == ':') {
      break;
    }
    s.pop_back();
  }
  return s;
}

bool same_path_text(std::string_view a, std::string_view b) {
  return !a.empty() && !b.empty() &&
         same_path_name(normalize_path_key(a), normalize_path_key(b));
}

std::string canonical_file_path(std::string_view text) {
  if (text.empty() || text.find('\0') != text.npos) return {};
  const fs::path path = path_from_utf8(text);
  std::error_code ec;
  if (fs::exists(path, ec)) {
    const fs::path canon = real_path(path, ec);
    if (!ec) return path_to_utf8(canon);
  }
  const fs::path norm = weakly_real_path(path, ec).lexically_normal();
  return ec ? path_to_utf8(fs::absolute(path, ec).lexically_normal()) : path_to_utf8(norm);
}

fs::path workspaces_dir(const HostEnv& host) { return data_dir(host) / "workspaces"; }

bool is_untitled_file(const HostEnv& host, std::string_view file) {
  if (file.empty() || host.local_app_data.empty()) return false;
  // `file` is canonical, as load_workspace gives it. Only the data folder is looked up, so that
  // this never waits for the drive of a workspace.
  const std::string parent = path_to_utf8(path_from_utf8(file).parent_path().lexically_normal());
  const std::string dir = path_to_utf8(workspaces_dir(host).lexically_normal());
  return same_path_text(parent, dir) || same_path_text(parent, canonical_file_path(dir));
}

void delete_untitled_if_owned(const HostEnv& host, std::string_view file) {
  if (file.empty() || !is_untitled_file(host, file)) return;
  std::error_code ec;
  fs::remove(path_from_utf8(file), ec);
}

fs::path new_untitled_path(const HostEnv& host, std::int64_t now_ms) {
  const fs::path dir = workspaces_dir(host);
  const std::string base = "untitled-" + std::to_string(now_ms);
  std::error_code ec;
  fs::path candidate = dir / (base + std::string(kWorkspaceExtension));
  if (!fs::exists(candidate, ec)) return candidate;
  for (int suffix = 2;; ++suffix) {
    candidate = dir / (base + "-" + std::to_string(suffix) + std::string(kWorkspaceExtension));
    if (!fs::exists(candidate, ec)) return candidate;
  }
}

Workspace plain_workspace(const std::string& folder) {
  if (folder.empty()) return {};
  Workspace ws;
  ws.folders.push_back(WorkspaceFolder{"", folder, false});
  name_folders(ws.folders);
  return ws;
}

std::string main_folder_of(const Workspace& ws) {
  for (const WorkspaceFolder& folder : ws.folders) {
    if (!folder.missing) return folder.path;
  }
  return {};
}

std::vector<WorkspaceFolder> existing_folders(const Workspace& ws) {
  std::vector<WorkspaceFolder> out;
  for (const WorkspaceFolder& folder : ws.folders) {
    if (!folder.missing) out.push_back(folder);
  }
  return out;
}

std::string missing_folders_error(const Workspace& ws) {
  std::vector<std::string> missing;
  for (const WorkspaceFolder& folder : ws.folders) {
    if (folder.missing) missing.push_back(folder.path);
  }
  if (missing.empty()) return {};
  if (missing.size() == 1) return "Folder not found: " + missing[0];
  return "Folder not found: " + missing[0] + " and " + std::to_string(missing.size() - 1) + " more";
}

}  // namespace

// ---- Prepared changes of the workspace ---------------------------------------------------

namespace {

constexpr const char* kOpenElsewhere = "This workspace is open in another office";

std::optional<PreparedWorkspaceChange> prepare_plain(WorkspaceChangeKind kind, std::string_view path,
                                                     std::string& error) {
  const std::string resolved = canonical_workspace(path);
  if (resolved.empty()) {
    error = "Choose a workspace folder";
    return std::nullopt;
  }
  PreparedWorkspaceChange prepared;
  prepared.kind = kind;
  prepared.workspace = plain_workspace(resolved);
  prepared.persist_entry = resolved;
  return prepared;
}

constexpr const char* kNeedsFolder = "A workspace needs at least one folder that exists";

// Of a workspace as it was written, without reading the file again.
PreparedWorkspaceChange prepare_written(WorkspaceChangeKind kind, Workspace written,
                                        const Workspace& current, bool untitled) {
  written.untitled = untitled;
  PreparedWorkspaceChange prepared;
  prepared.kind = kind;
  prepared.workspace = std::move(written);
  prepared.missing_error = missing_folders_error(prepared.workspace);
  prepared.expected_workspace = current;
  return prepared;
}

// What a new file with these folders would be loaded as. Fails if one of `keep` does not exist.
std::optional<Workspace> look_up_folders(const std::vector<std::string>& paths,
                                         const std::vector<std::string>& keep, std::string& error) {
  Workspace found;
  for (const std::string& path : paths) {
    const std::string resolved = canonical_workspace(path);
    found.folders.push_back({"", resolved.empty() ? path : resolved, resolved.empty()});
  }
  const bool lost = std::ranges::any_of(found.folders, [&](const WorkspaceFolder& folder) {
    return folder.missing && std::ranges::any_of(keep, [&](const std::string& path) {
      return same_path_text(path, folder.path);
    });
  });
  if (lost) error = kWorkspaceChanged;
  else if (std::ranges::all_of(found.folders, &WorkspaceFolder::missing)) error = kNeedsFolder;
  if (!error.empty()) return std::nullopt;
  name_folders(found.folders);
  return found;
}

std::optional<PreparedWorkspaceChange> prepare_add(const HostEnv& host, const Workspace& current,
                                                   const WorkspaceRequest& request, std::string& error) {
  auto plain = prepare_plain(WorkspaceChangeKind::add, request.path, error);
  if (!plain) return std::nullopt;
  plain->expected_workspace = current;
  if (current.folders.empty()) return plain;

  const std::string& resolved = plain->persist_entry;
  for (const WorkspaceFolder& existing : current.folders) {
    if (same_path_text(existing.path, resolved)) {
      error = "This folder is already in the workspace: " + existing.name;
      return std::nullopt;
    }
  }
  if (current.folders.size() >= kMaxWorkspaceFolders) {
    error = "A workspace can have at most 16 folders";
    return std::nullopt;
  }

  if (current.file.empty()) {
    const std::vector<std::string> paths{current.folders.front().path, resolved};
    auto found = look_up_folders(paths, request.keep, error);
    if (!found) return std::nullopt;
    const std::string text = workspace_text(paths);
    // From here on only Nexus's own folder is used, so that drop() does not wait for others.
    const auto write = [&] {
      const fs::path file = new_untitled_path(host, request.now_ms);
      if (write_workspace_text(file, text, error)) found->file = canonical_file_path(path_to_utf8(file));
      return found->file;
    };
    if (request.untitled) request.untitled->create(write);
    else write();
    if (found->file.empty()) {
      if (error.empty()) error = kWorkspaceChanged;   // dropped
      return std::nullopt;
    }
    auto prepared = prepare_written(WorkspaceChangeKind::add, std::move(*found), current, true);
    prepared.created_untitled = prepared.persist_entry = prepared.workspace.file;
    return prepared;
  }

  WorkspaceChange change;
  change.add = resolved;
  change.absolute_paths = current.untitled;
  auto written = change_workspace_file(path_from_utf8(current.file), change, request.keep, error);
  if (!written) return std::nullopt;
  return prepare_written(WorkspaceChangeKind::add, std::move(*written), current, current.untitled);
}

std::optional<PreparedWorkspaceChange> prepare_remove(const Workspace& current,
                                                      const WorkspaceRequest& request, std::string& error) {
  if (current.file.empty() && !current.folders.empty()) {
    error = kNeedsFolder;
    return std::nullopt;
  }
  std::vector<WorkspaceFolder> remaining = current.folders;
  if (std::erase_if(remaining, [&](const WorkspaceFolder& folder) {
        return same_path_text(folder.path, request.path);
      }) == 0) {
    error = "This folder is not in the workspace";
    return std::nullopt;
  }
  if (std::ranges::all_of(remaining, &WorkspaceFolder::missing)) {
    error = kNeedsFolder;
    return std::nullopt;
  }

  if (current.untitled && remaining.size() == 1) {
    // The folder may be gone since it was loaded, and the removed one may have unsaved files by now.
    if (canonical_workspace(remaining.front().path).empty()) error = kNeedsFolder;
    else if (std::ranges::any_of(request.keep, [&](const std::string& path) {
               return !same_path_text(path, remaining.front().path);
             })) error = kWorkspaceChanged;
    if (!error.empty()) return std::nullopt;
    PreparedWorkspaceChange prepared;
    prepared.kind = WorkspaceChangeKind::remove;
    prepared.workspace = plain_workspace(remaining.front().path);
    prepared.persist_entry = remaining.front().path;
    prepared.remove_untitled = current.file;   // still needed if this is not applied
    prepared.expected_workspace = current;
    return prepared;
  }

  WorkspaceChange change;
  change.remove = request.path;
  change.absolute_paths = current.untitled;
  auto written = change_workspace_file(path_from_utf8(current.file), change, request.keep, error);
  if (!written) return std::nullopt;
  return prepare_written(WorkspaceChangeKind::remove, std::move(*written), current, current.untitled);
}

std::optional<PreparedWorkspaceChange> prepare_save_as(const HostEnv& host, const Workspace& current,
                                                       const WorkspaceRequest& request, std::string& error) {
  if (current.folders.empty()) {
    error = "Choose a workspace folder";
    return std::nullopt;
  }
  std::string target = request.path;
  if (!is_workspace_file(target)) target += kWorkspaceExtension;
  const std::string canonical = canonical_file_path(target);
  if (same_path_text(current.file, canonical)) {
    PreparedWorkspaceChange prepared;
    prepared.kind = WorkspaceChangeKind::save_as;
    prepared.workspace = current;
    prepared.expected_workspace = current;
    prepared.no_op = true;
    return prepared;
  }
  if (std::ranges::any_of(request.open_elsewhere_files, [&](const std::string& open) {
        return same_path_text(open, canonical);
      })) {
    error = kOpenElsewhere;
    return std::nullopt;
  }

  const fs::path target_path = path_from_utf8(target);
  std::optional<Workspace> written;
  if (current.file.empty()) {
    const std::vector<std::string> paths{current.folders.front().path};
    written = look_up_folders(paths, request.keep, error);
    if (!written || !write_workspace_file(target_path, paths, false, true, error)) return std::nullopt;
    written->file = canonical_file_path(target);
  } else {
    WorkspaceChange change;
    change.save_as = target_path;
    written = change_workspace_file(path_from_utf8(current.file), change, request.keep, error);
    if (!written) return std::nullopt;
  }
  const bool untitled = is_untitled_file(host, written->file);
  auto prepared = prepare_written(WorkspaceChangeKind::save_as, std::move(*written), current, untitled);
  prepared.persist_entry = prepared.workspace.file;
  if (current.untitled) prepared.remove_untitled = current.file;
  return prepared;
}

}  // namespace

std::optional<PreparedWorkspaceChange> prepare_workspace_open(const HostEnv& host,
                                                              std::string_view path,
                                                              std::string& error, bool lock_file) {
  error.clear();
  if (!is_workspace_file(path)) return prepare_plain(WorkspaceChangeKind::open, path, error);

  fs::path file = path_from_utf8(path);
  std::shared_ptr<void> guard;
  if (lock_file) {
    std::error_code ec;
    if (fs::status(file, ec).type() == fs::file_type::not_found) {
      error = "The workspace file does not exist: " + std::string(path);
      return std::nullopt;
    }
    guard = lock_file_for_reading(fs::path(file), file);
    if (!guard) {
      error = "The workspace file cannot be read: " + std::string(path) + ". It cannot be opened.";
      return std::nullopt;
    }
  }
  auto loaded = load_workspace(file, error);
  if (!loaded) return std::nullopt;
  loaded->untitled = is_untitled_file(host, loaded->file);
  PreparedWorkspaceChange prepared;
  prepared.workspace = std::move(*loaded);
  prepared.missing_error = missing_folders_error(prepared.workspace);
  prepared.persist_entry = prepared.workspace.file;
  prepared.file_guard = std::move(guard);
  return prepared;
}

bool UntitledFile::create(const std::function<std::string()>& write) {
  const std::lock_guard lock(mutex_);
  if (dropped_) return false;
  path_ = write();
  return !path_.empty();
}

void UntitledFile::keep() {
  const std::lock_guard lock(mutex_);
  path_.clear();
}

void UntitledFile::drop() {
  const std::lock_guard lock(mutex_);
  dropped_ = true;
  std::error_code ignored;
  if (!path_.empty()) fs::remove(path_from_utf8(path_), ignored);
  path_.clear();
}

std::optional<PreparedWorkspaceChange> prepare_workspace_change(const HostEnv& host,
                                                                const Workspace& current,
                                                                const WorkspaceRequest& request,
                                                                std::string& error) {
  error.clear();
  switch (request.kind) {
    case WorkspaceChangeKind::add: return prepare_add(host, current, request, error);
    case WorkspaceChangeKind::remove: return prepare_remove(current, request, error);
    case WorkspaceChangeKind::save_as: return prepare_save_as(host, current, request, error);
    case WorkspaceChangeKind::open: break;
  }
  return prepare_workspace_open(host, request.path, error);
}

std::optional<PreparedWorkspaceChange> prepare_workspace_add(const HostEnv& host,
                                                             const Workspace& current,
                                                             std::string_view folder_path,
                                                             std::int64_t now_ms, std::string& error) {
  return prepare_workspace_change(host, current, {.kind = WorkspaceChangeKind::add,
                                                  .path = std::string(folder_path), .now_ms = now_ms}, error);
}

std::optional<PreparedWorkspaceChange> prepare_workspace_remove(const HostEnv& host,
                                                                const Workspace& current,
                                                                std::string_view folder_path,
                                                                std::string& error) {
  return prepare_workspace_change(host, current, {.kind = WorkspaceChangeKind::remove,
                                                  .path = std::string(folder_path)}, error);
}

std::optional<PreparedWorkspaceChange> prepare_workspace_save_as(
    const HostEnv& host, const Workspace& current, std::string_view file,
    const std::vector<std::string>& open_elsewhere_files, std::string& error) {
  return prepare_workspace_change(host, current, {.kind = WorkspaceChangeKind::save_as,
                                                  .path = std::string(file),
                                                  .open_elsewhere_files = open_elsewhere_files}, error);
}

void look_up_chat_folders(PreparedWorkspaceChange& prepared, const std::vector<std::string>& paths) {
  prepared.chat_folders.clear();
  // A chat whose main folder comes first among them goes on in the workspace that has it.
  if (paths.empty() || std::ranges::any_of(prepared.workspace.folders, [&](const WorkspaceFolder& folder) {
        return !folder.missing && same_path_text(folder.path, paths.front());
      })) return;
  for (const std::string& path : paths) prepared.chat_folders.emplace_back(path, canonical_workspace(path));
}

std::string canonical_workspace_file(std::string_view path) { return canonical_file_path(path); }

namespace {

std::vector<std::string> path_components(std::string_view text) {
  std::vector<std::string> parts;
  if (text.empty()) return parts;
  for (const fs::path& part : path_from_utf8(text)) {
    std::string utf8 = path_to_utf8(part);
    if (!utf8.empty()) parts.push_back(std::move(utf8));
  }
  return parts;
}

bool paths_overlap(std::string_view a, std::string_view b) {
  const auto left = path_components(a);
  const auto right = path_components(b);
  if (left.empty() || right.empty()) return false;
  const std::size_t count = std::min(left.size(), right.size());
  for (std::size_t i = 0; i < count; ++i) {
    if (!same_path_name(left[i], right[i])) return false;
  }
  return true;
}

// Index only readable runs. Parent ids never become paths during this walk.
struct Chat {
  RunInfo info;
  std::vector<std::string> ids;  // head first
  bool incomplete = false;
};

struct SessionState;

// For a run whose program ended before it did.
void close_run(RunState& run, std::int64_t time_ms) {
  const std::vector<AgentState> agents = run.agents;
  for (const AgentState& agent : agents) {
    Event event;
    event.time_ms = time_ms;
    event.agent = agent.id;
    if (agent.turn_active) {
      event.kind = EventKind::turn_finished;
      apply(run, event);
    }
    if (has_ended(agent.status)) continue;
    event.kind = EventKind::task_status;
    event.status = TaskStatus::cancelled;
    event.text = agent.summary;
    apply(run, event);
  }
  for (const SteeringEntry& entry : run.steering) {
    if (entry.state != SteeringState::queued && entry.state != SteeringState::delivered) continue;
    Event event;
    event.time_ms = time_ms;
    event.agent = "lead";
    event.ref = entry.id;
    event.kind = entry.state == SteeringState::queued ? EventKind::steering_dropped
                                                      : EventKind::steering_unacknowledged;
    event.text = entry.state == SteeringState::queued ? "Run interrupted" : "Lead did not acknowledge";
    apply(run, event);
  }
  Event end;
  end.time_ms = time_ms;
  end.kind = EventKind::run_finished;
  end.run_status = RunStatus::cancelled;
  apply(run, end);
}

std::optional<RunState> read_run(const fs::path& folder) {
  const auto id = path_to_utf8(folder.filename());
  if (!valid_run_id(id) || !ordinary_entry(folder) || !ordinary_entry(folder / kEventsFile))
    return std::nullopt;
  std::ifstream in(folder / kEventsFile, std::ios::binary);
  RunState run;
  bool started = false, finished = false;
  std::int64_t last_ms = 0;
  for (std::string line; std::getline(in, line);) {
    const std::optional<Event> event = event_from_line(line);
    if (!event) continue;
    apply(run, *event);
    started = started || event->kind == EventKind::run_started;
    finished = finished || event->kind == EventKind::run_finished;
    last_ms = event->time_ms;
  }
  if (!started || in.bad()) return std::nullopt;
  run.id = id;
  if (!finished) close_run(run, last_ms);
  for (auto& prompt : run.prompts) {
    if (prompt.state == PromptState::pending) prompt.state = PromptState::interrupted;
    if (prompt.state == PromptState::submitted) prompt.state = PromptState::uncertain;
    prompt.text.clear();
    prompt.cwd.clear();
    prompt.deadline_ms = 0;
  }
  run.viewing_history = true;
  return run;
}

// ---- Keys ------------------------------------------------------------------------------

// Every key of every provider, also one that loses against a variable of another scope.
std::vector<std::string> known_keys(const Config& config, const HostEnv& host) {
  std::vector<std::string> keys;
  for (const ProviderConfig& provider : config.providers) {
    const std::string& name = provider.api_key_env;
    if (name.empty()) continue;
    if (const auto secret = find_secret(host, name)) keys.push_back(secret->value);
    if (!host.registry) continue;
    for (const EnvScope scope : {EnvScope::user, EnvScope::machine}) {
      if (const auto value = host.registry(scope, name)) keys.push_back(*value);
    }
  }
  std::erase_if(keys, [](const std::string& key) { return key.empty(); });
  std::ranges::sort(keys);
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return keys;
}

std::string prefix_utf8(std::string text, std::size_t limit) {
  if (text.size() <= limit) return text;
  while (limit && (static_cast<unsigned char>(text[limit]) & 0xC0) == 0x80) --limit;
  text.resize(limit);
  return text;
}

std::string task_context(const RunState& run, const std::vector<std::string>& keys) {
  std::string text;
  const auto field = [&](const std::string& value) {
    return prefix_utf8(redact(value, keys), 8192);
  };
  for (const auto& agent : run.agents) {
    if (agent.id == "lead") continue;
    text += "Task " + field(agent.title) + " (" + std::string(to_string(agent.status)) +
            "): " + field(agent.summary) + "\n";
    if (text.size() > 48 * 1024) break;
  }
  return text;
}

std::string chat_context(const RunState& head,
                         const std::vector<std::shared_ptr<const RunState>>& earlier,
                         const std::vector<std::string>& keys) {
  const auto exchange = [&](const RunState& run) {
    return "User: " + prefix_utf8(redact(run.prompt, keys), 8192) +
           "\nAnswer (" + std::string(to_string(run.status)) + "): " +
           prefix_utf8(redact(run.summary, keys), 8192) + "\n" + task_context(run, keys);
  };
  constexpr std::size_t limit = 48 * 1024;
  std::vector<std::string> records;
  std::size_t size = 0;
  const auto add = [&](const RunState& run) {
    auto record = exchange(run);
    if (record.size() > limit - size && !records.empty()) return false;
    size += record.size();
    records.push_back(std::move(record));
    return true;
  };
  add(head);
  for (auto it = earlier.rbegin(); it != earlier.rend() && size < limit; ++it) {
    if (!add(**it)) break;
  }
  std::string header;
  while (records.size() < earlier.size() + 1) {
    header = "[" + std::to_string(earlier.size() + 1 - records.size()) +
             " earlier exchanges left out]\n";
    if (size + header.size() <= limit || records.size() == 1) break;
    size -= records.back().size();
    records.pop_back();
  }
  for (const auto& record : records) header += record;
  return prefix_utf8(std::move(header), limit);
}

struct HubState {
  bool initialized = false;
  bool demo = false;
  HostEnv host;
  std::function<std::int64_t()> now_ms;
  std::function<std::unique_ptr<TurnRunner>(const Config&, const HostEnv&)> make_runner_fn;

  Config config;
  std::string config_error;
  Scores scores;
  std::string scores_error;
  ProviderRefresh provider_refresh;
  std::vector<std::string> refresh_pending;
  std::int64_t refresh_started = 0;
  std::vector<ProviderStatus> providers;
  std::vector<AccountTelemetry> account;
  std::unique_ptr<TurnRunner> account_runner;
  struct AccountTimes {
    std::int64_t last_read = 0, last_failed = 0, last_passive = 0, requested = 0;
    std::int64_t short_reset_observed = 0, weekly_reset_observed = 0;
    std::int64_t short_loaded = 0, weekly_loaded = 0;
    std::string problem;
    bool failed = false;
  };
  std::map<std::string, AccountTimes> account_times;
  std::map<std::string, std::uint64_t> account_generation;
  bool usage_dirty = false;
  std::optional<std::int64_t> last_usage_save;
  std::uint64_t settings_generation = 0;
  std::uint64_t providers_generation = 0;
  std::vector<std::string> keys;  // grows only; older runs may still print older keys
  std::optional<std::vector<SavedRun>> history;
  std::vector<SessionState*> sessions;  // in creation order

  fs::path runs_folder() const { return data_dir(host) / "runs"; }

  void merge_keys() {
    if (demo) return;
    for (auto& key : known_keys(config, host)) {
      if (std::ranges::find(keys, key) == keys.end()) keys.push_back(std::move(key));
    }
  }

  void find_providers() {
    if (!demo) {
      providers = discover_providers(config, host);
    } else {
      providers.clear();
      for (const ProviderConfig& provider : config.providers) {
        ProviderStatus& status = providers.emplace_back();
        status.id = provider.id;
        status.label = provider.label;
        status.available = true;
      }
    }
    ++providers_generation;
  }

  std::unique_ptr<TurnRunner> make_runner() const {
    if (make_runner_fn) return make_runner_fn(config, host);
    return std::make_unique<CliTurnRunner>(config, host, AccountHttpGet{},
        [](const TurnRequest& turn, const NativeApprovalOperation*) {
          return turn.access == Access::write;
        });
  }

  void refresh_account(std::string_view only = {}) {
    if (!account_runner) return;
    for (const auto& provider : config.providers) {
      const auto meter = account_meter(provider);
      if (reads_usage(meter) && (only.empty() || only == provider.id)) {
        account_times[provider.id].requested = now_ms();
        account_runner->refresh_account(provider.id);
      }
    }
  }

  void reset_account_runner(bool read_usage = true) {
    if (demo) return;
    ++settings_generation;
    merge_keys();
    account_runner = make_runner();
    if (read_usage) refresh_account();
  }

  std::string next_lead() const {
    if (demo || !config.winner_leads || scores.rounds.empty()) return config.lead;
    return score_leader(scores, config, scores.lead);
  }

  void count_run(const RunState& run, const std::string& id) {
    auto points = round_points(run);
    if (!points) return;
    auto combined = load_scores(host, scores_error);
    for (const auto& round : scores.rounds) add_round(combined, round, config, next_lead());
    if (!add_round(combined, {id, run.finished_ms, std::move(*points)}, config, next_lead())) return;
    scores = std::move(combined);
    save_scores(host, scores, scores_error);
  }

  void finish_refresh(const std::vector<AccountTelemetry>& items) {
    if (!provider_refresh.running) return;
    for (const auto& item : items) {
      if ((!item.read_ms && !item.probe_failed) ||
          (item.read_ms && item.read_ms < refresh_started)) continue;
      if (std::erase(refresh_pending, item.provider) && item.probe_failed)
        provider_refresh.failed.push_back(item.provider);
    }
    const auto now = now_ms();
    if (now - refresh_started >= 60'000) {
      provider_refresh.failed.insert(provider_refresh.failed.end(),
                                     refresh_pending.begin(), refresh_pending.end());
      refresh_pending.clear();
    }
    if (refresh_pending.empty()) {
      provider_refresh.running = false;
      provider_refresh.finished_ms = now;
    }
  }

  void save_usage(bool force = false) {
    if (demo || !usage_dirty) return;
    const auto now = now_ms();
    if (!force && last_usage_save && now - *last_usage_save < 5000) return;
    last_usage_save = now;
    if (save_account_usage(host, config, account)) usage_dirty = false;
  }

  void merge_account(std::vector<AccountTelemetry> items) {
    const auto now = now_ms();
    for (auto& incoming : items) {
      if (!incoming.read_ms && (incoming.full_snapshot || incoming.probe_failed))
        incoming.read_ms = now;
    }
    for (const auto& provider : config.providers) {
      if (!provider.enabled && !make_runner_fn) continue;
      std::vector<AccountTelemetry*> updates;
      for (auto& incoming : items) {
        if (incoming.provider == provider.id) updates.push_back(&incoming);
      }
      if (updates.empty()) continue;
      auto found = std::ranges::find(account, provider.id, &AccountTelemetry::provider);
      auto& known = found == account.end() ? account.emplace_back() : *found;
      known.provider = provider.id;
      auto& times = account_times[provider.id];
      const auto merge_slot = [&](auto AccountTelemetry::* slot, auto AccountTelemetry::* facts,
                                  std::int64_t& reset_observed, std::int64_t& loaded) {
        auto& current = known.*slot;
        const auto old = current;
        auto& histories = known.*facts;
        for (const auto* update : updates) {
          const auto& reported = update->*facts;
          histories.reset_lost_ms = std::max(histories.reset_lost_ms, reported.reset_lost_ms);
          histories.answered_ms = std::max(histories.answered_ms, reported.answered_ms);
          histories.cleared_ms = std::max(histories.cleared_ms, reported.cleared_ms);
          if (update->full_snapshot && !update->probe_failed) {
            histories.answered_ms = std::max(histories.answered_ms, update->read_ms);
            if (!(update->*slot)) histories.cleared_ms = std::max(histories.cleared_ms, update->read_ms);
          }
        }
        if (current && current->observed_ms <= histories.cleared_ms) current.reset();
        if (current && reset_observed <= histories.cleared_ms) current->resets_ms.reset();
        auto ordered = updates;
        std::stable_sort(ordered.begin(), ordered.end(), [&](const auto* a, const auto* b) {
          const auto order = [&](const auto* item) {
            const auto& value = item->*slot;
            return std::pair{value ? value->observed_ms : std::int64_t{}, item->read_ms != 0};
          };
          return order(a) < order(b);
        });
        for (const auto* item : ordered) {
          const auto& value = item->*slot;
          if (!value || value->observed_ms <= histories.cleared_ms) continue;
          if (!item->read_ms && value->used_percent)
            times.last_passive = std::max(times.last_passive, value->observed_ms);
          if (!supersedes(*value, current)) continue;
          if (item->full_snapshot && !item->probe_failed) current = value;
          else if (!merge_partial(current, *value))
            histories.reset_lost_ms = std::max(histories.reset_lost_ms, value->observed_ms);
          if (value->resets_ms || !current->resets_ms) reset_observed = value->observed_ms;
          if (value->observed_ms >= loaded) loaded = 0;
        }
        if (old.has_value() != current.has_value() ||
            (old && current && (old->id != current->id || old->used_percent != current->used_percent ||
              old->resets_ms != current->resets_ms || old->observed_ms != current->observed_ms))) {
          const auto meter = account_meter(provider);
          usage_dirty |= meter != AccountMeter::none && meter != AccountMeter::deepseek_balance;
        }
      };
      merge_slot(&AccountTelemetry::short_window, &AccountTelemetry::short_times,
                 times.short_reset_observed, times.short_loaded);
      merge_slot(&AccountTelemetry::weekly_window, &AccountTelemetry::weekly_times,
                 times.weekly_reset_observed, times.weekly_loaded);
      for (const auto* item : updates) {
        known.balance_cleared_ms = std::max(known.balance_cleared_ms, item->balance_cleared_ms);
        if (item->full_snapshot && !item->probe_failed && !item->balance_observed_ms)
          known.balance_cleared_ms = std::max(known.balance_cleared_ms, item->read_ms);
        if (item->probe_failed) times.last_failed = std::max(times.last_failed, item->read_ms);
        if (item->read_ms > times.last_read) {
          times.last_read = item->read_ms;
          times.problem = redact(item->problem, keys);
          times.failed = item->probe_failed;
        }
      }
      if (known.balance_observed_ms <= known.balance_cleared_ms) {
        known.balance_observed_ms = 0;
        known.balance_available.reset();
        known.balances.clear();
        known.note.clear();
      }
      for (auto* item : updates) {
        if (item->balance_observed_ms <= known.balance_cleared_ms ||
            item->balance_observed_ms < known.balance_observed_ms) continue;
        known.balance_observed_ms = item->balance_observed_ms;
        known.balance_available = item->balance_available;
        known.balances = std::move(item->balances);
        known.note = redact(std::move(item->note), keys);
      }
      known.problem = times.last_passive > times.last_read ? std::string() : times.problem;
      known.probe_failed = times.failed && times.last_passive <= times.last_read;
      known.read_ms = times.last_read;
    }
  }

  void init(const SessionOptions& options) {
    if (initialized) return;
    initialized = true;
    demo = options.demo;
    host = options.host;
    now_ms = options.now_ms ? options.now_ms : system_now_ms;
    make_runner_fn = options.make_runner;
    bool migrated = false;
    config = demo ? Config::defaults() : load_config(host, config_error, &migrated);
    if (migrated && config_error.empty()) {
      std::string detail;
      if (!nexus::save_config(host, config, detail)) config_error = std::move(detail);
    }
    if (!demo) {
      merge_keys();
      scores = load_scores(host, scores_error);
      account = load_account_usage(host, config, now_ms());
      for (const auto& item : account) {
        auto& times = account_times[item.provider];
        if (item.short_window) times.short_reset_observed = times.short_loaded = item.short_window->observed_ms;
        if (item.weekly_window) times.weekly_reset_observed = times.weekly_loaded = item.weekly_window->observed_ms;
      }
    }
    find_providers();
    reset_account_runner();
  }

  void poll_account(SessionState* caller);
  int active_provider_count(std::string_view provider) const;
  std::vector<SavedRun>& saved_runs();
  std::set<std::string> ids_open_elsewhere(const SessionState* self) const;
  std::vector<Chat> chats(const SessionState* self);
};

struct SessionState {
  std::shared_ptr<SessionHub> hub_owner;
  HubState* shared_hub = nullptr;
  Workspace selected, running;
  std::string workspace, workspace_error, run_workspace;
  std::string cached_target_workspace;
  std::vector<WorkspaceFolder> cached_target_folders;
  using KnownFolders = std::vector<std::pair<std::string, std::string>>;  // path, canonical path
  struct PendingChatLookup {
    std::uint64_t generation = 0;
    std::future<KnownFolders> future;
  };
  mutable KnownFolders chat_folders;
  std::uint64_t chat_lookup_generation = 0;
  PendingChatLookup chat_look_up;   // by a worker, which may outlive the session
  std::map<std::string, int> active_providers;
  std::uint64_t runner_generation = 0;
  std::uint64_t providers_generation = 0;
  RunState run;
  std::map<std::uint64_t, std::map<std::string, std::string>> delta_tails;

  std::unique_ptr<TurnRunner> runner;  // outlives the engine
  std::unique_ptr<Engine> engine;
  Continuation next;
  std::vector<std::shared_ptr<const RunState>> earlier;
  bool demo_started = false, incomplete_chat = false;

  std::ofstream file;
  bool saving = false;
  std::optional<SavedRun> live;  // the current run, if it has a file

  HubState& hub() { return *shared_hub; }
  const HubState& hub() const { return *shared_hub; }

  bool busy() const { return engine && engine->active(); }

  void sync_workspace_strings() {
    workspace = main_folder_of(selected);
  }

  // `file` is canonical. Compares texts only.
  bool open_elsewhere(std::string_view file) const {
    return std::ranges::any_of(hub().sessions, [&](const SessionState* other) {
      return other != this && same_path_text(other->selected.file, file);
    });
  }

  // The canonical folder, empty if missing, or nullopt if unverified (only when !may_probe).
  std::optional<std::string> chat_folder(const std::string& path, bool may_probe = true) const {
    const auto known = std::ranges::find_if(chat_folders, [&](const auto& entry) {
      return same_path_text(entry.first, path);
    });
    if (known != chat_folders.end()) return known->second;
    if (!may_probe) return std::nullopt;
    return chat_folders.emplace_back(path, canonical_workspace(path)).second;
  }

  struct ResolvedTarget {
    Continuation continuation;
    std::string target_workspace;
    std::vector<WorkspaceFolder> target_folders;
    std::string workspace_file;
    Workspace running_workspace;
  };

  ResolvedTarget resolve_target(std::string_view preferred = {}, bool fresh = false,
                                bool may_probe = true) const {
    ResolvedTarget out;
    const auto* lead = run.agent("lead");
    if (hub().demo || !lead) {
      const Workspace& ws = busy() ? running : selected;
      out.target_workspace = busy() ? run_workspace : workspace;
      out.target_folders = existing_folders(ws);
      out.workspace_file = ws.file;
      return out;
    }
    if (busy()) {
      out.target_workspace = run_workspace;
      out.target_folders = existing_folders(running);
      out.workspace_file = running.file;
      return out;
    }

    auto& result = out.continuation;
    result.title = first_line(earlier.empty() ? run.prompt : earlier.front()->prompt);

    const auto sel_existing = existing_folders(selected);
    const auto main_selected = std::ranges::find_if(sel_existing, [&](const WorkspaceFolder& f) {
      return same_path_text(f.path, run.workspace);
    });
    std::optional<std::string> run_main_canon;
    bool main_in_selected = false;
    if (main_selected != sel_existing.end()) {
      run_main_canon = main_selected->path;
      main_in_selected = true;
    } else {
      run_main_canon = chat_folder(run.workspace, may_probe);
      main_in_selected =
          run_main_canon && !run_main_canon->empty() &&
          std::ranges::any_of(sel_existing, [&](const WorkspaceFolder& f) {
            return same_path_text(f.path, *run_main_canon);
          });
    }

    bool force_replay = false;
    std::string prefix_reason;

    if (main_in_selected) {
      // Rule 1: main folder of the chat is in the selected workspace and exists.
      out.target_folders = sel_existing;
      result.workspace = *run_main_canon;
      out.target_workspace = sel_existing.size() == 1 ? run.workspace : *run_main_canon;
      out.workspace_file = selected.file;
      out.running_workspace = selected;
      if (sel_existing.size() >= 2) result.folders = sel_existing;
    } else if (!run.workspace_file.empty() && !selected.file.empty() &&
               same_path_text(run.workspace_file, selected.file)) {
      // Rule 2: same workspace file, but the chat's main folder was removed.
      if (sel_existing.empty()) {
        result.reason = "The folder of this chat does not exist: " + run.workspace;
        out.target_workspace = run.workspace;
        return out;
      }
      out.target_folders = sel_existing;
      result.workspace = sel_existing.front().path;
      out.target_workspace = result.workspace;
      out.workspace_file = selected.file;
      out.running_workspace = selected;
      if (sel_existing.size() >= 2) result.folders = sel_existing;
      force_replay = true;
    } else {
      // Rule 3: recorded folders of the chat.
      if (!run_main_canon) run_main_canon = chat_folder(run.workspace, may_probe);
      if (!run_main_canon) {
        result.reason = "Checking chat folders...";
        out.target_workspace = run.workspace;
        return out;
      }
      if (run_main_canon->empty()) {
        result.reason = "The folder of this chat does not exist: " + run.workspace;
        out.target_workspace = run.workspace;
        return out;
      }
      result.workspace = *run_main_canon;
      out.target_workspace = run.workspace;
      out.workspace_file = run.workspace_file;
      out.running_workspace.file = run.workspace_file;
      out.running_workspace.untitled = is_untitled_file(hub().host, run.workspace_file);
      if (run.folders.empty()) {
        out.target_folders = plain_workspace(*run_main_canon).folders;
        out.running_workspace.folders = out.target_folders;
      } else {
        for (const WorkspaceFolder& folder : run.folders) {
          const auto resolved = chat_folder(folder.path, may_probe);
          if (!resolved) continue;  // unverified: omit without missing-folder reason yet
          if (!resolved->empty()) {
            out.target_folders.push_back(folder);
            out.running_workspace.folders.push_back(folder);
          } else {
            WorkspaceFolder missing = folder;
            missing.missing = true;
            out.running_workspace.folders.push_back(std::move(missing));
            if (!prefix_reason.empty()) prefix_reason += " ";
            prefix_reason += "Folder not found, agents cannot use it: " + folder.path;
          }
        }
        if (out.target_folders.size() >= 2) result.folders = out.target_folders;
      }
    }

    const auto* own = available(lead->provider);
    if (!force_replay && own && !lead->session.empty() && !fresh) {
      result.mode = ContinueMode::resume;
      result.provider = own->id;
      result.reason = prefix_reason;
      return out;
    }
    const auto* fallback = (force_replay || fresh) && own ? own : replay_provider(preferred, lead->provider);
    if (!fallback) {
      const auto unavailable = no_lead_text(hub().providers, {});
      result.reason = prefix_reason.empty() ? unavailable : prefix_reason + " " + unavailable;
      return out;
    }
    result.mode = ContinueMode::replay;
    result.provider = fallback->id;
    std::string mode_reason;
    if (force_replay) {
      mode_reason =
          "The main folder of this chat is no longer in the workspace. The earlier messages are "
          "sent as text.";
    } else if (!own && !lead->session.empty()) {
      mode_reason = provider_label(lead->provider) + " is not available. " +
                    provider_label(fallback->id) + " gets the earlier messages as text.";
    } else if (lead->session.empty()) {
      mode_reason = "The provider session was not saved. The earlier messages are sent as text.";
    } else {
      mode_reason = "The provider starts again and gets the earlier messages as text.";
    }
    result.reason = prefix_reason.empty() ? mode_reason : (prefix_reason + " " + mode_reason);
    return out;
  }

  std::vector<std::string> chat_folder_paths() const {
    std::vector<std::string> paths;
    if (hub().demo || !run.agent("lead")) return paths;
    paths.push_back(run.workspace);         // the main folder first
    for (const WorkspaceFolder& folder : run.folders) {
      if (!same_path_text(folder.path, run.workspace)) paths.push_back(folder.path);
    }
    return paths;
  }

  // `known`: folders that need no look-up. Any other is looked up when `may_probe`, else unverified.
  void refresh_continuation(KnownFolders known = {}, bool may_probe = true) {
    ++chat_lookup_generation;
    chat_look_up = {};
    chat_folders = std::move(known);
    auto resolved = resolve_target({}, false, may_probe);
    next = std::move(resolved.continuation);
    cached_target_workspace = std::move(resolved.target_workspace);
    cached_target_folders = std::move(resolved.target_folders);
    providers_generation = hub().providers_generation;
  }

  const ProviderStatus* available(std::string_view id) const {
    const auto& providers = hub().providers;
    const auto entry = std::ranges::find(providers, id, &ProviderStatus::id);
    return entry != providers.end() && entry->available ? &*entry : nullptr;
  }

  const ProviderStatus* replay_provider(std::string_view preferred, std::string_view previous) const {
    if (const auto* provider = available(preferred)) return provider;
    if (const auto* provider = available(previous)) return provider;
    const auto candidates = fallback_providers(hub().providers, {}, previous, true);
    return candidates.empty() ? nullptr : available(candidates.front());
  }

  std::string provider_label(std::string_view id) const {
    const auto& providers = hub().providers;
    const auto entry = std::ranges::find(providers, id, &ProviderStatus::id);
    if (entry != providers.end() && !entry->label.empty()) return entry->label;
    const auto defaults = Config::defaults();
    const auto row = std::ranges::find(defaults.providers, id, &ProviderConfig::id);
    return row == defaults.providers.end() ? std::string(id) : row->label;
  }

  Continuation get_continuation(std::string_view preferred = {}, bool fresh = false) const {
    return resolve_target(preferred, fresh).continuation;
  }

  SavedRun live_info() const {
    SavedRun saved = *live;
    auto& info = saved.info;
    info.latest_prompt = info.prompt = first_line(run.prompt);
    info.workspace = run.workspace;
    info.started_ms = run.started_ms;
    info.status = run.status;
    info.folders = run.folders;
    saved.parent = run.parent;
    return saved;
  }

  // A folder for the run that has just started. Without one the run goes on unsaved.
  void open_file() {
    hub().saved_runs();  // read before the new run is among them
    live.reset();
    file = std::ofstream();
    const std::int64_t now = hub().now_ms();
    std::error_code error;
    make_private_folder(data_dir(hub().host));
    make_private_folder(hub().runs_folder());
    for (int attempt = 0; attempt < 10 && !live; ++attempt) {
      const std::string id = new_run_id(now);
      const fs::path folder = hub().runs_folder() / id;
      if (!fs::create_directory(folder, error)) continue;  // taken, or not possible
      file.open(folder / kEventsFile, std::ios::binary);
      live.emplace().info.id = id;
    }
    saving = true;  // a file that did not open fails at the first event
  }

  void save(const std::vector<Event>& events) {
    if (!saving || events.empty()) return;
    for (const Event& event : events) file << to_line(event) << '\n';
    file.flush();
    if (file.is_open() && file.good()) return;
    saving = false;
    Event notice;
    notice.kind = EventKind::notice;
    notice.time_ms = hub().now_ms();
    notice.text = "This run is not saved: cannot write in " + path_to_utf8(hub().runs_folder());
    apply(run, notice);
  }

  // Redact decoded values, including secrets split across streamed deltas.
  void hide_keys(Event& event) {
    const auto& keys = hub().keys;
    const auto clean_model = [&](ModelInfo& model) {
      for (auto* value : {&model.model, &model.effort}) {
        auto safe = redact(std::move(*value), keys);
        *value = cut_text(std::string(first_line(safe)), 128);
      }
    };
    if (event.model) clean_model(*event.model);
    for (auto& [id, model] : event.models) clean_model(model);
    if (keys.empty()) return;
    const auto clean = [&](std::string& value) { value = redact(std::move(value), keys); };
    if (event.kind == EventKind::text_delta) {
      auto& tail = delta_tails[event.turn][event.ref];
      tail += event.text;
      clean(tail);
      std::size_t hold = 0;
      for (const auto& key : keys) {
        const auto candidate = std::string_view(key);
        for (auto size = std::min(tail.size(), candidate.size() - 1); size > hold; --size) {
          if (tail.ends_with(candidate.substr(0, size))) {
            hold = size;
            break;
          }
        }
      }
      event.text = tail.substr(0, tail.size() - hold);
      tail.erase(0, tail.size() - hold);
    } else {
      if (event.kind == EventKind::text) {
        if (auto turn = delta_tails.find(event.turn); turn != delta_tails.end()) {
          turn->second.erase(event.ref);
        }
      }
      if (event.kind == EventKind::turn_finished) delta_tails.erase(event.turn);
      clean(event.text);
    }
    if (event.kind == EventKind::session || event.kind == EventKind::tool_started ||
        event.kind == EventKind::tool_finished || event.kind == EventKind::text ||
        event.kind == EventKind::text_delta) clean(event.ref);
    if (event.prompt) {
      clean(event.prompt->text);
      clean(event.prompt->cwd);
    }
    if (event.message) clean(event.message->body);
    if (event.plan) {
      clean(event.plan->reply);
      for (auto& task : event.plan->tasks) {
        clean(task.title);
        clean(task.instructions);
        for (auto& path : task.paths) clean(path);
      }
    }
    if (event.report) {
      clean(event.report->summary);
      clean(event.report->report);
      for (auto& path : event.report->files_changed) clean(path);
      for (auto& message : event.report->messages) clean(message.body);
      for (auto& finding : event.report->findings) clean(finding.body);
    }
  }

  // Moves everything new from the engine into the state and the file.
  void pull() {
    if (!busy()) return;
    std::vector<Event> events = engine->pump();
    std::set<std::string> completed;
    for (Event& event : events) {
      if (event.kind == EventKind::turn_started) ++active_providers[event.provider];
      if (event.kind == EventKind::turn_finished) {
        auto& count = active_providers[event.provider];
        if (count > 0) --count;
        completed.insert(event.provider);
      }
      hide_keys(event);
      apply(run, event);
      if (event.kind == EventKind::run_started) {
        if (live) run.id = live->info.id;
        if (incomplete_chat) run.notices.emplace_back(kEarlierUnavailable);
      }
    }
    for (const auto& provider : completed) {
      if (hub().active_provider_count(provider) == 0) hub().refresh_account(provider);
    }
    save(events);
    if (busy()) return;
    if (live && !hub().demo) hub().count_run(run, live->info.id);

    file = std::ofstream();
    if (live && saving) {
      auto finished = live_info();
      auto& runs = hub().saved_runs();
      std::erase_if(runs, [&](const SavedRun& item) { return item.info.id == finished.info.id; });
      runs.insert(runs.begin(), std::move(finished));
    } else if (live) {
      hub().history.reset();
    }
    live.reset();
    saving = false;
    running = Workspace{};
    run_workspace.clear();
    sync_workspace_strings();
    refresh_continuation();
  }

  bool submit(const SubmitRequest& request, std::string& error) {
    const auto refuse = [&](std::string reason) {
      error = std::move(reason);
      return false;
    };
    if (busy()) return refuse("A run is already active");
    auto& shared = hub();
    shared.merge_keys();
    RunRequest start;
    start.prompt = shared.keys.empty() ? request.prompt : redact(request.prompt, shared.keys);
    if (trim(start.prompt).empty()) return refuse("The prompt is empty");
    shared.find_providers();

    Workspace run_ws;
    std::string folder;
    std::vector<WorkspaceFolder> run_folders;
    std::string run_ws_file;
    bool explicit_folder = false;

    start.lead_provider = request.lead.empty() ? shared.next_lead() : request.lead;
    if (shared.demo) {
      run_ws = selected;
      folder = workspace;
      const auto ex = existing_folders(selected);
      if (ex.size() >= 2) run_folders = ex;
    } else if (request.continue_conversation) {
      refresh_continuation();
      const auto resolved = resolve_target(request.lead, request.fresh_session);
      const auto& target = resolved.continuation;
      if (target.mode == ContinueMode::none) {
        std::string reason = "This conversation cannot be continued";
        if (!target.reason.empty()) reason += ": " + target.reason;
        return refuse(std::move(reason));
      }
      const auto& lead = *run.agent("lead");
      folder = target.workspace;
      run_folders = target.folders;
      run_ws_file = resolved.workspace_file;
      run_ws = resolved.running_workspace;
      start.lead_provider = target.provider;
      start.parent = run.id;
      start.context = chat_context(run, earlier, shared.keys);
      if (target.mode == ContinueMode::replay) start.replay_notice = target.reason;
      else start.lead_session = lead.session;
      if (run.status != RunStatus::done) {
        start.resume_note = prefix_utf8("The previous run ended as " +
            std::string(to_string(run.status)) + ".\n" + task_context(run, shared.keys), 16 * 1024);
      }
    } else if (!request.workspace.empty()) {
      folder = request.workspace;
      explicit_folder = true;
    } else {
      run_ws = selected;
      folder = workspace;
      const auto ex = existing_folders(selected);
      if (ex.size() >= 2) run_folders = ex;
      run_ws_file = selected.file;
    }

    for (const auto& provider : shared.config.providers) {
      if (!provider.enabled) continue;
      start.models.emplace(provider.id, shared.demo ? ModelInfo{"demo-" + provider.id, "medium"} :
          ModelInfo{redact(provider.model, shared.keys), redact(provider.effort, shared.keys)});
    }
    if (!shared.demo) {
      folder = canonical_workspace(folder);
      if (folder.empty()) return refuse("Choose a workspace folder");
      if (explicit_folder) run_ws = plain_workspace(folder);
      std::vector<WorkspaceFolder> own_roots =
          run_folders.empty() ? std::vector<WorkspaceFolder>{WorkspaceFolder{"", folder, false}}
                              : run_folders;
      for (const SessionState* other : shared.sessions) {
        if (other == this || !other->busy()) continue;
        std::vector<WorkspaceFolder> their_roots = existing_folders(other->running);
        if (their_roots.empty() && !other->run_workspace.empty()) {
          their_roots.push_back(WorkspaceFolder{"", other->run_workspace, false});
        }
        for (const WorkspaceFolder& own_f : own_roots) {
          for (const WorkspaceFolder& their_f : their_roots) {
            if (!paths_overlap(their_f.path, own_f.path)) continue;
            if (own_roots.size() == 1) {
              return refuse("Another office is running agents in " + their_f.path +
                            ". Wait until that run ends, or choose another folder.");
            }
            return refuse("Another office is running agents in " + their_f.path +
                          ", which overlaps the folder " + own_f.name +
                          " of this workspace. Wait until that run ends, or remove that folder "
                          "from the workspace.");
          }
        }
      }
    }
    start.workspace = path_from_utf8(folder);
    start.folders = run_folders;
    start.workspace_file = run_ws_file;

    engine.reset();
    if (!runner || runner_generation != shared.settings_generation) {
      runner = shared.demo ? std::make_unique<ScriptedRunner>(demo_script, shared.now_ms)
                           : shared.make_runner();
      runner_generation = shared.settings_generation;
    }
    EngineDeps deps;
    deps.now_ms = shared.now_ms;
    deps.runner = runner.get();
    if (!shared.demo) {
      deps.role_text = [this](std::string_view role) { return role_text(hub().host.home, role); };
      deps.redact = [this](std::string_view text) { return redact(std::string(text), hub().keys); };
    }
    engine = std::make_unique<Engine>(std::move(deps));
    if (!engine->start(start, shared.providers, shared.config.limits, error)) return false;

    if (request.continue_conversation && !shared.demo) {
      earlier.push_back(std::make_shared<const RunState>(std::move(run)));
      if (earlier.size() >= kMaxChatRuns) {
        earlier.erase(earlier.begin());
        incomplete_chat = true;
      }
    } else {
      earlier.clear();
      incomplete_chat = false;
    }
    running = run_ws;
    run_workspace = folder;
    sync_workspace_strings();
    active_providers.clear();
    delta_tails.clear();
    if (!shared.demo) {
      open_file();
      if (!request.continue_conversation) {
        if (explicit_folder) {
          if (persist_selection(folder, {}, error)) {
            selected = plain_workspace(folder);
            sync_workspace_strings();
            workspace_error.clear();
          }
        } else if (!selected.folders.empty()) {
          const std::string entry = selected.file.empty() ? folder : selected.file;
          persist_selection(entry, {}, error);
        }
      }
    }
    pull();
    refresh_continuation();
    return true;
  }

  bool persist_selection(const std::string& entry, const std::string& removed_untitled,
                         std::string& error) {
    auto& shared = hub();
    const bool same_last =
        removed_untitled.empty() && same_path_text(shared.config.last_workspace, entry) &&
        !shared.config.recent_workspaces.empty() &&
        same_path_text(shared.config.recent_workspaces.front(), entry);
    if (same_last) return true;

    Config draft = shared.config;
    if (draft.recent_workspaces.empty() && !draft.last_workspace.empty()) {
      draft.recent_workspaces.push_back(draft.last_workspace);
    }
    if (!removed_untitled.empty()) {
      std::erase_if(draft.recent_workspaces, [&](const std::string& item) {
        return same_path_text(item, removed_untitled);
      });
    }
    std::erase_if(draft.recent_workspaces, [&](const std::string& item) {
      return same_path_text(item, entry);
    });
    draft.recent_workspaces.insert(draft.recent_workspaces.begin(), entry);
    std::vector<std::string> dropped;
    if (draft.recent_workspaces.size() > 10) {
      dropped.assign(draft.recent_workspaces.begin() + 10, draft.recent_workspaces.end());
      draft.recent_workspaces.resize(10);
    }
    draft.last_workspace = entry;

    std::string detail = shared.config_error == kSettingsLocked ? shared.config_error : std::string();
    if (!detail.empty() || !nexus::save_config(shared.host, draft, detail)) {
      error = "Could not save workspace selection";
      workspace_error = error + ". " + detail;
      return false;
    }
    shared.config.last_workspace = std::move(draft.last_workspace);
    shared.config.recent_workspaces = std::move(draft.recent_workspaces);
    for (const std::string& item : dropped) {
      if (is_untitled_file(shared.host, item) && !open_elsewhere(item) &&
          !same_path_text(selected.file, item)) {
        delete_untitled_if_owned(shared.host, item);
      }
    }
    return true;
  }

  // The checks that every change of the workspace begins with.
  bool may_change_workspace(std::string& error) const {
    error.clear();
    if (hub().demo) error = "Not available in demo mode";
    else if (busy()) error = "A run is active";
    return error.empty();
  }

  // `may_wait`: folders of the chat are looked up here, else by a worker.
  bool apply_workspace_change(const PreparedWorkspaceChange& prepared, bool may_wait, std::string& error) {
    const auto refuse = [&](const char* text) {
      delete_untitled_if_owned(hub().host, prepared.created_untitled);
      error = text;
      return false;
    };
    if (!may_change_workspace(error)) {
      delete_untitled_if_owned(hub().host, prepared.created_untitled);
      return false;
    }
    if (prepared.expected_workspace && selected != *prepared.expected_workspace) {
      return refuse(kWorkspaceChanged);
    }
    if (prepared.no_op) return true;
    if (prepared.workspace.folders.empty()) return refuse("Choose a workspace folder");
    if (open_elsewhere(prepared.workspace.file)) return refuse(kOpenElsewhere);
    if (!prepared.persist_entry.empty() &&
        !persist_selection(prepared.persist_entry, prepared.remove_untitled, error)) {
      return refuse("Could not save workspace selection");
    }
    delete_untitled_if_owned(hub().host, prepared.remove_untitled);
    KnownFolders known;                     // the first entry of a folder counts
    for (const WorkspaceFolder& folder : existing_folders(prepared.workspace)) {
      known.emplace_back(folder.path, folder.path);
    }
    known.insert(known.end(), prepared.chat_folders.begin(), prepared.chat_folders.end());
    selected = prepared.workspace;
    sync_workspace_strings();
    workspace_error = prepared.missing_error;
    const std::vector<std::string> unknown =
        may_wait ? std::vector<std::string>{} : unknown_chat_folders(known);
    refresh_continuation(std::move(known), may_wait);
    start_chat_look_up(unknown);
    return true;
  }

  void start_chat_look_up(const std::vector<std::string>& unknown) {
    if (unknown.empty()) return;
    const std::uint64_t generation = chat_lookup_generation;
    std::packaged_task<KnownFolders()> task([unknown] {
      KnownFolders found;
      for (const std::string& path : unknown) found.emplace_back(path, canonical_workspace(path));
      return found;
    });
    chat_look_up = {generation, task.get_future()};
    std::thread(std::move(task)).detach();   // a drive can keep it for long
  }

  // None if the chat goes on in the selected workspace (Rule 1 or Rule 2).
  std::vector<std::string> unknown_chat_folders(const KnownFolders& known) const {
    std::vector<std::string> paths = chat_folder_paths();
    if (paths.empty()) return {};
    const auto sel_existing = existing_folders(selected);
    const auto in_selected = [&](std::string_view p) {
      return !p.empty() && std::ranges::any_of(sel_existing, [&](const WorkspaceFolder& folder) {
        return same_path_text(folder.path, p);
      });
    };
    if (in_selected(paths.front())) return {};
    if (const auto verified = std::ranges::find_if(known, [&](const auto& entry) {
          return same_path_text(entry.first, paths.front());
        });
        verified != known.end() && in_selected(verified->second)) {
      return {};
    }
    if (!run.workspace_file.empty() && !selected.file.empty() &&
        same_path_text(run.workspace_file, selected.file)) {
      return {};
    }
    std::erase_if(paths, [&](const std::string& path) {
      return std::ranges::any_of(known, [&](const auto& entry) { return same_path_text(entry.first, path); });
    });
    return paths;
  }

  void take_chat_look_up() {
    if (!chat_look_up.future.valid() || busy() ||
        chat_look_up.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      return;
    }
    const std::uint64_t generation = chat_look_up.generation;
    KnownFolders known = chat_look_up.future.get();
    chat_look_up = {};
    if (generation != chat_lookup_generation) return;
    known.insert(known.end(), chat_folders.begin(), chat_folders.end());
    refresh_continuation(std::move(known), false);
  }

  bool select_workspace(std::string_view path, std::string& error) {
    if (!may_change_workspace(error)) return false;
    if (is_workspace_file(path)) {
      std::error_code ec;
      if (fs::exists(path_from_utf8(path), ec) && open_elsewhere(canonical_file_path(path))) {
        error = kOpenElsewhere;
        return false;
      }
    }
    const auto prepared = prepare_workspace_open(hub().host, path, error, false);
    return prepared && apply_workspace_change(*prepared, true, error);
  }

  bool add_folder(std::string_view path, std::string& error) {
    if (!may_change_workspace(error)) return false;
    if (selected.folders.empty()) return select_workspace(path, error);
    const auto prepared = prepare_workspace_add(hub().host, selected, path, hub().now_ms(), error);
    return prepared && apply_workspace_change(*prepared, true, error);
  }

  bool remove_folder(std::string_view path, std::string& error) {
    if (!may_change_workspace(error)) return false;
    const auto prepared = prepare_workspace_remove(hub().host, selected, path, error);
    return prepared && apply_workspace_change(*prepared, true, error);
  }

  bool save_workspace_as(std::string_view file, std::string& error) {
    if (!may_change_workspace(error)) return false;
    std::vector<std::string> elsewhere;
    for (const SessionState* other : hub().sessions) {
      if (other != this && !other->selected.file.empty()) elsewhere.push_back(other->selected.file);
    }
    const auto prepared = prepare_workspace_save_as(hub().host, selected, file, elsewhere, error);
    return prepared && apply_workspace_change(*prepared, true, error);
  }

  std::vector<RecentWorkspace> recent_workspaces() const {
    std::vector<RecentWorkspace> out;
    const auto& shared = hub();
    for (const std::string& entry : shared.config.recent_workspaces) {
      if (is_workspace_file(entry) && is_untitled_file(shared.host, entry)) {
        std::string ignored;
        const auto loaded = load_workspace(path_from_utf8(entry), ignored);
        if (!loaded) continue;
        out.push_back({entry, folders_title(loaded->folders) + " (Untitled)"});
      } else {
        out.push_back({entry, entry});
      }
    }
    return out;
  }
};

void HubState::poll_account(SessionState* caller) {
  if (demo) return;
  auto items = account_runner ? account_runner->poll_account() : std::vector<AccountTelemetry>();
  finish_refresh(items);
  if (caller && caller->runner) {
    for (auto& item : caller->runner->poll_account()) {
      if (caller->runner_generation >= account_generation[item.provider]) {
        items.push_back(std::move(item));
      }
    }
  }
  merge_account(std::move(items));
  const auto now = now_ms();
  for (auto& item : account) {
    auto& times = account_times[item.provider];
    const auto update = [&](auto& window, std::int64_t loaded) {
      if (window) {
        window->state = MeterState::fresh;
        if (usage_stale(*window, now) || window->observed_ms <= times.last_failed ||
            window->observed_ms == loaded) window->state = MeterState::stale;
      }
    };
    update(item.short_window, times.short_loaded);
    update(item.weekly_window, times.weekly_loaded);
    item.balance_state = !item.balance_observed_ms ? MeterState::unavailable :
        item.balance_observed_ms <= times.last_failed || item.balance_observed_ms < now - usage_fresh_ms
        ? MeterState::stale : MeterState::fresh;
    const auto provider = std::ranges::find(config.providers, item.provider, &ProviderConfig::id);
    if (provider != config.providers.end() && reads_usage(account_meter(*provider)) &&
        account_meter(*provider) != AccountMeter::deepseek_balance &&
        now - times.requested >= usage_fresh_ms &&
        (item.probe_failed || (item.short_window && item.short_window->state == MeterState::stale) ||
         (item.weekly_window && item.weekly_window->state == MeterState::stale) ||
         item.short_times.reset_lost_ms > item.short_times.answered_ms ||
         item.weekly_times.reset_lost_ms > item.weekly_times.answered_ms))
      refresh_account(item.provider);
  }
  save_usage();
}

int HubState::active_provider_count(std::string_view provider) const {
  int total = 0;
  for (const SessionState* session : sessions) {
    if (const auto it = session->active_providers.find(std::string(provider));
        it != session->active_providers.end()) {
      total += it->second;
    }
  }
  return total;
}

std::vector<SavedRun>& HubState::saved_runs() {
  if (!history) {
    history = read_history(runs_folder());
    std::set<std::string> live_ids;
    for (const SessionState* session : sessions) {
      if (session->live) live_ids.insert(session->live->info.id);
    }
    if (!live_ids.empty()) {
      std::erase_if(*history, [&](const SavedRun& item) {
        return live_ids.contains(item.info.id);
      });
    }
  }
  return *history;
}

std::set<std::string> HubState::ids_open_elsewhere(const SessionState* self) const {
  std::set<std::string> ids;
  for (const SessionState* other : sessions) {
    if (other == self) continue;
    if (!other->run.id.empty()) ids.insert(other->run.id);
    for (const auto& earlier_run : other->earlier) {
      if (earlier_run && !earlier_run->id.empty()) ids.insert(earlier_run->id);
    }
  }
  return ids;
}

std::vector<Chat> HubState::chats(const SessionState* self) {
  auto saved = saved_runs();
  std::set<std::string> live_ids;
  for (const SessionState* session : sessions) {
    if (session->live) live_ids.insert(session->live->info.id);
  }
  if (!live_ids.empty()) {
    std::erase_if(saved, [&](const SavedRun& item) {
      return live_ids.contains(item.info.id);
    });
    for (const SessionState* session : sessions) {
      if (session->live) saved.insert(saved.begin(), session->live_info());
    }
  }
  std::ranges::sort(saved, [](const auto& a, const auto& b) {
    if (a.info.started_ms != b.info.started_ms) return a.info.started_ms > b.info.started_ms;
    return a.info.id > b.info.id;
  });
  std::map<std::string, const SavedRun*> by_id;
  std::set<std::string> parents, visited;
  for (const auto& item : saved) {
    by_id.emplace(item.info.id, &item);
    if (!item.parent.empty()) parents.insert(item.parent);
  }
  std::vector<Chat> result;
  const auto append = [&](const SavedRun& head) {
    Chat chat;
    chat.info = head.info;
    std::set<std::string> chain;
    for (auto item = &head; item && chain.insert(item->info.id).second;) {
      if (chat.ids.size() < kMaxChatRuns) {
        chat.ids.push_back(item->info.id);
        chat.info.prompt = item->info.prompt;
        chat.incomplete = !item->parent.empty();
      }
      // Once an already explored chain extends beyond the visible limit, all
      // of its remaining members are already accounted for.
      if (!visited.insert(item->info.id).second && chat.ids.size() == kMaxChatRuns) break;
      const auto next = by_id.find(item->parent);
      item = next == by_id.end() ? nullptr : next->second;
    }
    chat.info.runs = static_cast<int>(chat.ids.size());
    result.push_back(std::move(chat));
  };
  for (const auto& item : saved) {
    if (!parents.contains(item.info.id)) append(item);
  }
  // A pure cycle has no natural head. Keep an entry rooted at its newest run.
  for (const auto& item : saved) {
    if (!visited.contains(item.info.id)) append(item);
  }
  std::ranges::sort(result, [&](const Chat& a, const Chat& b) {
    if (a.info.started_ms != b.info.started_ms) return a.info.started_ms > b.info.started_ms;
    return a.info.id > b.info.id;
  });
  const auto elsewhere = ids_open_elsewhere(self);
  for (auto& chat : result) {
    chat.info.open_elsewhere = std::ranges::any_of(
        chat.ids, [&](const std::string& id) { return elsewhere.contains(id); });
  }
  return result;
}

}  // namespace

struct SessionHub::Impl : HubState {};
struct Session::Impl : SessionState {};

SessionHub::SessionHub() : impl_(std::make_unique<Impl>()) {}

SessionHub::~SessionHub() {
  if (!impl_) return;
  impl_->save_usage(true);
  impl_->account_runner.reset();
}

Session::Session(SessionOptions options) : impl_(std::make_unique<Impl>()) {
  impl_->hub_owner = options.hub ? std::move(options.hub) : std::make_shared<SessionHub>();
  impl_->shared_hub = impl_->hub_owner->impl_.get();
  auto& shared = impl_->hub();
  shared.init(options);
  impl_->providers_generation = shared.providers_generation;
  if (shared.demo) {
    if (options.demo_folders.size() >= 2) {
      impl_->selected.folders = std::move(options.demo_folders);
    } else {
      const std::string demo_ws =
          options.workspace.empty() ? std::string(kDemoWorkspace) : std::move(options.workspace);
      impl_->selected = plain_workspace(demo_ws);
    }
  } else if (options.prepared_workspace) {
    PreparedWorkspaceChange& prepared = *options.prepared_workspace;
    if (impl_->open_elsewhere(prepared.workspace.file)) {
      impl_->workspace_error = kOpenElsewhere;
    } else {
      impl_->selected = std::move(prepared.workspace);
      impl_->workspace_error = std::move(prepared.missing_error);
    }
  } else if (!options.workspace.empty()) {
    if (is_workspace_file(options.workspace)) {
      std::string load_err;
      if (auto loaded = load_workspace(path_from_utf8(options.workspace), load_err)) {
        loaded->untitled = is_untitled_file(shared.host, loaded->file);
        impl_->selected = std::move(*loaded);
        impl_->workspace_error = missing_folders_error(impl_->selected);
      } else {
        impl_->workspace_error = std::move(load_err);
      }
    } else {
      const std::string resolved = canonical_workspace(options.workspace);
      if (!resolved.empty()) impl_->selected = plain_workspace(resolved);
      else impl_->workspace_error = "Choose a workspace folder";
    }
  } else if (!shared.config.last_workspace.empty()) {
    if (is_workspace_file(shared.config.last_workspace)) {
      std::string load_err;
      if (auto loaded = load_workspace(path_from_utf8(shared.config.last_workspace), load_err)) {
        loaded->untitled = is_untitled_file(shared.host, loaded->file);
        impl_->selected = std::move(*loaded);
        impl_->workspace_error = missing_folders_error(impl_->selected);
      } else {
        impl_->workspace_error = "Last workspace is unavailable";
      }
    } else {
      const std::string resolved = canonical_workspace(shared.config.last_workspace);
      if (!resolved.empty()) impl_->selected = plain_workspace(resolved);
      else impl_->workspace_error = "Last workspace is unavailable";
    }
  }
  impl_->sync_workspace_strings();
  impl_->refresh_continuation();
  shared.sessions.push_back(impl_.get());
}

Session::~Session() {
  if (!impl_) return;
  auto& shared = impl_->hub();
  impl_->engine.reset();
  impl_->runner.reset();
  if (impl_->file.is_open()) impl_->file = std::ofstream();
  if (impl_->live) {
    impl_->live.reset();
    impl_->saving = false;
    shared.history.reset();
  }
  std::erase(shared.sessions, impl_.get());
  shared.save_usage(true);
}

void Session::update() {
  if (impl_->hub().demo && !impl_->demo_started) {
    impl_->demo_started = true;
    SubmitRequest request;
    request.prompt = kDemoPrompt;
    std::string ignored;  // a run that was submitted earlier goes on
    impl_->submit(request, ignored);
  }
  impl_->pull();
  impl_->hub().poll_account(impl_.get());
  if (!impl_->busy() && impl_->providers_generation != impl_->hub().providers_generation) {
    auto known = std::move(impl_->chat_folders);
    const auto unknown = impl_->unknown_chat_folders(known);
    impl_->refresh_continuation(std::move(known), false);
    impl_->start_chat_look_up(unknown);
  }
  impl_->take_chat_look_up();
}

const RunState& Session::run() const { return impl_->run; }
bool Session::busy() const { return impl_->busy(); }

bool Session::submit(const SubmitRequest& request, std::string& error) {
  error.clear();
  return impl_->submit(request, error);
}

void Session::cancel() {
  if (impl_->busy()) impl_->engine->cancel();
}

bool Session::respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                                std::string& error) {
  // The caller can hold views into RunState, which pull() may change.
  const std::string prompt_id(id), response(answer);
  impl_->pull();
  if (!impl_->engine || impl_->run.viewing_history) {
    error = "No active run";
    return false;
  }
  if (!impl_->engine->respond_to_prompt(prompt_id, action, response, error)) return false;
  impl_->pull();
  return true;
}

bool Session::steer(std::string_view text, std::string& id, std::string& error) {
  if (impl_->engine) return impl_->engine->steer(text, id, error);
  id.clear();
  error = "No active run";
  return false;
}

bool Session::select_workspace(std::string_view path, std::string& error) {
  return impl_->select_workspace(path, error);
}

bool Session::apply_workspace_change(const PreparedWorkspaceChange& prepared, std::string& error) {
  const std::string before = impl_->workspace_error;
  if (impl_->apply_workspace_change(prepared, false, error)) return true;
  impl_->workspace_error = before;   // `error` says it, and the session stays as it was
  return false;
}
const std::string& Session::workspace() const {
  return busy() ? impl_->run_workspace : impl_->workspace;
}
const std::string& Session::workspace_error() const { return impl_->workspace_error; }
const Workspace& Session::workspace_info() const {
  return busy() ? impl_->running : impl_->selected;
}
bool Session::add_folder(std::string_view path, std::string& error) {
  return impl_->add_folder(path, error);
}
bool Session::remove_folder(std::string_view path, std::string& error) {
  return impl_->remove_folder(path, error);
}
bool Session::save_workspace_as(std::string_view file, std::string& error) {
  return impl_->save_workspace_as(file, error);
}
const std::vector<WorkspaceFolder>& Session::target_folders() const {
  return impl_->cached_target_folders;
}
std::vector<RecentWorkspace> Session::recent_workspaces() const {
  return impl_->recent_workspaces();
}
const std::vector<AccountTelemetry>& Session::account_telemetry() const {
  return impl_->hub().account;
}

Continuation Session::continuation() const {
  return busy() ? Continuation{} : impl_->next;
}
bool Session::can_continue() const { return continuation().mode != ContinueMode::none; }
const std::vector<std::shared_ptr<const RunState>>& Session::earlier_runs() const {
  return impl_->earlier;
}
std::vector<std::string> Session::chat_folder_paths() const { return impl_->chat_folder_paths(); }
const std::string& Session::target_workspace() const {
  return impl_->cached_target_workspace;
}
bool Session::new_chat(std::string& error) {
  if (busy()) {
    error = "A run is active";
    return false;
  }
  error.clear();
  impl_->run = RunState{};
  impl_->earlier.clear();
  impl_->incomplete_chat = false;
  impl_->refresh_continuation();
  return true;
}

const Config& Session::config() const { return impl_->hub().config; }
const std::string& Session::config_error() const { return impl_->hub().config_error; }

bool Session::save_config(const Config& config, std::string& error) {
  error.clear();
  auto& shared = impl_->hub();
  if (shared.demo) {
    error = "Not available in demo mode";
    return false;
  }
  Config draft = config;
  const auto current_keys = known_keys(draft, shared.host);
  for (auto& provider : draft.providers) {
    provider.model = redact(redact(std::move(provider.model), current_keys), shared.keys);
    provider.effort = redact(redact(std::move(provider.effort), current_keys), shared.keys);
  }
  draft.last_workspace = shared.config.last_workspace;
  draft.recent_workspaces = shared.config.recent_workspaces;
  if (!nexus::save_config(shared.host, draft, error,
                          shared.config_error == kSettingsLocked)) return false;
  shared.save_usage(true);
  // Read back, because numbers out of range were clamped on the way.
  auto previous = std::exchange(shared.config, load_config(shared.host, shared.config_error));
  for (const auto& provider : previous.providers) {
    const auto next = std::ranges::find(shared.config.providers, provider.id, &ProviderConfig::id);
    if (next != shared.config.providers.end() && provider.enabled == next->enabled &&
        provider.kind == next->kind && provider.base_url == next->base_url &&
        provider.api_key_env == next->api_key_env) continue;
    std::erase_if(shared.account, [&](const auto& item) { return item.provider == provider.id; });
    shared.account_times.erase(provider.id);
    shared.account_generation[provider.id] = shared.settings_generation + 1;
    shared.usage_dirty = true;
  }
  for (const auto& provider : shared.config.providers) {
    if (std::ranges::find(previous.providers, provider.id, &ProviderConfig::id) ==
        previous.providers.end())
      shared.account_generation[provider.id] = shared.settings_generation + 1;
  }
  shared.save_usage(true);
  shared.find_providers();
  shared.reset_account_runner();
  impl_->refresh_continuation();
  return true;
}

const std::vector<ProviderStatus>& Session::providers() const { return impl_->hub().providers; }
void Session::refresh_providers() {
  auto& shared = impl_->hub();
  if (shared.provider_refresh.running) return;
  if (!shared.demo && shared.host.reload) {
    auto updated = shared.host.reload();
    if (updated.vars != shared.host.vars || updated.home != shared.host.home ||
        updated.local_app_data != shared.host.local_app_data) {
      if (!updated.reload) updated.reload = shared.host.reload;
      shared.host = std::move(updated);
      shared.reset_account_runner(false);
    }
  }
  // Drain answers queued before this click before waiting for fresh ones.
  if (shared.account_runner) shared.merge_account(shared.account_runner->poll_account());
  const auto previous = shared.providers;
  shared.find_providers();
  shared.merge_keys();
  impl_->refresh_continuation();

  auto& refresh = shared.provider_refresh;
  refresh = {};
  refresh.running = true;
  shared.refresh_started = shared.now_ms();
  for (const auto& provider : shared.providers) {
    const auto old = std::ranges::find(previous, provider.id, &ProviderStatus::id);
    const bool was_available = old != previous.end() && old->available;
    if (provider.available && !was_available) refresh.ready.push_back(provider.id);
    if (!provider.available && was_available) refresh.lost.push_back(provider.id);
    const auto config = std::ranges::find(shared.config.providers, provider.id, &ProviderConfig::id);
    if (!shared.account_runner || !provider.available || config == shared.config.providers.end() ||
        !config->enabled || !reads_usage(account_meter(*config))) continue;
    shared.refresh_pending.push_back(provider.id);
    shared.account_times[provider.id].requested = shared.refresh_started;
    shared.account_runner->refresh_account_now(provider.id);
  }
  shared.finish_refresh({});
}

const ProviderRefresh& Session::provider_refresh() const { return impl_->hub().provider_refresh; }
const Scores& Session::scores() const { return impl_->hub().scores; }
const std::string& Session::scores_error() const { return impl_->hub().scores_error; }
std::string Session::next_lead() const { return impl_->hub().next_lead(); }

std::vector<RunInfo> Session::history() const {
  if (impl_->hub().demo) return {};
  std::vector<RunInfo> history;
  for (auto& chat : impl_->hub().chats(impl_.get())) history.push_back(std::move(chat.info));
  return history;
}

bool Session::open_run(const std::string& id, std::string& error) {
  error.clear();
  if (busy()) {
    error = "A run is active";
    return false;
  }
  auto& shared = impl_->hub();
  if (!shared.demo && valid_run_id(id)) {
    shared.history.reset();
    for (const auto& chat : shared.chats(impl_.get())) {
      if (std::ranges::find(chat.ids, id) == chat.ids.end()) continue;
      if (chat.info.open_elsewhere) {
        error = "This chat is open in another office";
        return false;
      }
      auto head = read_run(shared.runs_folder() / chat.info.id);
      if (!head) continue;
      std::vector<std::shared_ptr<const RunState>> earlier;
      bool incomplete = chat.incomplete;
      for (const auto& member : chat.ids | std::views::drop(1)) {
        auto state = read_run(shared.runs_folder() / member);
        if (!state) {
          incomplete = true;
          break;
        }
        earlier.push_back(std::make_shared<const RunState>(std::move(*state)));
      }
      if (incomplete) head->notices.emplace_back(kEarlierUnavailable);
      std::ranges::reverse(earlier);
      impl_->earlier = std::move(earlier);
      impl_->run = std::move(*head);
      impl_->incomplete_chat = incomplete;
      impl_->refresh_continuation();
      return true;
    }
    // A readable older run can fall beyond the history walk's fifty-run limit.
    if (auto state = read_run(shared.runs_folder() / id)) {
      if (shared.ids_open_elsewhere(impl_.get()).contains(id)) {
        error = "This chat is open in another office";
        return false;
      }
      if (!state->parent.empty()) state->notices.emplace_back(kEarlierUnavailable);
      impl_->earlier.clear();
      impl_->run = std::move(*state);
      impl_->incomplete_chat = !impl_->run.parent.empty();
      impl_->refresh_continuation();
      return true;
    }
  }
  error = "Run not found";
  return false;
}

bool Session::folder_in_use(const std::filesystem::path& folder) const {
  const auto& shared = impl_->hub();
  if (shared.demo || folder.empty()) return false;
  const bool any_busy = std::ranges::any_of(shared.sessions, [](const SessionState* session) {
    return session->busy() &&
           (!session->run_workspace.empty() || !session->running.folders.empty());
  });
  if (!any_busy) return false;
  const std::string resolved = canonical_workspace(path_to_utf8(folder));
  if (resolved.empty()) return false;
  return std::ranges::any_of(shared.sessions, [&](const SessionState* session) {
    if (!session->busy()) return false;
    const auto roots = existing_folders(session->running);
    if (!roots.empty()) {
      return std::ranges::any_of(roots, [&](const WorkspaceFolder& f) {
        return paths_overlap(f.path, resolved);
      });
    }
    return paths_overlap(session->run_workspace, resolved);
  });
}

}  // namespace nexus
