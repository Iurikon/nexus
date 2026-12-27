#include <app/source_control_view.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <extras/IconsFontAwesome6.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <app/agent_windows.h>
#include <app/markdown_view.h>
#include <app/office_ids.h>
#include <app/source_control_model.h>
#include <app/theme.h>
#include <nexus/config.h>

namespace nexus::app {
namespace {

using namespace palette;

constexpr const char* kIdentityCommands =
    "git config --global user.name \"Your Name\"\n"
    "git config --global user.email \"you@example.com\"\n";
constexpr std::int64_t kDoneMs = 4000;

// Tooltip of the last item, also when it is disabled.
void tooltip(const std::string& text) {
  if (!text.empty() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", text.c_str());
  }
}

// A button that is disabled while `block` says why not.
bool action_button(const char* label, ButtonKind kind, const std::string& block,
                   const std::string& help = {}, ImVec2 size = {0, 0}) {
  ImGui::BeginDisabled(!block.empty());
  const bool pressed = cut_button(label, kind, size);
  ImGui::EndDisabled();
  tooltip(block.empty() ? help : block);
  return pressed;
}

float button_width(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.4f;
}

void coloured(std::uint32_t tint, const std::string& text) {
  ImGui::PushStyleColor(ImGuiCol_Text, rgba(tint));
  ImGui::TextUnformatted(text.data(), text.data() + text.size());
  ImGui::PopStyleColor();
}

void wrapped(std::uint32_t tint, const std::string& text) {
  ImGui::PushTextWrapPos(0);
  coloured(tint, text);
  ImGui::PopTextWrapPos();
}

// Text on the current line, cut to the width; the tooltip then has all of it.
void fitted(std::uint32_t tint, const std::string& text, float width) {
  const std::string shown = fit_text(text, std::max(width, 0.0f));
  coloured(tint, shown);
  if (shown != text) tooltip(text);
}

// Paths may contain ImGui's "###", so they are hashed as plain bytes.
int path_id(const FileRow& row) {
  return static_cast<int>(ImHashData(row.path.data(), row.path.size(), static_cast<ImGuiID>(row.section) + 1));
}

std::uint32_t letter_colour(char letter) {
  switch (letter) {
    case 'A':
    case '?': return success;
    case 'D':
    case '!': return palette::error;
    default: return gold;
  }
}

std::string diff_text(const GitDiff& diff) {
  std::string text;
  for (const DiffLine& line : diff.lines) {
    if (line.kind == DiffLineKind::added) text += '+';
    if (line.kind == DiffLineKind::removed) text += '-';
    if (line.kind == DiffLineKind::context) text += ' ';
    text += line.text;
    text += '\n';
  }
  return text;
}

bool changed_line(const DiffLine& line) {
  return line.kind == DiffLineKind::added || line.kind == DiffLineKind::removed;
}

// Grows the string behind the message field.
int resize_message(ImGuiInputTextCallbackData* data) {
  if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
    std::string& text = *static_cast<std::string*>(data->UserData);
    text.resize(static_cast<std::size_t>(data->BufTextLen));
    data->Buf = text.data();
  }
  return 0;
}

enum class Tab { changes, history };

// A line of the changes list. All have the same height, for the clipper.
struct ListLine {
  enum class Kind { heading, file, more } kind = Kind::heading;
  std::size_t row = 0;          // heading: the first row of its section
  std::string text;             // heading, more
};

}  // namespace

struct SourceControlView::Impl {
  explicit Impl(bool demo) : demo(demo) {}

  const bool demo;
  const int folder_id = next_folder_tool_id();
  std::filesystem::path workspace;
  std::unique_ptr<GitService> service;
  std::shared_ptr<const GitSnapshot> snap = std::make_shared<GitSnapshot>();
  std::uint64_t seen_version = 0;
  std::int64_t now_ms = 0, idle_since_ms = 0;
  int last_visible_frame = -2;
  bool workspace_changed = false;           // the next visible frame reads it

  // Changes
  std::vector<FileRow> rows;
  std::vector<ListLine> lines;
  std::optional<FileRow> selected;
  std::size_t selected_index = 0;
  bool selection_moved = false;             // by a refresh, so the keyboard has to follow
  std::optional<DiffRequest> wanted_diff;
  bool list_focused = false;

  // History
  Tab tab = Tab::changes;
  std::string selected_oid, wanted_oid;

  // Commit
  std::string message;
  std::uint64_t commit_id = 0;              // the running commit of `message`
  bool reload_message = false, focus_message = false;

  // Branches
  std::string new_branch;
  std::uint64_t create_id = 0;
  bool close_popups = false;

  std::string new_tag, tag_remote;
  std::uint64_t create_tag_id = 0;

  // Notices
  std::string start_error;
  std::uint64_t dismissed_id = 0, seen_last_id = 0;
  std::int64_t done_until_ms = 0;
  bool details_open = false;

  struct Confirmation {
    GitAction action;
    DiscardPrompt prompt;
    bool opened = false;
  };
  std::optional<Confirmation> confirmation;

  // The diff pane measures a diff once for each snapshot.
  std::uint64_t measured_version = 0;
  const void* measured_diff = nullptr;
  float measured_scale = 0, diff_width = 0;
  bool mixed_endings = false, reset_scroll = false;

  // What the frame asked for. It runs after drawing, as `snap` may change with it.
  std::optional<GitAction> queued;
  bool want_refresh = false, want_cancel = false;

  void set_workspace(std::filesystem::path path);
  void draw(bool& open, bool run_active, int slot, FolderChoice* choice);
  void take_snapshot();
  void rebuild_rows();
  void select(std::size_t index);
  void follow_selection();
  void run_requests();

  void content(bool run_active);
  void notice_strip(bool run_active);
  void draw_empty(const EmptyState&);
  void top_row(const ActionBlocks&);
  void branch_popup(const ActionBlocks&);
  void tag_popup(const ActionBlocks&);
  void remote_popup(const ActionBlocks&);
  void changes_list(float height);
  void file_line(std::size_t index, float height);
  void commit_box(const ActionBlocks&, float field_height);
  void history_list();
  void file_pane();
  void commit_pane();
  void diff_view(const GitDiff&, bool single_file);
  void action_question();

  std::string busy_reason() const { return snap->running ? "Wait for the current git command." : ""; }
  void ask_discard(const FileRow& row) {
    confirmation = Confirmation{discard_action(row), discard_prompt(row, snap->status)};
  }
  void push(std::string remote) {
    GitAction action;
    action.op = GitOp::push;
    action.branch = snap->status.branch;
    action.remote = std::move(remote);
    queued = std::move(action);
  }
};

