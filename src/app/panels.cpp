#include <thread>
#include <app/panels.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <utility>

#include <extras/IconsFontAwesome6.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>
#include <raylib.h>

#include <app/agent_windows.h>
#include <app/chrome.h>
#include <app/markdown_view.h>
#include <app/office_ids.h>
#include <app/source_control_model.h>
#include <app/theme.h>
#include <app/version.h>
#include <app/worker.h>
#include <app/workspace_model.h>

#include <platform.h>

namespace nexus::app {
namespace {

using namespace palette;

bool ended(RunStatus status) {
  return status == RunStatus::done || status == RunStatus::failed || status == RunStatus::cancelled;
}

std::string_view prompt_kind_text(PromptKind kind) {
  switch (kind) {
    case PromptKind::command: return "Run a command";
    case PromptKind::file_change: return "Change files";
    case PromptKind::read: return "Read outside the workspace";
    case PromptKind::question: return "Question";
  }
  return "User prompt";
}

std::string_view prompt_state_text(PromptState state) {
  switch (state) {
    case PromptState::pending: return "Pending";
    case PromptState::submitted: return "Submitted";
    case PromptState::approved: return "Approved";
    case PromptState::denied: return "Denied";
    case PromptState::answered: return "Answered";
    case PromptState::timed_out: return "Timed out";
    case PromptState::cancelled: return "Cancelled";
    case PromptState::withdrawn: return "Withdrawn";
    case PromptState::uncertain: return "Delivery uncertain";
    case PromptState::interrupted: return "Interrupted";
  }
  return "";
}

// "About 42 s remaining", or the state of a prompt without a deadline.
std::string prompt_time_text(const UserPrompt& prompt, std::int64_t now_ms) {
  if (prompt.deadline_ms <= 0) return std::string(prompt_state_text(prompt.state));
  const auto seconds = 1 + (prompt.deadline_ms - now_ms - 1) / 1000;
  return (prompt.kind == PromptKind::question ? "" : "About ") + std::to_string(seconds) + " s remaining";
}

// The live contract supplies the complete, bounded and redacted preview.
bool has_preview(const UserPrompt& prompt) {
  return !prompt.text.empty() && (prompt.kind != PromptKind::command || !prompt.cwd.empty());
}

constexpr float kAllowWidth = 104, kDenyWidth = 76, kReplyHeight = 70;   // at 100%
constexpr const char* kCommandWarning = "Commands are not limited to the task's folders";
constexpr const char* kNoPreview = "Request details unavailable";

// "Running" from "running".
std::string title_case(std::string_view name) {
  std::string text(name);
  if (!text.empty() && text[0] >= 'a' && text[0] <= 'z') text[0] = static_cast<char>(text[0] - 32);
  return text;
}

void wrapped(std::uint32_t tint, std::string_view text) {
  ImGui::PushStyleColor(ImGuiCol_Text, rgba(tint));
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text.data(), text.data() + text.size());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

// Violet is too dark for small text on obsidian.
std::uint32_t ink(std::uint32_t tint) { return tint == violet ? violet_light : tint; }

// Small text that ends at the right edge of the panel, on the line of the last item.
void right_text(std::uint32_t tint, const std::string& text) {
  ImGui::PushFont(fonts().text, kSmallSize);
  const float width = ImGui::CalcTextSize(text.c_str()).x;
  ImGui::SameLine();
  const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width;
  ImGui::SetCursorPosX(std::max(x, ImGui::GetCursorPosX()));
  small_text(tint, text);
  ImGui::PopFont();
}

// One attachment chip, measured in the small font it is drawn in.
struct ChipParts {
  std::string label;
  float width = 0, height = 0, pad = 0, icon_w = 0, icon_gap = 0, text_w = 0, remove_gap = 0,
        remove_w = 0, line_h = 0;
};

ChipParts chip_parts(const Attachment& item, float available) {
  ChipParts part;
  part.pad = px(8);
  part.height = px(26);
  part.icon_gap = px(6);
  part.remove_gap = px(4);
  part.remove_w = px(18);
  ImGui::PushFont(fonts().text, kSmallSize);
  part.line_h = ImGui::GetTextLineHeight();
  part.icon_w = ImGui::CalcTextSize(ICON_FA_IMAGE).x;
  const float fixed = part.pad * 2 + part.icon_w + part.icon_gap + part.remove_gap + part.remove_w;
  const float room = std::max(px(24), available - fixed);
  part.label = fit_text(item.filename, room);
  part.text_w = ImGui::CalcTextSize(part.label.c_str()).x;
  ImGui::PopFont();
  part.width = std::min(std::max(available, fixed), fixed + part.text_w);
  return part;
}

float chip_rows_height(const AttachmentDraft& draft, float available) {
  if (draft.items.empty()) return 0;
  const float gap_x = px(6), gap_y = px(6);
  float x = 0, y = 0, row_h = 0;
  for (const Attachment& item : draft.items) {
    const ChipParts part = chip_parts(item, available);
    if (x > 0 && x + gap_x + part.width > available) {
      y += row_h + gap_y;
      x = 0;
      row_h = 0;
    }
    if (x > 0) x += gap_x;
    x += part.width;
    row_h = std::max(row_h, part.height);
  }
  return y + row_h;
}

void status_icon(TaskStatus status, std::int64_t now_ms, float radius = 7) {
  const float line = ImGui::GetTextLineHeight(), r = px(radius);
  const ImVec2 at = ImGui::GetCursorScreenPos();
  draw_status(ImGui::GetWindowDrawList(), {at.x + r, at.y + line / 2 + 1}, r, status, now_ms);
  ImGui::Dummy({2 * r, line});
  ImGui::SameLine();
}

void lead_preview(const ProviderIdentity& provider, const std::string& label) {
  if (!ImGui::BeginComboPreview()) return;
  const float line = ImGui::GetTextLineHeight();
  ImVec2 at = ImGui::GetCursorScreenPos();
  const float right = at.x + ImGui::GetContentRegionAvail().x;
  if (right - at.x >= px(20)) {
    draw_provider_mark(ImGui::GetWindowDrawList(), {at.x + px(7.5f), at.y + line / 2}, px(14), provider);
    at.x += px(20);
  }
  if (right > at.x) {
    ImGui::RenderTextClipped(at, {right, at.y + line}, label.c_str(), nullptr, nullptr);
  }
  ImGui::EndComboPreview();
}

void draw_account(const AccountView& account) {
  if (!account.heading.empty()) small_text(gold, account.heading);
  for (const UsageMeterView& meter : account.meters) {
    if (!meter.title.empty()) wrapped(ivory, meter.title);
    if (meter.fraction) {
      ImVec4 fill = meter.over_limit ? rgba(palette::error) : ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram);
      if (meter.stale) fill.w *= 0.5f;
      ImGui::PushStyleColor(ImGuiCol_PlotHistogram, fill);
      ImGui::ProgressBar(*meter.fraction, {-1, 0}, meter.value.c_str());
      ImGui::PopStyleColor();
    } else if (!meter.value.empty()) {
      small_text(ivory_shade, meter.value, true);
    }
    if (!meter.reset.empty()) small_text(ivory_shade, meter.reset, true);
    if (!meter.freshness.empty()) small_text(meter.stale ? gold_light : ivory_shade, meter.freshness, true);
  }
  for (const std::string& balance : account.balances) wrapped(ivory, balance);
  if (!account.freshness.empty()) small_text(ivory_shade, account.freshness, true);
  for (const std::string& message : account.messages) small_text(ivory_shade, message, true);
}

bool same(const ProviderConfig& a, const ProviderConfig& b) {
  return a.id == b.id && a.label == b.label && a.kind == b.kind && a.enabled == b.enabled &&
         a.exe == b.exe && a.model == b.model && a.effort == b.effort &&
         a.api_key_env == b.api_key_env && a.base_url == b.base_url &&
         a.auto_compact_tokens == b.auto_compact_tokens;
}

bool same_settings(const Config& a, const Config& b) {   // the workspace and theme are saved separately
  const Limits &x = a.limits, &y = b.limits;
  return a.lead == b.lead && a.allow_shell == b.allow_shell && x.max_parallel == y.max_parallel &&
         x.max_tasks == y.max_tasks && x.max_reviews == y.max_reviews &&
         x.max_questions == y.max_questions && x.idle_minutes == y.idle_minutes &&
         x.turn_minutes == y.turn_minutes &&
         std::equal(a.providers.begin(), a.providers.end(), b.providers.begin(), b.providers.end(), same);
}

// Begins a docked panel with the common look. End it with ImGui::End() in any case.
bool begin_panel(const char* name, ImGuiWindowFlags flags = 0) {
  const bool visible = ImGui::Begin(name, nullptr, flags | ImGuiWindowFlags_NoCollapse);
  if (visible) decorate_panel();
  return visible;
}

bool row_is_hot() {
  return ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
}

ImGuiDockNode* central_node(ImGuiDockNode* node) {
  if (!node || node->IsCentralNode()) return node;
  for (ImGuiDockNode* child : node->ChildNodes) {
    if (ImGuiDockNode* found = central_node(child)) return found;
  }
  return nullptr;
}

ImGuiDockNode* find_central_node(ImGuiID dockspace) {
  return central_node(ImGui::DockBuilderGetNode(dockspace));
}

// A user-docked panel in the centre needs a tab bar too. The tools ask for theirs themselves.
bool centre_has_other_window(ImGuiDockNode* centre) {
  for (ImGuiWindow* window : centre->Windows) {
    const std::string_view name(window->Name);
    if (name != "Floor" && name != kEditorWindowName && name != kSourceControlWindowName) return true;
  }
  return false;
}

constexpr const char* kNoticeCard = "Prompt notice";
constexpr const char* kNoticeStrip = "Prompt notice strip";
constexpr const char* kOfficeNotice = "Office notice";
constexpr const char* kStopTitle = "Stop the run?";
constexpr const char* kFilesTitle = "Unsaved files";
constexpr const char* kOpenTitle = "Open this workspace?";
constexpr const char* kStoppingTitle = "Stopping the agents...";
constexpr const char* kStoppingElsewhere = "stopping";   // chat belongs to a closing office

std::string read_run_parent(const std::filesystem::path& runs_folder, const std::string& id) {
  if (id.empty() || id == "." || id == ".." || id.find_first_of("/\\:") != std::string::npos) return {};
  std::error_code ignored;
  const std::filesystem::path file = runs_folder / id / "events.jsonl";
  if (!std::filesystem::is_regular_file(file, ignored)) return {};
  std::ifstream in(file, std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    const auto ev = event_from_line(line);
    if (ev && ev->kind == EventKind::run_started) return ev->parent;
  }
  return {};
}

// Puts the notices above all panels and below open menus, popups and dialogs. raised: a panel that
// comes above the other panels, null if none. False: there is no notice.
bool sort_windows(ImGuiContext& context, const ImGuiWindow* raised) {
  const ImGuiWindow* const card = ImGui::FindWindowByName(kNoticeCard);
  const ImGuiWindow* const strip = ImGui::FindWindowByName(kNoticeStrip);
  const ImGuiWindow* const office = ImGui::FindWindowByName(kOfficeNotice);
  const auto shown = [](const ImGuiWindow* window) { return window && window->Active; };
  if (!shown(card) && !shown(strip) && !shown(office)) return false;
  const auto rank = [&](const ImGuiWindow* window) {   // children stay with their window
    const ImGuiWindow* const root = window->RootWindow;
    if (root == card || root == strip || root == office) return 2;
    if (root->Active && (root->Flags & ImGuiWindowFlags_Popup)) return 3;
    return raised && root->RootWindowDockTree == raised->RootWindowDockTree ? 1 : 0;
  };
  std::ranges::stable_sort(context.Windows, {}, rank);
  return true;
}

// After ImGui has ended the frame, because a click on a panel raises that panel only then.
void order_notice(ImGuiContext* context, ImGuiContextHook*) { sort_windows(*context, nullptr); }

// While Ctrl+Tab is held, ImGui draws the chosen panel after all windows, so also over the notice.
// For the time of Render() the panel gets its place under the notice in the normal order instead.
struct ChosenPanel {
  ImGuiWindow* window = nullptr;            // null: nothing to restore
  ImGuiWindowFlags flags = 0;
  std::vector<ImGuiWindow*> order;
};
ChosenPanel g_chosen;

void lower_chosen_panel(ImGuiContext* context, ImGuiContextHook*) {
  ImGuiWindow* const chosen = context->NavWindowingTarget;
  if (!chosen) return;
  g_chosen.order.assign(context->Windows.begin(), context->Windows.end());
  if (!sort_windows(*context, chosen)) return;
  g_chosen.window = chosen;
  g_chosen.flags = chosen->Flags;
  chosen->Flags |= ImGuiWindowFlags_NoBringToFrontOnFocus;   // Render() then does not draw it last
}

void restore_chosen_panel(ImGuiContext* context, ImGuiContextHook*) {
  if (!g_chosen.window) return;
  g_chosen.window->Flags = g_chosen.flags;
  std::ranges::copy(g_chosen.order, context->Windows.begin());
  g_chosen.window = nullptr;
}

// While the user is elsewhere, the notice is the last window that ImGui falls back to when the
// focused one closes, and it forgets its focused button, so that Enter presses none on return.
void yield_focus(ImGuiWindow* window) {
  ImGuiContext& context = *ImGui::GetCurrentContext();
  if (context.NavWindow && context.NavWindow->RootWindow == window) return;
  auto& order = context.WindowsFocusOrder;
  std::rotate(order.begin(), order.begin() + window->FocusOrder, order.begin() + window->FocusOrder + 1);
  for (int i = 0; i < order.Size; ++i) order[i]->FocusOrder = static_cast<short>(i);
  window->NavLastIds[0] = 0;
  window->NavLastChildNavWindow = nullptr;
}

// Makes the last text the place where the keyboard enters a window, instead of a button.
void keyboard_entry() {
  const ImRect box(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  const ImGuiID id = ImGui::GetID("##entry");
  ImGui::ItemAdd(box, id);
  ImGui::RenderNavCursor(box, id);
}

// A window that ImGui still measures is not on the screen yet.
bool still_measuring(const ImGuiWindow* window) {
  return std::ranges::any_of(ImGui::GetCurrentContext()->Windows, [window](const ImGuiWindow* part) {
    return part->Active && part->RootWindow == window && part->HiddenFramesCannotSkipItems > 0;
  });
}

void sync_centre_flags(ImGuiDockNode* centre, bool show_tab_bar) {
  if (!centre) return;
  ImGuiDockNodeFlags flags = centre->LocalFlags | ImGuiDockNodeFlags_NoCloseButton;
  if (!show_tab_bar && !centre_has_other_window(centre)) flags |= ImGuiDockNodeFlags_NoTabBar;
  else flags &= ~ImGuiDockNodeFlags_NoTabBar;
  centre->SetLocalFlags(flags);
}

std::string name_in(const RunState& run, const std::string& id) {
  const AgentState* const agent = run.agent(id);
  return agent && !agent->title.empty() ? agent->title : id;
}

bool waits_for_user(const RunState& run, std::string_view agent) {
  return run.live && !run.viewing_history && std::ranges::any_of(run.prompts, [&](const UserPrompt& prompt) {
    return prompt.agent == agent && prompt.state == PromptState::pending;
  });
}

const char* report_status(ReportStatus value) {
  switch (value) {
    case ReportStatus::done: return "Done";
    case ReportStatus::waiting: return "Waiting";
    case ReportStatus::failed: return "Failed";
  }
  return "";
}

void draw_report(const RunState& run, const Report& report) {
  small_text(gold, report_status(report.status));
  if (report.verdict == Verdict::approved) small_text(success, "Approved");
  if (report.verdict == Verdict::changes_requested) small_text(gold_light, "Changes requested");
  draw_markdown("summary", report.summary);
  if (!report.report.empty()) {
    draw_markdown("report", report.report, {.colour = ivory_shade});
    if (cut_button("Copy report", ButtonKind::normal)) ImGui::SetClipboardText(report.report.c_str());
  }
  if (!report.files_changed.empty()) {
    section("FILES CHANGED");
    for (const std::string& path : report.files_changed) wrapped(ivory_shade, path);
  }
  int id = 0;
  if (!report.findings.empty()) {
    section("FINDINGS");
    for (const Finding& finding : report.findings) {
      ImGui::PushID(id++);
      small_text(finding.blocker ? palette::error : gold,
                 (finding.blocker ? "Blocker · " : "Note · ") + finding.task, true);
      draw_markdown("finding", finding.body, {.colour = ivory_shade});
      ImGui::PopID();
    }
  }
  if (!report.messages.empty()) {
    section("MESSAGES");
    for (const OutMessage& message : report.messages) {
      ImGui::PushID(id++);
      small_text(cyan, title_case(to_string(message.kind)) + " to " + name_in(run, message.to), true);
      draw_markdown("message", message.body, {.colour = ivory_shade});
      ImGui::PopID();
    }
  }
}

}  // namespace

Panels::Panels(SessionOptions options, FloorView& floor, void* window, const AppArgs& args)
    : options_(std::move(options)), floor_(floor), window_(window), demo_(args.demo),
      update_demo_(demo_ && args.update), can_check_updates_(!demo_ && args.screenshot.empty()),
      version_(update_demo_ ? "0.0.4" : app_version()), update_check_(version_),
      launch_check_(can_check_updates_ && version_ != "0.0.0") {
  options_.hub = std::make_shared<SessionHub>();
  office_ = &add_office({options_.workspace, {}, {}}, std::nullopt);
  office_->selected = args.select;
  if (args.setup || (!demo_ && args.screenshot.empty() && !session().config().setup_done))
    setup_.emplace(session().config(), options_);
  const auto add_hook = [](ImGuiContextHookType type, ImGuiContextHookCallback callback) {
    ImGuiContextHook hook;
    hook.Type = type;
    hook.Callback = callback;
    ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook);
  };
  add_hook(ImGuiContextHookType_EndFramePost, order_notice);
  add_hook(ImGuiContextHookType_RenderPre, lower_chosen_panel);
  add_hook(ImGuiContextHookType_RenderPost, restore_chosen_panel);
}

Panels::~Panels() {
  if (workspace_check_ && workspace_check_->writes) {
    // Time to finish a file that is being written. A slow drive can keep the worker longer, and
    // the end of the process then ends it, so what nobody uses is deleted here.
    workspace_check_->result.wait_for(std::chrono::seconds(1));
    if (workspace_check_->untitled) workspace_check_->untitled->drop();
  }
  for (const auto& office : offices_) {   // all at the same time; Retirer waits for them
    office->retire_tools();
  }
}

// --- Offices -----------------------------------------------------------------------

std::optional<int> Panels::next_slot() const {
  std::vector<int> taken;
  for (const auto& office : offices_) taken.push_back(office->slot);
  for (const LeavingOffice& office : leaving_) {
    if (now_ms_ - office.closing_ms < kWarpOutMs) taken.push_back(office.slot);
  }
  return free_slot(taken);
}

Office& Panels::add_office(NewOffice start, std::optional<std::int64_t> opened_ms) {
  SessionOptions options = options_;
  options.workspace = std::move(start.workspace);
  options.prepared_workspace = std::move(start.prepared);
  options_.demo_folders.clear();            // only the first office of a demo has several
  offices_.push_back(std::make_unique<Office>(++last_office_id_, next_slot().value_or(0),
                                              std::move(options), demo_, retirer_,
                                              start.prepared_roots));
  offices_.back()->opened_ms = opened_ms;
  return *offices_.back();
}

Office* Panels::find_office(int id) const {
  const auto found = std::ranges::find_if(offices_, [id](const auto& office) { return office->id == id; });
  return found == offices_.end() ? nullptr : found->get();
}

std::vector<Office*> Panels::by_slot() const {
  std::vector<Office*> offices;
  for (const auto& office : offices_) offices.push_back(office.get());
  std::ranges::sort(offices, {}, &Office::slot);
  return offices;
}

void Panels::open_demo_office(std::int64_t opened_ms) {
  if (!next_slot()) return;
  std::vector<std::string> used;
  for (const auto& office : offices_) used.push_back(office->session->workspace());
  add_office({demo_folder(used), {}, {}}, opened_ms);
  floor_.show_all(opened_ms);
}

