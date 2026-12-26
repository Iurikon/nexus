#include <app/panels.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

#include <extras/IconsFontAwesome6.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <app/agent_windows.h>
#include <app/chrome.h>
#include <app/markdown_view.h>
#include <app/source_control_model.h>
#include <app/theme.h>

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

bool same_settings(const Config& a, const Config& b) {   // last_workspace is not a setting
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

// Puts the notice above all panels and below open menus, popups and dialogs. raised: a panel that
// comes above the other panels, null if none. False: there is no notice.
bool sort_windows(ImGuiContext& context, const ImGuiWindow* raised) {
  const ImGuiWindow* const card = ImGui::FindWindowByName(kNoticeCard);
  const ImGuiWindow* const strip = ImGui::FindWindowByName(kNoticeStrip);
  if (!(card && card->Active) && !(strip && strip->Active)) return false;
  const auto rank = [&](const ImGuiWindow* window) {   // children stay with their window
    const ImGuiWindow* const root = window->RootWindow;
    if (root == card || root == strip) return 2;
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

Panels::Panels(Session& session, FloorView& floor, void* window, std::string selected, bool demo)
    : session_(session), floor_(floor), window_(window), selected_(std::move(selected)),
      tools_(!demo), source_control_(demo), demo_(demo), workspace_draft_(session.workspace()) {
  tools_.set_workspace(path_from_utf8(session_.workspace()));
  source_control_.set_workspace(path_from_utf8(session_.workspace()));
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

std::string Panels::agent_name(const std::string& id) const {
  return name_in(session_.run(), id);
}

void Panels::call_for_attention() {
  const RunState& run = session_.run();
  if (!session_.busy()) announced_.clear();
  if (!session_.busy() || !run.live) return;
  for (const UserPrompt& prompt : run.prompts) {
    if (prompt.state == PromptState::pending && announced_.insert(prompt.id).second) ask_attention(window_);
  }
}

void Panels::draw(std::int64_t now_ms) {
  now_ms_ = now_ms;
  if (shown_run_ != session_.run().id || shown_scale_ != px(1)) {
    shown_run_ = session_.run().id;
    shown_scale_ = px(1);
    clear_markdown_cache();
  }
  const bool busy = session_.busy();
  if (busy != was_busy_) {
    history_loaded_ = false;
    if (busy) last_steering_id_.clear();
  }
  if (!busy) stopping_ = false;
  was_busy_ = busy;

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
  const RunState& run = session_.run();
  std::erase_if(prompt_responses_, [&](const auto& entry) {
    return run.viewing_history || std::ranges::find(run.prompts, entry.first, &UserPrompt::id) ==
                                      run.prompts.end();
  });
  if (!selected_.empty() && run.status != RunStatus::idle && run.status != RunStatus::planning &&
      !run.agent(selected_)) {
    selected_.clear();
  }
  floor_panel();
  tasks_panel();
  history_panel();
  providers_panel();
  agent_panel();
  settings_panel();
  command_panel();
  const std::string before_subagents = selected_;
  agent_windows_.draw(session_.run(), session_.config(), now_ms_, selected_);
  if (!selected_.empty() && selected_ != before_subagents) focus_reports_ = true;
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
             [&](bool& open) { source_control_.draw(open, session_.busy(), now_ms_); });
  centre_tab(editor_state_, kEditorWindowName, [&](bool& open) { tools_.draw_editor(open); });
  close_question();
  dirty_question();

  if (focus_in_ > 0 && --focus_in_ == 0) {   // when all panels are in their place
    if (new_layout_) {
      for (const char* name : {"Tasks", "Agent"}) ImGui::SetWindowFocus(name);
    }
    new_layout_ = false;
    if (std::exchange(floor_first_, false) && !editor_state_.open) ImGui::SetWindowFocus("Floor");
    ImGui::SetWindowFocus("Command");
    focus_prompt_ = true;
  }
  prompt_notice_window(dockspace);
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
  ImGui::DockBuilderDockWindow("Agent", right);
  ImGui::DockBuilderDockWindow(AgentWindows::activity_window, right);
  ImGui::DockBuilderDockWindow("Settings", right);
  ImGui::DockBuilderFinish(dockspace);
  new_layout_ = true;
  focus_in_ = 2;
}

// --- Floor -------------------------------------------------------------------------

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
      agent_windows_.menu();
      if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Code Editor")) request_editor_open(editor_state_);
        if (ImGui::MenuItem(kSourceControlWindowName)) request_editor_open(source_control_state_);
        ImGui::EndMenu();
      }
      ImGui::EndMenuBar();
    }
    ImGui::PopStyleColor(2);
    const ImVec2 origin = ImGui::GetCursorScreenPos(), size = ImGui::GetContentRegionAvail();
    const FloorAction action = floor_.draw(session_.run(), session_.config(), now_ms_, selected_);
    if (action.kind == FloorAction::Kind::bubble) {
      agent_windows_.open_activity(session_.run(), action.agent);
    } else if (action.kind == FloorAction::Kind::desk && session_.run().agent(action.agent)) {
      selected_ = action.agent;
      focus_reports_ = true;
      ImGui::SetWindowFocus("Agent");
    }

    ImDrawList* const list = ImGui::GetWindowDrawList();
    const ImVec2 at{origin.x + px(24), origin.y + px(16)};
    list->AddText(fonts().strong, px(kTitleSize), at, packed(gold), "T H E   N E X U S");
    const float below = at.y + px(kTitleSize) + px(8);
    list->AddRectFilledMultiColor({at.x, below}, {at.x + px(190), below + px(1.5f)}, packed(gold),
                                  packed(gold_deep, 0), packed(gold_deep, 0), packed(gold));
    const char* const keys = "Drag to pan    Wheel to zoom    F fits the room";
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

void Panels::commit_workspace(const std::string& path) {
  const std::string previous = session_.workspace();
  workspace_error_.clear();
  if (!session_.select_workspace(path, workspace_error_)) return;
  workspace_draft_ = session_.workspace();
  if (previous != session_.workspace()) {
    tools_.set_workspace(path_from_utf8(session_.workspace()));
    source_control_.set_workspace(path_from_utf8(session_.workspace()));
    clear_attachment_state();
  }
}

void Panels::request_workspace(std::string path) {
  if (session_.busy()) {
    workspace_error_ = "A run is active";
    return;
  }
  std::error_code path_error;
  const auto candidate = path_from_utf8(path);
  const bool same_folder = !session_.workspace().empty() && candidate.is_absolute() &&
                           std::filesystem::equivalent(candidate, path_from_utf8(session_.workspace()), path_error);
  if (!demo_ && tools_.has_dirty() && !same_folder && candidate.is_absolute() &&
      std::filesystem::is_directory(candidate, path_error)) {
    pending_workspace_ = std::move(path);
    workspace_error_.clear();
    return;
  }
  commit_workspace(path);
}

std::string Panels::composer_provider(const Continuation& chat) const {
  const std::string& usual = chat.mode == ContinueMode::none || chat.provider.empty()
                                 ? session_.config().lead : chat.provider;
  // A chat goes on with the provider that holds its session, unless its text is sent again.
  return lead_.empty() || chat.mode == ContinueMode::resume ? usual : lead_;
}

ComposerView Panels::composer() const {
  const Continuation chat = session_.continuation();
  return composer_view(chat, session_.run().status, session_.busy(),
                       draft_sendable(prompt_, prompt_attachments_),
                       provider_label(session_.config(), composer_provider(chat)),
                       session_.target_workspace());
}

void Panels::start_new_chat() {
  submit_error_.clear();
  history_error_.clear();
  if (!session_.new_chat(submit_error_)) return;
  lead_.clear();
  selected_.clear();
  last_steering_id_.clear();
  history_loaded_ = false;
  focus_prompt_ = true;
}

void Panels::submit(bool steering, bool fresh_session) {
  submit_error_.clear();
  attachment_error_.clear();
  attachment_note_.clear();
  attachment_note_until_ms_ = 0;
  if (steering) {
    std::string id;
    if (session_.steer(compose_message(steering_, steering_attachments_), id, submit_error_)) {
      steering_.clear();
      clear_attachments(steering_attachments_);
      attachment_error_.clear();
      attachment_note_.clear();
      attachment_note_until_ms_ = 0;
      last_steering_id_ = std::move(id);
      agent_windows_.open_activity(session_.run(), {}, false);
    }
    return;
  }
  SubmitRequest request;
  request.prompt = compose_message(prompt_, prompt_attachments_);
  if (composer().blocked) return;            // never a new chat in place of the shown one
  const Continuation chat = session_.continuation();
  request.lead = chat.mode == ContinueMode::resume ? "" : lead_;
  request.continue_conversation = chat.mode != ContinueMode::none;
  request.fresh_session = fresh_session;
  if (session_.submit(request, submit_error_)) {
    prompt_.clear();
    clear_attachments(prompt_attachments_);
    attachment_error_.clear();
    attachment_note_.clear();
    attachment_note_until_ms_ = 0;
    last_steering_id_.clear();
    submit_error_.clear();
    selected_.clear();
  }
}

void Panels::clear_attachment_feedback() {
  attachment_error_.clear();
  attachment_note_.clear();
  attachment_note_until_ms_ = 0;
}

void Panels::clear_attachment_state() {
  clear_attachments(prompt_attachments_);
  clear_attachments(steering_attachments_);
  clear_attachment_feedback();
}

void Panels::paste_attachment(bool steering) {
  const ClipboardReadResult result = read_clipboard_image();
  if (result.status == ClipboardReadStatus::none) return;   // ordinary text paste
  // Claim V before the text widget sees it so InputTextMultiline does not paste text too.
  ImGui::SetKeyOwner(ImGuiKey_V, ImGui::GetID("##screenshot_paste_owner"),
                     ImGuiInputFlags_LockThisFrame | ImGuiInputFlags_LockUntilRelease);
  AttachmentDraft& draft = steering ? steering_attachments_ : prompt_attachments_;
  if (result.status == ClipboardReadStatus::error) {
    attachment_error_ = result.error;
    attachment_note_.clear();
    attachment_note_until_ms_ = 0;
    return;
  }
  if (!can_add_attachment(draft)) {
    attachment_error_ = std::string(kErrorTooManyAttachments);
    attachment_note_.clear();
    attachment_note_until_ms_ = 0;
    return;
  }
  std::string save_error;
  const std::optional<Attachment> saved =
      save_screenshot(path_from_utf8(session_.target_workspace()), result.image, now_ms_, save_error);
  if (!saved) {
    attachment_error_ = save_error;
    attachment_note_.clear();
    attachment_note_until_ms_ = 0;
    return;
  }
  if (!add_attachment(draft, *saved, save_error)) {
    attachment_error_ = save_error;
    attachment_note_.clear();
    attachment_note_until_ms_ = 0;
    return;
  }
  attachment_error_.clear();
  submit_error_.clear();
  attachment_note_ = "Screenshot attached: " + saved->filename;
  attachment_note_until_ms_ = now_ms_ + 4000;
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
    ImGui::SetItemTooltip("%s\n%ux%u · %llu bytes", item.relative_path.c_str(), item.width, item.height,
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
  if (refocus_field) focus_prompt_ = true;
  return true;
}

bool Panels::prompt_field(std::string& draft, float height, bool steering) {
  constexpr float size = 18.5f;
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(16), px(12)));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, rgba(0x0A1226));
  ImGui::PushStyleColor(ImGuiCol_NavCursor, rgba(cyan, 0));   // it has its own frame
  ImGui::PushFont(nullptr, size);
  if (std::exchange(focus_prompt_, false)) ImGui::SetKeyboardFocusHere();
  const bool enter = ImGui::InputTextMultiline(
      steering ? "##steering" : "##prompt", &draft, {-1, height},
      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_WordWrap);
  if (ImGui::IsItemEdited()) {
    submit_error_.clear();
    attachment_error_.clear();
  }
  if (enter) focus_prompt_ = true;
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
                                   : session_.can_continue()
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
  if (const auto folder = folder_dialog_.take()) {
    workspace_draft_ = *folder;
    request_workspace(*folder);
  }
  if (begin_panel("Command")) {
    if (begin_tabs("command_tabs")) {
      if (ImGui::BeginTabItem("Prompt")) {
        prompt_tab();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Terminal")) {
        tools_.draw_terminal();
        ImGui::EndTabItem();
      }
      const RunState& run = session_.run();
      const auto pending = session_.busy() && !stopping_ && !run.viewing_history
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
  return closing_ || pending_workspace_.has_value() || folder_dialog_.active() ||
         ImGui::GetTopMostPopupModal() != nullptr;
}

void Panels::stop_button(bool modal, float width, float height) {
  ImGui::BeginDisabled(stopping_ || modal);
  if (cut_button(stopping_ ? "Stopping...###stop" : "Stop###stop", ButtonKind::danger, {width, height})) {
    session_.cancel();
    stopping_ = true;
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
  small_text(ivory_shade, provider_label(session_.config(), prompt.provider) + " · " + state);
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
  auto& response = prompt_responses_[prompt.id];
  ImGui::BeginDisabled(locked || !has_preview(prompt));
  wrapped(ivory_shade, "Reply");
  ImGui::InputTextMultiline("##reply", &response.reply, {-1, px(kReplyHeight)}, ImGuiInputTextFlags_WordWrap);
  if (ImGui::IsItemEdited()) response.error.clear();
  ImGui::EndDisabled();
}

void Panels::prompt_reply_button(const UserPrompt& prompt, bool locked,
                                 std::optional<PromptSubmission>& submission) {
  const bool blank = prompt_responses_[prompt.id].reply.find_first_not_of(" \t\r\n") == std::string::npos;
  ImGui::BeginDisabled(locked || submission.has_value() || blank || !has_preview(prompt));
  if (cut_button("Send reply", ButtonKind::main, {0, px(32)})) submission = {prompt.id, PromptAction::answer};
  ImGui::EndDisabled();
}

const std::string* Panels::prompt_error(const UserPrompt& prompt) const {
  const auto response = prompt_responses_.find(prompt.id);
  if (response == prompt_responses_.end() || response->second.error.empty()) return nullptr;
  return &response->second.error;
}

// Session can pump and change the prompt list when it consumes a response.
void Panels::send_response(const PromptSubmission& submission) {
  const auto& [id, action] = submission;
  auto& response = prompt_responses_[id];
  const std::string_view answer = action == PromptAction::answer ? response.reply : std::string_view{};
  if (session_.respond_to_prompt(id, action, answer, response.error)) prompt_responses_.erase(id);
}

void Panels::user_prompts_tab() {
  const bool modal = command_modal_active();
  if (session_.busy()) stop_button(modal, px(100), px(26));

  const RunState& run = session_.run();
  const bool live = session_.busy() && run.live && !run.viewing_history;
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
      const bool locked = stopping_ || modal;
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
  const RunState& run = session_.run();
  PromptNoticeView view = prompt_notice(notice_, run, session_.busy(), stopping_, now_ms_);
  const bool card = view.mode == PromptNoticeMode::card;
  if (!card || notice_drawn_ != view.id) notice_frames_ = 0;
  notice_drawn_ = view.id;
  // Time that passes before the card is on the screen does not count, however long a frame takes.
  if (notice_frames_ < 2) view.armed = false;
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
      if (cut_button("Show", ButtonKind::normal, {show_w, show_h})) restore_notice(notice_, now_ms_);
      ImGui::EndDisabled();
    }
  }
  ImGui::End();
  // The arming delay counts from the first frame after the one that brought the card on the screen.
  if (card && !notice_.minimized && notice_frames_ < 2) {
    restore_notice(notice_, now_ms_);
    notice_frames_ = still_measuring(window) ? 0 : notice_frames_ + 1;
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
  if (cut_button("Later", ButtonKind::normal, {later_w, button_h})) minimize_notice(notice_);
  ImGui::EndDisabled();
  ImGui::PopID();
}

// --- Prompt ------------------------------------------------------------------------

void Panels::prompt_tab() {
  const bool steering = session_.busy();  // This is the displayed intent for both input paths.
  const Continuation chat = session_.continuation();
  const ComposerView view = composer();
  const bool has_chat = !steering && (view.blocked || chat.mode != ContinueMode::none);
  const bool resuming = chat.mode == ContinueMode::resume;
  const bool modal = command_modal_active();
  const bool workspace_locked = steering || modal || demo_;
  std::string& draft = steering ? steering_ : prompt_;
  AttachmentDraft& active_attachments = steering ? steering_attachments_ : prompt_attachments_;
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

  const auto last = std::ranges::find(session_.run().steering, last_steering_id_, &SteeringEntry::id);
  const bool show_receipt = !last_steering_id_.empty() && last != session_.run().steering.end();
  const std::string& workspace_error = workspace_error_.empty() ? session_.workspace_error() : workspace_error_;
  const bool show_note = !attachment_note_.empty() && now_ms_ < attachment_note_until_ms_;
  const bool note_status = show_note && submit_error_.empty() && attachment_error_.empty() &&
                           workspace_error.empty();
  const bool receipt_status = show_receipt && submit_error_.empty() && attachment_error_.empty() &&
                              workspace_error.empty() && !show_note;
  const std::string status = !submit_error_.empty() ? submit_error_
                           : !attachment_error_.empty() ? attachment_error_
                           : !workspace_error.empty() ? workspace_error
                           : show_note ? attachment_note_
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
  if (!steering && (!steering_.empty() || !steering_attachments_.items.empty())) {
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
        agent_windows_.open_activity(session_.run(), "lead");
      }
      ImGui::SetItemTooltip("%s", last->detail.empty() ? last->body.c_str() : last->detail.c_str());
    } else if (note_status) {
      wrapped(ivory_shade, status);
    } else {
      wrapped(palette::error, status);
    }
  }
  if (!steering && (!steering_.empty() || !steering_attachments_.items.empty()) &&
      ImGui::TreeNode("Unsent steering draft")) {
    if (!steering_.empty()) wrapped(ivory, steering_);
    if (!demo_ && !steering_attachments_.items.empty()) {
      attachment_chips(steering_attachments_, ImGui::GetContentRegionAvail().x, false);
    }
    if (cut_button("Copy draft", ButtonKind::normal)) {
      ImGui::SetClipboardText(compose_message(steering_, steering_attachments_).c_str());
    }
    ImGui::SameLine();
    if (cut_button("Discard draft", ButtonKind::normal)) {
      steering_.clear();
      clear_attachments(steering_attachments_);
    }
    ImGui::TreePop();
  }

  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                      ImVec2(px(9), (row - ImGui::GetTextLineHeight()) / 2));
  ImGui::BeginDisabled(workspace_locked);
  if (cut_button(ICON_FA_FOLDER_OPEN "##folder", ButtonKind::normal, {row, row})) {
    folder_dialog_.open(window_, session_.workspace());
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", demo_ ? "Not available in demo mode"
                                 : steering ? "A run is active" : "Choose a workspace folder");
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(path_w);
  std::string locked_workspace = session_.workspace();
  std::string& workspace_field = workspace_locked ? locked_workspace : workspace_draft_;
  const bool open_path = ImGui::InputTextWithHint("##workspace", "Workspace folder", &workspace_field,
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
  const bool path_active = ImGui::IsItemActive() || ImGui::IsItemDeactivated();
  if (ImGui::IsItemEdited()) workspace_error_.clear();
  ImGui::SetItemTooltip("%s", workspace_field.empty() ? "The folder the agents work in" : workspace_field.c_str());
  ImGui::SameLine();
  if (cut_button("Open", ButtonKind::normal, {open_w, row}) || open_path) {
    request_workspace(workspace_draft_);
  }
  ImGui::EndDisabled();
  if (!wrap_controls) ImGui::SameLine();

  const Config& config = session_.config();
  const std::string lead = steering && !session_.run().agents.empty()
                              ? session_.run().agents.front().provider
                              : composer_provider(chat);
  const std::string lead_label = "Lead: " + provider_label(config, lead);
  const ProviderIdentity lead_provider = provider_identity(config, lead);
  ImGui::BeginDisabled(steering || resuming || modal);
  ImGui::SetNextItemWidth(lead_w);
  if (ImGui::BeginCombo("##lead", nullptr)) {
    for (const ProviderStatus& provider : session_.providers()) {
      ImGui::PushID(provider.id.c_str());
      provider_tag(config, provider.id);
      if (ImGui::Selectable(provider.label.c_str(), provider.id == lead)) {
        lead_ = provider.id;
        submit_error_.clear();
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

  const bool can_send = !stopping_ && !modal && !pending_workspace_ && !folder_dialog_.active() &&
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
  if (can_send && !stopping_ && (pressed || (prompt_focus && (enter || shortcut)))) {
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
  if (!begin_panel("Tasks")) {
    ImGui::End();
    return;
  }
  const RunState& run = session_.run();
  const Config& config = session_.config();
  if (run.agents.empty()) {
    section("NO RUN YET");
    wrapped(ivory_shade, "Write a prompt below. The lead splits it into tasks, and each task gets a desk.");
    ImGui::End();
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
    std::string needs;
    if (i > 0 && i - 1 < run.plan.tasks.size()) {
      for (const std::string& id : run.plan.tasks[i - 1].depends_on) {
        needs += (needs.empty() ? "After " : ", ") + agent_name(id);
      }
    }
    const float height = px(7) + line + small + (needs.empty() ? 0 : small) + px(7);

    const bool is_selected = agent.id == selected_;
    if (ImGui::InvisibleButton("row", {width, height}, ImGuiButtonFlags_EnableNav)) {
      selected_ = is_selected ? "" : agent.id;
      if (!is_selected) {
        focus_reports_ = true;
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
    if (!needs.empty()) {
      y += small;
      list->AddText({x, y}, packed(ivory_shade, 0.65f), fit_text(needs, room).c_str());
    }
    ImGui::PopFont();
    if (!tooltip.empty()) ImGui::SetItemTooltip("%s", tooltip.c_str());
    ImGui::PopID();
  }
  ImGui::End();
}

// --- Providers ---------------------------------------------------------------------

void Panels::providers_panel() {
  if (!begin_panel("Providers")) {
    ImGui::End();
    return;
  }
  if (cut_button(ICON_FA_ROTATE "  Refresh", ButtonKind::normal)) session_.refresh_providers();
  const RunState& run = session_.run();
  const Config& config = session_.config();
  const auto& accounts = session_.account_telemetry();
  for (const ProviderStatus& provider : session_.providers()) {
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
  if (session_.providers().empty()) wrapped(ivory_shade, "No providers are set up.");
  ImGui::End();
}

// --- Agent -------------------------------------------------------------------------

void Panels::agent_panel() {
  if (begin_panel("Agent")) {
    const AgentState* const agent = selected_.empty() ? nullptr : session_.run().agent(selected_);
    if (agent) {
      agent_details(*agent);
    } else {
      overview();
    }
  }
  ImGui::End();
}

void Panels::overview() {
  const RunState& run = session_.run();
  if (run.agents.empty()) {
    section("OVERVIEW");
    wrapped(ivory_shade,
            "The summary, notices and messages of a run appear here. Click a desk to see what its "
            "agent does.");
    return;
  }
  if (!session_.earlier_runs().empty()) {
    section("EARLIER IN THIS CHAT");
    for (const auto& earlier : session_.earlier_runs()) earlier_run(*earlier);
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
    if (!run.workspace.empty()) small_text(ivory_shade, ICON_FA_FOLDER_OPEN "  " + run.workspace, true);
  }
  if (!run.steering.empty() && cut_button("Steering activity", ButtonKind::normal)) {
    agent_windows_.open_activity(run, "lead");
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
  right_text(ivory_shade, time_text(state.sent_ms - session_.run().started_ms));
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
  const RunState& run = session_.run();
  const Config& config = session_.config();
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
    const bool show_reports = std::exchange(focus_reports_, false);
    if (ImGui::BeginTabItem("Reports", nullptr, show_reports ? ImGuiTabItemFlags_SetSelected : 0)) {
      reports(agent);
      ImGui::EndTabItem();
    }
    end_tabs();
  }
  if (back) selected_.clear();
}

void Panels::reports(const AgentState& agent) {
  const std::int64_t started = session_.run().started_ms;
  const bool other_agent = report_run_ms_ != started || report_agent_ != agent.id;
  if (other_agent || report_version_ >= agent.reports.size() || report_version_ + 1 == report_count_) {
    report_version_ = agent.reports.empty() ? 0 : agent.reports.size() - 1;
  }
  report_run_ms_ = started;
  report_agent_ = agent.id;
  report_count_ = agent.reports.size();
  if (agent.reports.empty()) {
    wrapped(ivory_shade, "Report unavailable");
    return;
  }
  const auto label = [&](std::size_t index) {
    const AgentReport& version = agent.reports[index];
    return "Version " + std::to_string(index + 1) + " · " +
           provider_label(session_.config(), version.provider);
  };
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##report_version", label(report_version_).c_str())) {
    for (std::size_t i = agent.reports.size(); i-- > 0;) {
      provider_tag(session_.config(), agent.reports[i].provider);
      if (ImGui::Selectable(label(i).c_str(), i == report_version_)) report_version_ = i;
      if (i == report_version_) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  const Report& report = agent.reports[report_version_].report;
  const std::string source = agent.id + "/" + std::to_string(started) + "/" + std::to_string(report_version_);
  ImGui::PushID(source.c_str());
  if (ImGui::BeginChild("report", {0, 0})) {
    draw_report(session_.run(), report);
  }
  ImGui::EndChild();
  ImGui::PopID();
}

void Panels::transcript(const AgentState& agent) {
  ImGui::BeginChild("transcript", {0, 0});
  const RunState& run = session_.run();
  const std::string shown = run.id + "/" + std::to_string(run.started_ms) + "/" + agent.id;
  const bool other_agent = shown_agent_ != shown;
  if (other_agent) {
    shown_agent_ = shown;
    clicked_.clear();
    follow_ = true;
  } else {
    // At the end it follows; scrolling up by any means leaves the end.
    follow_ = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
  }
  if (agent.transcript.empty()) {
    wrapped(ivory_shade, agent.status == TaskStatus::pending ? "Waiting for its turn." : "Nothing yet.");
  }
  ImGui::PushID(shown.c_str());
  heights_.begin(follow_);
  for (std::size_t i = 0; i < agent.transcript.size(); ++i) {
    const TranscriptEntry& item = agent.transcript[i];
    const bool clicked = std::ranges::find(clicked_, i) != clicked_.end();
    const std::uint64_t signature = row_signature(
        {shown}, {i, item.text.size(), item.detail.size(), item.finished, item.error, clicked});
    if (heights_.skip(signature, item.finished)) continue;
    ImGui::PushID(static_cast<int>(i));
    entry(agent, item, i);
    ImGui::PopID();
    heights_.done();
  }
  heights_.end(agent.transcript.size());
  ImGui::PopID();
  if (follow_) ImGui::SetScrollHereY(1);
  ImGui::EndChild();
}

void Panels::entry(const AgentState& agent, const TranscriptEntry& item, std::size_t index) {
  std::uint32_t tint = ivory_shade;
  std::string head, body = item.text;
  const SteeringEntry* steer = steering_for_entry(session_.run(), agent.id, item);
  if (item.kind == EntryKind::message_in || item.kind == EntryKind::message_out) {
    const bool out = item.kind == EntryKind::message_out;
    head = out ? "Message sent" : "Message received";
    tint = cyan;
    for (const MessageState& state : session_.run().messages) {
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
  const std::string time = time_text(item.time_ms - session_.run().started_ms);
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
        const auto old = std::find(clicked_.begin(), clicked_.end(), index);
        if (old == clicked_.end()) {
          clicked_.push_back(index);
        } else {
          clicked_.erase(old);
        }
      }
    }
    right_text(ivory_shade, time);
    // A failed tool shows its result from the start, the others after a click.
    const bool clicked = std::find(clicked_.begin(), clicked_.end(), index) != clicked_.end();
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
  if (!begin_panel("Settings")) {
    ImGui::End();
    return;
  }
  if (!draft_loaded_) {
    draft_ = session_.config();
    draft_loaded_ = true;
  }
  const float footer = px(34) + ImGui::GetTextLineHeightWithSpacing() * 1.3f;
  ImGui::BeginChild("fields", {0, ImGui::GetContentRegionAvail().y - footer});
  if (!session_.config_error().empty()) wrapped(palette::error, session_.config_error());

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
  ImGui::EndChild();

  const bool changed = !same_settings(draft_, session_.config());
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
    draft_.last_workspace = session_.config().last_workspace;
    settings_error_.clear();
    if (session_.save_config(draft_, settings_error_)) {
      settings_error_.clear();
      settings_note_ = "Saved. Changes apply from the next run.";
      draft_loaded_ = false;
      submit_error_.clear();
    }
  }
  ImGui::SameLine();
  if (cut_button("Discard", ButtonKind::normal, {px(96), px(32)})) {
    draft_loaded_ = false;
    settings_error_.clear();
  }
  ImGui::EndDisabled();
  ImGui::End();
}

void Panels::provider_settings(ProviderConfig& provider, std::size_t index) {
  ImGui::PushID(static_cast<int>(index));
  provider_tag(draft_, provider.id);
  const bool open = ImGui::TreeNodeEx("provider", ImGuiTreeNodeFlags_None, "%s",
                                      provider.label.empty() ? provider.id.c_str() : provider.label.c_str());
  const ProviderStatus* status = nullptr;
  for (const ProviderStatus& known : session_.providers()) {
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
  if (!begin_panel("History")) {
    ImGui::End();
    return;
  }
  if (ImGui::IsWindowAppearing()) history_loaded_ = false;
  if (!history_loaded_) {
    history_ = session_.history();
    history_loaded_ = true;
  }
  const bool busy = session_.busy();
  ImGui::BeginDisabled(busy);
  if (cut_button(ICON_FA_PLUS "  New chat", ButtonKind::normal)) start_new_chat();
  ImGui::EndDisabled();
  if (!history_error_.empty()) wrapped(palette::error, history_error_);
  if (history_.empty()) {
    section("NO SAVED CHATS");
    wrapped(ivory_shade, "Chats are kept here. Open one to see it and to go on with it.");
  } else if (busy) {
    small_text(ivory_shade, "Chats can be opened when this run has ended.", true);
  }
  ImGui::BeginDisabled(busy);
  for (const RunInfo& run : history_) {
    ImGui::PushID(run.id.c_str());
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, line = ImGui::GetTextLineHeight();
    const float height = line * 2 + px(12);
    if (ImGui::InvisibleButton("run", {width, height}, ImGuiButtonFlags_EnableNav)) {
      history_error_.clear();
      if (session_.open_run(run.id, history_error_)) {
        history_error_.clear();
        last_steering_id_.clear();
        selected_.clear();
        lead_.clear();
        submit_error_.clear();
        focus_prompt_ = true;
      }
    }
    const bool hot = row_is_hot();
    ImDrawList* const list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, at, {at.x + width, at.y + height}, px(7), packed(navy, hot ? 0.95f : 0.5f), 0);
    draw_status(list, {at.x + px(17), at.y + px(6) + line / 2}, px(6.5f), as_task_status(run.status), now_ms_);
    const float x = at.x + px(33), room = width - px(43);
    list->AddText({x, at.y + px(5)}, ImGui::GetColorU32(rgba(ivory)), fit_text(run.prompt, room).c_str());
    ImGui::PushFont(nullptr, kSmallSize);
    const std::string when = local_time(run.started_ms) + "  " + title_case(history_detail(run, session_.workspace()));
    list->AddText({x, at.y + px(5) + line}, ImGui::GetColorU32(rgba(ivory_shade)), fit_text(when, room).c_str());
    ImGui::PopFont();
    ImGui::SetItemTooltip("%s\n%s", run.prompt.c_str(), run.workspace.c_str());
    ImGui::PopID();
  }
  ImGui::EndDisabled();
  ImGui::End();
}

// --- Closing -----------------------------------------------------------------------

void Panels::close_question() {
  const char* const title = "Stop the run?";
  if (!closing_ || pending_workspace_ || exit_confirmed_) return;
  if (!session_.busy() && !ImGui::IsPopupOpen(title)) {
    exit_confirmed_ = true;
    return;
  }
  if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(22), px(18)));
  if (ImGui::BeginPopupModal(title, nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                 ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::PushFont(fonts().strong, kTitleSize);
    ImGui::TextColored(rgba(gold), "%s", title);
    ImGui::PopFont();
    ImGui::TextUnformatted("Agents are still working. Closing the window stops them.\n"
                           "What they have changed so far stays in the workspace.");
    ImGui::Dummy({0, px(8)});
    const bool proceed = cut_button("Stop and close", ButtonKind::danger, {px(150), px(34)});
    ImGui::SameLine();
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (cut_button("Keep running", ButtonKind::main, {px(150), px(34)}) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      closing_ = false;
      ImGui::CloseCurrentPopup();
    } else if (proceed || !session_.busy()) {
      exit_confirmed_ = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar();
}

void Panels::dirty_question() {
  const bool switching = pending_workspace_.has_value();
  const bool exiting = exit_confirmed_ && !switching;
  if (!switching && !exiting) return;
  if (exiting && !tools_.has_dirty()) {
    may_close_ = true;
    return;
  }
  constexpr const char* title = "Unsaved files";
  if (!ImGui::IsPopupOpen(title)) {
    dirty_error_.clear();
    ImGui::OpenPopup(title);
  }
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
  if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize |
                                             ImGuiWindowFlags_NoSavedSettings)) return;
  ImGui::TextUnformatted(switching ? "Save changes before opening another workspace?"
                                 : "Save changes before closing the Nexus?");
  if (!dirty_error_.empty()) wrapped(palette::error, dirty_error_);
  std::optional<DirtyChoice> choice;
  if (cut_button("Save All", ButtonKind::main)) choice = DirtyChoice::save_all;
  ImGui::SameLine();
  if (cut_button("Discard", ButtonKind::danger)) choice = DirtyChoice::discard;
  ImGui::SameLine();
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  if (cut_button("Cancel", ButtonKind::normal) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    choice = DirtyChoice::cancel;
  }
  if (choice) {
    dirty_error_.clear();
    const ToolResult result = tools_.resolve_dirty(*choice, dirty_error_);
    if (result == ToolResult::ok) {
      if (switching) commit_workspace(*pending_workspace_);
      else may_close_ = true;
    } else if (result == ToolResult::cancelled) {
      closing_ = exit_confirmed_ = false;
      workspace_draft_ = session_.workspace();
    }
    if (result == ToolResult::ok || result == ToolResult::cancelled) {
      pending_workspace_.reset();
      ImGui::CloseCurrentPopup();
    }
  }
  ImGui::EndPopup();
}

}  // namespace nexus::app