// --- State ---------------------------------------------------------------------------

void SourceControlView::Impl::set_workspace(std::filesystem::path path) {
  if (path == workspace) return;
  workspace = std::move(path);
  workspace_changed = true;
  rows.clear();
  lines.clear();
  selected.reset();
  wanted_diff.reset();
  selected_oid.clear();
  wanted_oid.clear();
  message.clear();
  reload_message = true;
  new_branch.clear();
  new_tag.clear();
  tag_remote.clear();
  commit_id = create_id = create_tag_id = 0;
  start_error.clear();
  dismissed_id = seen_last_id = 0;
  done_until_ms = 0;
  details_open = false;
  confirmation.reset();
  close_popups = true;
  if (service) {
    service->set_workspace(workspace);
    snap = service->snapshot();
  }
}

void SourceControlView::Impl::take_snapshot() {
  snap = service->snapshot();
  if (snap->refreshing || now_ms < idle_since_ms) idle_since_ms = now_ms;
  if (snap->version == seen_version) return;
  seen_version = snap->version;
  rebuild_rows();
  if (std::ranges::find(snap->history, selected_oid, &GitCommit::oid) == snap->history.end()) {
    selected_oid.clear();
  }
  if (!snap->last || snap->last->id == seen_last_id) return;
  const GitResult& last = *snap->last;
  seen_last_id = last.id;
  if (last.ok) done_until_ms = now_ms + kDoneMs;
  if (last.id == commit_id) {
    if (last.ok) {
      message.clear();
      reload_message = true;
    }
    commit_id = 0;
  }
  if (last.id == create_tag_id) {
    if (last.ok) new_tag = suggested_git_tag(snap->tags);
    create_tag_id = 0;
  }
  if (last.id == create_id) {
    if (last.ok) new_branch.clear();
    create_id = 0;
  }
}

void SourceControlView::Impl::rebuild_rows() {
  std::vector<FileRow> now = source_control_rows(snap->status);
  if (now != rows) {
    if (selected) {
      const auto index = keep_selection(now, *selected, selected_index);
      if (!index) {
        selected.reset();
      } else {
        const FileRow& row = now[*index];
        selection_moved |= *index != selected_index || row.path != selected->path ||
                           row.section != selected->section;
        selected = row;
        selected_index = *index;
      }
    }
    rows = std::move(now);
  }
  lines.clear();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const FileSection section = rows[i].section;
    if (i == 0 || rows[i - 1].section != section) {
      const std::size_t count = section == FileSection::untracked
          ? snap->status.untracked_total
          : static_cast<std::size_t>(std::ranges::count(rows, section, &FileRow::section));
      lines.push_back({ListLine::Kind::heading, i, section_title(section) + (" " + std::to_string(count))});
    }
    lines.push_back({ListLine::Kind::file, i, {}});
  }
  const auto untracked = static_cast<std::size_t>(
      std::ranges::count(rows, FileSection::untracked, &FileRow::section));
  if (snap->status.untracked_total > untracked) {
    lines.push_back({ListLine::Kind::more, 0, std::to_string(snap->status.untracked_total - untracked) +
                                                  " more untracked files are not shown."});
  }
}

void SourceControlView::Impl::select(std::size_t index) {
  selected = rows[index];
  selected_index = index;
}

// Tells the service what the panes show, only when that changes.
void SourceControlView::Impl::follow_selection() {
  if (snap->state != GitRepoState::ready) return;
  std::optional<DiffRequest> diff = selected ? diff_request(*selected) : std::nullopt;
  if (diff != wanted_diff) {
    wanted_diff = diff;
    reset_scroll = true;
    service->show_diff(std::move(diff));
  }
  const std::string oid = tab == Tab::history ? selected_oid : "";
  if (oid != wanted_oid) {
    wanted_oid = oid;
    reset_scroll = true;
    service->show_commit(oid);
  }
}

void SourceControlView::Impl::run_requests() {
  if (!service) return;
  follow_selection();
  if (std::exchange(want_cancel, false)) service->cancel();
  if (const auto action = std::exchange(queued, std::nullopt)) {
    start_error.clear();
    details_open = false;
    if (snap->last) dismissed_id = snap->last->id;
    const std::uint64_t id = service->start(*action, start_error);
    if (action->op == GitOp::commit) commit_id = id;
    if (action->op == GitOp::create_branch) create_id = id;
    if (action->op == GitOp::create_tag) create_tag_id = id;
  }
  if (std::exchange(want_refresh, false)) {
    idle_since_ms = now_ms;
    service->refresh();
  } else if (poll_due(*snap, true, now_ms - idle_since_ms)) {
    idle_since_ms = now_ms;
    service->refresh(GitRefresh::poll);
  }
}

// --- Window --------------------------------------------------------------------------