void Panels::update() {
  if (std::exchange(launch_check_, false)) update_check_.start();
  update_check_.poll();
  if (setup_) setup_->update();
  for (const auto& office : offices_) office->session->update();
  for (LeavingOffice& office : leaving_) {
    if (!office.session) continue;
    office.session->update();
    if (office.session->busy()) continue;
    office.last_run = office.session->run();
    office.session.reset();                 // waits for nothing now
    read_histories_again();                 // its chat can be opened elsewhere
  }
  // Also when no frame is drawn, because the window was minimized meanwhile.
  if (closing_ && closing_->stage == Closing::Stage::stopping && !working()) may_close_ = true;
}

bool Panels::working() const {
  return std::ranges::any_of(offices_, [](const auto& office) { return office->session->busy(); }) ||
         std::ranges::any_of(leaving_, [](const LeavingOffice& office) { return office.session != nullptr; });
}

void Panels::read_histories_again() {
  for (const auto& office : offices_) office->history_loaded = false;
}

void Panels::ask_switch(int id, bool reveal) {
  if (!command_modal_active() && id != office_->id) switch_ = Switch{id, true, reveal};
}

void Panels::ask_close(int id) {
  if (command_modal_active() || !several()) return;
  ask_switch(id, true);
  close_office_ = id;
}

void Panels::switch_to(Office& next) {
  if (&next == office_) return;
  ImGui::ClearActiveID();
  ImGui::ClosePopupsExceptModals();
  clear_markdown_cache();                   // two idle offices both have an empty run id
  next.agent_windows.take_windows(office_->agent_windows);
  office_->focus_prompt = false;
  rearm_notice(next.notice, now_ms_);
  next.notice_drawn.clear();
  next.notice_frames = 0;
  next.history_loaded = false;
  office_ = &next;
  switched_ = true;
}

void Panels::close_office(Office& office) {
  const std::vector<Office*> order = by_slot();
  const auto other = std::ranges::find_if(order, [&](const Office* item) { return item != &office; });
  if (other == order.end()) return;         // the last one stays
  if (&office == office_) switch_to(**other);
  office.session->cancel();
  office.retire_tools();
  leaving_.push_back({office.id, office.slot, now_ms_, office.name, std::move(office.session), {}});
  std::erase_if(offices_, [&](const auto& item) { return item.get() == &office; });
  read_histories_again();
}

// The questions begin here, and an office whose questions are answered is closed.
void Panels::start_closing() {
  if (closing_ && closing_->stage == Closing::Stage::done) {
    if (Office* const office = find_office(closing_->office)) close_office(*office);
    closing_.reset();
  }
  // The window's close button goes before the question about one office.
  if (std::exchange(close_asked_, false) && (!closing_ || closing_->office != 0)) closing_.emplace();
  if (const int id = std::exchange(close_office_, 0); id != 0 && !closing_ && id == office_->id && several()) {
    closing_.emplace().office = id;
  }
}

void Panels::start_frame() {
  switched_ = false;
  std::erase_if(leaving_, [&](const LeavingOffice& office) {
    return !office.session && now_ms_ - office.closing_ms >= kWarpOutMs;
  });

  // In the frame that asked, a question may have come up. It belongs to the office it is about.
  if (const auto wanted = std::exchange(switch_, std::nullopt);
      wanted && !(wanted->by_user && command_modal_active())) {
    if (Office* const next = find_office(wanted->office)) {
      if (wanted->reveal) floor_.reveal(next->slot, now_ms_);
      switch_to(*next);
    }
  }
  start_closing();
  poll_workspace_check();

  if (auto problem = new_office_dialog_.take_error(); !problem.empty()) office_->workspace_error = std::move(problem);
  if (const auto path = new_office_dialog_.take()) open_workspace(*path, true);   // sets new_office_ later
  if (auto start = std::exchange(new_office_, std::nullopt);
      start && next_slot() && !command_modal_active()) {
    Office& office = add_office(std::move(*start), now_ms_);
    floor_.show_all(now_ms_);
    switch_to(office);
    office.show_prompt_tab = true;
    focus_in_ = 2;                          // the prompt gets the keyboard, as after the start
  }

  bool runs_changed = false;
  for (const auto& office : offices_) {
    const bool busy = office->session->busy();
    if (busy != office->was_busy) {
      runs_changed = true;
      if (busy) office->last_steering_id.clear();
    }
    if (!busy) office->stopping = false;
    office->was_busy = busy;
  }
  if (runs_changed) read_histories_again();

  std::vector<std::string> places;
  for (const auto& office : offices_) places.push_back(office_place(office->session->workspace_info()));
  const std::vector<std::string> names = office_names(places);
  for (std::size_t i = 0; i < offices_.size(); ++i) {
    Office& office = *offices_[i];
    office.name = names[i];
    office.sign = office_sign(office.session->run(), office.was_busy, now_ms_);
  }
}

std::string Panels::agent_name(const std::string& id) const {
  return name_in(session().run(), id);
}

void Panels::call_for_attention() {
  for (const auto& office : offices_) {
    const RunState& run = office->session->run();
    if (!office->session->busy()) office->announced.clear();
    if (!office->session->busy() || !run.live) continue;
    for (const UserPrompt& prompt : run.prompts) {
      if (prompt.state == PromptState::pending && office->announced.insert(prompt.id).second) {
        ask_attention(window_);
      }
    }
  }
}

void Panels::draw(std::int64_t now_ms) {
  now_ms_ = now_ms;
  start_frame();
  if (shown_run_ != session().run().id || shown_scale_ != px(1)) {
    shown_run_ = session().run().id;
    shown_scale_ = px(1);
    clear_markdown_cache();
  }

  const ImGuiViewport* const viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->WorkPos);
  ImGui::SetNextWindowSize(viewport->WorkSize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(8), px(8)));
  ImGui::Begin("##nexus", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                   ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground);
  ImGui::PopStyleVar();
  const ImGuiID dockspace = ImGui::GetID("dock");
  if (std::exchange(first_draw_, false)) {   // before dock_layout, which writes a place itself
    show_providers_first_ = ImGui::FindWindowSettingsByID(ImHashStr("Scores")) == nullptr;
    const bool saved_place = ImGui::FindWindowSettingsByID(ImHashStr(kSourceControlWindowName)) != nullptr;
    source_control_state_ = source_control_start(demo_, saved_place);
    floor_first_ = source_control_state_.dock_pending;
  }
  if (reset_layout_ || !ImGui::DockBuilderGetNode(dockspace)) {
    dock_layout(dockspace);
    if (editor_state_.open) request_editor_layout_reset(editor_state_);
    source_control_state_ = source_control_reset(demo_, source_control_state_);
    floor_first_ = source_control_state_.dock_pending;
  }
  reset_layout_ = false;
  const auto centre_tab_bar = [&] {
    return begin_editor_tab_frame(editor_state_).show_tab_bar ||
           begin_editor_tab_frame(source_control_state_).show_tab_bar;
  };
  sync_centre_flags(find_central_node(dockspace), centre_tab_bar());
  ImGui::PushStyleColor(ImGuiCol_Border, rgba(void_blue));   // the gaps between the panels
  ImGui::DockSpace(dockspace, {0, 0}, ImGuiDockNodeFlags_NoWindowMenuButton);
  ImGui::PopStyleColor();
  decorate_dock_tabs();
  ImGui::End();

  // --select names an agent before the plan exists, so wait for it during planning.
  for (const auto& office : offices_) {
    const RunState& run = office->session->run();
    std::erase_if(office->prompt_responses, [&](const auto& entry) {
      return run.viewing_history || std::ranges::find(run.prompts, entry.first, &UserPrompt::id) ==
                                        run.prompts.end();
    });
    if (!office->selected.empty() && run.status != RunStatus::idle && run.status != RunStatus::planning &&
        !run.agent(office->selected)) {
      office->selected.clear();
    }
  }
  ImGuiWindow* const office_notice_win = ImGui::FindWindowByName(kOfficeNotice);
  const bool over_office_notice = office_notice_win && office_notice_win->WasActive &&
                                  ImGui::GetCurrentContext()->HoveredWindow == office_notice_win;
  const bool saved_click = ImGui::GetIO().MouseClicked[0];
  if (over_office_notice) ImGui::GetIO().MouseClicked[0] = false;

  floor_panel();
  tasks_panel();
  history_panel();
  providers_panel();
  scores_panel();
  agent_panel();
  settings_panel();
  command_panel();
  const std::string before_subagents = office_->selected;
  office_->agent_windows.draw(session().run(), session().config(), now_ms_, office_->selected, office_->slot);
  if (!office_->selected.empty() && office_->selected != before_subagents) office_->focus_reports = true;
  sync_centre_flags(find_central_node(dockspace), centre_tab_bar());
  // Both tools are tabs beside Floor and are docked, drawn, focused and observed alike.
  const auto centre_tab = [dockspace](EditorTabState& state, const char* name, const auto& draw_window) {
    const EditorTabFrame tab = begin_editor_tab_frame(state);
    if (!tab.open) return;
    if (const ImGuiDockNode* centre = find_central_node(dockspace); tab.dock_to_centre && centre) {
      ImGui::DockBuilderDockWindow(name, centre->ID);
    }
    bool open = true;
    draw_window(open);
    if (open && tab.focus) ImGui::SetWindowFocus(name);
    const ImGuiDockNode* current = find_central_node(dockspace);
    const ImGuiWindow* window = ImGui::FindWindowByName(name);
    observe_editor_tab(state, open, open && current && window && window->DockNode == current);
  };
  centre_tab(source_control_state_, kSourceControlWindowName,
             [&](bool& open) { source_control_panel(open); });
  // Its unsaved files decide what a worker may write, so there must be no new ones meanwhile.
  ImGui::BeginDisabled(workspace_check_ && workspace_check_->writes);
  centre_tab(editor_state_, kEditorWindowName, [&](bool& open) { office_->tools->draw_editor(open, office_->slot); });
  ImGui::EndDisabled();
  workspace_question();
  opening_question();
  if (setup_ && !closing_ && !opening_ && !office_->pending_change &&
      setup_->draw(session(), draft_loaded_ ? &draft_ : nullptr, now_ms_)) setup_.reset();
  closing_question();

  if (!setup_ && focus_in_ > 0 && --focus_in_ == 0) {   // when all panels are in their place
    if (new_layout_) {
      for (const char* name : {"Tasks", "Agent"}) ImGui::SetWindowFocus(name);
    }
    new_layout_ = false;
    if (std::exchange(floor_first_, false) && !editor_state_.open) ImGui::SetWindowFocus("Floor");
    ImGui::SetWindowFocus("Command");
    office_->focus_prompt = true;
  }
  prompt_notice_window(dockspace);
  if (over_office_notice) ImGui::GetIO().MouseClicked[0] = saved_click;
  office_notice(dockspace);
}

void Panels::source_control_panel(bool& open) {
  const std::vector<WorkspaceFolder> folders = existing_folders(office_->workspace.folders);
  FolderChoice choice;
  for (std::size_t i = 0; i < folders.size(); ++i) {
    choice.names.push_back(folders[i].name);
    if (folders[i].path == office_->source_control_folder) choice.chosen = static_cast<int>(i);
  }
  const std::string folder = folders.empty() ? "" : folders[static_cast<std::size_t>(choice.chosen)].path;
  SourceControlView& view = office_->source_control(folder);
  const std::filesystem::path root = view.root();
  const bool run_active = session().busy() ||
                          session().folder_in_use(root.empty() ? path_from_utf8(folder) : root);
  view.draw(open, run_active, now_ms_, office_->slot, folders.size() > 1 ? &choice : nullptr);
  if (!folders.empty()) {
    office_->source_control_folder = folders[static_cast<std::size_t>(choice.chosen)].path;
  }
}

void Panels::dock_layout(unsigned dockspace) {
  const ImVec2 size = ImGui::GetContentRegionAvail();
  ImGui::DockBuilderRemoveNode(dockspace);
  ImGui::DockBuilderAddNode(dockspace, static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace));
  ImGui::DockBuilderSetNodeSize(dockspace, size);

  const float left_w = std::clamp(size.x * 0.143f, px(236), px(300));
  const float right_w = std::clamp(size.x * 0.2f, px(316), px(420));
  const float bottom_h = std::clamp(size.y * 0.2f, px(172), px(224));
  ImGuiID centre = dockspace, left = 0, right = 0, bottom = 0, left_bottom = 0;
  ImGui::DockBuilderSplitNode(centre, ImGuiDir_Left, left_w / size.x, &left, &centre);
  ImGui::DockBuilderSplitNode(centre, ImGuiDir_Right, right_w / (size.x - left_w), &right, &centre);
  ImGui::DockBuilderSplitNode(centre, ImGuiDir_Down, bottom_h / size.y, &bottom, &centre);
  ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, std::clamp(px(262) / size.y, 0.2f, 0.42f),
                              &left_bottom, &left);
  for (const ImGuiID bare : {bottom}) {   // the prompt needs no tab
    ImGuiDockNode* const node = ImGui::DockBuilderGetNode(bare);
    node->SetLocalFlags(node->LocalFlags | static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_NoTabBar));
  }
  ImGui::DockBuilderDockWindow("Floor", centre);
  ImGui::DockBuilderDockWindow(kEditorWindowName, centre);
  ImGui::DockBuilderDockWindow(kSourceControlWindowName, centre);
  ImGui::DockBuilderDockWindow("Command", bottom);
  ImGui::DockBuilderDockWindow("Tasks", left);
  ImGui::DockBuilderDockWindow("Running Subagents", left);
  ImGui::DockBuilderDockWindow("History", left);
  ImGui::DockBuilderDockWindow("Providers", left_bottom);
  ImGui::DockBuilderDockWindow("Scores", left_bottom);
  show_providers_first_ = true;
  ImGui::DockBuilderDockWindow("Agent", right);
  ImGui::DockBuilderDockWindow(AgentWindows::activity_window, right);
  ImGui::DockBuilderDockWindow("Settings", right);
  ImGui::DockBuilderFinish(dockspace);
  new_layout_ = true;
  focus_in_ = 2;
}

// --- Floor -------------------------------------------------------------------------

std::vector<FloorRoom> Panels::floor_rooms() const {
  std::vector<FloorRoom> rooms;
  for (const auto& office : offices_) {
    FloorRoom room{office->id, office->slot, &office->session->run(), office->selected,
                   office->name, office->sign, office.get() == office_};
    if (office->opened_ms && now_ms_ - *office->opened_ms < kWarpInMs) {
      room.warp = Warp::in;
      room.warp_ms = now_ms_ - *office->opened_ms;
    }
    rooms.push_back(std::move(room));
  }
  for (const LeavingOffice& office : leaving_) {
    const std::int64_t elapsed = now_ms_ - office.closing_ms;
    if (elapsed >= kWarpOutMs) continue;    // its slot may have a new office
    rooms.push_back({office.id, office.slot, &office.run(), {}, office.name,
                     office_sign(office.run(), office.session != nullptr, now_ms_), false, Warp::out, elapsed});
  }
  return rooms;
}

// Another office gets its selection at once and becomes active in the next frame.
void Panels::floor_action(const FloorAction& action) {
  using Kind = FloorAction::Kind;
  if (action.kind == Kind::none) return;
  if (action.kind == Kind::nothing) {
    office_->selected.clear();
    return;
  }
  Office* const target = find_office(action.office);
  if (!target) return;
  const bool active = target == office_;
  if (!active) {
    if (command_modal_active()) return;
    ask_switch(target->id, false);          // a click on the floor never moves the camera
  }
  if (action.kind == Kind::room) {
    if (active) target->selected.clear();
    return;
  }
  const RunState& run = target->session->run();
  target->selected = action.agent;
  if (action.kind == Kind::bubble) {
    target->agent_windows.open_activity(run, action.agent);
  } else if (run.agent(action.agent)) {
    target->focus_reports = true;
    ImGui::SetWindowFocus("Agent");
  }
}

void Panels::new_office_item() {
  const bool room = next_slot().has_value();
  ImGui::BeginDisabled(command_modal_active() || !room);
  if (ImGui::MenuItem("New office")) {
    if (demo_) {
      std::vector<std::string> used;
      for (const auto& office : offices_) used.push_back(office->session->workspace());
      new_office_ = NewOffice{demo_folder(used), {}, {}};
    } else {
      new_office_dialog_.open(window_, session().workspace());
    }
  }
  ImGui::EndDisabled();
  if (!room && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("At most %d offices can be open.", kMaxOffices);
  }
}

namespace {

// A menu entry that says why it is disabled.
void explain(const std::string& reason) {
  if (!reason.empty() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", reason.c_str());
  }
}

bool menu_entry(const char* label, const std::string& blocked) {
  const bool chosen = ImGui::MenuItem(label, nullptr, false, blocked.empty());
  explain(blocked);
  return chosen;
}

// Where a dialog for workspace files starts: beside the open one, else in the main folder.
std::string dialog_start(const Workspace& workspace) {
  if (!workspace.file.empty() && !workspace.untitled) {
    return path_to_utf8(path_from_utf8(workspace.file).parent_path());
  }
  const std::vector<WorkspaceFolder> folders = existing_folders(workspace.folders);
  return folders.empty() ? "" : folders.front().path;
}

// A path that is too long loses its beginning, as its end says more.
std::string fit_path(std::string_view path, float width) {
  if (ImGui::CalcTextSize(path.data(), path.data() + path.size()).x <= width) return std::string(path);
  std::string text;
  do {
    path.remove_prefix(1);
    while (!path.empty() && (static_cast<unsigned char>(path.front()) & 0xC0) == 0x80) path.remove_prefix(1);
    text = "..." + std::string(path);
  } while (!path.empty() && ImGui::CalcTextSize(text.c_str()).x > width);
  return text;
}

}  // namespace

void Panels::workspace_menu() {
  if (!ImGui::BeginMenu("Workspace", !command_modal_active())) return;
  const Workspace workspace = session().workspace_info();
  const WorkspaceBlocks blocks = workspace_blocks(workspace, session().busy(), demo_);
  if (menu_entry("Open Workspace from File...", blocks.open)) open_dialog(DialogKind::open_workspace);
  const std::string full = "At most " + std::to_string(kMaxOffices) + " offices can be open.";
  if (menu_entry("Open Workspace in New Office...", demo_ ? "Not available in demo mode" : next_slot() ? "" : full)) {
    new_office_dialog_.open(window_, dialog_start(workspace), DialogKind::open_workspace);
  }
  recent_menu(blocks.open);
  ImGui::Separator();
  if (menu_entry("Add Folder to Workspace...", blocks.add)) open_dialog(DialogKind::add_folder);
  if (ImGui::BeginMenu("Remove Folder from Workspace", blocks.remove.empty())) {
    for (const WorkspaceFolder& folder : workspace.folders) {
      ImGui::PushID(folder.name.c_str());
      const std::string label = display_label(folder.name) + (folder.missing ? " (not found)" : "");
      if (ImGui::MenuItem(label.c_str())) {
        change_workspace({.kind = WorkspaceChangeKind::remove, .path = folder.path});
      }
      ImGui::SetItemTooltip("%s", folder.path.c_str());
      ImGui::PopID();
    }
    ImGui::EndMenu();
  } else {
    explain(blocks.remove);
  }
  if (menu_entry("Save Workspace As...", blocks.save_as)) open_dialog(DialogKind::save_workspace);
  ImGui::EndMenu();
}

