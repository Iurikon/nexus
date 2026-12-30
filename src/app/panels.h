#pragma once
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <app/editor_tab.h>
#include <app/app_args.h>
#include <app/chat_view.h>
#include <app/floor_view.h>
#include <app/office.h>
#include <app/retire.h>
#include <app/setup_view.h>
#include <nexus/session.h>
#include <nexus/update.h>

namespace nexus::app {

// Everything round the floor, and the docking that holds it together. It owns the offices, and
// the panels show the active one.
class Panels {
 public:
  // window: the native handle, owner of the folder dialog
  Panels(SessionOptions, FloorView&, void* window, const AppArgs&);
  ~Panels();                                // no child is alive when it returns
  Panels(const Panels&) = delete;
  Panels& operator=(const Panels&) = delete;

  void update();                            // once per frame, also while minimized: all sessions
  void draw(std::int64_t now_ms);           // one frame, between NewFrame and Render
  void call_for_attention();                // once per new request, also while minimized
  void ask_to_close() { close_asked_ = true; }   // the window's close button
  bool may_close() const { return may_close_; }
  bool working() const;                     // a run is active or still stopping
  // Screenshots. opened_ms: on the clock of draw(). The active office stays.
  void open_demo_office(std::int64_t opened_ms);
  std::optional<ThemeId> take_theme_request();
 private:
  struct PromptSubmission {                 // collected while drawing, sent afterwards
    std::string id;
    PromptAction action;
  };
  Session& session() const { return *office_->session; }   // of the active office

  // Offices. All that changes the list or the active office runs at the start of draw(), before
  // any window, so that no frame mixes two offices.
  struct Closing {                          // the questions before an office or the window closes
    enum class Stage { runs, files, stopping, done } stage = Stage::runs;
    int office = 0;                         // 0: the window with all offices
    std::set<int> discarded;                // whose unsaved files may be lost
  };
  struct NewOffice {                        // what it starts with
    std::string workspace;                  // demo and the start of the app, else empty
    std::optional<PreparedWorkspaceChange> prepared;
    std::vector<PreparedWorkspaceRoot> prepared_roots;
  };
  Office& add_office(NewOffice, std::optional<std::int64_t> opened_ms);
  Office* find_office(int id) const;        // null if it is closed
  std::vector<Office*> by_slot() const;
  std::optional<int> next_slot() const;     // nullopt: no office can be opened
  bool several() const { return offices_.size() > 1; }
  void start_frame();
  void start_closing();
  void switch_to(Office&);
  void close_office(Office&);
  void ask_switch(int id, bool reveal);     // by the user, so not while a question is open
  void ask_close(int id);
  void read_histories_again();
  std::vector<FloorRoom> floor_rooms() const;
  void floor_action(const FloorAction&);
  void new_office_item();
  void workspace_menu();
  void recent_menu(const std::string& blocked);
  bool begin_office_menu(const char* label) const;
  void office_popup_tabs();
  void office_menu(float right);
  bool office_tab(const Office&, float width);
  void office_notice(unsigned dockspace);
  void version_item(const std::string& label, float x, float y, float width, bool available);
  const UpdateStatus& update_status() const;
  void about();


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
  void scores_panel();
  void agent_panel();
  void settings_panel();
  void history_panel();
  void tasks();
  void providers();
  void settings();
  void setup_button();
  void history();
  void history_row(const RunInfo&, bool busy);
  void workspace_question();
  void opening_question();
  void closing_question();
  bool runs_question(const std::vector<Office*>& busy);   // true: go on
  void files_question(Office&);
  void stopping_popup();
  void open_workspace(const std::string& path, bool new_office = false);   // a folder or a file
  void open_dialog(DialogKind);
  void take_dialog(const std::string& path);
  void source_control_panel(bool& open);
  // Changes of the workspace. A worker does all disk work of the workspace and its folders, and
  // the result is applied at the start of a frame.
  struct Opening {                          // a workspace file that is new to the user
    std::string path;
    std::vector<WorkspaceFolder> folders;
    bool new_office = false;
  };
  struct WorkspaceCheck {                   // what a worker found
    Office::PendingChange change;
    std::optional<std::vector<WorkspaceFolder>> staying;   // only looked: these folders would stay
    std::optional<Opening> confirmation;    // ask this first
    std::string file;                       // the workspace file to open, also if it cannot be read
    std::string error;
  };
  struct RunningCheck {
    int office = 0;                         // it belongs to this one, also if another is shown
    bool new_office = false;
    std::future<WorkspaceCheck> result;
    bool writes = false;                    // a workspace file
    std::shared_ptr<UntitledFile> untitled;   // that it may create
  };
  void check_open(std::string path, bool new_office, bool ask, std::optional<Opening> confirmed = {});
  void change_workspace(Office::PendingChange);   // may ask about unsaved files first
  void write_change(Office::PendingChange);       // add, remove, save as; the files are settled
  void poll_workspace_check();
  void ask_or_apply(Office&, Office::PendingChange, const std::vector<WorkspaceFolder>& staying);
  static std::vector<WorkspaceFolder> leaving_folders(const Office&,
                                                      const std::vector<WorkspaceFolder>& staying);
  void apply_change(Office&, Office::PendingChange);
  static void workspace_problem(Office&, std::string text);
  Office* office_with(const std::string& file) const;    // that has this workspace file open