void SourceControlView::Impl::draw(bool& open, bool run_active, int slot, FolderChoice* choice) {
  bool keep_open = true;
  // It never takes the keyboard by itself. Panels focuses it when the user asks for it.
  const bool visible = ImGui::Begin(kSourceControlWindowName, &keep_open,
                                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing |
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  std::optional<OfficeIds> ids(std::in_place, slot);
  if (visible) {
    decorate_panel();
    if (choice) folder_list(choice->names, choice->chosen);
  }
  if (choice) ImGui::PushID(folder_id);
  if (visible) {
    if (!demo) {
      const int frame = ImGui::GetFrameCount();
      want_refresh |= last_visible_frame != frame - 1 || std::exchange(workspace_changed, false);
      last_visible_frame = frame;
      if (!service) {
        GitServiceOptions options;
        options.vars = HostEnv::system().vars;
        service = std::make_unique<GitService>(std::move(options));
        service->set_workspace(workspace);
      }
      if (workspace.empty()) want_refresh = false;
      take_snapshot();
      if (!workspace.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
          ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
        want_refresh = true;
      }
    }
    content(run_active);
  }
  action_question();   // also when the tab is hidden behind it
  if (choice) ImGui::PopID();
  ids.reset();
  ImGui::End();
  if (visible) {
    run_requests();
    close_popups = false;
  }
  if (!keep_open) open = false;
}

void SourceControlView::Impl::content(bool run_active) {
  const std::optional<EmptyState> empty = empty_state(*snap, demo);
  list_focused = false;
  if (empty) {
    if (!demo) notice_strip(false);
    draw_empty(*empty);
    return;
  }
  const float inner_height = ImGui::GetContentRegionAvail().y;
  const ActionBlocks blocks = action_blocks(*snap, run_active, message);
  top_row(blocks);
  notice_strip(run_active);

  const ImGuiStyle& style = ImGui::GetStyle();
  const float width = ImGui::GetContentRegionAvail().x;
  const float left = std::min(std::clamp(width * 0.38f, px(250), px(380)), width * 0.55f);
  constexpr ImGuiChildFlags child = ImGuiChildFlags_NavFlattened;
  constexpr ImGuiWindowFlags still = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  if (ImGui::BeginChild("##left", {left, 0}, child, still)) {
    if (begin_tabs("source_control_tabs")) {
      if (ImGui::BeginTabItem("Changes")) {
        tab = Tab::changes;
        if (action_button("Stage all", ButtonKind::normal, blocks.stage_all)) {
          queued.emplace().op = GitOp::stage_all;
        }
        ImGui::SameLine();
        if (action_button("Unstage all", ButtonKind::normal, blocks.unstage_all)) {
          queued.emplace().op = GitOp::unstage_all;
        }
        const float lines_shown = inner_height >= px(700) ? 5.0f : 3.0f;
        const float field = lines_shown * ImGui::GetTextLineHeight() + 2 * style.FramePadding.y;
        const float below = field + ImGui::GetFrameHeight() + 2 * style.ItemSpacing.y;
        changes_list(std::max(ImGui::GetContentRegionAvail().y - below, px(60)));
        commit_box(blocks, field);
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("History")) {
        tab = Tab::history;
        history_list();
        ImGui::EndTabItem();
      }
      end_tabs();
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("##right", {0, 0}, child, still)) {
    if (tab == Tab::changes) file_pane();
    else commit_pane();
  }
  ImGui::EndChild();
}

void SourceControlView::Impl::draw_empty(const EmptyState& empty) {
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const float width = std::min(px(460), room.x);
  ImGui::SetCursorPos({ImGui::GetCursorPosX() + (room.x - width) / 2, ImGui::GetCursorPosY() + room.y * 0.3f});
  if (ImGui::BeginChild("##empty", {width, 0}, ImGuiChildFlags_NavFlattened)) {
    ImGui::PushFont(fonts().strong, kTitleSize);
    wrapped(gold, empty.title);
    ImGui::PopFont();
    if (!empty.detail.empty()) wrapped(ivory_shade, empty.detail);
    if (!empty.button.empty()) {
      ImGui::Dummy({0, px(4)});
      const bool untrusted = snap->state == GitRepoState::untrusted;
      if (action_button(empty.button.c_str(), ButtonKind::normal, busy_reason(),
                        untrusted ? snap->fix_command : "")) {
        if (untrusted) ImGui::SetClipboardText(snap->fix_command.c_str());
        else if (snap->state == GitRepoState::not_repository) queued.emplace().op = GitOp::init;
        else want_refresh = true;
      }
    }
  }
  ImGui::EndChild();
}

// --- Top row -------------------------------------------------------------------------

void SourceControlView::Impl::top_row(const ActionBlocks& blocks) {
  const GitStatus& status = snap->status;
  const float width = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
  const float height = ImGui::GetFrameHeight(), start = ImGui::GetCursorPosX();
  const bool icons = width < px(500);   // words would not leave room for the branch
  const char* const push_name = push_label(status);
  const std::string push_text = icons ? ICON_FA_ARROW_UP "##push" : std::string(push_name) + "##push";
  const char* const fetch_text = icons ? ICON_FA_CLOUD_ARROW_DOWN "##fetch" : "Fetch##fetch";
  const char* const pull_text = icons ? ICON_FA_ARROW_DOWN "##pull" : "Pull##pull";
  const char* const refresh_text = icons ? ICON_FA_ROTATE "##refresh" : "Refresh##refresh";
  constexpr const char* tags = ICON_FA_TAG "##tags";
  const float buttons = button_width(tags) + button_width(fetch_text) + button_width(pull_text) + button_width(push_text.c_str()) +
                        button_width(refresh_text) + 4 * gap;

  const float room = std::max(width - buttons - gap, px(40));
  const std::string branch = branch_label(status), sync = sync_label(status);
  const float pad = px(10), caret = ImGui::CalcTextSize(ICON_FA_CARET_DOWN).x;
  const float fixed = 2 * pad + caret + px(6);
  const float branch_w = std::min({fixed + ImGui::CalcTextSize(branch.c_str()).x + 1, px(180), room});
  const std::string branch_text = fit_text(branch, std::max(branch_w - fixed, 0.0f));
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const bool open = cut_button("##branch", ButtonKind::normal, {branch_w, height});
  const float text_y = at.y + (height - ImGui::GetTextLineHeight()) / 2;
  ImDrawList* const list = ImGui::GetWindowDrawList();
  list->AddText({at.x + pad, text_y}, packed(ivory), branch_text.data(), branch_text.data() + branch_text.size());
  list->AddText({at.x + branch_w - pad - caret, text_y}, packed(gold), ICON_FA_CARET_DOWN);
  const bool sync_fits = width >= px(640) && branch_w + gap + ImGui::CalcTextSize(sync.c_str()).x <= room;

  std::string help = branch;
  if (!sync_fits && !sync.empty()) help += "\n" + sync;
  std::error_code ignored;
  if (!snap->root.empty() && !std::filesystem::equivalent(snap->root, snap->workspace, ignored)) {
    help += "\nRepository: " + path_to_utf8(snap->root) +
            ". The workspace is a subfolder; all changes of the repository are shown.";
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && ImGui::BeginTooltip()) {
    ImGui::PushTextWrapPos(px(420));
    ImGui::TextUnformatted(help.data(), help.data() + help.size());
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
  }
  if (open) ImGui::OpenPopup("branches");
  ImGui::SetNextWindowPos({at.x, at.y + height + px(2)}, ImGuiCond_Appearing);
  branch_popup(blocks);

  if (sync_fits && !sync.empty()) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    coloured(ivory_shade, sync);
    if (!status.upstream.empty()) tooltip(git_display_text(status.upstream));
  }
  ImGui::SameLine();
  ImGui::SetCursorPosX(start + std::max(width - buttons, branch_w + gap));
  if (cut_button(tags, ButtonKind::normal)) {
    new_tag = suggested_git_tag(snap->tags);
    tag_remote.clear();
    ImGui::OpenPopup("tags");
  }
  tooltip("Tags");
  ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + px(2)},
                          ImGuiCond_Appearing);
  tag_popup(blocks);
  ImGui::SameLine();
  if (action_button(fetch_text, ButtonKind::normal, blocks.fetch, icons ? "Fetch" : "")) {
    queued.emplace().op = GitOp::fetch;
  }
  ImGui::SameLine();
  if (action_button(pull_text, ButtonKind::normal, blocks.pull, icons ? "Pull" : "")) {
    GitAction& action = queued.emplace();
    action.op = GitOp::pull;
    action.branch = status.branch;
  }
  ImGui::SameLine();
  const bool publish = status.upstream.empty() || status.upstream_gone;
  if (action_button(push_text.c_str(), ButtonKind::normal, blocks.push, icons ? push_name : "")) {
    if (publish && snap->remotes.size() > 1) ImGui::OpenPopup("remotes");
    else push("");
  }
  ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + px(2)}, ImGuiCond_Appearing);
  remote_popup(blocks);
  ImGui::SameLine();
  if (cut_button(refresh_text, ButtonKind::normal)) want_refresh = true;
  tooltip(icons ? "Refresh (F5)" : "F5");
}