void Panels::recent_menu(const std::string& blocked) {
  if (!ImGui::BeginMenu("Open Recent", blocked.empty())) {
    explain(blocked);
    return;
  }
  if (ImGui::IsWindowAppearing() && !recent_check_.valid()) {
    recent_check_ = check_on_worker([entries = session().config().recent_workspaces,
                                     directory = data_dir(options_.host) / "workspaces"] {
      std::vector<RecentWorkspace> recent;
      std::error_code ec;
      const auto untitled = weakly_real_path(directory, ec);
      for (const auto& entry : entries) {
        const auto path = path_from_utf8(entry);
        if (!ec && is_workspace_file(entry)) {
          std::error_code parent_error;
          const auto parent = weakly_real_path(path.parent_path(), parent_error);
          if (!parent_error && same_path(path_to_utf8(parent), path_to_utf8(untitled))) {
            std::string ignored;
            if (const auto loaded = load_workspace(path, ignored)) {
              recent.push_back({entry, folders_title(loaded->folders) + " (Untitled)"});
            }
            continue;
          }
        }
        recent.push_back({entry, entry});
      }
      return recent;
    });
  }
  if (check_ready(recent_check_)) recent_ = recent_check_.get();
  if (recent_check_.valid()) ImGui::TextDisabled("Loading recent workspaces...");
  else if (recent_.empty()) ImGui::TextDisabled("No recent workspaces");
  const float width = std::min(px(420), ImGui::GetMainViewport()->WorkSize.x * 0.5f);
  std::string chosen;
  for (std::size_t i = 0; !recent_check_.valid() && i < recent_.size(); ++i) {
    ImGui::PushID(static_cast<int>(i));
    if (ImGui::MenuItem(display_label(fit_path(recent_[i].title, width)).c_str())) chosen = recent_[i].path;
    ImGui::SetItemTooltip("%s", recent_[i].path.c_str());
    ImGui::PopID();
  }
  ImGui::EndMenu();
  if (!chosen.empty()) open_workspace(chosen);
}

bool Panels::begin_office_menu(const char* label) const {
  const bool any_waiting = std::ranges::any_of(offices_, [](const auto& office) {
    return office->sign.tone == SignTone::waiting;
  });
  if (any_waiting) ImGui::PushStyleColor(ImGuiCol_Text, rgba(gold));
  const bool open = ImGui::BeginMenu(label);
  if (any_waiting) ImGui::PopStyleColor();
  return open;
}

void Panels::office_popup_tabs() {
  for (const Office* const office : by_slot()) {
    if (office_tab(*office, px(180))) ImGui::CloseCurrentPopup();
  }
}

// Horizontal ImGui menu items include spacing on each side of the text.
static float menu_item_width(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x + 2 * ImGui::GetStyle().ItemSpacing.x;
}

// The menu bar is shared, so it is outside the ids of the office.
void Panels::office_menu(float right) {
  const bool modal = command_modal_active();
  if (!several()) {
    office_tab_scroll_ = 0;
    return;
  }

  const std::vector<Office*> ordered = by_slot();
  const float gap = px(4);
  const float count = static_cast<float>(ordered.size());
  const float min_tab = px(60);
  const float min_total = count * min_tab + (count - 1) * gap;
  const float avail = std::min(ImGui::GetContentRegionAvail().x,
                               right - ImGui::GetCursorScreenPos().x) - px(12);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px(8));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, ImGui::GetStyle().ItemSpacing.y));

  if (avail >= min_total) {
    office_tab_scroll_ = 0;
    const float width = std::floor(std::clamp((avail - (count - 1) * gap) / count, min_tab, px(150)));
    ImGui::BeginDisabled(modal);
    for (std::size_t i = 0; i < ordered.size(); ++i) {
      if (i > 0) ImGui::SameLine();
      office_tab(*ordered[i], width);
    }
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
    return;
  }

  // Narrow menu bar: keep tabs in the menu bar at 60 px minimum with < / > scroll controls,
  // or fall back to a compact Offices menu when the bar cannot fit even one 60 px tab + arrows.
  const float bar = ImGui::GetFrameHeight();
  const float arrow_w = px(18);
  const float min_scroll_w = min_tab + 2 * arrow_w + 2 * gap;
  if (avail < min_scroll_w) {
    ImGui::PopStyleVar();
    ImGui::BeginDisabled(modal);
    const float menu_avail = right - ImGui::GetCursorScreenPos().x;
    const char* const label = menu_avail >= menu_item_width("Offices")
                                  ? "Offices###offices"
                                  : ICON_FA_ELLIPSIS "###offices";
    if (begin_office_menu(label)) {
      office_popup_tabs();
      ImGui::EndMenu();
    }
    ImGui::EndDisabled();
    return;
  }

  const float viewport_w = std::floor(avail - 2 * arrow_w - 2 * gap);
  const float max_scroll = std::max(0.0f, min_total - viewport_w);
  const float step = min_tab + gap;
  if (switched_) {
    for (std::size_t i = 0; i < ordered.size(); ++i) {
      if (ordered[i] != office_) continue;
      const float left = static_cast<float>(i) * step;
      if (left < office_tab_scroll_) office_tab_scroll_ = left;
      else if (left + min_tab > office_tab_scroll_ + viewport_w) {
        office_tab_scroll_ = left + min_tab - viewport_w;
      }
      break;
    }
  }
  office_tab_scroll_ = std::clamp(office_tab_scroll_, 0.0f, max_scroll);

  const auto scroll_arrow = [&](const char* id, const char* tip, bool left, bool disabled) {
    ImGui::BeginDisabled(modal || disabled);
    const bool clicked = ImGui::InvisibleButton(id, {arrow_w, bar}, ImGuiButtonFlags_EnableNav);
    const bool hot = ImGui::IsItemHovered();
    const bool focus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    if (hot || focus) ImGui::SetTooltip("%s", tip);
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float height = std::round(bar - px(4));
    const ImVec2 box_min{min.x, std::round(min.y + (bar - height) / 2)};
    const ImVec2 box_max{max.x, box_min.y + height};
    ImDrawList* const list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, box_min, box_max, px(4),
                  packed(hot ? chrome::hover : chrome::tab, disabled ? 0.5f : 1.0f),
                  focus ? packed(cyan) : packed(gold_deep, disabled ? 0.35f : 0.6f));
    const ImVec2 c{(box_min.x + box_max.x) / 2, (box_min.y + box_max.y) / 2};
    const float dx = px(3), dy = px(4);
    const ImU32 ink = ImGui::GetColorU32(rgba(hot ? ivory : ivory_shade, disabled ? 0.45f : 0.9f));
    if (left) {
      list->AddLine({c.x + dx / 2, c.y - dy}, {c.x - dx / 2, c.y}, ink, px(1.5f));
      list->AddLine({c.x - dx / 2, c.y}, {c.x + dx / 2, c.y + dy}, ink, px(1.5f));
    } else {
      list->AddLine({c.x - dx / 2, c.y - dy}, {c.x + dx / 2, c.y}, ink, px(1.5f));
      list->AddLine({c.x + dx / 2, c.y}, {c.x - dx / 2, c.y + dy}, ink, px(1.5f));
    }
    ImGui::EndDisabled();
    return clicked;
  };

  if (scroll_arrow("##tabs_left", "Earlier offices", true, office_tab_scroll_ <= 0.5f)) {
    office_tab_scroll_ = std::max(0.0f, office_tab_scroll_ - step);
  }
  ImGui::SameLine();

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::BeginChild("##office_tabs", {viewport_w, bar}, ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                        ImGuiWindowFlags_NoBackground);
  ImGui::SetScrollX(office_tab_scroll_);
  if (!modal && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
      ImGui::GetIO().MouseWheel != 0) {
    office_tab_scroll_ = std::clamp(office_tab_scroll_ - ImGui::GetIO().MouseWheel * step, 0.0f, max_scroll);
    ImGui::SetScrollX(office_tab_scroll_);
  }
  ImGui::BeginDisabled(modal);
  for (std::size_t i = 0; i < ordered.size(); ++i) {
    if (i > 0) ImGui::SameLine();
    office_tab(*ordered[i], min_tab);
  }
  ImGui::EndDisabled();
  ImGui::EndChild();
  ImGui::PopStyleVar();

  ImGui::SameLine();
  if (scroll_arrow("##tabs_right", "More offices", false, office_tab_scroll_ >= max_scroll - 0.5f)) {
    office_tab_scroll_ = std::min(max_scroll, office_tab_scroll_ + step);
  }
  ImGui::PopStyleVar();
}

bool Panels::office_tab(const Office& office, float width) {
  const bool active = &office == office_, waiting = office.sign.tone == SignTone::waiting;
  const float close_w = px(20), pad = px(7), mark = px(15);
  const float bar = ImGui::GetFrameHeight(), height = std::round(bar - px(4));
  ImGui::PushID(office.slot);
  const ImVec2 min{ImGui::GetCursorScreenPos().x, std::round(ImGui::GetCursorScreenPos().y + (bar - height) / 2)};
  const ImVec2 max{min.x + width, min.y + height};
  ImDrawList* const list = ImGui::GetWindowDrawList();
  list->ChannelsSplit(2);                   // the buttons decide how the tab under them looks
  list->ChannelsSetCurrent(1);

  bool acted = false;
  const float line = ImGui::GetTextLineHeight(), middle = (min.y + max.y) / 2;
  const auto focused = [] { return ImGui::IsItemFocused() && ImGui::GetIO().NavVisible; };
  if (ImGui::InvisibleButton("office", {width - close_w, bar}, ImGuiButtonFlags_EnableNav)) {
    ask_switch(office.id, true);
    acted = true;
  }
  const bool tab_hot = ImGui::IsItemHovered(), tab_focus = focused();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) || tab_focus) {
    const std::string folders = folder_lines(office.session->workspace_info().folders);
    ImGui::SetTooltip("%s\n%s\n%s", office.name.c_str(), folders.empty() ? "No folder" : folders.c_str(),
                      office.sign.status.c_str());
  }
  ImGui::SameLine(0, 0);
  if (ImGui::InvisibleButton("close", {close_w, bar}, ImGuiButtonFlags_EnableNav)) {
    ask_close(office.id);
    acted = true;
  }
  const bool close_hot = ImGui::IsItemHovered(), close_focus = focused();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) || close_focus) ImGui::SetTooltip("Close this office");

  if (waiting) {
    list->AddText(fonts().text, px(kSmallSize), {min.x + pad - px(1), middle - px(kSmallSize) / 2},
                  packed(sign_colour(office.sign.tone)), ICON_FA_BELL);
  } else {
    draw_status(list, {min.x + pad + px(5), middle}, px(5), sign_mark(office.sign.tone), now_ms_);
  }
  const float text_x = min.x + pad + mark;
  list->AddText({text_x, middle - line / 2}, ImGui::GetColorU32(rgba(active ? ivory : ivory_shade)),
                fit_text(office.name, max.x - close_w - text_x).c_str());
  const ImVec2 centre{max.x - close_w / 2 - px(1), middle};
  const float arm = px(3.5f);
  const ImU32 cross = close_hot || close_focus ? packed(palette::error) : ImGui::GetColorU32(rgba(ivory_shade, 0.8f));
  list->AddLine({centre.x - arm, centre.y - arm}, {centre.x + arm, centre.y + arm}, cross, px(1.4f));
  list->AddLine({centre.x - arm, centre.y + arm}, {centre.x + arm, centre.y - arm}, cross, px(1.4f));

  list->ChannelsSetCurrent(0);
  const bool lit = tab_hot || close_hot;
  draw_cut_rect(list, min, max, px(5), packed(active ? navy : lit ? chrome::hover : chrome::tab),
                tab_focus || close_focus ? packed(cyan) : active ? packed(gold) : packed(gold_deep, 0.6f));
  list->ChannelsMerge();
  ImGui::PopID();
  return acted;
}

const UpdateStatus& Panels::update_status() const {
  if (update_demo_) {
    static const UpdateStatus sample = read_update("0.0.4", {200, R"({"tag_name":"v0.0.5"})"});
    return sample;
  }
  return update_check_.status();
}

