#include <app/panels.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <utility>

#include <extras/IconsFontAwesome6.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <app/theme.h>
#include <app/agent_windows.h>

namespace nexus::app {
namespace {

using namespace palette;

bool ended(RunStatus status) {
  return status == RunStatus::done || status == RunStatus::failed || status == RunStatus::cancelled;
}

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

void provider_tag(const Config& config, const std::string& id) {
  const float line = ImGui::GetTextLineHeight();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  draw_gem(ImGui::GetWindowDrawList(), {at.x + px(5), at.y + line / 2 + 1}, px(6),
           packed(provider_colour(config, id)));
  ImGui::Dummy({px(10), line});
  ImGui::SameLine(0, px(5));
}

std::string local_time(std::int64_t ms) {
  const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
  std::tm local{};
  if (localtime_s(&local, &seconds) != 0) return "";
  char text[32];
  std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", &local);
  return text;
}

bool meter_stale(MeterState state, std::int64_t observed_ms, std::int64_t now_ms) {
  return state == MeterState::stale ||
         (observed_ms > 0 && now_ms > observed_ms && now_ms - observed_ms > 5 * 60 * 1000);
}

void meter_freshness(std::int64_t observed_ms, bool stale) {
  const std::string observed = observed_ms > 0 ? local_time(observed_ms) : "";
  if (stale) small_text(gold_light, observed.empty() ? "Stale" : "Stale · " + observed, true);
  else if (!observed.empty()) small_text(ivory_shade, "Updated " + observed, true);
}

void usage_meter(const std::optional<UsageWindow>& window, std::string_view fallback, std::int64_t now_ms) {
  if (!window) {
    small_text(ivory_shade, std::string(fallback) + " usage unavailable", true);
    return;
  }
  const bool stale = meter_stale(window->state, window->observed_ms, now_ms) ||
                     (window->resets_ms && *window->resets_ms <= now_ms);
  wrapped(ivory, window->label.empty() ? fallback : std::string_view(window->label));
  if (window->used_percent) {
    char percent[32];
    std::snprintf(percent, sizeof percent, "%.1f%% used", *window->used_percent);
    ImGui::ProgressBar(static_cast<float>(*window->used_percent / 100), {-1, 0}, percent);
  } else {
    small_text(ivory_shade, "Usage unavailable", true);
  }
  small_text(ivory_shade, usage_reset_text(*window, now_ms), true);
  meter_freshness(window->observed_ms, stale);
}

bool same(const ProviderConfig& a, const ProviderConfig& b) {
  return a.id == b.id && a.label == b.label && a.kind == b.kind && a.enabled == b.enabled &&
         a.exe == b.exe && a.model == b.model && a.effort == b.effort &&
         a.api_key_env == b.api_key_env && a.base_url == b.base_url;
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

// A user-docked panel in the centre needs a tab bar too.
bool centre_has_other_window(ImGuiDockNode* centre) {
  for (ImGuiWindow* window : centre->Windows) {
    const std::string_view name(window->Name);
    if (name != "Floor" && name != kEditorWindowName) return true;
  }
  return false;
}

void sync_centre_flags(ImGuiDockNode* centre, bool show_tab_bar) {
  if (!centre) return;
  ImGuiDockNodeFlags flags = centre->LocalFlags | ImGuiDockNodeFlags_NoCloseButton;
  if (!show_tab_bar && !centre_has_other_window(centre)) flags |= ImGuiDockNodeFlags_NoTabBar;
  else flags &= ~ImGuiDockNodeFlags_NoTabBar;
  centre->SetLocalFlags(flags);
}

}  // namespace

Panels::Panels(Session& session, FloorView& floor, void* window, std::string selected, bool demo)
    : session_(session), floor_(floor), window_(window), selected_(std::move(selected)),
      tools_(!demo), demo_(demo), workspace_draft_(session.workspace()) {
  tools_.set_workspace(path_from_utf8(session_.workspace()));
}

std::string Panels::agent_name(const std::string& id) const {
  const AgentState* const agent = session_.run().agent(id);
  return agent && !agent->title.empty() ? agent->title : id;
}

void Panels::draw(std::int64_t now_ms) {
  now_ms_ = now_ms;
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
  if (reset_layout_ || !ImGui::DockBuilderGetNode(dockspace)) {
    dock_layout(dockspace);
    if (editor_state_.open) request_editor_layout_reset(editor_state_);
  }
  reset_layout_ = false;
  sync_centre_flags(find_central_node(dockspace), begin_editor_tab_frame(editor_state_).show_tab_bar);
  ImGui::PushStyleColor(ImGuiCol_Border, rgba(void_blue));   // the gaps between the panels
  ImGui::DockSpace(dockspace, {0, 0}, ImGuiDockNodeFlags_NoWindowMenuButton);
  ImGui::PopStyleColor();
  ImGui::End();

  // --select names an agent before the plan exists, so wait for it during planning.
  const RunState& run = session_.run();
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
  const EditorTabFrame tab = begin_editor_tab_frame(editor_state_);
  ImGuiDockNode* centre = find_central_node(dockspace);
  sync_centre_flags(centre, tab.show_tab_bar);
  if (tab.open) {
    if (tab.dock_to_centre && centre) {
      ImGui::DockBuilderDockWindow(kEditorWindowName, centre->ID);
      centre = find_central_node(dockspace);
    }
    bool editor_open = true;
    tools_.draw_editor(editor_open);
    if (editor_open && tab.focus) ImGui::SetWindowFocus(kEditorWindowName);
    const ImGuiDockNode* current = find_central_node(dockspace);
    const ImGuiWindow* editor = ImGui::FindWindowByName(kEditorWindowName);
    observe_editor_tab(editor_state_, editor_open,
                       editor_open && current && editor && editor->DockNode == current);
  }
  close_question();
  dirty_question();

  if (focus_in_ > 0 && --focus_in_ == 0) {   // when all panels are in their place
    if (new_layout_) {
      for (const char* name : {"Tasks", "Agent"}) ImGui::SetWindowFocus(name);
    }
    new_layout_ = false;
    ImGui::SetWindowFocus("Command");
    focus_prompt_ = true;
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
    if (ImGui::BeginMenuBar()) {
      agent_windows_.menu();
      if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Code Editor")) request_editor_open(editor_state_);
        ImGui::EndMenu();
      }
      ImGui::EndMenuBar();
    }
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
    continue_ = false;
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

void Panels::submit(bool steering) {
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
  request.lead = lead_;
  request.continue_conversation = continue_ && session_.can_continue();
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
      save_screenshot(path_from_utf8(session_.workspace()), result.image, now_ms_, save_error);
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
                                   : continue_ && session_.can_continue()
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
    if (ImGui::BeginTabBar("command_tabs")) {
      if (ImGui::BeginTabItem("Prompt")) {
        prompt_tab();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Terminal")) {
        tools_.draw_terminal();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
  }
  ImGui::End();
}

void Panels::prompt_tab() {
  const bool steering = session_.busy();  // This is the displayed intent for both input paths.
  const bool can_continue = !steering && session_.can_continue();
  const bool continuing = can_continue && continue_;
  const bool modal = closing_ || pending_workspace_.has_value() || folder_dialog_.active() ||
                     ImGui::GetTopMostPopupModal() != nullptr;
  const bool workspace_locked = steering || modal || demo_;
  std::string& draft = steering ? steering_ : prompt_;
  AttachmentDraft& active_attachments = steering ? steering_attachments_ : prompt_attachments_;
  const float row = px(32);
  const float total = ImGui::GetContentRegionAvail().x, space = ImGui::GetStyle().ItemSpacing.x;
  const float lead_w = std::clamp(total * 0.21f, px(110), px(174));
  const float send_w = steering ? px(138) : px(98);
  const float stop_w = steering ? px(100) : 0;
  const float open_w = px(54);
  const char* const continue_text = "Continue conversation";
  const float continue_w = can_continue ? ImGui::CalcTextSize(continue_text).x + row + 2 * space : 0;
  const float action_width = lead_w + send_w + stop_w + continue_w + space * 4;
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
    draft_height -= ImGui::CalcTextSize(status.c_str(), nullptr, false, total).y + gap;
  }
  const float chips = !demo_ && !active_attachments.items.empty()
                          ? attachment_chips_height(active_attachments, total)
                          : 0;
  if (chips > 0) draft_height -= chips + gap;
  if (!steering && (!steering_.empty() || !steering_attachments_.items.empty())) {
    draft_height -= ImGui::GetFrameHeightWithSpacing();
  }
  ImGui::BeginDisabled(modal);
  const bool enter = prompt_field(draft, std::max(px(40), draft_height), steering);
  ImGui::EndDisabled();
  if (chips > 0) attachment_chips(active_attachments, total, true);
  if (!status.empty()) {
    if (receipt_status) {
      if (ImGui::SmallButton((status + " · View activity###steering_receipt").c_str())) {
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
    if (ImGui::SmallButton("Copy draft")) {
      ImGui::SetClipboardText(compose_message(steering_, steering_attachments_).c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Discard draft")) {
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
                              : lead_.empty() ? config.lead : lead_;
  const std::string lead_label = continuing ? "Lead (conversation)" : "Lead: " + provider_label(config, lead);
  ImGui::BeginDisabled(steering || continuing || modal);
  ImGui::SetNextItemWidth(lead_w);
  if (ImGui::BeginCombo("##lead", lead_label.c_str())) {
    for (const ProviderStatus& provider : session_.providers()) {
      ImGui::PushID(provider.id.c_str());
      provider_tag(config, provider.id);
      if (ImGui::Selectable(provider.label.c_str(), provider.id == lead)) {
        lead_ = provider.id;
        submit_error_.clear();
      }
      if (!provider.available) small_text(ivory_shade, provider.reason, true);
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  ImGui::SetItemTooltip("The provider that plans the work and answers you");
  ImGui::EndDisabled();

  if (can_continue) {
    ImGui::SameLine();
    ImGui::BeginDisabled(modal);
    if (ImGui::Checkbox(continue_text, &continue_)) submit_error_.clear();
    ImGui::EndDisabled();
  }

  const bool can_send = !stopping_ && !modal && !pending_workspace_ && !folder_dialog_.active() &&
                        draft_sendable(draft, active_attachments);
  const bool prompt_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  const bool shortcut = can_send && prompt_focus && !path_active && !ImGui::GetIO().WantTextInput &&
                        (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Enter) ||
                         ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter));
  ImGui::SameLine();
  const float action_right = send_w + (steering ? stop_w + space : 0);
  if (ImGui::GetContentRegionAvail().x < action_right) ImGui::NewLine();
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - action_right));
  ImGui::BeginDisabled(!can_send);
  const bool pressed = cut_button(steering ? "Send to lead" : ICON_FA_PLAY "  Start",
                                  ButtonKind::main, {send_w, row});
  ImGui::SetItemTooltip("Ctrl+Enter");
  ImGui::EndDisabled();
  if (steering) {
    ImGui::SameLine();
    ImGui::BeginDisabled(stopping_ || modal || closing_ || pending_workspace_.has_value());
    if (cut_button(stopping_ ? "Stopping...##stop" : "Stop##stop", ButtonKind::danger, {stop_w, row})) {
      session_.cancel();
      stopping_ = true;
    }
    ImGui::EndDisabled();
  }
  if (can_send && !stopping_ && (pressed || (prompt_focus && (enter || shortcut)))) submit(steering);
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
    draw_status(list, {at.x + px(17), at.y + px(8) + line / 2}, px(7), agent.status, now_ms_);
    const float x = at.x + px(33), room = width - px(43);
    list->AddText({x, at.y + px(6)}, packed(ivory, dim ? 0.6f : 1),
                  fit_text(agent.title.empty() ? agent.id : agent.title, room).c_str());
    ImGui::PushFont(nullptr, kSmallSize);
    float y = at.y + px(6) + line;
    list->AddText({x, y}, packed(status_colour(agent.status), dim ? 0.7f : 1),
                  title_case(to_string(agent.status)).c_str());
    if (!agent.provider.empty()) {
      const std::string provider = provider_label(config, agent.provider);
      const float text = ImGui::CalcTextSize(provider.c_str()).x, right = at.x + width - px(10);
      list->AddText({right - text, y}, packed(ivory_shade), provider.c_str());
      draw_gem(list, {right - text - px(10), y + small / 2}, px(5.5f),
               packed(provider_colour(config, agent.provider)));
    }
    if (!needs.empty()) {
      y += small;
      list->AddText({x, y}, packed(ivory_shade, 0.65f), fit_text(needs, room).c_str());
    }
    ImGui::PopFont();
    if (!agent.activity.empty()) ImGui::SetItemTooltip("%s", first_line(agent.activity).c_str());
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
  const auto& accounts = session_.account_telemetry();
  for (const ProviderStatus& provider : session_.providers()) {
    ImGui::PushID(provider.id.c_str());
    provider_tag(session_.config(), provider.id);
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
    const auto account = std::ranges::find(accounts, provider.id, &AccountTelemetry::provider);
    if (provider.id == "claude" || provider.id == "codex") {
      small_text(gold, "Account usage");
      usage_meter(account == accounts.end() ? std::nullopt : account->short_window, "Short-window", now_ms_);
      usage_meter(account == accounts.end() ? std::nullopt : account->weekly_window, "Weekly", now_ms_);
      if (provider.id == "claude" && provider.available &&
          (account == accounts.end() || (!account->short_window && !account->weekly_window))) {
        small_text(ivory_shade, "Updates when Claude reports usage", true);
      }
    } else if (provider.id == "deepseek") {
      small_text(gold, "Remaining balance");
      if (account == accounts.end() || account->balances.empty()) small_text(ivory_shade, "Unavailable");
      if (account != accounts.end()) {
        for (const BalanceAmount& balance : account->balances) {
          wrapped(ivory, balance.currency + " " + balance.total);
        }
        if (account->balance_available == false) small_text(gold_light, "Balance insufficient for API calls", true);
        meter_freshness(account->balance_observed_ms,
                        meter_stale(account->balance_state, account->balance_observed_ms, now_ms_));
      }
    }
    if (account != accounts.end() && !account->note.empty()) small_text(ivory_shade, account->note, true);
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
  section("SUMMARY");
  if (!run.summary.empty()) {
    wrapped(ivory, run.summary);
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

void Panels::message_row(const MessageState& state) {
  const Message& message = state.message;
  const std::uint32_t tint = message_colour(message.kind);
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::Indent(px(12));
  small_text(ink(tint), title_case(to_string(message.kind)));
  right_text(ivory_shade, time_text(state.sent_ms - session_.run().started_ms));
  small_text(ivory_shade, agent_name(message.from) + "  " ICON_FA_ARROW_RIGHT "  " + agent_name(message.to),
             true);
  wrapped(ivory, message.body);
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
      const float need = ImGui::CalcTextSize(instructions->c_str(), nullptr, false,
                                             ImGui::GetContentRegionAvail().x - px(12)).y;
      ImGui::BeginChild("instructions", {0, std::min(need + px(4), room)});
      wrapped(ivory_shade, *instructions);
      ImGui::EndChild();
      ImGui::TreePop();
    }
  }
  if (ImGui::BeginTabBar("agent_tabs")) {
    if (ImGui::BeginTabItem("Transcript")) {
      transcript(agent);
      ImGui::EndTabItem();
    }
    const bool show_reports = std::exchange(focus_reports_, false);
    if (ImGui::BeginTabItem("Reports", nullptr, show_reports ? ImGuiTabItemFlags_SetSelected : 0)) {
      reports(agent);
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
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
      if (ImGui::Selectable(label(i).c_str(), i == report_version_)) report_version_ = i;
      if (i == report_version_) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  const auto status = [](ReportStatus value) {
    switch (value) {
      case ReportStatus::done: return "Done";
      case ReportStatus::waiting: return "Waiting";
      case ReportStatus::failed: return "Failed";
    }
    return "";
  };
  const Report& report = agent.reports[report_version_].report;
  const std::string source = agent.id + "/" + std::to_string(started) + "/" + std::to_string(report_version_);
  ImGui::PushID(source.c_str());
  if (ImGui::BeginChild("report", {0, 0})) {
    small_text(gold, status(report.status));
    if (report.verdict == Verdict::approved) small_text(success, "Approved");
    if (report.verdict == Verdict::changes_requested) small_text(gold_light, "Changes requested");
    if (!report.summary.empty()) wrapped(ivory, report.summary);
    if (!report.report.empty()) {
      wrapped(ivory_shade, report.report);
      if (ImGui::SmallButton("Copy report")) ImGui::SetClipboardText(report.report.c_str());
    }
    if (!report.files_changed.empty()) {
      section("FILES CHANGED");
      for (const std::string& path : report.files_changed) wrapped(ivory_shade, path);
    }
    if (!report.findings.empty()) {
      section("FINDINGS");
      for (const Finding& finding : report.findings) {
        small_text(finding.blocker ? palette::error : gold, (finding.blocker ? "Blocker · " : "Note · ") + finding.task, true);
        wrapped(ivory_shade, finding.body);
      }
    }
    if (!report.messages.empty()) {
      section("MESSAGES");
      for (const OutMessage& message : report.messages) {
        small_text(cyan, title_case(to_string(message.kind)) + " to " + agent_name(message.to), true);
        wrapped(ivory_shade, message.body);
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopID();
}

void Panels::transcript(const AgentState& agent) {
  ImGui::BeginChild("transcript", {0, 0});
  const float width = ImGui::GetContentRegionAvail().x;
  const bool other_agent = shown_agent_ != agent.id || heights_.size() > agent.transcript.size();
  if (other_agent) {
    shown_agent_ = agent.id;
    clicked_.clear();
    follow_ = true;
  } else {
    // At the end it follows; scrolling up by any means leaves the end.
    follow_ = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
  }
  if (other_agent || shown_width_ != width) heights_.clear();
  shown_width_ = width;

  if (agent.transcript.empty()) {
    wrapped(ivory_shade, agent.status == TaskStatus::pending ? "Waiting for its turn." : "Nothing yet.");
  }
  ImGui::PushFont(fonts().mono, kMonoSize);
  for (std::size_t i = 0; i < agent.transcript.size(); ++i) {
    const TranscriptEntry& item = agent.transcript[i];
    // Finished entries out of sight keep the height they had and are not laid out.
    const float top = ImGui::GetCursorPosY();
    if (i < heights_.size() && item.finished) {
      const float y = top - ImGui::GetScrollY();
      if (y + heights_[i] < -px(50) || y > ImGui::GetWindowHeight() + px(50)) {
        ImGui::Dummy({0, heights_[i] - ImGui::GetStyle().ItemSpacing.y});
        continue;
      }
    }
    ImGui::PushID(static_cast<int>(i));
    entry(item, i);
    ImGui::PopID();
    const float height = ImGui::GetCursorPosY() - top;
    if (i < heights_.size()) {
      heights_[i] = height;
    } else {
      heights_.push_back(height);
    }
  }
  ImGui::PopFont();
  if (follow_) ImGui::SetScrollHereY(1);
  ImGui::EndChild();
}

void Panels::entry(const TranscriptEntry& item, std::size_t index) {
  std::uint32_t tint = ivory_shade;
  std::string head, body = item.text;
  const SteeringEntry* steer = steering_for_entry(session_.run(), shown_agent_, item);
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

  const ImVec2 at = ImGui::GetCursorScreenPos();
  const std::string time = time_text(item.time_ms - session_.run().started_ms);
  ImGui::BeginGroup();
  ImGui::Indent(px(12));
  if (item.kind == EntryKind::tool) {
    status_icon(item.error      ? TaskStatus::failed
                : item.finished ? TaskStatus::done
                                : TaskStatus::running,
                now_ms_, 5.5f);
    ImGui::PushStyleColor(ImGuiCol_Text, rgba(cyan_core));
    ImGui::TextUnformatted(fit_text(item.text, ImGui::GetContentRegionAvail().x - px(46)).c_str());
    ImGui::PopStyleColor();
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
    if (!item.detail.empty() && clicked != item.error) {
      ImGui::PushFont(nullptr, kMonoSize - 1);
      wrapped(ivory_shade, item.detail);
      ImGui::PopFont();
    }
  } else {
    if (!head.empty()) {
      ImGui::PushFont(fonts().text, kSmallSize);
      ImGui::TextColored(rgba(ink(tint)), "%s", fit_text(head, ImGui::GetContentRegionAvail().x - px(46)).c_str());
      ImGui::PopFont();
      right_text(ivory_shade, time);
    }
    wrapped(ivory, body);
    if (steer && !item.detail.empty()) wrapped(ivory_shade, item.detail);
  }
  ImGui::Unindent(px(12));
  ImGui::EndGroup();
  ImGui::GetWindowDrawList()->AddRectFilled({at.x + px(2), at.y + px(1)},
                                            {at.x + px(4.5f), ImGui::GetItemRectMax().y},
                                            packed(tint, item.kind == EntryKind::text ? 0.35f : 0.9f));
  if (ImGui::BeginPopupContextItem("copy")) {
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
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##lead", provider_label(draft_, draft_.lead).c_str())) {
    for (const ProviderConfig& provider : draft_.providers) {
      ImGui::PushID(provider.id.c_str());
      provider_tag(draft_, provider.id);
      if (ImGui::Selectable(provider.label.c_str(), provider.id == draft_.lead)) draft_.lead = provider.id;
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }

  section("SHELL ACCESS");
  ImGui::Checkbox("Allow commands", &draft_.allow_shell);
  small_text(draft_.allow_shell ? gold_light : ivory_shade,
             "Claude and DeepSeek agents may run any command in the workspace without asking.", true);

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
  if (!history_error_.empty()) wrapped(palette::error, history_error_);
  if (history_.empty()) {
    section("NO SAVED RUNS");
    wrapped(ivory_shade, "Finished runs are kept here. Opening one shows it on the floor.");
  } else if (busy) {
    small_text(ivory_shade, "Saved runs can be opened when this run has ended.", true);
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
      }
    }
    const bool hot = row_is_hot();
    ImDrawList* const list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, at, {at.x + width, at.y + height}, px(7), packed(navy, hot ? 0.95f : 0.5f), 0);
    draw_status(list, {at.x + px(17), at.y + px(6) + line / 2}, px(6.5f), as_task_status(run.status), now_ms_);
    const float x = at.x + px(33), room = width - px(43);
    list->AddText({x, at.y + px(5)}, ImGui::GetColorU32(rgba(ivory)), fit_text(run.prompt, room).c_str());
    ImGui::PushFont(nullptr, kSmallSize);
    const std::string when = local_time(run.started_ms) + "  " + title_case(to_string(run.status));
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