void SourceControlView::Impl::tag_popup(const ActionBlocks& blocks) {
  if (!ImGui::BeginPopup("tags")) return;
  if (close_popups || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float field_width = px(200);
  const float width = field_width + gap + button_width("Create");
  ImGui::SetNextItemWidth(field_width);
  const bool enter = ImGui::InputTextWithHint("##new_tag", "Tag name", &new_tag,
                                              ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  const bool valid = valid_git_tag_name(new_tag);
  const std::string invalid = valid ? "" : "That is not a valid tag name.";
  const bool create = action_button("Create", ButtonKind::normal,
                                    blocks.create_tag.empty() ? invalid : blocks.create_tag,
                                    "Create a local tag on the current commit.");
  if (!valid) small_text(palette::error, invalid, true);
  if ((create || enter) && valid && blocks.create_tag.empty()) {
    queued = create_tag_action(*snap, new_tag);
  }
  if (snap->last && !snap->last->ok && snap->last->action.op == GitOp::create_tag &&
      snap->last->id != dismissed_id) small_text(palette::error, snap->last->error.text, true);

  const auto& remotes = snap->remotes;
  if (std::ranges::find(remotes, tag_remote) == remotes.end()) {
    tag_remote = std::ranges::find(remotes, "origin") != remotes.end() ? "origin" :
                 remotes.empty() ? "" : remotes.front();
  }
  if (remotes.size() > 1) {
    ImGui::SetNextItemWidth(field_width);
    if (ImGui::BeginCombo("Remote", git_display_text(tag_remote).c_str())) {
      for (std::size_t i = 0; i < remotes.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const auto& remote = remotes[i];
        if (ImGui::Selectable("##remote", remote == tag_remote)) tag_remote = remote;
        const ImVec2 at = ImGui::GetItemRectMin();
        const auto label = git_display_text(remote);
        ImGui::GetWindowDrawList()->AddText(at, packed(ivory), label.c_str());
        if (remote == tag_remote) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
      }
      ImGui::EndCombo();
    }
  }

  if (snap->tags.empty()) {
    small_text(ivory_shade, "No tags yet");
  } else {
    const float row_height = ImGui::GetFrameHeightWithSpacing();
    const float list_height = std::min(row_height * static_cast<float>(snap->tags.size()), px(260));
    if (ImGui::BeginChild("tag_list", {width, list_height})) {
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(snap->tags.size()), row_height);
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const auto& tag = snap->tags[static_cast<std::size_t>(i)];
          ImGui::PushID(i);
          const float button = button_width("Push");
          const float label_width = ImGui::GetContentRegionAvail().x - button - gap;
          ImGui::AlignTextToFramePadding();
          const auto label = git_display_text(tag.name) + "  " + git_display_text(tag.commit.substr(0, 7));
          coloured(ivory, fit_text(label, label_width));
          tooltip(label);
          ImGui::SameLine(ImGui::GetCursorStartPos().x + label_width + gap);
          if (!queued && action_button("Push", ButtonKind::normal, blocks.push_tag)) {
            confirmation = Confirmation{push_tag_action(tag, tag_remote), push_tag_prompt(tag, tag_remote)};
          }
          ImGui::PopID();
        }
      }
    }
    ImGui::EndChild();
  }
  if (confirmation) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