void Panels::version_item(const std::string& label, float x, float y, float width, bool available) {
  const float height = ImGui::GetFrameHeight();
  ImGui::SetCursorScreenPos({x, y});
  ImGui::BeginDisabled(command_modal_active());
  const bool clicked = ImGui::InvisibleButton("##version", {width, height}, ImGuiButtonFlags_EnableNav);
  const bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
  const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
  const auto tint = available ? (hot ? cyan_core : cyan) : (hot ? ivory : ivory_shade);
  ImGui::GetWindowDrawList()->AddText(fonts().text, px(kSmallSize),
                                     {min.x + px(6), min.y + (height - px(kSmallSize)) / 2},
                                     ImGui::GetColorU32(rgba(tint)), label.c_str());
  if (!available) {
    ImGui::SetItemTooltip("%s", version_ == "0.0.0" ? "Local development build"
                                                    : ("Nexus " + version_).c_str());
    if (clicked) focus_settings_ = true;
  } else if (clicked) {
    ImGui::OpenPopup("##update");
  }
  ImGui::EndDisabled();
  if (!available) return;

  ImGui::SetNextWindowPos(max, ImGuiCond_Appearing, {1, 0});
  if (ImGui::BeginPopup("##update")) {
    const UpdateStatus& status = update_status();
    small_text(cyan, "Nexus " + status.latest + " is available");
    small_text(ivory_shade, "You have " + version_ + ".");
    if (cut_button("Open download page", ButtonKind::normal)) {
      OpenURL(status.url.c_str());
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (cut_button("Later", ButtonKind::normal)) {
      update_dismissed_ = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void Panels::floor_panel() {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, rgba(void_blue));
  const bool visible =
      ImGui::Begin("Floor", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  if (visible) {
    ImGui::PushStyleColor(ImGuiCol_Header, rgba(chrome::hover));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, rgba(chrome::hover));
    if (ImGui::BeginMenuBar()) {
      const ImRect bar = ImGui::GetCurrentWindow()->MenuBarRect();   // on a shelf, like the tabs
      ImGui::GetWindowDrawList()->AddRectFilled({bar.Min.x, bar.Max.y - std::round(px(chrome::kShelf))},
                                                bar.Max, packed(navy));
      const auto fixed_items = [&] {
        office_->agent_windows.menu();
        if (ImGui::BeginMenu("View")) {
          if (ImGui::MenuItem("Code Editor")) request_editor_open(editor_state_);
          if (ImGui::MenuItem(kSourceControlWindowName)) request_editor_open(source_control_state_);
          ImGui::EndMenu();
        }
        workspace_menu();
        new_office_item();
      };
      const float right = ImGui::GetCurrentWindow()->ClipRect.Max.x;
      const ImVec2 start = ImGui::GetCursorScreenPos();
      const float menu_avail = right - start.x;
      const float fixed_width = menu_item_width("Windows") + menu_item_width("View") +
                                menu_item_width("Workspace") + menu_item_width("New office");
      const float offices_width = several() ? px(8) + menu_item_width(ICON_FA_ELLIPSIS) : 0;
      const bool available = update_status().state == UpdateState::available && !update_dismissed_;
      const std::string label = available ? "Update " + update_status().latest :
                                version_ == "0.0.0" ? "dev" : "v" + version_;
      ImGui::PushFont(fonts().text, kSmallSize);
      const float version_width = std::ceil(ImGui::CalcTextSize(label.c_str()).x) + px(12);
      ImGui::PopFont();
      const float version_x = std::floor(right - version_width);
      const float version_left = version_x - px(4);
      bool show_version;
      if (menu_avail >= fixed_width + offices_width) {
        fixed_items();
        show_version = version_left - ImGui::GetCursorScreenPos().x >= offices_width;
        office_menu(show_version ? version_left : right);
      } else {
        const bool icon_only = menu_avail < menu_item_width("Menu");
        if (icon_only) ImGui::PushStyleVarX(ImGuiStyleVar_ItemSpacing, 0);
        const bool open = begin_office_menu(icon_only ? ICON_FA_ELLIPSIS "###floor_menu" : "Menu###floor_menu");
        if (icon_only) ImGui::PopStyleVar();
        if (open) {
          fixed_items();
          if (several()) {
            ImGui::SeparatorText("Offices");
            ImGui::BeginDisabled(command_modal_active());
            office_popup_tabs();
            ImGui::EndDisabled();
          }
          ImGui::EndMenu();
        } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
          ImGui::SetTooltip("Floor menu");
        }
        show_version = ImGui::GetCursorScreenPos().x <= version_left;
      }
      if (show_version) version_item(label, version_x, start.y, version_width, available);
      ImGui::EndMenuBar();
    }
    ImGui::PopStyleColor(2);
    const OfficeIds ids(office_->slot);
    const ImVec2 origin = ImGui::GetCursorScreenPos(), size = ImGui::GetContentRegionAvail();
    floor_action(floor_.draw(floor_rooms(), session().config(), now_ms_));

    ImDrawList* const list = ImGui::GetWindowDrawList();
    const ImVec2 at{origin.x + px(24), origin.y + px(16)};
    list->AddText(fonts().strong, px(kTitleSize), at, packed(gold), "T H E   N E X U S");
    const float below = at.y + px(kTitleSize) + px(8);
    list->AddRectFilledMultiColor({at.x, below}, {at.x + px(190), below + px(1.5f)}, packed(gold),
                                  packed(gold_deep, 0), packed(gold_deep, 0), packed(gold));
    const char* const keys =
        several() ? "Drag to pan    Wheel to zoom    F fits all offices    Shift+F fits this one"
                  : "Drag to pan    Wheel to zoom    F fits the room";
    ImGui::PushFont(nullptr, kSmallSize - 1);
    const ImVec2 extent = ImGui::CalcTextSize(keys);
    if (extent.x + px(48) < size.x) {
      const ImVec2 corner{origin.x + size.x - extent.x - px(20), origin.y + size.y - extent.y - px(10)};
      list->AddRectFilled({corner.x - px(8), corner.y - px(3)},
                          {corner.x + extent.x + px(8), corner.y + extent.y + px(3)},
                          packed(void_blue, 0.75f));
      list->AddText(corner, packed(ivory_shade, 0.6f), keys);
    }
    ImGui::PopFont();
    decorate_panel();
  }
  ImGui::End();
}

// --- Command -----------------------------------------------------------------------

Office* Panels::office_with(const std::string& file) const {
  const auto found = std::ranges::find_if(offices_, [&](const auto& office) {
    const std::string& open = office->workspace.file;
    return !open.empty() && same_path(open, file);
  });
  return found == offices_.end() ? nullptr : found->get();
}

void Panels::open_dialog(DialogKind kind) {
  const Workspace& workspace = session().workspace_info();
  const bool file = kind == DialogKind::open_workspace || kind == DialogKind::save_workspace;
  office_->folder_dialog.open(window_, file ? dialog_start(workspace) : session().workspace(), kind,
                              kind == DialogKind::save_workspace ? save_name(workspace) : "");
}

void Panels::take_dialog(const std::string& path) {
  using Kind = WorkspaceChangeKind;
  switch (office_->folder_dialog.kind()) {
    case DialogKind::folder:
      office_->workspace_draft = path;
      open_workspace(path);
      break;
    case DialogKind::open_workspace: open_workspace(path); break;
    case DialogKind::add_folder: change_workspace({.kind = Kind::add, .path = path}); break;
    case DialogKind::save_workspace: change_workspace({.kind = Kind::save_as, .path = path}); break;
  }
}

void Panels::open_workspace(const std::string& path, bool new_office) {
  if (!new_office && session().busy()) {
    office_->workspace_error = "A run is active";
    return;
  }
  check_open(path, new_office,
             is_workspace_file(path) && must_confirm(session().config().recent_workspaces, path));
}

namespace {

// On a worker: what the editor needs to know of the folders.
std::vector<PreparedWorkspaceRoot> prepare_roots(const std::vector<WorkspaceFolder>& folders) {
  std::vector<PreparedWorkspaceRoot> roots;
  for (const WorkspaceFolder& folder : existing_folders(folders)) {
    roots.push_back(prepare_workspace_root(path_from_utf8(folder.path)));
  }
  return roots;
}

// On a worker: the folders that a change would leave, as the file is now. Null: it cannot be read.
std::optional<std::vector<WorkspaceFolder>> staying_folders(const Workspace& current,
                                                            const Office::PendingChange& change,
                                                            std::string& problem) {
  std::vector<WorkspaceFolder> folders = current.folders;
  if (!current.file.empty()) {
    auto loaded = load_workspace(path_from_utf8(current.file), problem);
    if (!loaded) return std::nullopt;
    folders = std::move(loaded->folders);
  } else {
    std::error_code ignored;
    for (WorkspaceFolder& folder : folders) {
      folder.missing = !std::filesystem::is_directory(path_from_utf8(folder.path), ignored);
    }
  }
  if (change.kind == WorkspaceChangeKind::remove) {
    std::erase_if(folders, [&](const WorkspaceFolder& folder) { return same_path(folder.path, change.path); });
  }
  return folders;
}

bool holds(const std::vector<WorkspaceFolder>& folders, const std::string& path) {
  return std::ranges::any_of(folders, [&](const WorkspaceFolder& folder) {
    return !folder.missing && same_path(folder.path, path);
  });
}

// Nothing is lost, or only what the user has said to discard.
bool answered(const Office::PendingChange& change, const std::vector<WorkspaceFolder>& leaving) {
  return std::ranges::all_of(leaving, [&](const WorkspaceFolder& folder) {
    return change.discard && holds(change.leaving, folder.path);
  });
}

}  // namespace

void Panels::workspace_problem(Office& office, std::string text) {
  office.workspace_error = std::move(text);
  office.show_prompt_tab = true;            // where the error is
}

// ask: the file is new to the user. confirmed: what the user has agreed to.
void Panels::check_open(std::string path, bool new_office, bool ask, std::optional<Opening> confirmed) {
  if (workspace_check_) return;
  office_->workspace_error = "Loading workspace...";
  workspace_check_ = {office_->id, new_office,
                      check_on_worker([host = options_.host, path = std::move(path), new_office, ask,
                                       chat = office_->session->chat_folder_paths(),
                                       confirmed = std::move(confirmed)] {
    WorkspaceCheck result;
    result.change.path = path;
    if (is_workspace_file(path)) result.file = canonical_workspace_file(path);
    auto prepared = prepare_workspace_open(host, path, result.error, !ask || confirmed.has_value());
    if (!prepared) return result;
    const Workspace& found = prepared->workspace;
    result.file = found.file;
    if (ask && !(confirmed && same_path(confirmed->path, found.file) &&
                 confirmed->folders == found.folders)) {
      result.confirmation = Opening{found.file, found.folders, new_office};
      return result;                        // without the lock, so that others can go on writing
    }
    result.change.prepared_roots = prepare_roots(found.folders);
    if (!new_office) look_up_chat_folders(*prepared, chat);
    result.change.prepared = std::move(prepared);
    return result;
  })};
}

void Panels::change_workspace(Office::PendingChange change) {
  if (workspace_check_) return;
  if (demo_ || session().busy()) {
    workspace_problem(*office_, demo_ ? "Not available in demo mode" : "A run is active");
    return;
  }
  // Any change of a file also brings in what others have changed in it, and that can drop a folder.
  const bool may_lose_files = office_->tools->has_dirty() &&
      (change.kind == WorkspaceChangeKind::remove || !office_->workspace.file.empty());
  if (!may_lose_files) {
    write_change(std::move(change));
    return;
  }
  office_->workspace_error = "Checking workspace folders...";
  workspace_check_ = {office_->id, false,
                      check_on_worker([change = std::move(change), current = office_->workspace]() mutable {
    WorkspaceCheck result;
    result.change = std::move(change);
    result.staying = staying_folders(current, result.change, result.error);
    return result;
  })};
}

void Panels::write_change(Office::PendingChange change) {
  if (workspace_check_) return;
  WorkspaceRequest request{.kind = change.kind, .path = change.path};
  for (const auto& office : offices_) {
    if (office.get() != office_ && !office->workspace.file.empty()) {
      request.open_elsewhere_files.push_back(office->workspace.file);
    }
  }
  // Folders with unsaved files that nobody was asked about. The file may have lost them since. No
  // others get any until the change is applied, because the editor is disabled.
  for (const WorkspaceFolder& folder : existing_folders(office_->workspace.folders)) {
    if (!(change.discard && holds(change.leaving, folder.path)) &&
        office_->tools->has_dirty_in(folder.path)) {
      request.keep.push_back(folder.path);
    }
  }
  request.now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
  if (change.kind == WorkspaceChangeKind::add) request.untitled = std::make_shared<UntitledFile>();
  change.untitled = request.untitled;
  office_->workspace_error = "Changing the workspace...";
  const std::shared_ptr<UntitledFile> untitled = request.untitled;
  workspace_check_ = {office_->id, false,
                      check_on_worker([host = options_.host, current = office_->workspace,
                                       change = std::move(change), request = std::move(request),
                                       chat = office_->session->chat_folder_paths()]() mutable {
    WorkspaceCheck result;
    result.change = std::move(change);
    const std::vector<std::string>& keep = request.keep;
    auto prepared = prepare_workspace_change(host, current, request, result.error);
    if (!prepared) {
      std::string ignored;                  // nothing is written. Ask again if one of `keep` is lost
      auto staying = keep.empty() ? std::nullopt : staying_folders(current, result.change, ignored);
      if (staying && !std::ranges::all_of(keep, [&](const auto& path) { return holds(*staying, path); })) {
        result.error.clear();
        result.staying = std::move(staying);
      }
      return result;
    }
    result.change.prepared_roots = prepare_roots(prepared->workspace.folders);
    look_up_chat_folders(*prepared, chat);
    result.change.prepared = std::move(prepared);
    return result;
  }), true, untitled};
}

void Panels::poll_workspace_check() {
  if (!workspace_check_ || !check_ready(workspace_check_->result)) return;
  RunningCheck check = *std::exchange(workspace_check_, std::nullopt);
  WorkspaceCheck result = check.result.get();
  Office* const office = find_office(check.office);
  if (!office) return;
  office->workspace_error.clear();
  Office* const owner = office_with(result.file);
  const bool elsewhere = owner && (check.new_office || owner != office);
  if (!result.error.empty() && !elsewhere) {   // what another office has open need not be readable
    workspace_problem(*office, std::move(result.error));
    return;
  }
  const bool written = result.change.prepared && result.change.kind != WorkspaceChangeKind::open;
  if (closing_ || close_asked_) {           // no further question
    if (!written) return;                   // nothing has changed
    if (!result.change.prepared->created_untitled.empty()) {
      result.change.untitled->drop();
      workspace_problem(*office, "The folder was not added, because closing had begun");
      return;
    }
    // The user may still cancel the closing, so the office follows its file.
    apply_change(*office, std::move(result.change));
    return;
  }
  if (office != office_) switch_to(*office);   // a question about closing has shown another one

  if (written) {                            // all questions came before
    apply_change(*office, std::move(result.change));
    return;
  }
  if (result.staying) {
    ask_or_apply(*office, std::move(result.change), *result.staying);
    return;
  }
  if (elsewhere) {
    office->workspace_draft = field_text(office->workspace);
    // Processing is at the start of the frame, before drawing any office.
    floor_.reveal(owner->slot, now_ms_);
    switch_to(*owner);
    return;
  }
  if (result.confirmation) {
    if (owner) check_open(result.file, false, false);   // this office has it open, so the user knows it
    else opening_ = std::move(result.confirmation);
    return;
  }
  if (check.new_office) {
    new_office_ = NewOffice{{}, std::move(result.change.prepared), std::move(result.change.prepared_roots)};
    return;
  }
  const std::vector<WorkspaceFolder> staying = result.change.prepared->workspace.folders;
  ask_or_apply(*office, std::move(result.change), staying);
}

// The folders with unsaved files that are not among the staying ones.
std::vector<WorkspaceFolder> Panels::leaving_folders(const Office& office,
                                                     const std::vector<WorkspaceFolder>& staying) {
  std::vector<WorkspaceFolder> leaving = existing_folders(office.workspace.folders);
  std::erase_if(leaving, [&](const WorkspaceFolder& folder) {
    return holds(staying, folder.path) || !office.tools->has_dirty_in(folder.path);
  });
  return leaving;
}

// Asks about the unsaved files in them, if the user has not said yet to discard them.
void Panels::ask_or_apply(Office& office, Office::PendingChange change,
                          const std::vector<WorkspaceFolder>& staying) {
  if (office.session->busy()) {
    workspace_problem(office, "A run is active");
    return;
  }
  std::vector<WorkspaceFolder> leaving = leaving_folders(office, staying);
  const bool settled = answered(change, leaving);
  change.leaving = std::move(leaving);
  if (settled) {
    if (change.prepared) apply_change(office, std::move(change));
    else write_change(std::move(change));
    return;
  }
  change.discard = false;
  change.question = "Save changes before opening another workspace?";
  if (change.kind != WorkspaceChangeKind::open || office_with(change.prepared->workspace.file) == &office) {
    std::string names;
    for (const auto& folder : change.leaving) names += (names.empty() ? "" : ", ") + folder.name;
    change.question = "Save changes in " + names + " before removing " +
                      (change.leaving.size() == 1 ? "it" : "them") + " from the workspace?";
  }
  office.pending_change = std::move(change);
}

// No disk access but the settings and Nexus's own untitled files.
void Panels::apply_change(Office& office, Office::PendingChange change) {
  office.workspace_error.clear();
  std::string problem;
  if (!office.session->apply_workspace_change(*change.prepared, problem)) {
    workspace_problem(office, std::move(problem));
    return;
  }
  if (change.untitled) change.untitled->keep();
  // Only now, so that nothing is lost when the change fails.
  std::string ignored;
  for (const WorkspaceFolder& folder : change.leaving) {
    if (change.discard) office.tools->resolve_dirty_in(folder.path, DirtyChoice::discard, ignored);
  }
  if (office.follow_workspace(change.prepared_roots)) {
    clear_attachments(office.prompt_attachments);
    clear_attachments(office.steering_attachments);
    if (&office == office_) clear_attachment_feedback();
  }
  office.workspace_draft = field_text(office.workspace);
}

std::string Panels::composer_provider(const Continuation& chat) const {
  const std::string usual = chat.mode == ContinueMode::none || chat.provider.empty()
                                ? session().next_lead() : chat.provider;
  // A chat goes on with the provider that holds its session, unless its text is sent again.
  return office_->lead.empty() || chat.mode == ContinueMode::resume ? usual : office_->lead;
}

ComposerView Panels::composer() const {
  const Continuation chat = session().continuation();
  return composer_view(chat, session().run().status, session().busy(),
                       draft_sendable(office_->prompt, office_->prompt_attachments),
                       provider_label(session().config(), composer_provider(chat)),
                       target_text(session().target_folders()));
}

void Panels::start_new_chat() {
  office_->submit_error.clear();
  office_->history_error.clear();
  if (!session().new_chat(office_->submit_error)) return;
  office_->lead.clear();
  office_->selected.clear();
  office_->last_steering_id.clear();
  read_histories_again();
  office_->focus_prompt = true;
}

void Panels::submit(bool steering, bool fresh_session) {
  office_->submit_error.clear();
  office_->attachment_error.clear();
  office_->attachment_note.clear();
  office_->attachment_note_until_ms = 0;
  if (steering) {
    std::string id;
    if (session().steer(compose_message(office_->steering, office_->steering_attachments), id, office_->submit_error)) {
      office_->steering.clear();
      clear_attachments(office_->steering_attachments);
      office_->attachment_error.clear();
      office_->attachment_note.clear();
      office_->attachment_note_until_ms = 0;
      office_->last_steering_id = std::move(id);
      office_->agent_windows.open_activity(session().run(), {}, false);
    }
    return;
  }
  SubmitRequest request;
  request.prompt = compose_message(office_->prompt, office_->prompt_attachments);
  if (composer().blocked) return;            // never a new chat in place of the shown one
  const Continuation chat = session().continuation();
  request.lead = chat.mode == ContinueMode::resume ? "" : office_->lead;
  request.continue_conversation = chat.mode != ContinueMode::none;
  request.fresh_session = fresh_session;
  if (session().submit(request, office_->submit_error)) {
    office_->prompt.clear();
    clear_attachments(office_->prompt_attachments);
    office_->attachment_error.clear();
    office_->attachment_note.clear();
    office_->attachment_note_until_ms = 0;
    office_->last_steering_id.clear();
    office_->submit_error.clear();
    office_->selected.clear();
  }
}

void Panels::clear_attachment_feedback() {
  office_->attachment_error.clear();
  office_->attachment_note.clear();
  office_->attachment_note_until_ms = 0;
}

void Panels::paste_attachment(bool steering) {
  const ClipboardReadResult result = read_clipboard_image();
  if (result.status == ClipboardReadStatus::none) return;   // ordinary text paste
  // Claim V before the text widget sees it so InputTextMultiline does not paste text too.
  ImGui::SetKeyOwner(ImGuiKey_V, ImGui::GetID("##screenshot_paste_owner"),
                     ImGuiInputFlags_LockThisFrame | ImGuiInputFlags_LockUntilRelease);
  AttachmentDraft& draft = steering ? office_->steering_attachments : office_->prompt_attachments;
  if (result.status == ClipboardReadStatus::error) {
    office_->attachment_error = result.error;
    office_->attachment_note.clear();
    office_->attachment_note_until_ms = 0;
    return;
  }
  if (!can_add_attachment(draft)) {
    office_->attachment_error = std::string(kErrorTooManyAttachments);
    office_->attachment_note.clear();
    office_->attachment_note_until_ms = 0;
    return;
  }
  std::string save_error;
  std::optional<Attachment> saved =
      save_screenshot(path_from_utf8(session().target_workspace()), result.image, now_ms_, save_error);
  if (!saved) {
    office_->attachment_error = save_error;
    office_->attachment_note.clear();
    office_->attachment_note_until_ms = 0;
    return;
  }
  if (session().target_folders().size() > 1) {   // then a relative path could be of any folder
    saved->absolute_path = session().target_workspace() + "/" + saved->relative_path;
    saved->absolute_path = forward_slashes(saved->absolute_path);
  }
  if (!add_attachment(draft, *saved, save_error)) {
    office_->attachment_error = save_error;
    office_->attachment_note.clear();
    office_->attachment_note_until_ms = 0;
    return;
  }
  office_->attachment_error.clear();
  office_->submit_error.clear();
  office_->attachment_note = "Screenshot attached: " + saved->filename;
  office_->attachment_note_until_ms = now_ms_ + 4000;
}

float Panels::attachment_chips_height(const AttachmentDraft& draft, float width) const {
  return chip_rows_height(draft, width);
}

bool Panels::attachment_chips(AttachmentDraft& draft, float width, bool refocus_field) {
  if (draft.items.empty()) return false;
  const float available = std::max(width, px(80));
  const ImVec2 start = ImGui::GetCursorScreenPos();
  const float gap_x = px(6), gap_y = px(6);
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float text_size = px(kSmallSize);
  std::size_t remove_index = draft.items.size();
  float x = 0, y = 0, row_h = 0;
  ImGui::PushID(refocus_field ? "##field_chips" : "##unsent_chips");
  for (std::size_t i = 0; i < draft.items.size(); ++i) {
    const Attachment& item = draft.items[i];
    const ChipParts part = chip_parts(item, available);
    if (x > 0 && x + gap_x + part.width > available) {
      y += row_h + gap_y;
      x = 0;
      row_h = 0;
    }
    if (x > 0) x += gap_x;
    const ImVec2 min{start.x + x, start.y + y};
    const ImVec2 max{min.x + part.width, min.y + part.height};
    const float cut = std::min(px(8), part.height * 0.3f);
    const float button_x = max.x - part.pad - part.remove_w;
    const ImVec2 button_min{button_x, min.y + (part.height - part.remove_w) / 2};
    const ImVec2 button_max{button_x + part.remove_w, button_min.y + part.remove_w};

    ImGui::PushID(static_cast<int>(i));
    ImGui::SetCursorScreenPos(min);
    const float body_w = std::max(px(8), button_x - part.remove_gap - min.x);
    ImGui::InvisibleButton("chip", {body_w, part.height});
    const bool hot = ImGui::IsItemHovered();
    ImGui::SetItemTooltip("%s\n%ux%u · %llu bytes",
                          (item.absolute_path.empty() ? item.relative_path : item.absolute_path).c_str(), item.width, item.height,
                          static_cast<unsigned long long>(item.bytes));
    ImGui::SetCursorScreenPos(button_min);
    const bool remove_clicked = ImGui::InvisibleButton("remove", {part.remove_w, part.remove_w},
                                                       ImGuiButtonFlags_EnableNav);
    const bool remove_hot = ImGui::IsItemHovered();
    const bool remove_focus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    ImGui::SetItemTooltip("Remove %s", item.filename.c_str());
    if (remove_clicked && remove_index == draft.items.size()) remove_index = i;

    const bool active = hot || remove_hot;
    draw_cut_rect(list, min, max, cut, packed(active ? slate : navy, active ? 0.85f : 0.75f),
                  packed(active ? gold : gold_deep, active ? 0.9f : 0.65f));
    const float text_y = min.y + (part.height - part.line_h) / 2;
    list->AddText(fonts().text, text_size, {min.x + part.pad, text_y}, packed(cyan), ICON_FA_IMAGE);
    list->AddText(fonts().text, text_size, {min.x + part.pad + part.icon_w + part.icon_gap, text_y},
                  packed(ivory), part.label.c_str());
    const ImVec2 centre{(button_min.x + button_max.x) / 2, (button_min.y + button_max.y) / 2};
    const float arm = part.remove_w * 0.22f;
    const ImU32 cross = remove_hot ? packed(palette::error) : packed(ivory_shade);
    list->AddLine({centre.x - arm, centre.y - arm}, {centre.x + arm, centre.y + arm}, cross, px(1.5f));
    list->AddLine({centre.x - arm, centre.y + arm}, {centre.x + arm, centre.y - arm}, cross, px(1.5f));
    if (remove_focus) {
      draw_cut_rect(list, {button_min.x - px(2), button_min.y - px(2)},
                    {button_max.x + px(2), button_max.y + px(2)}, cut, 0, packed(cyan), px(2));
    }
    ImGui::PopID();
    x += part.width;
    row_h = std::max(row_h, part.height);
  }
  ImGui::PopID();
  ImGui::SetCursorScreenPos({start.x, start.y + y + row_h + ImGui::GetStyle().ItemSpacing.y});
  if (remove_index == draft.items.size()) return false;
  remove_attachment(draft, remove_index);
  clear_attachment_feedback();
  if (refocus_field) office_->focus_prompt = true;
  return true;
}

bool Panels::prompt_field(std::string& draft, float height, bool steering) {
  constexpr float size = 18.5f;
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(16), px(12)));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, rgba(palette::field_dark));
  ImGui::PushStyleColor(ImGuiCol_NavCursor, rgba(cyan, 0));   // it has its own frame
  ImGui::PushFont(nullptr, size);
  if (std::exchange(office_->focus_prompt, false)) ImGui::SetKeyboardFocusHere();
  const bool enter = ImGui::InputTextMultiline(
      steering ? "##steering" : "##prompt", &draft, {-1, height},
      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_WordWrap);
  if (ImGui::IsItemEdited()) {
    office_->submit_error.clear();
    office_->attachment_error.clear();
  }
  if (enter) office_->focus_prompt = true;
  const bool hot = ImGui::IsItemHovered();
  const bool typing = ImGui::IsItemActive() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
  const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
  ImGui::PopFont();
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar(2);

  // The field is a child window, so its frame and invitation need one on top of it.
  ImGui::SetCursorScreenPos(min);
  ImGui::BeginChild("##over", {max.x - min.x, max.y - min.y}, ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float cut = px(10);
  list->AddTriangleFilled(min, {min.x + cut, min.y}, {min.x, min.y + cut}, packed(obsidian));
  list->AddTriangleFilled(max, {max.x - cut, max.y}, {max.x, max.y - cut}, packed(obsidian));
  draw_cut_rect(list, min, max, cut, 0, typing ? packed(cyan) : packed(gold_deep, hot ? 1.0f : 0.75f),
                typing ? px(1.6f) : 1);
  if (draft.empty()) {
    const char* const invitation = steering ? "Send an instruction to the lead."
                                   : session().can_continue()
                                       ? "What should happen next?"
                                       : "What shall we build? Describe it here, and the lead will share "
                                         "the work out.";
    list->AddText(fonts().text, px(size), {min.x + px(16) + (typing ? px(4) : 0), min.y + px(12)},
                  packed(ivory_shade, 0.72f), invitation, nullptr, max.x - min.x - px(36));
  }
  ImGui::EndChild();
  return enter && ImGui::GetIO().KeyCtrl;
}

