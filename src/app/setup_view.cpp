#include <app/setup_view.h>

#include <algorithm>
#include <utility>
#include <imgui.h>
#include <raylib.h>

#include <app/theme.h>

namespace nexus::app {
namespace {

using namespace palette;

struct StateMark {
  const char* text;
  TaskStatus icon;
};

StateMark mark(SetupState state) {
  switch (state) {
    case SetupState::ready: return {"Ready", TaskStatus::done};
    case SetupState::checking: return {"Checking", TaskStatus::running};
    case SetupState::not_installed: return {"Not installed", TaskStatus::waiting};
    case SetupState::signed_out: return {"Signed out", TaskStatus::waiting};
    case SetupState::no_key: return {"No key", TaskStatus::waiting};
    case SetupState::off: return {"Off", TaskStatus::pending};
    case SetupState::problem: break;
  }
  return {"Settings", TaskStatus::failed};
}

SetupItem demo_item(const ProviderConfig& provider) {
  ProviderStatus status;
  SignIn login = SignIn::yes;
  if (!provider.enabled) status.problem = ProviderProblem::off;
  else if (provider.id == "codex") login = SignIn::no;
  else if (provider.id == "gemini") {
    status.problem = ProviderProblem::program_missing;
    status.reason = "Antigravity CLI not found";
  } else if (provider.id == "deepseek") {
    status.problem = ProviderProblem::key_missing;
    status.reason = "No API key: set " + provider.api_key_env;
  }
  return provider_setup(provider, status, login, true, this_system());
}

void open_guide(std::string_view url) {
  // OpenURL uses the shell. Pass only literals, even if a provider gains its own URL later.
  for (const char* guide : {"https://code.claude.com/docs/en/setup", "https://developers.openai.com/codex/cli",
                            "https://antigravity.google/docs", "https://platform.deepseek.com/api_keys",
                            "https://git-scm.com/downloads"}) {
    if (url == guide) OpenURL(guide);
  }
}

}  // namespace

SetupView::SetupView(const Config& config, const SessionOptions& options)
    : options_(options), choices_(config), wanted_(config.lead) {
  check();
}

void SetupView::check() {
  if (options_.demo) {
    items_.clear();
    for (const auto& provider : choices_.providers) items_.push_back(demo_item(provider));
    git_ = git_setup(true, this_system());
  } else {
    check_.start(choices_, options_.host);
    items_ = check_.providers();
    git_ = check_.git();
  }
}

void SetupView::update() {
  if (options_.demo) return;
  if (IsWindowMinimized() || !IsWindowFocused()) {
    if (!away_) away_ = GetTime();
  } else if (away_) {
    if (GetTime() - *away_ >= 2 && !check_.running()) check();
    away_.reset();
  }
  if (!check_.running()) return;
  check_.poll();
  items_ = check_.providers();
  git_ = check_.git();
}

void SetupView::command_box(const std::string& command) {
  const float button = px(84), pad = px(8);
  const float width = ImGui::GetContentRegionAvail().x - button - ImGui::GetStyle().ItemSpacing.x;
  const float height = ImGui::GetFrameHeight();
  ImGui::PushFont(fonts().mono, kMonoSize);
  const float wrap = width - 2 * pad;
  const float lines = ImGui::CalcTextSize(command.c_str(), nullptr, false, wrap).y;
  const float box = std::max(height, lines + px(10));
  const auto pos = ImGui::GetCursorScreenPos();
  ImGui::Dummy({width, box});
  ImDrawList* list = ImGui::GetWindowDrawList();
  list->AddRectFilled(pos, {pos.x + width, pos.y + box}, packed(field_dark));
  list->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {pos.x + pad, pos.y + (box - lines) / 2},
                packed(cyan_core), command.c_str(), nullptr, wrap);
  ImGui::PopFont();
  ImGui::SameLine();
  const auto id = ImGui::GetID("copy");
  const bool copied = copied_ == id && ImGui::GetTime() < copied_until_;
  if (cut_button(copied ? "Copied###copy" : "Copy###copy", ButtonKind::normal, {button, height})) {
    ImGui::SetClipboardText(command.c_str());
    copied_ = id;
    copied_until_ = ImGui::GetTime() + 2;
  }
}