  bool prompt_field(std::string& draft, float height, bool steering);
  void paste_attachment(bool steering);
  float attachment_chips_height(const AttachmentDraft&, float width) const;
  bool attachment_chips(AttachmentDraft&, float width, bool refocus_field);
  void clear_attachment_feedback();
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

  SessionOptions options_;                  // for every session, with the hub
  Retirer retirer_;
  std::vector<std::unique_ptr<Office>> offices_;   // in the order of opening, never empty
  Office* office_ = nullptr;                // the active one. Changes only at the start of a frame
  std::vector<LeavingOffice> leaving_;
  int last_office_id_ = 0;
  struct Switch {
    int office = 0;
    bool by_user = true, reveal = false;
  };
  std::optional<Switch> switch_;            // these three are done at the start of the next frame
  std::optional<NewOffice> new_office_;
  std::optional<Opening> opening_;          // waits for the answer
  std::optional<RunningCheck> workspace_check_;
  std::future<std::vector<RecentWorkspace>> recent_check_;
  std::vector<RecentWorkspace> recent_;     // of the open menu
  int close_office_ = 0;                    // whose closing the user asked for
  std::optional<Closing> closing_;
  bool close_asked_ = false, may_close_ = false;
  bool switched_ = false;                   // the first frame of this active office
  FolderDialog new_office_dialog_;
  FloorView& floor_;
  void* window_;
  std::int64_t now_ms_ = 0;
  EditorTabState editor_state_;
  EditorTabState source_control_state_;
  bool demo_ = false;
  bool update_demo_;
  bool can_check_updates_;
  std::string version_;
  UpdateCheck update_check_;
  bool launch_check_;
  bool manual_update_ = false;
  bool update_dismissed_ = false;
  bool focus_settings_ = false;
  bool reset_layout_ = false;
  int focus_in_ = 2;                        // frames until the prompt takes the keyboard
  bool show_providers_first_ = false;
  bool new_layout_ = false;                 // then also bring the first tabs to the front
  bool floor_first_ = false;                // and Floor before the tab docked beside it
  bool first_draw_ = true;

  std::string dirty_error_;

  int office_notice_pressed_ = 0;           // office id while Show is held, without taking focus
  float office_tab_scroll_ = 0;             // horizontal scroll when menu bar tabs overflow
  std::string shown_run_;                   // whose texts the caches hold
  float shown_scale_ = 0;

  // Settings
  std::optional<SetupView> setup_;
  Config draft_;
  bool draft_loaded_ = false;
  std::string score_settings_error_;
  std::string settings_error_, settings_note_, theme_error_;
  std::optional<ThemeId> theme_request_;
};
}