void SourceControlView::Impl::branch_popup(const ActionBlocks& blocks) {
  if (!ImGui::BeginPopup("branches")) return;
  if (close_popups || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
  const float create_w = button_width("Create"), field_w = px(230);
  const float width = field_w + ImGui::GetStyle().ItemSpacing.x + create_w;
  const bool valid = valid_git_branch_name(new_branch);
  ImGui::SetNextItemWidth(field_w);
  const bool enter = ImGui::InputTextWithHint("##new_branch", "New branch", &new_branch,
                                              ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  const std::string block = !blocks.create_branch.empty() ? blocks.create_branch
                            : new_branch.empty()          ? "Enter a name for the branch."
                                                          : "";
  ImGui::BeginDisabled(!valid);
  const bool create = action_button("Create", ButtonKind::normal, block,
                                    "It starts at the current commit and keeps your changes.");
  ImGui::EndDisabled();
  if (!new_branch.empty() && !valid) small_text(palette::error, "That is not a valid branch name.");
  if ((create || enter) && valid && blocks.create_branch.empty()) {
    GitAction& action = queued.emplace();
    action.op = GitOp::create_branch;
    action.text = new_branch;
    ImGui::CloseCurrentPopup();
  }

  const float row_h = ImGui::GetTextLineHeight() + px(8);
  const auto count = static_cast<int>(snap->branches.size());
  if (count == 0) {
    small_text(ivory_shade, "No branches yet");
    ImGui::EndPopup();
    return;
  }
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
  const float list_h = std::min(row_h * static_cast<float>(count), px(260));
  if (ImGui::BeginChild("##list", {width, list_h}, ImGuiChildFlags_NavFlattened)) {
    ImGuiListClipper clipper;
    clipper.Begin(count, row_h);
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const GitBranch& branch = snap->branches[static_cast<std::size_t>(i)];
        const bool elsewhere = !branch.current && !branch.worktree.empty();
        const std::string reason = branch.current ? ""
                                   : elsewhere    ? "Checked out in " + git_display_text(branch.worktree)
                                                  : blocks.switch_branch;
        ImGui::PushID(i);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::BeginDisabled(!reason.empty());
        if (ImGui::Selectable("##branch", branch.current, ImGuiSelectableFlags_None, {0, row_h}) &&
            !branch.current) {
          GitAction& action = queued.emplace();
          action.op = GitOp::switch_branch;
          action.text = branch.name;
        }
        const std::string name = git_display_text(branch.name);
        const std::string shown = fit_text(name, ImGui::GetContentRegionAvail().x - px(32));
        ImDrawList* const list = ImGui::GetWindowDrawList();
        const float y = at.y + (row_h - ImGui::GetTextLineHeight()) / 2;
        if (branch.current) list->AddText({at.x + px(4), y}, packed(success), ICON_FA_CHECK);
        list->AddText({at.x + px(26), y}, ImGui::GetColorU32(ImGuiCol_Text), shown.data(),
                      shown.data() + shown.size());
        ImGui::EndDisabled();
        tooltip(shown == name ? reason : reason.empty() ? name : name + "\n" + reason);
        ImGui::PopID();
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
  if (queued) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

void SourceControlView::Impl::remote_popup(const ActionBlocks& blocks) {
  if (!ImGui::BeginPopup("remotes")) return;
  if (close_popups || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
  small_text(gold, "PUBLISH TO");
  std::vector<std::string> remotes = snap->remotes;
  std::ranges::stable_partition(remotes, [](const std::string& name) { return name == "origin"; });
  ImGui::BeginDisabled(!blocks.push.empty());
  for (std::size_t i = 0; i < remotes.size(); ++i) {
    ImGui::PushID(static_cast<int>(i));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const std::string name = git_display_text(remotes[i]), shown = fit_text(name, px(260));
    const float width = std::max(ImGui::CalcTextSize(shown.data(), shown.data() + shown.size()).x, px(120));
    if (ImGui::Selectable("##remote", false, ImGuiSelectableFlags_None, {width, 0})) push(remotes[i]);
    ImGui::GetWindowDrawList()->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), shown.data(),
                                        shown.data() + shown.size());
    if (shown != name) tooltip(name);
    ImGui::PopID();
  }
  ImGui::EndDisabled();
  ImGui::EndPopup();
}

// --- Notice strip --------------------------------------------------------------------

void SourceControlView::Impl::notice_strip(bool run_active) {
  const GitResult* const failed =
      snap->last && !snap->last->ok && snap->last->id != dismissed_id ? &*snap->last : nullptr;
  const bool done = snap->last && snap->last->ok && now_ms < done_until_ms;
  const bool failure = !start_error.empty() || failed;
  const std::string detail = start_error.empty() && failed ? failed->error.detail : "";
  const bool identity = start_error.empty() && failed && failed->error.kind == GitErrorKind::missing_identity;
  bool cancel = false;
  std::uint32_t tint = ivory_shade;
  std::string text;
  if (failure) {
    text = start_error.empty() ? failed->error.text : start_error;
    tint = palette::error;
  } else if (snap->running && snap->running_action) {
    text = busy_label(*snap->running_action);
    tint = cyan;
    cancel = snap->cancellable;
  } else if (!snap->refresh_error.empty()) {
    text = snap->refresh_error;
    tint = palette::error;
  } else if (snap->progress != GitProgress::none) {
    text = progress_notice(snap->progress);
    tint = gold_light;
  } else if (done && !done_label(snap->last->action).empty()) {
    text = done_label(snap->last->action);
    tint = success;
  } else if (run_active) {
    text = "A run is active. Agents may change these files.";
  }
  if (text.empty()) return;

  const float gap = ImGui::GetStyle().ItemSpacing.x, height = ImGui::GetFrameHeight();
  const float width = ImGui::GetContentRegionAvail().x, start = ImGui::GetCursorPosX();
  const char* const details_text = details_open ? "Hide details" : "Details";
  float buttons = 0;
  if (identity) buttons += button_width("Copy commands") + gap;
  if (!detail.empty()) buttons += button_width(details_text) + gap;
  if (failure) buttons += height + gap;
  if (cancel) buttons += button_width("Cancel") + gap;

  ImGui::AlignTextToFramePadding();
  fitted(tint, text, width - buttons);
  if (buttons > 0) {
    ImGui::SameLine();
    ImGui::SetCursorPosX(start + std::max(width - buttons + gap, 0.0f));
  }
  if (identity) {
    if (cut_button("Copy commands", ButtonKind::normal)) ImGui::SetClipboardText(kIdentityCommands);
    tooltip(kIdentityCommands);
    ImGui::SameLine();
  }
  if (!detail.empty()) {
    if (cut_button(details_text, ButtonKind::normal)) details_open = !details_open;
    ImGui::SameLine();
  }
  if (failure) {
    if (cut_button(ICON_FA_XMARK "##dismiss", ButtonKind::normal, {height, height})) {
      start_error.clear();
      if (snap->last) dismissed_id = snap->last->id;
      details_open = false;
    }
    tooltip("Dismiss");
  } else if (cancel) {
    if (cut_button("Cancel", ButtonKind::normal)) want_cancel = true;
  }
  if (details_open && !detail.empty()) draw_code("git_detail", detail, {}, px(120));
}

// --- Changes -------------------------------------------------------------------------

void SourceControlView::Impl::changes_list(float height) {
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
  if (ImGui::BeginChild("##files", {0, height}, ImGuiChildFlags_NavFlattened)) {
    list_focused = ImGui::IsWindowFocused();
    if (rows.empty()) small_text(ivory_shade, "No changes");
    const float line_h = ImGui::GetTextLineHeight() + px(6);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(lines.size()), line_h);
    if (selected) {   // the only row that Tab reaches, and the one the keyboard follows
      for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].kind == ListLine::Kind::file && lines[i].row == selected_index) {
          clipper.IncludeItemByIndex(static_cast<int>(i));
          break;
        }
      }
    }
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const ListLine& line = lines[static_cast<std::size_t>(i)];
        if (line.kind == ListLine::Kind::file) {
          file_line(line.row, line_h);
          continue;
        }
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float room = ImGui::GetContentRegionAvail().x;
        ImGui::Dummy({room, line_h});
        const bool heading = line.kind == ListLine::Kind::heading;
        ImGui::PushFont(heading ? fonts().strong : nullptr, kSmallSize);
        const std::string shown = fit_text(line.text, room);
        ImGui::GetWindowDrawList()->AddText({at.x, at.y + (line_h - ImGui::GetTextLineHeight()) / 2},
                                            packed(heading ? gold : ivory_shade), shown.c_str());
        ImGui::PopFont();
        if (shown != line.text) tooltip(line.text);
      }
    }
    selection_moved = false;

    const ImGuiIO& io = ImGui::GetIO();
    if (list_focused && selected && !io.WantTextInput && io.KeyMods == ImGuiMod_None && !snap->running &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
      if (selected->can_stage && ImGui::IsKeyPressed(ImGuiKey_S, false)) queued = stage_action(*selected);
      else if (selected->can_unstage && ImGui::IsKeyPressed(ImGuiKey_U, false)) queued = unstage_action(*selected);
      else if (selected->can_discard && ImGui::IsKeyPressed(ImGuiKey_Delete, false)) ask_discard(*selected);
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
}