void Panels::command_panel() {
  if (auto problem = office_->folder_dialog.take_error(); !problem.empty()) office_->workspace_error = std::move(problem);
  if (const auto path = office_->folder_dialog.take()) take_dialog(*path);
  if (begin_panel("Command")) {
    const OfficeIds ids(office_->slot);
    if (begin_tabs("command_tabs")) {
      const bool show_prompt = std::exchange(office_->show_prompt_tab, false);
      if (ImGui::BeginTabItem("Prompt", nullptr, show_prompt ? ImGuiTabItemFlags_SetSelected : 0)) {
        prompt_tab();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Terminal")) {
        office_->tools->draw_terminal(!switched_);
        ImGui::EndTabItem();
      }
      const RunState& run = session().run();
      const auto pending = session().busy() && !office_->stopping && !run.viewing_history
          ? std::ranges::count_if(run.prompts, [&](const UserPrompt& prompt) {
              return prompt_actionable(prompt, now_ms_);
            })
          : 0;
      const std::string label = pending > 0 ? "User prompts (" + std::to_string(pending) + ")"
                                            : "User prompts";
      if (ImGui::BeginTabItem((label + "###user_prompts").c_str())) {
        user_prompts_tab();
        ImGui::EndTabItem();
      }
      end_tabs();
    }
  }
  ImGui::End();
}

bool Panels::command_modal_active() const {
  return setup_ || closing_ || opening_ || workspace_check_ || office_->pending_change ||
         office_->folder_dialog.active() || new_office_dialog_.active() ||
         ImGui::GetTopMostPopupModal() != nullptr;
}

void Panels::stop_button(bool modal, float width, float height) {
  ImGui::BeginDisabled(office_->stopping || modal);
  if (cut_button(office_->stopping ? "Stopping...###stop" : "Stop###stop", ButtonKind::danger, {width, height})) {
    session().cancel();
    office_->stopping = true;
  }
  ImGui::EndDisabled();
}

void Panels::prompt_title(const UserPrompt& prompt, const std::string& state, float wrap_x) {
  const std::string name = agent_name(prompt.agent);
  const std::string agent = name == prompt.agent ? name : name + " (" + prompt.agent + ")";
  ImGui::BeginGroup();
  ImGui::PushTextWrapPos(wrap_x);
  ImGui::TextColored(rgba(gold_light), "%s", (std::string(prompt_kind_text(prompt.kind)) + " · " + agent).c_str());
  ImGui::PopTextWrapPos();
  small_text(ivory_shade, provider_label(session().config(), prompt.provider) + " · " + state);
  ImGui::EndGroup();
}

void Panels::prompt_decision(const UserPrompt& prompt, bool locked, std::optional<PromptSubmission>& submission) {
  ImGui::BeginDisabled(locked || submission.has_value());
  ImGui::BeginDisabled(!has_preview(prompt));
  if (cut_button("Allow once", ButtonKind::normal, {px(kAllowWidth), px(32)})) {
    submission = {prompt.id, PromptAction::approve_once};
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (cut_button("Deny", ButtonKind::normal, {px(kDenyWidth), px(32)})) {
    submission = {prompt.id, PromptAction::deny};
  }
  ImGui::EndDisabled();
}

// max_height limits the literal request, which then scrolls. 0 shows all of it.
void Panels::prompt_request(const UserPrompt& prompt, float max_height) {
  if (!has_preview(prompt)) {
    wrapped(palette::error, kNoPreview);
    return;
  }
  if (prompt.kind != PromptKind::question) {
    draw_code("request", prompt.text, {}, max_height);   // literal, so that formatting hides nothing
  } else if (max_height <= 0) {
    wrapped(ivory, prompt.text);
  } else {
    ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, max_height});
    if (ImGui::BeginChild("##question", {0, 0}, ImGuiChildFlags_AutoResizeY)) wrapped(ivory, prompt.text);
    ImGui::EndChild();
  }
  if (!prompt.cwd.empty()) small_text(ivory_shade, ICON_FA_FOLDER_OPEN "  " + prompt.cwd, true);
  if (prompt.kind == PromptKind::command) small_text(gold_light, kCommandWarning, true);
}

void Panels::prompt_reply_field(const UserPrompt& prompt, bool locked) {
  auto& response = office_->prompt_responses[prompt.id];
  ImGui::BeginDisabled(locked || !has_preview(prompt));
  wrapped(ivory_shade, "Reply");
  ImGui::InputTextMultiline("##reply", &response.reply, {-1, px(kReplyHeight)}, ImGuiInputTextFlags_WordWrap);
  if (ImGui::IsItemEdited()) response.error.clear();
  ImGui::EndDisabled();
}

void Panels::prompt_reply_button(const UserPrompt& prompt, bool locked,
                                 std::optional<PromptSubmission>& submission) {
  const bool blank = office_->prompt_responses[prompt.id].reply.find_first_not_of(" \t\r\n") == std::string::npos;
  ImGui::BeginDisabled(locked || submission.has_value() || blank || !has_preview(prompt));
  if (cut_button("Send reply", ButtonKind::main, {0, px(32)})) submission = {prompt.id, PromptAction::answer};
  ImGui::EndDisabled();
}

const std::string* Panels::prompt_error(const UserPrompt& prompt) const {
  const auto response = office_->prompt_responses.find(prompt.id);
  if (response == office_->prompt_responses.end() || response->second.error.empty()) return nullptr;
  return &response->second.error;
}

// Session can pump and change the prompt list when it consumes a response.
void Panels::send_response(const PromptSubmission& submission) {
  const auto& [id, action] = submission;
  auto& response = office_->prompt_responses[id];
  const std::string_view answer = action == PromptAction::answer ? response.reply : std::string_view{};
  if (session().respond_to_prompt(id, action, answer, response.error)) office_->prompt_responses.erase(id);
}

void Panels::user_prompts_tab() {
  const bool modal = command_modal_active();
  if (session().busy()) stop_button(modal, px(100), px(26));

  const RunState& run = session().run();
  const bool live = session().busy() && run.live && !run.viewing_history;
  std::optional<PromptSubmission> submission;
  if (ImGui::BeginChild("##user_prompt_cards", {0, 0})) {
    if (run.prompts.empty()) {
      wrapped(ivory_shade, live ? "No requests or questions yet." : "No user prompts for this run.");
    }

    // Those that wait for an answer first, each group with the oldest on top.
    std::vector<const UserPrompt*> cards;
    for (const UserPrompt& prompt : run.prompts) cards.push_back(&prompt);
    std::ranges::stable_partition(cards, [live](const UserPrompt* prompt) {
      return live && prompt->state == PromptState::pending;
    });
    for (const UserPrompt* const card : cards) {
      const UserPrompt& prompt = *card;
      ImGui::PushID(prompt.id.c_str());
      ImGui::Separator();
      const bool actionable = live && prompt_actionable(prompt, now_ms_);
      const bool expired = live && prompt.state == PromptState::pending && !actionable;
      const bool question = prompt.kind == PromptKind::question;
      const bool locked = office_->stopping || modal;
      const std::string state = expired      ? "Deadline reached"
                                : actionable ? prompt_time_text(prompt, now_ms_)
                                             : std::string(prompt_state_text(prompt.state));
      // The answer to a request stands beside its title: the panel is low, and buttons under a
      // long request would be out of sight.
      const bool decides = actionable && !question;
      const float buttons_w =
          decides ? px(kAllowWidth) + px(kDenyWidth) + ImGui::GetStyle().ItemSpacing.x : 0;
      const float row_x = ImGui::GetCursorPosX(), row_w = ImGui::GetContentRegionAvail().x;
      const bool beside = decides && row_w - buttons_w >= px(220);
      prompt_title(prompt, state, beside ? row_x + row_w - buttons_w - px(12) : 0);
      if (decides) {
        if (beside) ImGui::SameLine(row_x + row_w - buttons_w);
        prompt_decision(prompt, locked, submission);
      }
      if (actionable) {
        prompt_request(prompt, 0);
        if (question) {
          prompt_reply_field(prompt, locked || submission.has_value());
          prompt_reply_button(prompt, locked, submission);
        }
      }
      if (const std::string* const problem = prompt_error(prompt); problem && !run.viewing_history) {
        wrapped(palette::error, *problem);
      }
      ImGui::PopID();
    }
  }
  ImGui::EndChild();
  if (submission) send_response(*submission);
}

// --- Prompt notice -----------------------------------------------------------------

// The oldest waiting prompt over the app, whichever tab is open.
void Panels::prompt_notice_window(unsigned dockspace) {
  const RunState& run = session().run();
  PromptNoticeView view = prompt_notice(office_->notice, run, session().busy(), office_->stopping, now_ms_);
  const bool card = view.mode == PromptNoticeMode::card;
  if (!card || office_->notice_drawn != view.id) office_->notice_frames = 0;
  office_->notice_drawn = view.id;
  // Time that passes before the card is on the screen does not count, however long a frame takes.
  if (office_->notice_frames < 2) view.armed = false;
  const auto prompt = std::ranges::find(run.prompts, view.id, &UserPrompt::id);
  if (view.mode == PromptNoticeMode::hidden || prompt == run.prompts.end()) return;

  const std::string waiting = view.waiting == 1 ? "1 request waits for you"
                                                : std::to_string(view.waiting) + " requests wait for you";
  const ImVec2 pad = card ? ImVec2(px(18), px(14)) : ImVec2(px(16), px(7));
  const float show_w = px(70), bell_w = px(26);
  const ImGuiViewport* const viewport = ImGui::GetMainViewport();
  const float margin = px(12), room = viewport->WorkSize.x - 2 * margin;
  const float width = std::round(std::min(
      room, card ? px(560) : 2 * pad.x + bell_w + ImGui::CalcTextSize(waiting.c_str()).x + px(16) + show_w));

  // Under the tabs and the menu of the centre, so that those stay in reach.
  ImVec2 at{viewport->WorkPos.x + (viewport->WorkSize.x - width) / 2, viewport->WorkPos.y + margin};
  if (const ImGuiDockNode* const centre = find_central_node(dockspace)) {
    const int bars = centre->IsNoTabBar() || centre->IsHiddenTabBar() ? 1 : 2;
    at = {centre->Pos.x + (centre->Size.x - width) / 2,
          centre->Pos.y + static_cast<float>(bars) * ImGui::GetFrameHeight() + px(10)};
  }
  const float left = viewport->WorkPos.x + margin;
  at.x = std::round(std::clamp(at.x, left, std::max(left, left + room - width)));
  const float bottom = viewport->WorkPos.y + viewport->WorkSize.y - margin;
  const float max_height = std::round(viewport->WorkSize.y * 0.6f);
  at.y = std::round(std::min(at.y, bottom - max_height));   // the whole card fits, also in a low centre

  ImGui::SetNextWindowPos(at);
  ImGui::SetNextWindowSizeConstraints({width, 0}, {width, max_height});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
  const bool visible = ImGui::Begin(
      card ? kNoticeCard : kNoticeStrip, nullptr,
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
          ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground |
          ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleVar(3);
  ImGuiWindow* const window = ImGui::GetCurrentWindow();
  yield_focus(window);

  std::optional<PromptSubmission> submission;
  if (visible) {
    const OfficeIds ids(office_->slot);
    const ImVec2 min = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    const ImVec2 max{min.x + size.x, min.y + size.y};
    ImDrawList* const list = ImGui::GetWindowDrawList();
    list->PushClipRect(min, max);
    draw_cut_rect(list, min, max, px(card ? 14.0f : 9.0f), packed(card ? obsidian : navy), 0);
    draw_cut_rect(list, {min.x + px(1), min.y + px(1)}, {max.x - px(1), max.y - px(1)},
                  px(card ? 14.0f : 9.0f), 0, packed(gold), px(2));
    list->PopClipRect();
    if (card) {
      prompt_notice_card(*prompt, view, max_height, submission);
    } else {
      const float show_h = px(28);
      ImGui::BeginDisabled(command_modal_active());
      const ImVec2 line = ImGui::GetCursorPos();
      ImGui::SetCursorPosY(line.y + (show_h - ImGui::GetTextLineHeight()) / 2);
      ImGui::TextColored(rgba(gold), "%s", ICON_FA_BELL);
      ImGui::SameLine(line.x + bell_w);
      ImGui::TextUnformatted(waiting.c_str());
      keyboard_entry();
      ImGui::SetCursorPos({width - pad.x - show_w, line.y});
      if (cut_button("Show", ButtonKind::normal, {show_w, show_h})) restore_notice(office_->notice, now_ms_);
      ImGui::EndDisabled();
    }
  }
  ImGui::End();
  // The arming delay counts from the first frame after the one that brought the card on the screen.
  if (card && !office_->notice.minimized && office_->notice_frames < 2) {
    restore_notice(office_->notice, now_ms_);
    office_->notice_frames = still_measuring(window) ? 0 : office_->notice_frames + 1;
  }
  if (submission) send_response(*submission);
}

void Panels::prompt_notice_card(const UserPrompt& prompt, const PromptNoticeView& view, float max_height,
                                std::optional<PromptSubmission>& submission) {
  const bool modal = command_modal_active();
  const bool question = prompt.kind == PromptKind::question;
  const std::string* const problem = prompt_error(prompt);
  const float width = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.y;
  ImGui::PushID(prompt.id.c_str());   // so that the keyboard focus of one card is not on the next

  const std::string place = view.waiting > 1 ? "1 of " + std::to_string(view.waiting) : "";
  const float place_w = place.empty() ? 0 : ImGui::CalcTextSize(place.c_str()).x + px(12);
  ImGui::PushFont(fonts().strong, kTitleSize);
  const std::string heading = std::string(question ? ICON_FA_CIRCLE_QUESTION : ICON_FA_BELL) + "  " +
                              (question ? "An agent has a question" : "An agent needs your permission");
  ImGui::TextColored(rgba(gold), "%s", fit_text(heading, width - place_w).c_str());
  ImGui::PopFont();
  keyboard_entry();
  if (!place.empty()) right_text(gold_light, place);

  // The buttons keep their place under a body that scrolls when even a short request does not fit.
  const float button_h = px(32), space = px(4);
  const float body_h = std::max(px(40), max_height - ImGui::GetCursorPosY() - space - gap - button_h -
                                            ImGui::GetCurrentWindow()->WindowPadding.y - gap);
  ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, body_h});
  if (ImGui::BeginChild("##body", {0, 0}, ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened)) {
    prompt_title(prompt, prompt_time_text(prompt, now_ms_), 0);
    // The request gets the height that everything under it leaves.
    const float text_w = ImGui::GetContentRegionAvail().x;
    const auto text_height = [&](const std::string& text, float size) {
      ImGui::PushFont(nullptr, size);
      const float height = ImGui::CalcTextSize(text.c_str(), nullptr, false, text_w).y;
      ImGui::PopFont();
      return height + gap;
    };
    float below = gap;
    if (!prompt.cwd.empty()) below += text_height(ICON_FA_FOLDER_OPEN "  " + prompt.cwd, kSmallSize);
    if (prompt.kind == PromptKind::command) below += text_height(kCommandWarning, kSmallSize);
    if (question) below += ImGui::GetTextLineHeight() + gap + px(kReplyHeight) + gap;
    if (problem) below += text_height(*problem, kTextSize);
    const float above = ImGui::GetCursorPosY();
    prompt_request(prompt, std::max(px(64), body_h - above - below));

    // The reply can be written at once, but only sent when the buttons are armed.
    if (question) prompt_reply_field(prompt, modal);
    if (problem) wrapped(palette::error, *problem);
  }
  ImGui::EndChild();
  ImGui::Dummy({0, space});
  const ImVec2 row = ImGui::GetCursorPos();
  ImGui::PushItemFlag(ImGuiItemFlags_NoNavDefaultFocus, true);
  if (question) {
    prompt_reply_button(prompt, modal || !view.armed, submission);
  } else {
    prompt_decision(prompt, modal || !view.armed, submission);
  }
  ImGui::PopItemFlag();
  const float later_w = px(76);
  ImGui::SetCursorPos({row.x + width - later_w, row.y});
  ImGui::BeginDisabled(modal);
  if (cut_button("Later", ButtonKind::normal, {later_w, button_h})) minimize_notice(office_->notice);
  ImGui::EndDisabled();
  ImGui::PopID();
}

// Requests in the other offices, at the bottom of the centre and above every tab there.
void Panels::office_notice(unsigned dockspace) {
  std::vector<Office*> waiting = by_slot();
  std::erase_if(waiting, [&](const Office* office) {
    return office == office_ || office->sign.tone != SignTone::waiting;
  });
  if (waiting.empty()) {
    office_notice_pressed_ = 0;
    return;
  }

  const ImGuiViewport* const viewport = ImGui::GetMainViewport();
  ImVec2 area_min = viewport->WorkPos, area = viewport->WorkSize;
  if (const ImGuiDockNode* const centre = find_central_node(dockspace)) {
    area_min = centre->Pos;
    area = centre->Size;
  }
  const ImVec2 pad(px(16), px(7));
  const float show_w = px(70), show_h = px(28), bell_w = px(26);
  const auto label = [](const Office& office) { return office.name + ": " + office.sign.status; };
  float text_w = 0;
  for (const Office* const office : waiting) text_w = std::max(text_w, ImGui::CalcTextSize(label(*office).c_str()).x);
  const float extra = 2 * pad.x + bell_w + px(16) + show_w;
  const float width = std::round(std::min(text_w + extra, std::max(area.x - px(24), extra)));

  ImGui::SetNextWindowPos({std::round(area_min.x + area.x / 2), std::round(area_min.y + area.y - px(12))},
                          ImGuiCond_Always, {0.5f, 1});
  ImGui::SetNextWindowSizeConstraints({width, 0}, {width, FLT_MAX});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
  const bool visible = ImGui::Begin(
      kOfficeNotice, nullptr,
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
          ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav |
          ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleVar(3);
  ImGuiWindow* const window = ImGui::GetCurrentWindow();
  yield_focus(window);

  const bool modal = command_modal_active();
  const bool over_window = ImGui::GetCurrentContext()->HoveredWindow == window;
  // Claim hover so UpdateMouseMovingWindowEndFrame does not focus this window on click.
  if (over_window) ImGui::SetHoveredID(window->GetID("##notice_shield"));

  if (visible) {
    const ImVec2 min = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    const ImVec2 max{min.x + size.x, min.y + size.y};
    ImDrawList* const list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, min, max, px(9), packed(navy), 0);
    draw_cut_rect(list, {min.x + px(1), min.y + px(1)}, {max.x - px(1), max.y - px(1)}, px(9), 0, packed(gold), px(2));
    ImGui::BeginDisabled(modal);
    const ImVec2 show_text = ImGui::CalcTextSize("Show");
    const float cut = std::min(px(8), show_h * 0.3f);
    for (Office* const office : waiting) {
      ImGui::PushID(office->slot);
      const ImVec2 line = ImGui::GetCursorPos();
      ImGui::SetCursorPosY(line.y + (show_h - ImGui::GetTextLineHeight()) / 2);
      ImGui::TextColored(rgba(gold), "%s", ICON_FA_BELL);
      ImGui::SameLine(line.x + bell_w);
      ImGui::TextUnformatted(fit_text(label(*office), width - extra + 1).c_str());
      ImGui::SetCursorPos({width - pad.x - show_w, line.y});
      // Non-focusing button: never sets ImGui ActiveId or steals keyboard focus while held.
      ImGui::Dummy({show_w, show_h});
      const ImVec2 btn_min = ImGui::GetItemRectMin(), btn_max = ImGui::GetItemRectMax();
      const bool hot = !modal && over_window && ImGui::IsMouseHoveringRect(btn_min, btn_max, false);
      if (hot && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) office_notice_pressed_ = office->id;
      const bool held = !modal && office_notice_pressed_ == office->id && ImGui::IsMouseDown(ImGuiMouseButton_Left);
      if (!modal && office_notice_pressed_ == office->id && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (hot) {
          ask_switch(office->id, true);
          if (office->notice.minimized) restore_notice(office->notice, now_ms_);
        }
        office_notice_pressed_ = 0;
      }
      std::uint32_t edge = gold_deep;
      ImVec4 fill = rgba(navy);
      if (hot) fill = rgba(chrome::hover), edge = gold;
      if (held) fill = rgba(slate);
      draw_cut_rect(list, btn_min, btn_max, cut, ImGui::GetColorU32(fill),
                    ImGui::GetColorU32(rgba(edge, 0.8f)));
      list->AddText({btn_min.x + (show_w - show_text.x) / 2, btn_min.y + (show_h - show_text.y) / 2},
                    ImGui::GetColorU32(rgba(ivory)), "Show");
      ImGui::PopID();
    }
    ImGui::EndDisabled();
  }
  if (modal || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) office_notice_pressed_ = 0;
  ImGui::End();
}

