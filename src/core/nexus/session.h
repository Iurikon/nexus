#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <nexus/session_hub.h>
#include <nexus/turn.h>
#include <nexus/config.h>
#include <nexus/scores.h>
#include <nexus/events.h>
#include <nexus/workspace.h>

namespace nexus {

enum class WorkspaceChangeKind { open, add, remove, save_as };

// A change of the workspace with all disk work done, for Session::apply_workspace_change.
struct PreparedWorkspaceChange {
  WorkspaceChangeKind kind = WorkspaceChangeKind::open;
  Workspace workspace;                     // exact snapshot to apply (canonical file and folders)
  std::string missing_error;               // "" or "Folder not found: <path>[ and <n> more]"
  std::string persist_entry;               // not empty: update last_workspace and recent_workspaces
  std::string created_untitled;            // not empty: new untitled file, deleted on failure
  std::string remove_untitled;             // not empty: old untitled file, deleted after the change
  std::optional<Workspace> expected_workspace;   // if set, the selected one must still equal it
  bool no_op = false;                      // such as saving to the file that is open
  std::shared_ptr<void> file_guard;        // no one can write workspace.file until it is released
  // Folders of the open chat: path, canonical path or empty. From look_up_chat_folders.
  std::vector<std::pair<std::string, std::string>> chat_folders;
};

// These do all disk work of a change and can run on any thread. `error` is a text for the user.
std::optional<PreparedWorkspaceChange> prepare_workspace_open(const HostEnv& host,
                                                              std::string_view path,
                                                              std::string& error,
                                                              bool lock_file = true);
std::optional<PreparedWorkspaceChange> prepare_workspace_add(const HostEnv& host,
                                                             const Workspace& current,
                                                             std::string_view folder_path,
                                                             std::int64_t now_ms,
                                                             std::string& error);
std::optional<PreparedWorkspaceChange> prepare_workspace_remove(const HostEnv& host,
                                                                const Workspace& current,
                                                                std::string_view folder_path,
                                                                std::string& error);
std::optional<PreparedWorkspaceChange> prepare_workspace_save_as(
    const HostEnv& host, const Workspace& current, std::string_view file,
    const std::vector<std::string>& open_elsewhere_files, std::string& error);

// The new untitled file of a change that is not applied yet. Its owner can end the wait for a
// worker at any time: drop() never waits for the drive of a workspace folder.
class UntitledFile {
 public:
  UntitledFile() = default;
  ~UntitledFile() { drop(); }
  UntitledFile(const UntitledFile&) = delete;
  UntitledFile& operator=(const UntitledFile&) = delete;
  // `write` gives the path of the file it made, or "". Not called after drop(): then false.
  bool create(const std::function<std::string()>& write);
  void keep();                             // it is in use now
  void drop();                             // deletes it, and no other can be created
 private:
  std::mutex mutex_;
  std::string path_;
  bool dropped_ = false;
};

// add, remove or save_as with what an app needs besides.
struct WorkspaceRequest {
  WorkspaceChangeKind kind = WorkspaceChangeKind::add;
  std::string path;                        // the folder, or the file for save_as
  std::int64_t now_ms = 0;                 // add: names an untitled file
  std::vector<std::string> open_elsewhere_files;   // save_as
  std::vector<std::string> keep;           // if one of these folders would be lost, nothing is written
  std::shared_ptr<UntitledFile> untitled;  // gets the new untitled file; empty: the caller deletes it
};
std::optional<PreparedWorkspaceChange> prepare_workspace_change(const HostEnv& host,
                                                                const Workspace& current,
                                                                const WorkspaceRequest& request,
                                                                std::string& error);
// So that apply_workspace_change knows at once which folders of the chat exist. `paths`:
// chat_folder_paths(). Without this, the session has a worker look them up after the change.
void look_up_chat_folders(PreparedWorkspaceChange&, const std::vector<std::string>& paths);
// The path as Workspace::file has it, also if the file cannot be read. Can run on any thread.
std::string canonical_workspace_file(std::string_view path);

struct ProviderRefresh {
  bool running = false;
  std::int64_t finished_ms = 0;
  std::vector<std::string> ready, lost, failed;
};

struct SessionOptions {
  bool demo = false;
  HostEnv host;                            // unused in demo mode
  std::function<std::int64_t()> now_ms;    // empty: system clock
  std::function<std::unique_ptr<TurnRunner>(const Config&, const HostEnv&)> make_runner;
  std::string workspace;                   // folder to start with; empty: the last one
  std::shared_ptr<SessionHub> hub;         // empty: one of its own
  std::vector<WorkspaceFolder> demo_folders;  // demo only
  std::optional<PreparedWorkspaceChange> prepared_workspace;  // used in place of `workspace`, without disk reads
};

struct SubmitRequest {
  std::string prompt;
  std::string workspace;                   // UTF-8 path of an existing folder
  std::string lead;                        // provider id; empty: from the config
  bool continue_conversation = false;
  bool fresh_session = false;
};

struct RunInfo {
  std::string id, prompt, workspace;       // prompt: first line
  std::int64_t started_ms = 0;
  RunStatus status = RunStatus::idle;
  std::string latest_prompt;
  int runs = 1;
  bool open_elsewhere = false;             // another session with this hub shows this chat
  std::vector<WorkspaceFolder> folders;    // two or more, or empty
};

enum class ContinueMode { none, resume, replay };
struct Continuation {
  ContinueMode mode = ContinueMode::none;
  std::string title, workspace, provider, reason;
  std::vector<WorkspaceFolder> folders;    // two or more, or empty
};

struct RecentWorkspace {
  std::string path, title;                 // path: for select_workspace
};

// The app's only way into the core. One thread.
class Session {
 public:
  explicit Session(SessionOptions);
  ~Session();                              // no child is alive when it returns
  void update();                           // once per frame
  const RunState& run() const;             // the live run or the opened one
  bool busy() const;
  bool submit(const SubmitRequest&, std::string& error);
  void cancel();
  bool respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                         std::string& error);
  bool steer(std::string_view text, std::string& id, std::string& error);
  bool select_workspace(std::string_view path, std::string& error);
  const std::string& workspace() const;
  const std::string& workspace_error() const;
  const Workspace& workspace_info() const;            // of the run while busy, else the selected one
  bool add_folder(std::string_view path, std::string& error);
  bool remove_folder(std::string_view path, std::string& error);      // the path of a WorkspaceFolder
  bool save_workspace_as(std::string_view file, std::string& error);  // adds a missing extension
  // Uses no drive of a workspace folder. Unverified Rule 3 chat folders are never advertised as
  // existing until a background lookup finishes and update() consumes it (discarding stale results).
  // On an error nothing changes, and `created_untitled` is deleted.
  bool apply_workspace_change(const PreparedWorkspaceChange& prepared, std::string& error);
  std::vector<std::string> chat_folder_paths() const;                 // recorded in the open chat
  const std::vector<WorkspaceFolder>& target_folders() const;         // where the prompt goes; one or more
  std::vector<RecentWorkspace> recent_workspaces() const;             // reads files: when a menu opens
  const std::vector<AccountTelemetry>& account_telemetry() const;
  Continuation continuation() const;
  bool can_continue() const;
  bool new_chat(std::string& error);
  const std::vector<std::shared_ptr<const RunState>>& earlier_runs() const;
  const std::string& target_workspace() const;

  const Config& config() const;
  const std::string& config_error() const;
  bool save_config(const Config&, std::string& error);
  const std::vector<ProviderStatus>& providers() const;
  void refresh_providers();
  const ProviderRefresh& provider_refresh() const;
  const Scores& scores() const;
  const std::string& scores_error() const;
  std::string next_lead() const;

  std::vector<RunInfo> history() const;    // newest first
  bool open_run(const std::string& id, std::string& error);
  // A run of any session with this hub works in this folder, above it or below it.
  bool folder_in_use(const std::filesystem::path& folder) const;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