void SourceControlView::Impl::file_line(std::size_t index, float height) {
  const FileRow& row = rows[index];
  const bool is_selected = selected && selected_index == index;
  ImGui::PushID(path_id(row));
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x;
  const bool button = row.can_stage || row.can_unstage;

  // Tab stops once in the list, at the selected row. Up and Down go through the rows.
  ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, selected ? !is_selected : index != 0);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImGui::GetColorU32(is_selected ? ImGuiCol_Header : ImGuiCol_HeaderHovered));
  if (ImGui::Selectable("##file", is_selected,
                        ImGuiSelectableFlags_SelectOnNav | ImGuiSelectableFlags_AllowOverlap,
                        {width, height})) {
    select(index);
  }
  ImGui::PopStyleColor();
  ImGui::PopItemFlag();
  if (is_selected && selection_moved) {
    if (list_focused) ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
    ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
  }
  tooltip(row.old_path.empty() ? git_display_text(row.path)
                               : git_display_text(row.old_path) + " -> " + git_display_text(row.path));

  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float y = at.y + (height - ImGui::GetTextLineHeight()) / 2;
  const char letter[2]{row.letter, 0};
  const float letter_w = ImGui::CalcTextSize(letter).x;
  list->AddText({at.x + px(12) - letter_w / 2, y}, packed(letter_colour(row.letter)), letter);
  float x = at.x + px(26);
  const float right = at.x + width - (button ? height + px(4) : px(4));
  const std::string name = fit_text(row.name, right - x);
  list->AddText({x, y}, packed(ivory), name.data(), name.data() + name.size());
  x += ImGui::CalcTextSize(name.data(), name.data() + name.size()).x + px(8);
  if (!row.folder.empty() && right - x > px(28)) {
    ImGui::PushFont(nullptr, kSmallSize);
    const std::string folder = fit_text(row.folder, right - x);
    list->AddText({x, at.y + (height - ImGui::GetTextLineHeight()) / 2}, packed(ivory_shade, 0.75f),
                  folder.data(), folder.data() + folder.size());
    ImGui::PopFont();
  }

  if (button) {
    const float side = height - px(4);
    const ImVec2 min{at.x + width - side - px(2), at.y + px(2)};
    const ImVec2 back = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(min);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);   // the keyboard has S and U
    ImGui::BeginDisabled(snap->running != 0);
    if (ImGui::InvisibleButton("move", {side, side})) {
      queued = row.can_stage ? stage_action(row) : unstage_action(row);
    }
    const bool hot = ImGui::IsItemHovered();
    ImGui::EndDisabled();
    ImGui::PopItemFlag();
    tooltip(snap->running               ? busy_reason()
            : row.can_unstage           ? "Unstage"
            : row.section == FileSection::conflicts ? "Mark resolved"
                                                    : "Stage");
    const float alpha = snap->running ? 0.4f : 1.0f;
    draw_cut_rect(list, min, {min.x + side, min.y + side}, side * 0.25f, packed(hot ? slate : navy, alpha),
                  packed(hot ? gold : gold_deep, 0.8f * alpha));
    const ImVec2 c{min.x + side / 2, min.y + side / 2};
    const float arm = side * 0.24f, thick = px(1.6f);
    list->AddLine({c.x - arm, c.y}, {c.x + arm, c.y}, packed(ivory, alpha), thick);
    if (row.can_stage) list->AddLine({c.x, c.y - arm}, {c.x, c.y + arm}, packed(ivory, alpha), thick);
    ImGui::SetCursorScreenPos(back);
  }
  ImGui::PopID();
}

void SourceControlView::Impl::commit_box(const ActionBlocks& blocks, float field_height) {
  if (std::exchange(reload_message, false)) {
    if (ImGuiInputTextState* const state = ImGui::GetInputTextState(ImGui::GetID("##message"))) {
      state->ReloadUserBufAndMoveToEnd();
    }
  }
  if (std::exchange(focus_message, false)) ImGui::SetKeyboardFocusHere();
  ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_WordWrap |
                              ImGuiInputTextFlags_CallbackResize;
  flags |= ImGuiInputTextFlags_Multiline;  // from imgui_internal.h, another enumeration
  if (commit_id != 0) flags |= ImGuiInputTextFlags_ReadOnly;
  // The only call with both many lines and a hint. Enter is a new line, Ctrl+Enter returns true.
  const bool enter = ImGui::InputTextEx("##message", "Commit message", message.data(),
                                        static_cast<int>(message.capacity()) + 1,
                                        {ImGui::GetContentRegionAvail().x, field_height}, flags,
                                        resize_message, &message);
  if (enter) focus_message = true;
  const bool pressed = action_button("Commit", ButtonKind::main, blocks.commit, "Ctrl+Enter",
                                     {ImGui::GetContentRegionAvail().x, 0});
  if ((pressed || enter) && commit_id == 0 &&
      (blocks.commit.empty() || action_blocks(*snap, false, message).commit.empty())) {
    GitAction& action = queued.emplace();
    action.op = GitOp::commit;
    action.text = message;
    action.branch = snap->status.branch;
  }
}