// --- Prompt ------------------------------------------------------------------------

void Panels::prompt_tab() {
  const bool steering = session().busy();  // This is the displayed intent for both input paths.
  const Continuation chat = session().continuation();
  const ComposerView view = composer();
  const bool has_chat = !steering && (view.blocked || chat.mode != ContinueMode::none);
  const bool resuming = chat.mode == ContinueMode::resume;
  const bool modal = command_modal_active();
  const bool workspace_locked = steering || modal || demo_;
  std::string& draft = steering ? office_->steering : office_->prompt;
  AttachmentDraft& active_attachments = steering ? office_->steering_attachments : office_->prompt_attachments;
  const float row = px(32);
  const float total = ImGui::GetContentRegionAvail().x, space = ImGui::GetStyle().ItemSpacing.x;
  const float lead_w = std::clamp(total * 0.21f, px(110), px(174));
  const float send_w = steering ? px(138) : px(98);
  const float stop_w = steering ? px(100) : 0;
  const float open_w = px(54);
  const char* const fresh_text = "Send with a fresh session";
  const float new_w = has_chat ? px(92) : 0;
  const float fresh_w = view.offer_fresh ? ImGui::CalcTextSize(fresh_text).x + px(26) : 0;
  const float extra_w = (has_chat ? new_w + space : 0) + (view.offer_fresh ? fresh_w + space : 0);
  const float action_width = lead_w + send_w + stop_w + extra_w + space * 4;
  const float available_path = total - row - open_w - action_width - space * 3;
  const bool wrap_controls = available_path < px(100);
  const float path_w = wrap_controls ? std::max(px(40), total - row - open_w - 2 * space) : available_path;

  // Ctrl+V in the active field attaches a clipboard image before ImGui pastes text.
  const ImGuiID field_id = ImGui::GetID(steering ? "##steering" : "##prompt");
  if (!demo_ && !modal && ImGui::GetActiveID() == field_id &&
      ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V)) {
    paste_attachment(steering);
  }

  const auto last = std::ranges::find(session().run().steering, office_->last_steering_id, &SteeringEntry::id);
  const bool show_receipt = !office_->last_steering_id.empty() && last != session().run().steering.end();
  const std::string& workspace_error = office_->workspace_error.empty() ? session().workspace_error() : office_->workspace_error;
  const bool show_note = !office_->attachment_note.empty() && now_ms_ < office_->attachment_note_until_ms;
  const bool note_status = show_note && office_->submit_error.empty() && office_->attachment_error.empty() &&
                           workspace_error.empty();
  const bool receipt_status = show_receipt && office_->submit_error.empty() && office_->attachment_error.empty() &&
                              workspace_error.empty() && !show_note;
  const std::string status = !office_->submit_error.empty() ? office_->submit_error
                           : !office_->attachment_error.empty() ? office_->attachment_error
                           : !workspace_error.empty() ? workspace_error
                           : show_note ? office_->attachment_note
                           : receipt_status ? std::string(steering_state_text(last->state)) : "";
  const float gap = ImGui::GetStyle().ItemSpacing.y;
  const float control_height = (wrap_controls ? 2 * row + gap : row);
  float draft_height = ImGui::GetContentRegionAvail().y - control_height - gap;
  if (!status.empty()) {
    draft_height -= (receipt_status ? ImGui::GetFrameHeight()
                                    : ImGui::CalcTextSize(status.c_str(), nullptr, false, total).y) + gap;
  }
  const float chips = !demo_ && !active_attachments.items.empty()
                          ? attachment_chips_height(active_attachments, total)
                          : 0;
  if (chips > 0) draft_height -= chips + gap;
  if (!steering && (!office_->steering.empty() || !office_->steering_attachments.items.empty())) {
    draft_height -= ImGui::GetFrameHeightWithSpacing();
  }
  ImGui::PushFont(nullptr, kSmallSize);
  draft_height -= ImGui::GetTextLineHeight() + gap;
  if (!view.note.empty()) {
    draft_height -= ImGui::CalcTextSize(view.note.c_str(), nullptr, false, total).y + gap;
  }
  std::string target = view.target;
  if (const float over = ImGui::CalcTextSize(target.c_str()).x - total; over > 0) {
    // Shorten the title, not the provider and the folder behind it.
    const std::size_t at = target.find(chat.title);
    if (!chat.title.empty() && at != std::string::npos) {
      const float room = ImGui::CalcTextSize(chat.title.c_str()).x - over;
      target.replace(at, chat.title.size(), fit_text(chat.title, std::max(room, px(60))));
    }
    target = fit_text(target, total);
  }
  ImGui::PopFont();
  small_text(view.blocked ? palette::error : has_chat ? gold_light : ivory_shade, target);
  if (target != view.target) ImGui::SetItemTooltip("%s", view.target.c_str());
  ImGui::BeginDisabled(modal);
  const bool enter = prompt_field(draft, std::max(px(40), draft_height), steering);
  ImGui::EndDisabled();
  if (!view.note.empty()) small_text(view.blocked ? palette::error : ivory_shade, view.note, true);
  if (chips > 0) attachment_chips(active_attachments, total, true);
  if (!status.empty()) {
    if (receipt_status) {
      if (cut_button((status + " · View activity###steering_receipt").c_str(), ButtonKind::normal)) {
        office_->agent_windows.open_activity(session().run(), "lead");
      }
      ImGui::SetItemTooltip("%s", last->detail.empty() ? last->body.c_str() : last->detail.c_str());
    } else if (note_status) {
      wrapped(ivory_shade, status);
    } else {
      wrapped(palette::error, status);
    }
  }
  if (!steering && (!office_->steering.empty() || !office_->steering_attachments.items.empty()) &&
      ImGui::TreeNode("Unsent steering draft")) {
    if (!office_->steering.empty()) wrapped(ivory, office_->steering);
    if (!demo_ && !office_->steering_attachments.items.empty()) {
      attachment_chips(office_->steering_attachments, ImGui::GetContentRegionAvail().x, false);
    }
    if (cut_button("Copy draft", ButtonKind::normal)) {
      ImGui::SetClipboardText(compose_message(office_->steering, office_->steering_attachments).c_str());
    }
    ImGui::SameLine();
    if (cut_button("Discard draft", ButtonKind::normal)) {
      office_->steering.clear();
      clear_attachments(office_->steering_attachments);
    }
    ImGui::TreePop();
  }

  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                      ImVec2(px(9), (row - ImGui::GetTextLineHeight()) / 2));
  ImGui::BeginDisabled(workspace_locked);
  if (cut_button(ICON_FA_FOLDER_OPEN "##folder", ButtonKind::normal, {row, row})) {
    open_dialog(DialogKind::folder);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", demo_ ? "Not available in demo mode"
                                 : steering ? "A run is active" : "Choose a workspace folder");
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(path_w);
  const Workspace& workspace = session().workspace_info();
  std::string locked_workspace = field_text(workspace);
  std::string& workspace_field = workspace_locked ? locked_workspace : office_->workspace_draft;
  const bool open_path = ImGui::InputTextWithHint("##workspace", field_hint(workspace).c_str(), &workspace_field,
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
  const bool path_active = ImGui::IsItemActive() || ImGui::IsItemDeactivated();
  if (ImGui::IsItemEdited()) office_->workspace_error.clear();
  const std::string field_tip = !workspace.file.empty() || workspace.folders.size() > 1 ? folder_lines(workspace.folders)
                                : workspace_field.empty() ? "The folder the agents work in" : workspace_field;
  ImGui::SetItemTooltip("%s", field_tip.c_str());
  ImGui::SameLine();
  if (cut_button("Open", ButtonKind::normal, {open_w, row}) || open_path) {
    // Nothing typed over the hint of an untitled workspace: it stays open.
    if (!office_->workspace_draft.empty() || !workspace.untitled) open_workspace(office_->workspace_draft);
  }
  ImGui::EndDisabled();
  if (!wrap_controls) ImGui::SameLine();

  const Config& config = session().config();
  const std::string lead = steering && !session().run().agents.empty()
                              ? session().run().agents.front().provider
                              : composer_provider(chat);
  const std::string lead_label = "Lead: " + provider_label(config, lead);
  const ProviderIdentity lead_provider = provider_identity(config, lead);
  ImGui::BeginDisabled(steering || resuming || modal);
  ImGui::SetNextItemWidth(lead_w);
  if (ImGui::BeginCombo("##lead", nullptr)) {
    for (const ProviderStatus& provider : session().providers()) {
      ImGui::PushID(provider.id.c_str());
      provider_tag(config, provider.id);
      if (ImGui::Selectable(provider.label.c_str(), provider.id == lead)) {
        office_->lead = provider.id;
        office_->submit_error.clear();
      }
      if (provider.id == lead) ImGui::SetItemDefaultFocus();
      if (!provider.available) small_text(ivory_shade, provider.reason, true);
      ImGui::PopID();
    }
    ImGui::EndCombo();
  } else {
    lead_preview(lead_provider, lead_label);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s\n%s",
                      resuming ? "This chat goes on with the provider that holds its session"
                               : "The provider that plans the work and answers you",
                      lead_provider.accessible_name.c_str());
  }
  ImGui::EndDisabled();

  const bool can_send = !office_->stopping && !modal && !command_modal_active() &&
                        (steering ? draft_sendable(draft, active_attachments) : view.can_send);
  const bool prompt_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  const bool shortcut = can_send && prompt_focus && !path_active && !ImGui::GetIO().WantTextInput &&
                        (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Enter) ||
                         ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter));
  ImGui::SameLine();
  const float action_right = send_w + (steering ? stop_w + space : 0) + extra_w;
  if (ImGui::GetContentRegionAvail().x < action_right) ImGui::NewLine();
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - action_right));
  bool new_chat = false, fresh = false;
  if (has_chat) {
    ImGui::BeginDisabled(modal || !view.can_start_new);
    new_chat = cut_button("New chat", ButtonKind::normal, {new_w, row});
    ImGui::SetItemTooltip("Leave this chat and start another. This one stays in History.");
    ImGui::EndDisabled();
    ImGui::SameLine();
  }
  if (view.offer_fresh) {
    ImGui::BeginDisabled(!can_send);
    fresh = cut_button(fresh_text, ButtonKind::normal, {fresh_w, row});
    ImGui::SetItemTooltip("The provider starts again and gets the earlier messages as text.");
    ImGui::EndDisabled();
    ImGui::SameLine();
  }
  ImGui::BeginDisabled(!can_send);
  const bool pressed = cut_button(steering ? "Send to lead" : has_chat ? "Send" : ICON_FA_PLAY "  Start",
                                  ButtonKind::main, {send_w, row});
  ImGui::SetItemTooltip("Ctrl+Enter");
  ImGui::EndDisabled();
  if (steering) {
    ImGui::SameLine();
    stop_button(modal, stop_w, row);
  }
  if (can_send && !office_->stopping && (pressed || (prompt_focus && (enter || shortcut)))) {
    submit(steering);
  } else if (can_send && fresh) {
    submit(false, true);
  } else if (new_chat) {
    start_new_chat();
  }
  ImGui::PopStyleVar();
}

// --- Tasks -------------------------------------------------------------------------

void Panels::tasks_panel() {
  if (begin_panel("Tasks")) {
    const OfficeIds ids(office_->slot);
    tasks();
  }
  ImGui::End();
}

void Panels::tasks() {
  const RunState& run = session().run();
  const Config& config = session().config();
  if (run.agents.empty()) {
    section("NO RUN YET");
    wrapped(ivory_shade, "Write a prompt below. The lead splits it into tasks, and each task gets a desk.");
    return;
  }

  ImGui::PushFont(fonts().strong, kTitleSize);
  status_icon(as_task_status(run.status), now_ms_, 9);
  ImGui::TextColored(rgba(status_colour(run.status)), "%s", title_case(to_string(run.status)).c_str());
  ImGui::PopFont();
  right_text(ivory_shade, time_text((ended(run.status) ? run.finished_ms : now_ms_) - run.started_ms));

  const auto done = std::count_if(run.agents.begin() + 1, run.agents.end(),
                                  [](const AgentState& a) { return a.status == TaskStatus::done; });
  if (const std::size_t tasks = run.agents.size() - 1; tasks > 0) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, height = px(4);
    ImDrawList* const list = ImGui::GetWindowDrawList();
    list->AddRectFilled(at, {at.x + width, at.y + height}, packed(navy));
    const float share = static_cast<float>(done) / static_cast<float>(tasks);
    list->AddRectFilledMultiColor(at, {at.x + width * share, at.y + height}, packed(cyan_deep),
                                  packed(cyan), packed(cyan), packed(cyan_deep));
    ImGui::Dummy({width, height});
    small_text(ivory_shade, std::to_string(done) + " of " + std::to_string(tasks) + " tasks done");
  }
  ImGui::Dummy({0, px(2)});

  for (std::size_t i = 0; i < run.agents.size(); ++i) {
    const AgentState& agent = run.agents[i];
    ImGui::PushID(static_cast<int>(i));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float line = ImGui::GetTextLineHeight(), small = std::round(px(kSmallSize) * 1.35f);
    std::string needs, scope;
    const auto task = std::ranges::find(run.plan.tasks, agent.id, &PlanTask::id);
    if (task != run.plan.tasks.end()) {
      if (!run.folders.empty()) {
        for (const auto& path : task->paths) scope += (scope.empty() ? "" : ", ") + path;
      }
      for (const std::string& id : task->depends_on) {
        needs += (needs.empty() ? "After " : ", ") + agent_name(id);
      }
    }
    const float height = px(7) + line + small + (needs.empty() ? 0 : small) +
                         (scope.empty() ? 0 : small) + px(7);

    const bool is_selected = agent.id == office_->selected;
    if (ImGui::InvisibleButton("row", {width, height}, ImGuiButtonFlags_EnableNav)) {
      office_->selected = is_selected ? "" : agent.id;
      if (!is_selected) {
        office_->focus_reports = true;
        ImGui::SetWindowFocus("Agent");
      }
    }
    const bool hot = row_is_hot();
    ImDrawList* const list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, at, {at.x + width, at.y + height}, px(7),
                  is_selected ? packed(violet, 0.28f) : packed(navy, hot ? 0.95f : 0.5f),
                  is_selected ? packed(violet) : 0);

    const bool dim = agent.status == TaskStatus::skipped || agent.status == TaskStatus::cancelled;
    draw_status(list, {at.x + px(17), at.y + px(8) + line / 2}, px(7),
                waits_for_user(run, agent.id) ? TaskStatus::waiting : agent.status, now_ms_);
    const float x = at.x + px(33), room = width - px(43);
    list->AddText({x, at.y + px(6)}, packed(ivory, dim ? 0.6f : 1),
                  fit_text(agent.title.empty() ? agent.id : agent.title, room).c_str());
    ImGui::PushFont(nullptr, kSmallSize);
    float y = at.y + px(6) + line;
    const bool waits = waits_for_user(run, agent.id);
    const std::string status = waits ? "Waiting for you" : title_case(to_string(agent.status));
    list->AddText({x, y}, packed(waits ? gold : status_colour(agent.status), dim ? 0.7f : 1), status.c_str());
    std::string tooltip = first_line(agent.activity);
    if (!scope.empty()) tooltip += (tooltip.empty() ? "" : "\n") + scope;
    if (!agent.provider.empty()) {
      const ProviderIdentity provider = provider_identity(config, agent.provider);
      const float right = at.x + width - px(10);
      const float text_room = right - x - ImGui::CalcTextSize(status.c_str()).x - px(25);
      if (text_room >= ImGui::CalcTextSize("...").x) {
        const std::string label = fit_text(provider_label(config, agent.provider), text_room);
        const float left = right - ImGui::CalcTextSize(label.c_str()).x;
        list->AddText({left, y}, packed(ivory_shade), label.c_str());
        draw_provider_mark(list, {left - px(10), y + ImGui::GetTextLineHeight() / 2}, px(13),
                           provider, dim ? 0.45f : 1.0f);
      }
      if (!tooltip.empty()) tooltip += "\n";
      tooltip += provider.accessible_name;
    }
    if (!scope.empty()) {
      y += small;
      list->AddText({x, y}, packed(ivory_shade), fit_path(scope, room).c_str());
    }
    if (!needs.empty()) {
      y += small;
      list->AddText({x, y}, packed(ivory_shade, 0.65f), fit_text(needs, room).c_str());
    }
    ImGui::PopFont();
    if (!tooltip.empty()) ImGui::SetItemTooltip("%s", tooltip.c_str());
    ImGui::PopID();
  }
}

// --- Providers ---------------------------------------------------------------------

void Panels::providers_panel() {
  if (begin_panel("Providers")) {
    const OfficeIds ids(office_->slot);
    providers();
  }
  ImGui::End();
}

void Panels::providers() {
  const auto& refresh = session().provider_refresh();
  ImGui::BeginDisabled(refresh.running);
  const bool clicked = cut_button(ICON_FA_ROTATE "  Refresh", ButtonKind::normal);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", "Looks for the programs and keys again and reads the usage. "
                           "Claude reports its usage only while it works.");
  if (clicked) session().refresh_providers();
  if (std::ranges::none_of(session().providers(), &ProviderStatus::available)) {
    if (ImGui::GetContentRegionAvail().x > px(250)) ImGui::SameLine();
    setup_button();
  }
  const auto status = refresh_text(refresh, session().config(), local_time(refresh.finished_ms, "%H:%M:%S"));
  if (!status.empty()) {
    if (ImGui::GetContentRegionAvail().x > ImGui::GetItemRectSize().x + px(100)) ImGui::SameLine();
    small_text(ivory_shade, status, true);
  }
  const RunState& run = session().run();
  const Config& config = session().config();
  const auto& accounts = session().account_telemetry();
  for (const ProviderStatus& provider : session().providers()) {
    ImGui::PushID(provider.id.c_str());
    provider_tag(config, provider.id);
    ImGui::PushFont(fonts().strong, 0);
    ImGui::TextUnformatted(provider.label.c_str());
    ImGui::PopFont();
    const std::string work = provider_work_text(run, provider.id);
    if (!work.empty()) {
      small_text(cyan, work);
    } else if (provider.available) {
      right_text(success, "Ready");
    } else {
      small_text(gold_light, provider.reason, true);
    }
    small_text(ivory_shade, "Run tokens: " + provider_tokens_text(run, provider.id), true);
    const auto settings = std::ranges::find(config.providers, provider.id, &ProviderConfig::id);
    if (settings != config.providers.end()) {
      const auto account = std::ranges::find(accounts, provider.id, &AccountTelemetry::provider);
      draw_account(account_view(*settings, provider.available,
                                account == accounts.end() ? nullptr : &*account, now_ms_));
    }
    ImGui::Dummy({0, px(3)});
    ImGui::PopID();
  }
  if (session().providers().empty()) wrapped(ivory_shade, "No providers are set up.");
}