void SetupView::row(const SetupItem& item, ProviderConfig* provider, std::int64_t now_ms) {
  const float width = ImGui::GetContentRegionAvail().x;
  const float line = ImGui::GetFrameHeight();
  const StateMark state = mark(item.state);
  ImGui::AlignTextToFramePadding();
  if (provider) provider_tag(choices_, item.id, line);
  ImGui::PushFont(fonts().strong, 0);
  const auto name = fit_text(item.label.empty() ? item.id : item.label, px(110));
  ImGui::TextUnformatted(name.c_str());
  ImGui::PopFont();
  if (name != item.label) ImGui::SetItemTooltip("%s", item.label.c_str());

  ImGui::SameLine(px(140));
  const auto at = ImGui::GetCursorScreenPos();
  draw_status(ImGui::GetWindowDrawList(), {at.x + px(6), at.y + line / 2}, px(6), state.icon, now_ms);
  ImGui::Dummy({px(12), line});
  ImGui::SameLine(0, px(6));
  ImGui::TextColored(rgba(status_colour(state.icon)), "%s", state.text);

  const float guide = width - px(202);
  const std::string detail = !provider && item.state == SetupState::ready ? "Optional" : item.detail;
  const bool show_detail = !detail.empty() && detail != state.text;
  ImGui::PushFont(nullptr, kSmallSize);
  const bool beside = ImGui::CalcTextSize(detail.c_str()).x < guide - px(274);
  ImGui::PopFont();
  if (show_detail && beside) {
    ImGui::SameLine(px(265));
    small_text(ivory_shade, detail);
  }
  if (!item.url.empty()) {
    ImGui::SameLine(guide);
    if (cut_button("Open guide", ButtonKind::normal, {px(112), line}) && !options_.demo)
      open_guide(item.url);
  }
  if (provider) {
    ImGui::SameLine(width - px(72));
    if (ImGui::Checkbox("Use", &provider->enabled) && provider->enabled) recheck_ = true;
  }
  if (show_detail && !beside) small_text(ivory_shade, detail, true);
  if (item.steps.empty()) return;
  ImGui::Indent(px(20));
  int number = 0;
  for (const auto& step : item.steps) {
    ImGui::PushID(++number);
    small_text(ivory, std::to_string(number) + ". " + step.text, true);
    if (!step.command.empty()) command_box(step.command);
    ImGui::PopID();
  }
  ImGui::Unindent(px(20));
}

bool SetupView::save(Session& session, Config* draft) {
  if (options_.demo) return true;
  const Config before = session.config();
  Config next = before;
  next.setup_done = true;
  next.lead = choices_.lead;
  for (auto& provider : next.providers) {
    const auto row = std::ranges::find(choices_.providers, provider.id, &ProviderConfig::id);
    if (row != choices_.providers.end()) provider.enabled = row->enabled;
  }
  const bool retry = !error_.empty();
  if (!session.save_config(next, error_)) return retry;
  // Only fold fields changed here into Settings. Its other edits still belong to the draft.
  if (draft) {
    draft->setup_done = true;
    if (draft->lead == before.lead) draft->lead = next.lead;
    for (std::size_t i = 0; i < next.providers.size(); ++i) {
      const auto& provider = next.providers[i];
      if (before.providers[i].enabled == provider.enabled) continue;
      const auto row = std::ranges::find(draft->providers, provider.id, &ProviderConfig::id);
      if (row != draft->providers.end()) row->enabled = provider.enabled;
    }
  }
  session.refresh_providers();
  return true;
}

