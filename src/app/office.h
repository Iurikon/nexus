#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <app/office_model.h>
#include <app/prompt_notice.h>
#include <app/retire.h>
#include <app/row_heights.h>
#include <app/screenshot_paste.h>
#include <app/source_control_view.h>
#include <app/win_shell.h>
#include <app/windows.h>
#include <app/workspace_tools.h>
#include <nexus/session.h>

namespace nexus::app {

// One independent session and everything the panels remember about it. Panels owns it.
struct Office {
  struct PromptResponse {
    std::string reply, error;
  };

  // A change of the workspace, while a worker prepares it or the user is asked about unsaved files.
  struct PendingChange {
    WorkspaceChangeKind kind = WorkspaceChangeKind::open;
    std::string path;                       // a folder or a file, as the user chose it
    std::vector<WorkspaceFolder> leaving;   // folders whose unsaved files would be lost
    std::string question;
    bool discard = false;                   // the answer, for when the change has succeeded
    // An opened workspace is ready before the question; other changes write a file, so after it.
    // They are asked about again only if a folder with unsaved files got lost meanwhile.
    std::optional<PreparedWorkspaceChange> prepared;
    std::vector<PreparedWorkspaceRoot> prepared_roots;
    std::shared_ptr<UntitledFile> untitled;  // of an added folder. Deleted if this is not applied
  };

  Office(int id, int slot, SessionOptions, bool demo, Retirer&,
         const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
  Office(const Office&) = delete;
  Office& operator=(const Office&) = delete;

  // Gives the folders of the session's workspace to all tools. True: the main folder is another one.
  // Folders in prepared_roots need no disk access.
  bool follow_workspace(const std::vector<PreparedWorkspaceRoot>& prepared_roots = {});
  // The view of the chosen folder, made when it is first shown.
  SourceControlView& source_control(const std::string& folder);
  void retire_tools();                      // before the office ends

  const int id;                             // never used again
  const int slot;                           // the place of its room, 0 to 3
  std::optional<std::int64_t> opened_ms;    // when its room began to warp in; the first does not
  std::string name;                         // both are new in each frame
  OfficeSign sign;

  std::unique_ptr<Session> session;
  Workspace workspace;                      // the selected one, as the tools have it
  // Shared only so that Retirer can end them: both may wait for children.
  std::shared_ptr<WorkspaceTools> tools;
  std::map<std::string, std::shared_ptr<SourceControlView>> source_controls;   // by folder path
  std::string source_control_folder;        // path of the chosen one
  AgentWindows agent_windows;
  std::string selected;

  // Command
  std::string prompt, steering, workspace_draft, lead, submit_error, workspace_error;
  std::string last_steering_id;
  std::unordered_map<std::string, PromptResponse> prompt_responses;
  PromptNoticeState notice;
  std::string notice_drawn;                 // the prompt of the last frame
  int notice_frames = 0;                    // how long its card has been on the screen, up to 2
  std::string attachment_error, attachment_note;
  std::int64_t attachment_note_until_ms = 0;
  AttachmentDraft prompt_attachments, steering_attachments;
  std::optional<PendingChange> pending_change;
  FolderDialog folder_dialog;
  bool focus_prompt = false, stopping = false;
  bool show_prompt_tab = false;             // the slot may remember another tab of an older office
  std::set<std::string> announced;          // requests the window has asked attention for

  // Agent
  std::string shown_agent;                  // whose transcript the fields below describe
  RowHeights heights;
  std::vector<std::size_t> clicked;         // tool entries whose result was opened or closed
  bool follow = true;
  std::string report_agent;
  std::int64_t report_run_ms = 0;
  std::size_t report_version = 0, report_count = 0;
  bool focus_reports = false;

  // History
  std::vector<RunInfo> history;
  std::unordered_map<std::string, int> history_owners;   // run id -> open office id owning this chat
  bool history_loaded = false, was_busy = false;
  std::string history_error;

 private:
  const bool demo_;
  Retirer& retirer_;
};

// A closed office: its room warps out, and its session goes on until its run has stopped.
struct LeavingOffice {
  int id = 0, slot = 0;
  std::int64_t closing_ms = 0;
  std::string name;
  std::unique_ptr<Session> session;         // null when the run has stopped
  RunState last_run;                        // then the room shows this
  const RunState& run() const { return session ? session->run() : last_run; }
};

}  // namespace nexus::app
