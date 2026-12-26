#pragma once
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <app/editor_tab.h>
#include <app/chat_view.h>
#include <app/floor_view.h>
#include <app/prompt_notice.h>
#include <app/row_heights.h>
#include <app/screenshot_paste.h>
#include <app/source_control_view.h>
#include <app/win_shell.h>
#include <app/windows.h>
#include <app/workspace_tools.h>
#include <nexus/session.h>

namespace nexus::app {

// Everything round the floor, and the docking that holds it together.
class Panels {
 public:
  // window: the native handle, owner of the folder dialog
  Panels(Session&, FloorView&, void* window, std::string selected, bool demo);

  void draw(std::int64_t now_ms);           // one frame, between NewFrame and Render
  void call_for_attention();                // once per new request, also while minimized
  void ask_to_close() { closing_ = true; }  // the window's close button
  bool may_close() const { return may_close_; }
 private:
  struct PromptSubmission {                 // collected while drawing, sent afterwards
    std::string id;
    PromptAction action;
  };
  void dock_layout(unsigned dockspace);
  void floor_panel();
  void command_panel();
  void prompt_tab();
  void user_prompts_tab();
  void prompt_notice_window(unsigned dockspace);
  void prompt_notice_card(const UserPrompt&, const PromptNoticeView&, float max_height,
                          std::optional<PromptSubmission>&);
  // The parts of a prompt's card, for the tab and the notice.
  void prompt_title(const UserPrompt&, const std::string& state, float wrap_x);
  void prompt_decision(const UserPrompt&, bool locked, std::optional<PromptSubmission>&);
  void prompt_request(const UserPrompt&, float max_height);
  void prompt_reply_field(const UserPrompt&, bool locked);
  void prompt_reply_button(const UserPrompt&, bool locked, std::optional<PromptSubmission>&);
  const std::string* prompt_error(const UserPrompt&) const;   // null if there is none
  void send_response(const PromptSubmission&);
  bool command_modal_active() const;
  void stop_button(bool modal, float width, float height);
  void tasks_panel();
  void providers_panel();
  void agent_panel();
  void settings_panel();
  void history_panel();
  void close_question();
  void dirty_question();
  void request_workspace(std::string path);
  void commit_workspace(const std::string& path);

  bool prompt_field(std::string& draft, float height, bool steering);
  void paste_attachment(bool steering);
  float attachment_chips_height(const AttachmentDraft&, float width) const;
  bool attachment_chips(AttachmentDraft&, float width, bool refocus_field);
  void clear_attachment_feedback();
  void clear_attachment_state();
  void overview();
  void earlier_run(const RunState&);
  void message_row(const MessageState&);
  void agent_details(const AgentState&);
  void reports(const AgentState&);
  void transcript(const AgentState&);
  void entry(const AgentState&, const TranscriptEntry&, std::size_t index);
  void provider_settings(ProviderConfig&, std::size_t index);
  void submit(bool steering, bool fresh_session = false);
  void start_new_chat();
  ComposerView composer() const;
  std::string composer_provider(const Continuation&) const;
  std::string agent_name(const std::string& id) const;

  Session& session_;
  FloorView& floor_;
  void* window_;
  std::int64_t now_ms_ = 0;
  std::string selected_;
  AgentWindows agent_windows_;
  WorkspaceTools tools_;
  EditorTabState editor_state_;
  SourceControlView source_control_;
  EditorTabState source_control_state_;
  bool demo_ = false;
  bool reset_layout_ = false;
  int focus_in_ = 2;                        // frames until the prompt takes the keyboard
  bool new_layout_ = false;                 // then also bring the first tabs to the front
  bool floor_first_ = false;                // and Floor before the tab docked beside it
  bool first_draw_ = true;

  // Command
  std::string prompt_, steering_, workspace_draft_, lead_, submit_error_, workspace_error_;
  std::string last_steering_id_, dirty_error_;
  struct PromptResponse {
    std::string reply, error;
  };
  std::unordered_map<std::string, PromptResponse> prompt_responses_;
  PromptNoticeState notice_;
  std::string notice_drawn_;                // the prompt of the last frame
  int notice_frames_ = 0;                   // how long its card has been on the screen, up to 2
  std::string attachment_error_, attachment_note_;
  std::int64_t attachment_note_until_ms_ = 0;
  AttachmentDraft prompt_attachments_, steering_attachments_;
  std::optional<std::string> pending_workspace_;
  bool exit_confirmed_ = false;
  bool focus_prompt_ = false, stopping_ = false;
  FolderDialog folder_dialog_;

  std::set<std::string> announced_;         // requests the window has asked attention for
  std::string shown_run_;                   // whose texts the caches hold
  float shown_scale_ = 0;

  // Agent
  std::string shown_agent_;                 // whose transcript the fields below describe
  RowHeights heights_;
  std::vector<std::size_t> clicked_;        // tool entries whose result was opened or closed
  bool follow_ = true;
  std::string report_agent_;
  std::int64_t report_run_ms_ = 0;
  std::size_t report_version_ = 0, report_count_ = 0;
  bool focus_reports_ = false;

  // Settings
  Config draft_;
  bool draft_loaded_ = false;
  std::string settings_error_, settings_note_;

  // History
  std::vector<RunInfo> history_;
  bool history_loaded_ = false, was_busy_ = false;
  std::string history_error_;

  bool closing_ = false, may_close_ = false;
};
}