void SourceControlView::Impl::file_pane() {
  if (!selected) {
    wrapped(ivory_shade, "Select a file to see its changes");
    return;
  }
  const FileRow& row = *selected;
  const GitDiffView* view = snap->diff && wanted_diff && snap->diff->request == *wanted_diff ? &*snap->diff : nullptr;
  const char* const stage_text = row.section == FileSection::conflicts ? "Mark resolved" : "Stage";
  const float width = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
  const float start = ImGui::GetCursorPosX();
  float buttons = 0;
  if (row.can_stage) buttons += button_width(stage_text) + gap;
  if (row.can_unstage) buttons += button_width("Unstage") + gap;
  if (row.can_discard) buttons += button_width("Discard") + gap;
  std::string added, removed;
  if (view && !view->loading && view->error.empty()) {
    added = "+" + std::to_string(view->diff.added);
    removed = "-" + std::to_string(view->diff.removed);
  }
  const float counts = added.empty() ? 0
                                     : ImGui::CalcTextSize(added.c_str()).x + ImGui::CalcTextSize(removed.c_str()).x + 2 * gap;
  ImGui::AlignTextToFramePadding();
  fitted(ivory, git_display_text(row.path), width - buttons - counts);
  if (!added.empty()) {
    ImGui::SameLine();
    coloured(success, added);
    ImGui::SameLine();
    coloured(palette::error, removed);
  }
  if (buttons > 0) {
    ImGui::SameLine();
    ImGui::SetCursorPosX(start + std::max(width - buttons + gap, 0.0f));
    const std::string busy = busy_reason();
    if (row.can_stage) {
      if (action_button(stage_text, ButtonKind::normal, busy)) queued = stage_action(row);
      if (row.can_discard) ImGui::SameLine();
    }
    if (row.can_unstage && action_button("Unstage", ButtonKind::normal, busy)) queued = unstage_action(row);
    if (row.can_discard && action_button("Discard", ButtonKind::normal, busy)) ask_discard(row);
  }
  if (!diff_request(row)) wrapped(ivory_shade, "This folder is another git repository.");
  else if (!view || view->loading) wrapped(ivory_shade, "Reading the diff...");
  else if (!view->error.empty()) wrapped(palette::error, view->error);
  else diff_view(view->diff, true);
}

// --- History -------------------------------------------------------------------------

void SourceControlView::Impl::history_list() {
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
  if (ImGui::BeginChild("##history", {0, 0}, ImGuiChildFlags_NavFlattened)) {
    if (snap->history.empty()) small_text(ivory_shade, "No commits yet");
    ImGui::PushFont(nullptr, kSmallSize);
    const float small = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    const float line = ImGui::GetTextLineHeight(), row_h = line + small + px(10);
    const auto chosen = std::ranges::find(snap->history, selected_oid, &GitCommit::oid);
    const int chosen_index = chosen == snap->history.end() ? -1 : static_cast<int>(chosen - snap->history.begin());
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(snap->history.size()), row_h);
    if (chosen_index >= 0) clipper.IncludeItemByIndex(chosen_index);
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const GitCommit& commit = snap->history[static_cast<std::size_t>(i)];
        ImGui::PushID(commit.oid.c_str());
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x, room = width - px(12);
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, i != std::max(chosen_index, 0));
        if (ImGui::Selectable("##commit", i == chosen_index, ImGuiSelectableFlags_SelectOnNav, {width, row_h})) {
          selected_oid = commit.oid;
        }
        ImGui::PopItemFlag();
        const std::string about = commit.short_oid + "  " + commit.author + "  " + local_time(commit.time_s * 1000);
        ImDrawList* const list = ImGui::GetWindowDrawList();
        const std::string subject = fit_text(commit.subject, room);
        list->AddText({at.x + px(6), at.y + px(4)}, packed(ivory), subject.data(), subject.data() + subject.size());
        ImGui::PushFont(nullptr, kSmallSize);
        const std::string shown = fit_text(about, room);
        list->AddText({at.x + px(6), at.y + px(5) + line}, packed(ivory_shade, 0.8f), shown.data(),
                      shown.data() + shown.size());
        ImGui::PopFont();
        tooltip(commit.subject + "\n" + about + (commit.refs.empty() ? "" : "\n" + commit.refs));
        ImGui::PopID();
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
}