void Panels::scores_panel() {
  const auto* providers = ImGui::FindWindowByName("Providers");
  if (providers && providers->DockId)
    ImGui::SetNextWindowDockID(providers->DockId, ImGuiCond_FirstUseEver);
  if (begin_panel("Scores", ImGuiWindowFlags_NoFocusOnAppearing)) {
    const auto& config = session().config();
    const auto& scores = session().scores();
    if (scores.rounds.empty()) {
      small_text(ivory_shade, "No points yet. A provider gets one for each implementation task it "
                              "finishes and that passes its review.", true);
    } else if (ImGui::BeginTable("score_rows", 4, ImGuiTableFlags_SizingFixedFit)) {
      ImGui::TableSetupColumn("Rank");
      ImGui::TableSetupColumn("Provider", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Points");
      ImGui::TableSetupColumn("Last round");
      for (const auto& row : score_rows(scores, config)) {
        ImGui::TableNextColumn();
        small_text(ivory_shade, std::to_string(row.rank));
        ImGui::TableNextColumn();
        provider_tag(config, row.provider);
        small_text(ivory, provider_label(config, row.provider), true);
        ImGui::TableNextColumn();
        small_text(ivory, std::to_string(row.points));
        ImGui::TableNextColumn();
        small_text(ivory_shade, row.last_round ? "+" + std::to_string(row.last_round) : "-");
        ImGui::SetItemTooltip("Last round");
      }
      ImGui::EndTable();
    }
    small_text(gold_light, "Next lead: " + provider_label(config, session().next_lead()), true);

    bool winner_leads = config.winner_leads;
    ImGui::BeginDisabled(demo_);
    const bool changed = ImGui::Checkbox("Winner leads next", &winner_leads);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("%s", "On: the provider with the most points leads the next new chat. "
                             "DeepSeek never does. Off: the lead chosen in Settings leads.");
    if (changed) {
      auto updated = config;
      updated.winner_leads = winner_leads;
      session().save_config(std::move(updated), score_settings_error_);
    }
    if (!score_settings_error_.empty()) small_text(palette::error, score_settings_error_, true);
    if (!session().scores_error().empty()) small_text(palette::error, session().scores_error(), true);
  }
  const auto* scores_window = ImGui::GetCurrentWindow();
  ImGui::End();

  // Docking selects a newly inserted tab even with NoFocusOnAppearing.
  if (show_providers_first_ && providers) {
    auto* node = providers->DockNode;
    if (!providers->DockId) show_providers_first_ = false;
    else if (node && node == scores_window->DockNode && node->TabBar &&
             ImGui::TabBarFindTabByID(node->TabBar, scores_window->TabId)) {
      node->TabBar->SelectedTabId = providers->TabId;
      node->TabBar->NextSelectedTabId = 0;
      show_providers_first_ = false;
    }
  }
}

// --- Agent -------------------------------------------------------------------------

void Panels::agent_panel() {
  if (begin_panel("Agent")) {
    const OfficeIds ids(office_->slot);
    const AgentState* const agent = office_->selected.empty() ? nullptr : session().run().agent(office_->selected);
    if (agent) {
      agent_details(*agent);
    } else {
      overview();
    }
  }
  ImGui::End();
}

void Panels::overview() {
  const RunState& run = session().run();
  if (run.agents.empty()) {
    section("OVERVIEW");
    wrapped(ivory_shade,
            "The summary, notices and messages of a run appear here. Click a desk to see what its "
            "agent does.");
    return;
  }
  if (!session().earlier_runs().empty()) {
    section("EARLIER IN THIS CHAT");
    for (const auto& earlier : session().earlier_runs()) earlier_run(*earlier);
  }
  section("SUMMARY");
  if (!run.summary.empty()) {
    draw_markdown("run summary", run.summary);
    if (cut_button(ICON_FA_COPY "  Copy", ButtonKind::normal)) ImGui::SetClipboardText(run.summary.c_str());
  } else {
    wrapped(ivory_shade, ended(run.status) ? "This run ended without a summary."
                                           : "The lead writes it when all tasks have ended.");
  }
  if (!run.prompt.empty()) {
    section("PROMPT");
    wrapped(ivory_shade, run.prompt);
    for (const WorkspaceFolder& folder : run.folders) {
      small_text(ivory_shade, ICON_FA_FOLDER_OPEN "  " + folder.name + "  " + folder.path, true);
    }
    if (run.folders.empty() && !run.workspace.empty()) {
      small_text(ivory_shade, ICON_FA_FOLDER_OPEN "  " + run.workspace, true);
    }
  }
  if (!run.steering.empty() && cut_button("Steering activity", ButtonKind::normal)) {
    office_->agent_windows.open_activity(run, "lead");
  }
  if (!run.notices.empty()) {
    section("NOTICES");
    for (const std::string& notice : run.notices) {
      ImGui::Bullet();
      wrapped(gold_light, notice);
    }
  }
  if (!run.messages.empty()) {
    section("MESSAGES");
    for (std::size_t i = run.messages.size(); i-- > 0;) {   // newest first
      ImGui::PushID(static_cast<int>(i));
      message_row(run.messages[i]);
      ImGui::PopID();
    }
  }
}

void Panels::earlier_run(const RunState& run) {
  ImGui::PushID(run.id.c_str());
  small_text(gold_light, "You  " + local_time(run.started_ms));
  wrapped(ivory_shade, run.prompt);
  small_text(status_colour(run.status), "Answer");
  if (run.summary.empty()) {
    wrapped(ivory_shade, "This run ended without a summary.");
  } else {
    draw_markdown("answer", run.summary);
  }
  if (run.agents.size() > 1 && ImGui::TreeNodeEx("Tasks", ImGuiTreeNodeFlags_SpanAvailWidth)) {
    for (std::size_t i = 1; i < run.agents.size(); ++i) {
      const AgentState& agent = run.agents[i];
      ImGui::PushID(static_cast<int>(i));
      status_icon(agent.status, now_ms_, 6);
      wrapped(ivory, agent.title.empty() ? agent.id : agent.title);
      small_text(status_colour(agent.status), title_case(to_string(agent.status)));
      if (!agent.summary.empty()) wrapped(ivory_shade, agent.summary);
      for (std::size_t version = 0; version < agent.reports.size(); ++version) {
        ImGui::PushID(static_cast<int>(version));
        const std::string label = agent.reports.size() == 1 ? "Report" : "Report " + std::to_string(version + 1);
        if (ImGui::TreeNodeEx("report", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", label.c_str())) {
          draw_report(run, agent.reports[version].report);
          ImGui::TreePop();
        }
        ImGui::PopID();
      }
      ImGui::PopID();
    }
    ImGui::TreePop();
  }
  ImGui::Dummy({0, px(4)});
  ImGui::PopID();
}

void Panels::message_row(const MessageState& state) {
  const Message& message = state.message;
  const std::uint32_t tint = message_colour(message.kind);
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::Indent(px(12));
  small_text(ink(tint), title_case(to_string(message.kind)));
  right_text(ivory_shade, time_text(state.sent_ms - session().run().started_ms));
  small_text(ivory_shade, agent_name(message.from) + "  " ICON_FA_ARROW_RIGHT "  " + agent_name(message.to),
             true);
  draw_markdown("body", message.body);
  if (state.state == MessageState::State::dropped) {
    small_text(gold_light, "Not delivered: " + state.reason, true);
  }
  ImGui::Unindent(px(12));
  ImGui::GetWindowDrawList()->AddRectFilled({at.x + px(2), at.y + px(2)},
                                            {at.x + px(4.5f), ImGui::GetItemRectMax().y},
                                            packed(tint, 0.85f));
  ImGui::Dummy({0, px(4)});
}

void Panels::agent_details(const AgentState& agent) {
  const RunState& run = session().run();
  const Config& config = session().config();
  const bool back = cut_button(ICON_FA_ARROW_LEFT "##back", ButtonKind::normal, {px(32), px(28)});
  ImGui::SetItemTooltip("Back to the overview");
  ImGui::SameLine();
  ImGui::PushFont(fonts().strong, kTitleSize);
  const std::string title = agent.title.empty() ? agent.id : agent.title;
  ImGui::TextUnformatted(fit_text(title, ImGui::GetContentRegionAvail().x).c_str());
  ImGui::PopFont();
  ImGui::SetItemTooltip("%s", title.c_str());

  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, px(2)));
  if (ImGui::BeginTable("facts", 2)) {
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed, px(78));
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
    const auto fact = [](const char* name) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      small_text(ivory_shade, name);
      ImGui::TableNextColumn();
    };
    fact("Status");
    status_icon(agent.status, now_ms_, 6);
    ImGui::TextColored(rgba(status_colour(agent.status)), "%s", title_case(to_string(agent.status)).c_str());
    fact("Role");
    ImGui::TextUnformatted(agent.role.c_str());
    fact("Provider");
    if (!agent.provider.empty()) provider_tag(config, agent.provider);
    ImGui::TextUnformatted(provider_label(config, agent.provider).c_str());
    const ModelText model = model_text(current_model(run, agent));
    fact("Model");
    wrapped(ivory, model.model);
    fact("Reasoning");
    wrapped(ivory, model.effort);
    fact("Run tokens");
    wrapped(ivory, agent_tokens_text(agent));
    ImGui::EndTable();
  }
  ImGui::PopStyleVar();
  if (!agent.summary.empty()) {
    wrapped(agent.status == TaskStatus::failed ? palette::error : ivory, agent.summary);
  }

  const std::string* instructions = agent.id == "lead" ? &run.prompt : nullptr;
  for (const PlanTask& task : run.plan.tasks) {
    if (task.id == agent.id) instructions = &task.instructions;
  }
  if (instructions && !instructions->empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, rgba(gold));
    const bool open = ImGui::TreeNodeEx("Instructions", ImGuiTreeNodeFlags_SpanAvailWidth);
    ImGui::PopStyleColor();
    if (open) {
      const float room = std::max(ImGui::GetContentRegionAvail().y * 0.4f, px(80));
      ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, room});
      if (ImGui::BeginChild("instructions", {0, 0}, ImGuiChildFlags_AutoResizeY)) {
        if (agent.id == "lead") {
          wrapped(ivory_shade, *instructions);   // what the user typed, as typed
        } else {
          draw_markdown("instructions", *instructions, {.colour = ivory_shade});
        }
      }
      ImGui::EndChild();
      ImGui::TreePop();
    }
  }
  if (begin_tabs("agent_tabs")) {
    if (ImGui::BeginTabItem("Transcript")) {
      transcript(agent);
      ImGui::EndTabItem();
    }
    const bool show_reports = std::exchange(office_->focus_reports, false);
    if (ImGui::BeginTabItem("Reports", nullptr, show_reports ? ImGuiTabItemFlags_SetSelected : 0)) {
      reports(agent);
      ImGui::EndTabItem();
    }
    end_tabs();
  }
  if (back) office_->selected.clear();
}

void Panels::reports(const AgentState& agent) {
  const std::int64_t started = session().run().started_ms;
  const bool other_agent = office_->report_run_ms != started || office_->report_agent != agent.id;
  if (other_agent || office_->report_version >= agent.reports.size() || office_->report_version + 1 == office_->report_count) {
    office_->report_version = agent.reports.empty() ? 0 : agent.reports.size() - 1;
  }
  office_->report_run_ms = started;
  office_->report_agent = agent.id;
  office_->report_count = agent.reports.size();
  if (agent.reports.empty()) {
    wrapped(ivory_shade, "Report unavailable");
    return;
  }
  const auto label = [&](std::size_t index) {
    const AgentReport& version = agent.reports[index];
    return "Version " + std::to_string(index + 1) + " · " +
           provider_label(session().config(), version.provider);
  };
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##report_version", label(office_->report_version).c_str())) {
    for (std::size_t i = agent.reports.size(); i-- > 0;) {
      provider_tag(session().config(), agent.reports[i].provider);
      if (ImGui::Selectable(label(i).c_str(), i == office_->report_version)) office_->report_version = i;
      if (i == office_->report_version) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  const Report& report = agent.reports[office_->report_version].report;
  const std::string source = agent.id + "/" + std::to_string(started) + "/" + std::to_string(office_->report_version);
  ImGui::PushID(source.c_str());
  if (ImGui::BeginChild("report", {0, 0})) {
    draw_report(session().run(), report);
  }
  ImGui::EndChild();
  ImGui::PopID();
}

void Panels::transcript(const AgentState& agent) {
  ImGui::BeginChild("transcript", {0, 0});
  const RunState& run = session().run();
  const std::string shown = run.id + "/" + std::to_string(run.started_ms) + "/" + agent.id;
  const bool other_agent = office_->shown_agent != shown;
  if (other_agent) {
    office_->shown_agent = shown;
    office_->clicked.clear();
    office_->follow = true;
  } else {
    // At the end it follows; scrolling up by any means leaves the end.
    office_->follow = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
  }
  if (agent.transcript.empty()) {
    wrapped(ivory_shade, agent.status == TaskStatus::pending ? "Waiting for its turn." : "Nothing yet.");
  }
  ImGui::PushID(shown.c_str());
  office_->heights.begin(office_->follow);
  for (std::size_t i = 0; i < agent.transcript.size(); ++i) {
    const TranscriptEntry& item = agent.transcript[i];
    const bool clicked = std::ranges::find(office_->clicked, i) != office_->clicked.end();
    const std::uint64_t signature = row_signature(
        {shown}, {i, item.text.size(), item.detail.size(), item.finished, item.error, clicked});
    if (office_->heights.skip(signature, item.finished)) continue;
    ImGui::PushID(static_cast<int>(i));
    entry(agent, item, i);
    ImGui::PopID();
    office_->heights.done();
  }
  office_->heights.end(agent.transcript.size());
  ImGui::PopID();
  if (office_->follow) ImGui::SetScrollHereY(1);
  ImGui::EndChild();
}

void Panels::entry(const AgentState& agent, const TranscriptEntry& item, std::size_t index) {
  std::uint32_t tint = ivory_shade;
  std::string head, body = item.text;
  const SteeringEntry* steer = steering_for_entry(session().run(), agent.id, item);
  if (item.kind == EntryKind::message_in || item.kind == EntryKind::message_out) {
    const bool out = item.kind == EntryKind::message_out;
    head = out ? "Message sent" : "Message received";
    tint = cyan;
    for (const MessageState& state : session().run().messages) {
      if (state.message.id != item.ref) continue;
      tint = message_colour(state.message.kind);
      head = title_case(to_string(state.message.kind)) + (out ? " to " : " from ") +
             agent_name(out ? state.message.to : state.message.from);
      body = state.message.body;
    }
  }
  if (steer) {
    tint = cyan;
    head = "Steering " + steer->id + " · " + item.text;
    body = steer->body;
  } else if (item.kind == EntryKind::notice) {
    tint = gold;
    head = "Notice";
  }
  if (item.kind == EntryKind::error) tint = palette::error, head = "Error";
  if (item.kind == EntryKind::tool) {
    tint = item.error ? palette::error : item.finished ? slate_light : cyan;
  }

  // What a model wrote is markdown and brings its own copy menu. The rest is literal.
  const bool written = !steer && (item.kind == EntryKind::text || item.kind == EntryKind::message_in ||
                                  item.kind == EntryKind::message_out);
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const std::string time = time_text(item.time_ms - session().run().started_ms);
  ImGui::BeginGroup();
  ImGui::Indent(px(12));
  if (item.kind == EntryKind::tool) {
    status_icon(item.error      ? TaskStatus::failed
                : item.finished ? TaskStatus::done
                                : TaskStatus::running,
                now_ms_, 5.5f);
    ImGui::PushFont(fonts().mono, kMonoSize);
    ImGui::PushStyleColor(ImGuiCol_Text, rgba(cyan_core));
    ImGui::TextUnformatted(fit_text(first_line(item.text), ImGui::GetContentRegionAvail().x - px(46)).c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
    if (!item.detail.empty()) {
      if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImGui::SetItemTooltip("%s\nClick to show or hide the result", item.text.c_str());
      if (ImGui::IsItemClicked()) {
        const auto old = std::find(office_->clicked.begin(), office_->clicked.end(), index);
        if (old == office_->clicked.end()) {
          office_->clicked.push_back(index);
        } else {
          office_->clicked.erase(old);
        }
      }
    }
    right_text(ivory_shade, time);
    // A failed tool shows its result from the start, the others after a click.
    const bool clicked = std::find(office_->clicked.begin(), office_->clicked.end(), index) != office_->clicked.end();
    if (!item.detail.empty() && clicked != item.error) draw_code("result", item.detail, {}, px(240));
  } else {
    if (!head.empty()) {
      ImGui::PushFont(fonts().text, kSmallSize);
      ImGui::TextColored(rgba(ink(tint)), "%s", fit_text(head, ImGui::GetContentRegionAvail().x - px(46)).c_str());
      ImGui::PopFont();
      right_text(ivory_shade, time);
    }
    if (written) {
      draw_markdown("body", body);
    } else {
      wrapped(ivory, body);
    }
    if (steer && !item.detail.empty()) wrapped(ivory_shade, item.detail);
  }
  ImGui::Unindent(px(12));
  ImGui::EndGroup();
  ImGui::GetWindowDrawList()->AddRectFilled({at.x + px(2), at.y + px(1)},
                                            {at.x + px(4.5f), ImGui::GetItemRectMax().y},
                                            packed(tint, item.kind == EntryKind::text ? 0.35f : 0.9f));
  if (!written && ImGui::BeginPopupContextItem("copy")) {
    ImGui::PushFont(fonts().text, kTextSize);
    if (ImGui::MenuItem("Copy")) {
      ImGui::SetClipboardText((item.detail.empty() ? body : body + "\n" + item.detail).c_str());
    }
    ImGui::PopFont();
    ImGui::EndPopup();
  }
  ImGui::Dummy({0, px(1)});
}

// --- Settings ----------------------------------------------------------------------

void Panels::settings_panel() {
  if (std::exchange(focus_settings_, false)) ImGui::SetNextWindowFocus();
  if (begin_panel("Settings")) {
    const OfficeIds ids(office_->slot);
    settings();
  }
  ImGui::End();
}

// One draft for all offices, because the settings are the same in all of them.
std::optional<ThemeId> Panels::take_theme_request() {
  return std::exchange(theme_request_, std::nullopt);
}

void Panels::setup_button() {
  ImGui::BeginDisabled(command_modal_active());
  if (cut_button("Setup guide", ButtonKind::normal)) setup_.emplace(session().config(), options_);
  ImGui::EndDisabled();
}

void Panels::about() {
  section("ABOUT");
  small_text(ivory_shade, version_ == "0.0.0" ? "Development build" : "Version " + version_);
  const UpdateStatus& status = update_status();
  const bool checking = status.state == UpdateState::checking;
  ImGui::BeginDisabled(checking || !can_check_updates_);
  const bool check = cut_button(checking ? "Checking..." : "Check for updates", ButtonKind::normal);
  ImGui::EndDisabled();
  if (check) {
    manual_update_ = true;
    update_dismissed_ = false;
    update_check_.start();
  }
  switch (status.state) {
    case UpdateState::idle:
    case UpdateState::checking: break;
    case UpdateState::current: small_text(ivory_shade, "You have the latest version."); break;
    case UpdateState::available:
    case UpdateState::local_build:
      small_text(ivory_shade, status.state == UpdateState::available
                                ? "Nexus " + status.latest + " is available."
                                : "The latest release is " + status.latest + ". This is a development build.",
                 true);
      if (cut_button("Open download page", ButtonKind::normal)) OpenURL(status.url.c_str());
      break;
    case UpdateState::failed:
      if (manual_update_) small_text(palette::error, status.error, true);
      break;
  }
}

void Panels::settings() {
  if (!draft_loaded_) {
    draft_ = session().config();
    draft_loaded_ = true;
  }
  const float footer = px(34) + ImGui::GetTextLineHeightWithSpacing() * 1.3f;
  ImGui::BeginChild("fields", {0, ImGui::GetContentRegionAvail().y - footer});
  if (!session().config_error().empty()) wrapped(palette::error, session().config_error());
  setup_button();

  section("THEME");
  const float available = ImGui::GetContentRegionAvail().x;
  const bool horizontal = available >= px(330);
  const float width = horizontal ? (available - 2 * ImGui::GetStyle().ItemSpacing.x) / 3 : available;
  const float height = ImGui::GetFrameHeight() + px(14);
  for (const ThemeId id : kThemes) {
    if (horizontal && id != kThemes.front()) ImGui::SameLine();
    const bool current = active_theme() == id;
    const auto name = theme_name(id);
    const bool chosen = ImGui::InvisibleButton(name.data(), {std::max(1.0f, width), height},
                                               ImGuiButtonFlags_EnableNav);
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    ImDrawList* const list = ImGui::GetWindowDrawList();
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    draw_cut_rect(list, min, max, px(7), packed(ImGui::IsItemHovered() ? chrome::hover : navy),
                  packed(current || focused ? cyan : gold_deep), focused ? 2.0f : 1.0f);
    list->PushClipRect(min, max, true);
    list->AddText({min.x + px(10), min.y + px(4)}, packed(ivory), name.data(), name.data() + name.size());
    if (current) {
      const ImVec2 end{max.x - px(9), min.y + px(8)};
      const ImVec2 elbow{end.x - px(5), end.y + px(6)};
      list->AddLine({elbow.x - px(3), elbow.y - px(3)}, elbow, packed(cyan), px(1.5f));
      list->AddLine(elbow, end, packed(cyan), px(1.5f));
    }
    const Palette& ink = palette_of(id);
    float swatch = min.x + px(10);
    for (const auto rgb : {ink.obsidian, ink.gold, ink.cyan, ink.ivory}) {
      const ImVec2 a{swatch, max.y - px(14)}, b{swatch + px(12), max.y - px(6)};
      list->AddRectFilled(a, b, packed(rgb));
      list->AddRect(a, b, packed(ivory_shade, 0.4f));
      swatch += px(16);
    }
    list->PopClipRect();

    if (chosen) {
      theme_request_ = id;
      draft_.theme = theme_key(id);
      theme_error_.clear();
      if (!demo_) {
        Config config = session().config();
        config.theme = draft_.theme;
        if (!session().save_config(config, theme_error_)) {
          theme_error_ = "Theme not saved: " + theme_error_;
        }
      }
    }
  }
  if (!theme_error_.empty()) wrapped(palette::error, theme_error_);

  section("LEAD");
  const ProviderIdentity lead_provider = provider_identity(draft_, draft_.lead);
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##lead", nullptr)) {
    for (const ProviderConfig& provider : draft_.providers) {
      ImGui::PushID(provider.id.c_str());
      provider_tag(draft_, provider.id);
      if (ImGui::Selectable(provider.label.c_str(), provider.id == draft_.lead)) draft_.lead = provider.id;
      if (provider.id == draft_.lead) ImGui::SetItemDefaultFocus();
      ImGui::PopID();
    }
    ImGui::EndCombo();
  } else {
    lead_preview(lead_provider, provider_label(draft_, draft_.lead));
    ImGui::SetItemTooltip("%s", lead_provider.accessible_name.c_str());
  }

  if (session().config().winner_leads && !session().scores().rounds.empty())
    small_text(ivory_shade, provider_label(session().config(), session().next_lead()) +
                            " leads new chats because of the scores. Turn off Winner leads next to use this choice.",
               true);
  section("SHELL ACCESS");
  ImGui::Checkbox("Allow commands", &draft_.allow_shell);
  small_text(draft_.allow_shell ? gold_light : ivory_shade,
             "Claude, Gemini and DeepSeek agents may run commands without asking. Off: every command asks.", true);

  section("LIMITS");
  const auto limit = [](const char* name, int& value, int low, int high) {
    ImGui::PushID(name);
    ImGui::AlignTextToFramePadding();
    small_text(ivory_shade, name);
    ImGui::SameLine(px(140));
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputInt("##value", &value, 1, 5)) value = std::clamp(value, low, high);
    ImGui::PopID();
  };
  limit("Agents at once", draft_.limits.max_parallel, 1, 8);
  limit("Tasks per run", draft_.limits.max_tasks, 1, 16);
  limit("Reviews per task", draft_.limits.max_reviews, 1, 5);
  limit("Questions per task", draft_.limits.max_questions, 0, 5);
  limit("Silent minutes", draft_.limits.idle_minutes, 1, 120);
  limit("Minutes per turn", draft_.limits.turn_minutes, 1, 480);

  section("PROVIDERS");
  for (std::size_t i = 0; i < draft_.providers.size(); ++i) provider_settings(draft_.providers[i], i);

  section("WINDOW");
  if (cut_button("Reset panel layout", ButtonKind::normal)) reset_layout_ = true;
  about();
  ImGui::EndChild();

  const bool changed = !same_settings(draft_, session().config());
  if (!settings_error_.empty()) {
    small_text(palette::error, settings_error_, true);
  } else if (changed) {
    small_text(gold_light, "Changes are not saved yet.");
  } else {
    small_text(ivory_shade, settings_note_.empty() ? "Changes apply from the next run." : settings_note_);
  }
  ImGui::BeginDisabled(!changed);
  if (cut_button("Save", ButtonKind::main, {px(110), px(32)})) {
    // Session keeps the workspace itself, perhaps since the draft was made.
    draft_.last_workspace = session().config().last_workspace;
    draft_.theme = session().config().theme;
    draft_.winner_leads = session().config().winner_leads;
    draft_.setup_done = session().config().setup_done;
    settings_error_.clear();
    if (session().save_config(draft_, settings_error_)) {
      settings_error_.clear();
      settings_note_ = "Saved. Changes apply from the next run.";
      draft_loaded_ = false;
      office_->submit_error.clear();
    }
  }
  ImGui::SameLine();
  if (cut_button("Discard", ButtonKind::normal, {px(96), px(32)})) {
    draft_loaded_ = false;
    settings_error_.clear();
  }
  ImGui::EndDisabled();
}