bool SetupView::draw(Session& session, Config* draft, std::int64_t now_ms) {
  const auto screen = ImGui::GetMainViewport()->Size;
  const ImVec2 size{std::min(px(760), screen.x - px(24)), std::min(px(680), screen.y - px(24))};
  if (!begin_question("Welcome to The Nexus", size)) return false;
  decorate_panel();
  ImGui::TextWrapped("The Nexus runs coding CLIs you already have an account for, and one ready provider is enough.");
  small_text(cyan, this_system() == SetupSystem::windows ? "Paste commands into PowerShell."
                                                        : "Paste commands into a terminal.");
  ImGui::Separator();

  std::string warning;
  for (std::size_t i = 0; i < items_.size(); ++i) {
    if (!choices_.providers[i].enabled && items_[i].state != SetupState::off) {
      ProviderStatus off;
      off.problem = ProviderProblem::off;
      items_[i] = provider_setup(choices_.providers[i], off, SignIn::unknown, true, this_system());
    }
    if (items_[i].state == SetupState::signed_out) {
      if (!warning.empty()) warning += '\n';
      warning += provider_label(choices_, items_[i].id) +
                 " is not signed in, so its tasks would fail. Sign in, or turn off Use.";
    }
  }
  if (!error_.empty()) warning = error_ + " Press again to close without saving.";
  const float width = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.y;
  const float right = ImGui::GetCursorPosX() + width;
  ImGui::PushFont(nullptr, kSmallSize);
  const float note = warning.empty() ? 0 : ImGui::CalcTextSize(warning.c_str(), nullptr, false, width).y + gap;
  ImGui::PopFont();
  const float max_note = size.y / 4;
  const float footer = px(36) + 2 * gap + 1 + std::min(note, max_note);
  ImGui::BeginChild("list", {0, std::max(px(30), ImGui::GetContentRegionAvail().y - footer)},
                    ImGuiChildFlags_NavFlattened);
  const bool compact = size.y < px(660);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {px(10), px(compact ? 4.0f : 6.0f)});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(9), px(compact ? 3.0f : 7.0f)});
  for (std::size_t i = 0; i < items_.size(); ++i) {
    if (i) ImGui::Separator();
    ImGui::PushID(static_cast<int>(i));
    row(items_[i], &choices_.providers[i], now_ms);
    ImGui::PopID();
  }
  section("Tools");
  row(git_, nullptr, now_ms);
  ImGui::PopStyleVar(2);
  ImGui::EndChild();
  ImGui::Separator();

  if (note > max_note) ImGui::BeginChild("warnings", {0, max_note - gap});
  if (!warning.empty()) small_text(error_.empty() ? gold_light : palette::error, warning, true);
  if (note > max_note) ImGui::EndChild();
  const bool ready = std::ranges::any_of(items_, [](const auto& item) { return item.state == SetupState::ready; });
  choices_.lead = setup_lead(items_, choices_.providers, wanted_);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Lead");
  ImGui::SameLine();
  ImGui::BeginDisabled(!ready);
  ImGui::SetNextItemWidth(std::min(px(210), width - px(435)));
  const std::string preview = ready ? provider_label(choices_, choices_.lead) : "None ready";
  if (ImGui::BeginCombo("##lead", preview.c_str())) {
    for (const auto& item : items_) {
      if (item.state != SetupState::ready) continue;
      ImGui::PushID(item.id.c_str());
      const bool selected = choices_.lead == item.id;
      if (ImGui::Selectable(display_label(provider_label(choices_, item.id)).c_str(), selected)) {
        choices_.lead = wanted_ = item.id;
      }
      if (selected) ImGui::SetItemDefaultFocus();
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  ImGui::SameLine(right - px(365));
  ImGui::BeginDisabled(check_.running());
  if (cut_button("Check again", ButtonKind::normal, {px(130), px(36)})) recheck_ = true;
  ImGui::EndDisabled();
  ImGui::SameLine();
  const bool finish = cut_button(ready ? "Start using The Nexus" : "Skip for now",
                                 ButtonKind::main, {px(224), px(36)});
  const bool closed = finish && save(session, draft);
  if (closed) ImGui::CloseCurrentPopup();
  else if (std::exchange(recheck_, false)) check();
  ImGui::EndPopup();
  return closed;
}

}  // namespace nexus::app