void SourceControlView::Impl::commit_pane() {
  if (selected_oid.empty()) {
    wrapped(ivory_shade, snap->history.empty() ? "No commits yet" : "Select a commit to see its changes");
    return;
  }
  const GitCommitView* const view = snap->commit && snap->commit->oid == selected_oid ? &*snap->commit : nullptr;
  if (!view || view->loading) {
    wrapped(ivory_shade, "Reading the commit...");
    return;
  }
  if (!view->error.empty()) {
    wrapped(palette::error, view->error);
    return;
  }
  const GitCommit& commit = view->details.commit;
  std::string message_text = view->details.message;
  std::erase_if(message_text, [](char ch) { return static_cast<unsigned char>(ch) < 32 && ch != '\n' && ch != '\t'; });
  const float width = ImGui::GetContentRegionAvail().x, spacing = ImGui::GetStyle().ItemSpacing.y;

  // A long message scrolls, so that the diff keeps most of the pane.
  const float text_w = width - ImGui::GetStyle().ScrollbarSize;
  const float message_h = ImGui::CalcTextSize(message_text.data(), message_text.data() + message_text.size(), false, text_w).y;
  if (ImGui::BeginChild("##message_text", {0, std::min(message_h + 1, ImGui::GetContentRegionAvail().y * 0.3f)})) {
    ImGui::PushTextWrapPos(text_w);
    ImGui::TextUnformatted(message_text.data(), message_text.data() + message_text.size());
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();

  ImGui::PushFont(nullptr, kSmallSize);
  fitted(ivory_shade, git_display_text(commit.author) + " <" + git_display_text(commit.email) + ">  " +
                          local_time(commit.time_s * 1000), width);
  const float copy_w = button_width("Copy id");
  ImGui::AlignTextToFramePadding();
  fitted(ivory_shade, commit.oid, width - copy_w - ImGui::GetStyle().ItemSpacing.x);
  ImGui::SameLine();
  if (cut_button("Copy id", ButtonKind::normal)) ImGui::SetClipboardText(commit.oid.c_str());
  const std::string added = "+" + std::to_string(view->details.diff.added);
  const std::string removed = "-" + std::to_string(view->details.diff.removed);
  coloured(success, added);
  ImGui::SameLine();
  coloured(palette::error, removed);
  if (commit.parents.size() > 1) {
    ImGui::SameLine();
    coloured(ivory_shade, "against the first parent");
  }
  ImGui::PopFont();
  ImGui::Dummy({0, std::max(px(2) - spacing, 0.0f)});
  diff_view(view->details.diff, false);
}

// --- Diff ----------------------------------------------------------------------------

void SourceControlView::Impl::diff_view(const GitDiff& diff, bool single_file) {
  if (single_file && diff.binary) {
    wrapped(ivory_shade, "Binary file. Its contents are not shown.");
    return;
  }
  if (diff.lines.empty()) {
    wrapped(ivory_shade, "No text changes");
    return;
  }
  ImGui::PushStyleColor(ImGuiCol_ChildBg, rgba(void_blue, 0.45f));
  const bool shown = ImGui::BeginChild("##diff", {0, 0}, ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  ImGui::PopStyleColor();
  if (shown) {
    if (std::exchange(reset_scroll, false)) {
      ImGui::SetScrollX(0);
      ImGui::SetScrollY(0);
    }
    ImGui::PushFont(fonts().mono, kMonoSize);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    const float cell = ImGui::CalcTextSize("0").x;
    const float numbers = cell * 6, marker_x = numbers * 2 + cell, text_x = marker_x + cell * 2;
    const auto numbered = [](const DiffLine& line) { return changed_line(line) || line.kind == DiffLineKind::context; };
    if (measured_version != snap->version || measured_diff != &diff || measured_scale != px(1)) {
      measured_version = snap->version;
      measured_diff = &diff;
      measured_scale = px(1);
      diff_width = 0;
      bool with_cr = false, without_cr = false;
      for (const DiffLine& line : diff.lines) {
        if (changed_line(line)) (line.carriage_return ? with_cr : without_cr) = true;
        // No byte is wider than a tab, which is four cells, so most lines need no measuring.
        const float left = numbered(line) ? text_x : cell;
        if (left + static_cast<float>(line.text.size()) * cell * 4 <= diff_width) continue;
        diff_width = std::max(diff_width, left + ImGui::CalcTextSize(line.text.data(), line.text.data() + line.text.size()).x);
      }
      mixed_endings = with_cr && without_cr;
      diff_width += mixed_endings ? cell * 4 : cell;   // room for CR
    }
    constexpr const char* cut_text = "The diff is too large. Only the first part is shown.";
    const float line_h = std::ceil(ImGui::GetTextLineHeight() * 1.12f);
    float content = diff_width;
    if (diff.truncated) content = std::max(content, ImGui::CalcTextSize(cut_text).x + cell * 2);
    const float line_w = std::max(content, ImGui::GetContentRegionAvail().x);
    const int count = static_cast<int>(diff.lines.size());
    ImDrawList* const list = ImGui::GetWindowDrawList();
    ImGuiListClipper clipper;
    clipper.Begin(count + (diff.truncated ? 1 : 0), line_h);
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy({line_w, line_h});
        const float y = at.y + (line_h - ImGui::GetTextLineHeight()) / 2;
        if (i == count) {
          list->AddText({at.x + cell, y}, packed(gold_light), cut_text);
          continue;
        }
        const DiffLine& line = diff.lines[static_cast<std::size_t>(i)];
        const char* const begin = line.text.data();
        const char* const end = begin + line.text.size();
        std::uint32_t tint = ivory;
        const char* marker = nullptr;
        switch (line.kind) {
          case DiffLineKind::added: tint = success, marker = "+"; break;
          case DiffLineKind::removed: tint = palette::error, marker = "-"; break;
          case DiffLineKind::hunk: tint = cyan; break;
          case DiffLineKind::file:
          case DiffLineKind::meta: tint = ivory_shade; break;
          case DiffLineKind::context: break;
        }
        const ImVec2 corner{at.x + line_w, at.y + line_h};
        if (marker) list->AddRectFilled(at, corner, packed(tint, 0.1f));
        if (line.kind == DiffLineKind::file) list->AddRectFilled(at, corner, packed(navy, 0.6f));
        if (!numbered(line)) {
          list->AddText({at.x + cell, y}, packed(tint), begin, end);
          continue;
        }
        const auto number = [&](int value, float right) {
          if (value <= 0) return;
          const std::string text = std::to_string(value);
          list->AddText({right - static_cast<float>(text.size()) * cell, y}, packed(ivory_shade, 0.6f), text.c_str());
        };
        number(line.old_line, at.x + numbers);
        number(line.new_line, at.x + numbers * 2);
        if (marker) list->AddText({at.x + marker_x, y}, packed(tint), marker);
        const float x = at.x + text_x;
        list->AddText({x, y}, packed(tint), begin, end);
        if (marker && line.carriage_return && mixed_endings) {
          list->AddText({x + ImGui::CalcTextSize(begin, end).x + cell, y}, packed(ivory_shade, 0.5f), "CR");
        }
      }
    }
    ImGui::PopStyleVar();
    ImGui::PopFont();
    if (ImGui::BeginPopupContextWindow("##diff_menu")) {
      if (ImGui::MenuItem("Copy diff")) ImGui::SetClipboardText(diff_text(diff).c_str());
      ImGui::EndPopup();
    }
  }
  ImGui::EndChild();
}

// --- Discard -------------------------------------------------------------------------

void SourceControlView::Impl::action_question() {
  constexpr const char* id = "##source_control_question";
  if (confirmation && !std::exchange(confirmation->opened, true)) ImGui::OpenPopup(id);
  if (!ImGui::IsPopupOpen(id)) return;
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(22), px(18)));
  if (ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                              ImGuiWindowFlags_NoSavedSettings)) {
    if (!confirmation) {   // another workspace
      ImGui::CloseCurrentPopup();
    } else {
      const DiscardPrompt& prompt = confirmation->prompt;
      ImGui::PushFont(fonts().strong, kTitleSize);
      coloured(gold, prompt.title);
      ImGui::PopFont();
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + px(420));
      ImGui::TextUnformatted(prompt.text.data(), prompt.text.data() + prompt.text.size());
      ImGui::PopTextWrapPos();
      ImGui::Dummy({0, px(8)});
      const bool confirmed = action_button(prompt.button.c_str(), ButtonKind::danger, busy_reason(), {},
                                           {px(130), px(34)});
      ImGui::SameLine();
      const bool cancel = cut_button("Cancel", ButtonKind::main, {px(130), px(34)});
      ImGui::SetItemDefaultFocus();
      // Enter and Space work only while the keyboard cursor shows, and a click before had hidden it.
      if (ImGui::IsWindowAppearing()) ImGui::SetNavCursorVisible(true);
      const bool cancelled = cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
      if (confirmed && !cancelled) queued = std::move(confirmation->action);
      if (confirmed || cancelled) {
        confirmation.reset();
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar();
}

// --- SourceControlView ---------------------------------------------------------------

SourceControlView::SourceControlView(bool demo) : impl_(std::make_unique<Impl>(demo)) {}
SourceControlView::~SourceControlView() = default;

void SourceControlView::set_workspace(std::filesystem::path workspace) {
  impl_->set_workspace(std::move(workspace));
}

std::filesystem::path SourceControlView::root() const {
  return impl_->snap->state == GitRepoState::ready ? impl_->snap->root : std::filesystem::path{};
}

void SourceControlView::draw(bool& open, bool run_active, std::int64_t now_ms, int slot,
                             FolderChoice* choice) {
  impl_->now_ms = now_ms;
  impl_->draw(open, run_active, slot, choice);
}

}  // namespace nexus::app