void Panels::provider_settings(ProviderConfig& provider, std::size_t index) {
  ImGui::PushID(static_cast<int>(index));
  provider_tag(draft_, provider.id);
  const bool open = ImGui::TreeNodeEx("provider", ImGuiTreeNodeFlags_None, "%s",
                                      provider.label.empty() ? provider.id.c_str() : provider.label.c_str());
  const ProviderStatus* status = nullptr;
  for (const ProviderStatus& known : session().providers()) {
    if (known.id == provider.id) status = &known;
  }
  if (status && status->available) right_text(success, "Ready");
  if (status && !status->available) small_text(gold_light, status->reason, true);
  if (open) {
    const auto field = [](const char* name, const char* hint, std::string& value) {
      small_text(ivory_shade, name);
      ImGui::PushID(name);
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##field", hint, &value);
      ImGui::PopID();
    };
    ImGui::Checkbox("Enabled", &provider.enabled);
    field("Path", "Found automatically", provider.exe);
    field("Model", "The program's own default", provider.model);
    field("Effort", "The program's own default", provider.effort);
    small_text(ivory_shade, "Compact context at (tokens)");
    if (provider.id == "deepseek") {
      ImGui::TextUnformatted("1,000,000 (fixed)");
    } else if (provider.kind == CliKind::antigravity) {
      ImGui::TextUnformatted("Managed by Antigravity");
    } else {
      ImGui::SetNextItemWidth(-1);
      ImGui::InputInt("##compact", &provider.auto_compact_tokens, 10'000, 100'000);
      if (ImGui::IsItemDeactivatedAfterEdit() && provider.auto_compact_tokens != 0) {
        provider.auto_compact_tokens =
            provider.auto_compact_tokens < 0
                ? 0 : std::clamp(provider.auto_compact_tokens, kMinAutoCompact, kMaxAutoCompact);
      }
      small_text(ivory_shade, "0 uses the CLI's own rule");
    }
    if (provider.kind == CliKind::antigravity && provider.api_key_env.empty()) {
      small_text(ivory_shade, "Uses the Google account signed in to the Antigravity CLI (agy).", true);
      ImGui::TreePop();
      ImGui::PopID();
      return;
    }
    field("Key variable", "Name of an environment variable", provider.api_key_env);
    if (status && !status->key_source.empty()) {
      small_text(success, status->key_source == "process"
                              ? std::string("Key found in the process environment")
                              : "Key found in the " + status->key_source + " variables");
    } else if (!provider.api_key_env.empty()) {
      small_text(ivory_shade, "Enter the variable's name here, never the key itself.", true);
    }
    ImGui::TreePop();
  }
  ImGui::PopID();
}

// --- History -----------------------------------------------------------------------

void Panels::history_panel() {
  if (begin_panel("History")) {
    const OfficeIds ids(office_->slot);
    history();
  }
  ImGui::End();
}

void Panels::history() {
  if (ImGui::IsWindowAppearing()) office_->history_loaded = false;
  if (!office_->history_loaded) {
    office_->history = session().history();
    office_->history_owners.clear();
    // Map every run id shown by another open office to that office, then walk saved parent chains
    // up to the 50-run chat depth so branched chats with shared ancestors find an open owner.
    std::unordered_map<std::string, int> open_run_owner;
    for (const auto& other : offices_) {
      if (other.get() == office_) continue;
      const Session& s = *other->session;
      if (!s.run().id.empty()) open_run_owner.emplace(s.run().id, other->id);
      for (const auto& earlier : s.earlier_runs()) {
        if (!earlier->id.empty()) open_run_owner.emplace(earlier->id, other->id);
      }
    }
    const std::filesystem::path runs_folder =
        demo_ ? std::filesystem::path{} : data_dir(options_.host) / "runs";
    std::unordered_map<std::string, std::string> parent_cache;
    const auto parent_of = [&](const std::string& id) -> const std::string& {
      const auto [it, inserted] = parent_cache.emplace(id, std::string{});
      if (inserted && !runs_folder.empty()) it->second = read_run_parent(runs_folder, id);
      return it->second;
    };
    for (const RunInfo& run : office_->history) {
      if (!run.open_elsewhere) continue;
      std::string cur = run.id;
      std::set<std::string> visited;
      for (int depth = 0; depth < 50 && !cur.empty() && visited.insert(cur).second; ++depth) {
        if (const auto found = open_run_owner.find(cur); found != open_run_owner.end()) {
          office_->history_owners[run.id] = found->second;
          break;
        }
        cur = parent_of(cur);
      }
    }
    office_->history_loaded = true;
  }
  const bool busy = session().busy();
  ImGui::BeginDisabled(busy);
  if (cut_button(ICON_FA_PLUS "  New chat", ButtonKind::normal)) start_new_chat();
  ImGui::EndDisabled();
  if (!office_->history_error.empty()) wrapped(palette::error, office_->history_error);
  if (office_->history.empty()) {
    section("NO SAVED CHATS");
    wrapped(ivory_shade, "Chats are kept here. Open one to see it and to go on with it.");
  } else if (busy) {
    small_text(ivory_shade, "Chats can be opened when this run has ended.", true);
  }
  // A click can mark the list for reading again, which happens in the next frame.
  for (const RunInfo& run : office_->history) history_row(run, busy);
}

void Panels::history_row(const RunInfo& run, bool busy) {
  // The open office that shows this chat (or an ancestor of it), if any.
  const Office* owner = nullptr;
  if (run.open_elsewhere) {
    if (const auto it = office_->history_owners.find(run.id); it != office_->history_owners.end()) {
      owner = find_office(it->second);
    }
  }
  const bool leaving_owner = run.open_elsewhere && !owner;
  ImGui::BeginDisabled(leaving_owner || (busy && !owner));
  ImGui::PushID(run.id.c_str());
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x, line = ImGui::GetTextLineHeight();
  const float height = line * 2 + px(12);
  if (ImGui::InvisibleButton("run", {width, height}, ImGuiButtonFlags_EnableNav) && !leaving_owner) {
    office_->history_error.clear();
    if (owner) {
      ask_switch(owner->id, true);
    } else if (session().open_run(run.id, office_->history_error)) {
      office_->history_error.clear();
      office_->last_steering_id.clear();
      office_->selected.clear();
      office_->lead.clear();
      office_->submit_error.clear();
      office_->focus_prompt = true;
      read_histories_again();
    }
  }
  const bool hot = row_is_hot();
  ImDrawList* const list = ImGui::GetWindowDrawList();
  draw_cut_rect(list, at, {at.x + width, at.y + height}, px(7), packed(navy, hot ? 0.95f : 0.5f), 0);
  draw_status(list, {at.x + px(17), at.y + px(6) + line / 2}, px(6.5f), as_task_status(run.status), now_ms_);
  const float x = at.x + px(33), room = width - px(43);
  list->AddText({x, at.y + px(5)}, ImGui::GetColorU32(rgba(ivory)), fit_text(run.prompt, room).c_str());
  ImGui::PushFont(nullptr, kSmallSize);
  std::string when = local_time(run.started_ms) + "  " +
                     title_case(history_detail(run, session().workspace(), session().workspace_info().folders));
  const std::string elsewhere = owner ? "open in " + owner->name : kStoppingElsewhere;
  if (run.open_elsewhere) when = elsewhere + "  " + when;   // in front, as the end may be cut
  list->AddText({x, at.y + px(5) + line}, ImGui::GetColorU32(rgba(owner ? gold_light : ivory_shade)),
                fit_text(when, room).c_str());
  ImGui::PopFont();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
    const std::string place = run.folders.empty() ? run.workspace : folder_lines(run.folders);
    if (owner) {
      ImGui::SetTooltip("%s\n%s\n%s", run.prompt.c_str(), place.c_str(), elsewhere.c_str());
    } else if (leaving_owner) {
      ImGui::SetTooltip("%s\n%s\nStopping; can be opened when finished", run.prompt.c_str(),
                        place.c_str());
    } else {
      ImGui::SetTooltip("%s\n%s", run.prompt.c_str(), place.c_str());
    }
  }
  ImGui::PopID();
  ImGui::EndDisabled();
}

// --- Closing -----------------------------------------------------------------------

namespace {

// Null until a button is pressed.
std::optional<DirtyChoice> files_popup(const std::string& question, const std::string& problem) {
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
  if (!ImGui::BeginPopupModal(kFilesTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize |
                                                    ImGuiWindowFlags_NoSavedSettings)) return std::nullopt;
  ImGui::TextUnformatted(question.c_str());
  if (!problem.empty()) wrapped(palette::error, problem);
  std::optional<DirtyChoice> choice;
  if (cut_button("Save All", ButtonKind::main)) choice = DirtyChoice::save_all;
  ImGui::SameLine();
  if (cut_button("Discard", ButtonKind::danger)) choice = DirtyChoice::discard;
  ImGui::SameLine();
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  if (cut_button("Cancel", ButtonKind::normal) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    choice = DirtyChoice::cancel;
  }
  ImGui::EndPopup();
  return choice;
}

void close_popup(const char* title) {
  if (ImGui::IsPopupOpen(title)) {
    ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->BeginPopupStack.Size, true);
  }
}

}  // namespace

// Before a change of the workspace that would lose unsaved files.
void Panels::workspace_question() {
  if (!office_->pending_change) return;
  Office::PendingChange& change = *office_->pending_change;
  if (!ImGui::IsPopupOpen(kFilesTitle)) {
    dirty_error_.clear();
    ImGui::OpenPopup(kFilesTitle);
  }
  const auto choice = files_popup(change.question, dirty_error_);
  if (!choice) return;
  dirty_error_.clear();
  if (*choice == DirtyChoice::cancel) {
    closing_.reset();
    office_->workspace_draft = field_text(office_->workspace);
  } else {
    for (const WorkspaceFolder& folder : change.leaving) {
      if (*choice == DirtyChoice::save_all &&
          office_->tools->resolve_dirty_in(folder.path, *choice, dirty_error_) != ToolResult::ok) {
        return;                             // the popup shows the error
      }
    }
    change.discard = *choice == DirtyChoice::discard;
    if (change.prepared) apply_change(*office_, std::move(change));
    else write_change(std::move(change));
  }
  office_->pending_change.reset();          // also releases the workspace file
  close_popup(kFilesTitle);
}

// Before a workspace file opens for the first time: it decides where agents may write.
void Panels::opening_question() {
  if (!opening_ || !begin_question(kOpenTitle)) return;
  const ImVec2 screen = ImGui::GetMainViewport()->WorkSize;
  const float width = std::min(px(520), screen.x - px(80));
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
  ImGui::TextUnformatted("Agents can read and change files in these folders:");
  ImGui::PopTextWrapPos();
  std::vector<std::string> lines;
  float height = 0;                         // known at once, so that the popup does not grow
  for (const WorkspaceFolder& folder : opening_->folders) {
    lines.push_back(folder.path + (folder.missing ? "  (not found)" : ""));
    height += ImGui::CalcTextSize(lines.back().c_str(), nullptr, false, width - px(20)).y +
              ImGui::GetStyle().ItemSpacing.y;
  }
  height = std::min(height, std::max(px(60), screen.y - px(240)));
  if (ImGui::BeginChild("##folders", {width, height})) {
    ImGui::PushTextWrapPos(width - px(20));   // beside the scroll bar
    for (std::size_t i = 0; i < lines.size(); ++i) {
      ImGui::TextColored(rgba(opening_->folders[i].missing ? ivory_shade : ivory), "%s", lines[i].c_str());
    }
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();
  ImGui::Dummy({0, px(8)});
  const bool open = cut_button("Open workspace", ButtonKind::normal, {px(150), px(34)});
  ImGui::SameLine();
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  const bool cancel = cut_button("Cancel", ButtonKind::main, {px(150), px(34)}) ||
                      ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  if (open || cancel) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
  if (!open && !cancel) return;
  const Opening answered = *std::exchange(opening_, std::nullopt);
  if (cancel) {
    closing_.reset();
    office_->workspace_draft = field_text(office_->workspace);
  } else {
    check_open(answered.path, answered.new_office, true, answered);
  }
}

// One step of closing an office or the window. Nothing is stopped or lost before the last answer.
void Panels::closing_question() {
  using Stage = Closing::Stage;
  if (!closing_ || opening_ || office_->pending_change) return;
  const bool window = closing_->office == 0;
  std::vector<Office*> asked = by_slot();
  if (!window) std::erase_if(asked, [&](const Office* office) { return office->id != closing_->office; });

  if (closing_->stage == Stage::runs) {
    std::vector<Office*> busy = asked;
    std::erase_if(busy, [](const Office* office) { return !office->session->busy(); });
    if (!runs_question(busy)) return;
    closing_->stage = Stage::files;
  }
  if (closing_->stage == Stage::files) {
    const auto unsaved = std::ranges::find_if(asked, [&](const Office* office) {
      return office->tools->has_dirty() && !closing_->discarded.contains(office->id);
    });
    if (unsaved != asked.end()) {
      if (*unsaved == office_) files_question(**unsaved);
      else switch_ = Switch{(*unsaved)->id, false, true};
      return;
    }
    if (!window) {
      closing_->stage = Stage::done;        // start_closing() ends it, before the next windows
      return;
    }
    for (const auto& office : offices_) {
      office->session->cancel();
      office->stopping = true;
    }
    closing_->stage = Stage::stopping;
  }
  if (closing_->stage == Stage::stopping) {
    if (working()) stopping_popup();
    else may_close_ = true;
  }
}

bool Panels::runs_question(const std::vector<Office*>& busy) {
  if (busy.empty()) {
    close_popup(kStopTitle);                // the runs have ended while it was open
    return true;
  }
  std::string text;
  if (closing_->office != 0) {
    text = "Agents are still working in " + busy.front()->name + ". Closing this office stops them.";
  } else if (!several()) {
    text = "Agents are still working. Closing the window stops them.";
  } else {
    for (const Office* const office : busy) text += (text.empty() ? "" : ", ") + office->name;
    text = "Agents are still working in: " + text + ". Closing the window stops them.";
  }
  if (!begin_question(kStopTitle)) return false;
  ImGui::TextUnformatted((text + "\nWhat they have changed so far stays in the workspace.").c_str());
  ImGui::Dummy({0, px(8)});
  const bool proceed = cut_button("Stop and close", ButtonKind::danger, {px(150), px(34)});
  ImGui::SameLine();
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  const bool keep = cut_button("Keep running", ButtonKind::main, {px(150), px(34)}) ||
                    ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  if (keep || proceed) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
  if (keep) closing_.reset();
  return proceed && !keep;
}

void Panels::files_question(Office& office) {
  if (!ImGui::IsPopupOpen(kFilesTitle)) {
    dirty_error_.clear();
    ImGui::OpenPopup(kFilesTitle);
  }
  const auto choice = files_popup(closing_->office != 0 ? "Save changes before closing this office?"
                                  : several() ? "Save changes in " + office.name + " before closing the Nexus?"
                                              : "Save changes before closing the Nexus?",
                                  dirty_error_);
  if (!choice) return;
  dirty_error_.clear();
  if (*choice == DirtyChoice::cancel) {
    closing_.reset();
  } else if (*choice == DirtyChoice::discard) {
    closing_->discarded.insert(office.id);  // only noted, so that a later Cancel loses nothing
  } else if (office.tools->resolve_dirty(DirtyChoice::save_all, dirty_error_) != ToolResult::ok) {
    return;                                 // the popup shows the error
  }
  close_popup(kFilesTitle);
}

void Panels::stopping_popup() {
  if (!begin_question(kStoppingTitle)) return;
  ImGui::TextUnformatted("The window closes when they have stopped.");
  ImGui::EndPopup();
}

}  // namespace nexus::app
