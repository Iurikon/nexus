#include <app/windows.h>

#include <algorithm>
#include <string_view>

#include <app/agent_windows.h>
#include <app/markdown_view.h>
#include <app/office_ids.h>
#include <app/theme.h>

namespace nexus::app {
namespace {

using namespace palette;

const std::string& agent_title(const AgentState& agent) {
  return agent.title.empty() ? agent.id : agent.title;
}

void wrapped(std::string_view text) {
  if (text.empty()) return;
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text.data(), text.data() + text.size());
  ImGui::PopTextWrapPos();
}

void provider_info(const ProviderIdentity& provider, const ModelText& text) {
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + px(280));
  ImGui::TextUnformatted(provider.accessible_name.c_str());
  ImGui::Text("Model: %s", text.model.c_str());
  ImGui::Text("Reasoning: %s", text.effort.c_str());
  ImGui::PopTextWrapPos();
}

void provider_badge(const ProviderIdentity& provider, const std::optional<ModelInfo>& model) {
  const float height = ImGui::GetFrameHeight();
  const float inset = px(25);
  const float width = std::min(ImGui::GetContentRegionAvail().x,
                              inset + ImGui::CalcTextSize(provider.label.c_str()).x + px(7));
  if (width <= 0) return;
  const bool pressed = ImGui::InvisibleButton("provider", {width, height}, ImGuiButtonFlags_EnableNav);
  const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
  const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
  if (ImGui::IsItemVisible()) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, min, max, px(5), packed(navy),
                  focused ? packed(cyan) : packed(provider.colour, 0.45f));
    list->PushClipRect(min, max, true);
    draw_provider_mark(list, {min.x + px(12), min.y + height / 2}, px(14), provider);
    list->AddText({min.x + inset, min.y + (height - ImGui::GetTextLineHeight()) / 2}, packed(ivory),
                  fit_text(provider.label, width - inset - px(7)).c_str());
    list->PopClipRect();
  }
  if (!pressed && (focused || ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))) {
    if (ImGui::BeginTooltip()) {
      provider_info(provider, model_text(model));
      ImGui::EndTooltip();
    }
  }
  if (pressed) ImGui::OpenPopup("provider details");
  if (ImGui::BeginPopup("provider details")) {
    provider_info(provider, model_text(model));
    ImGui::EndPopup();
  }
}

struct EntryContent {
  std::string label;
  std::string_view body;
  std::uint32_t colour;
};

EntryContent entry_content(const RunState& run, const TranscriptEntry& entry) {
  switch (entry.kind) {
    case EntryKind::text: return {"Text", entry.text, ivory_shade};
    case EntryKind::notice: return {"Notice", entry.text, gold};
    case EntryKind::error: return {"Error", entry.text, error};
    case EntryKind::tool:
      if (entry.error) return {"Tool failed", entry.text, error};
      if (entry.finished) return {"Tool finished", entry.text, success};
      return {"Tool running", entry.text, cyan};
    case EntryKind::message_in:
    case EntryKind::message_out: {
      const bool outgoing = entry.kind == EntryKind::message_out;
      EntryContent content{outgoing ? "Message sent" : "Message received", entry.text, cyan};
      const auto message = std::ranges::find_if(run.messages, [&](const MessageState& state) {
        return state.message.id == entry.ref;
      });
      if (message != run.messages.end()) {
        const std::string& id = outgoing ? message->message.to : message->message.from;
        const AgentState* peer = run.agent(id);
        content.label = (outgoing ? "Message to " : "Message from ") + (peer ? agent_title(*peer) : id);
        content.body = message->message.body;
        content.colour = message_colour(message->message.kind);
        if (content.colour == violet) content.colour = violet_light;
        if (!message->message.steering_id.empty()) content.label += " · " + message->message.steering_id;
        if (message->state == MessageState::State::dropped) content.label += " · Dropped";
      }
      return content;
    }
  }
  return {"Output", entry.text, ivory_shade};
}

void draw_steering(const Config& config, const SteeringEntry& steer, std::string_view label,
                   std::string_view provider, const std::optional<ModelInfo>& model,
                   std::string_view detail, std::string_view elapsed = {}) {
  ImGui::Separator();
  const std::string heading = "Steering " + steer.id + " · " + std::string(label);
  small_text(cyan, elapsed.empty() ? heading : std::string(elapsed) + "  " + heading, true);
  if (!provider.empty()) provider_badge(provider_identity(config, provider), model);
  wrapped(steer.body);
  if (!detail.empty()) wrapped(detail);
  if (cut_button("Copy", ButtonKind::normal)) ImGui::SetClipboardText(steer.body.c_str());
}

void draw_output_entry(const RunState& run, const Config& config, const OutputEntry& row) {
  const TranscriptEntry& entry = *row.entry;
  ImGui::PushID(row.agent->id.c_str());
  ImGui::PushID(static_cast<int>(row.entry_index));
  const auto attempt = row.agent->turn_providers.find(entry.turn);
  const std::string& provider = attempt == row.agent->turn_providers.end() ? row.agent->provider : attempt->second;
  if (const auto* steer = steering_for_entry(run, row.agent->id, entry)) {
    const std::string_view delivery_provider =
        attempt != row.agent->turn_providers.end() ? std::string_view(attempt->second)
        : entry.turn && entry.turn == steer->turn ? std::string_view(steer->provider)
        : std::string_view{};
    draw_steering(config, *steer, entry.text, delivery_provider, turn_model(*row.agent, steer->turn), entry.detail,
                  time_text(entry.time_ms - run.started_ms));
    ImGui::PopID();
    ImGui::PopID();
    return;
  }
  const EntryContent content = entry_content(run, entry);
  ImGui::Separator();
  ImGui::PushFont(fonts().strong, 0);
  wrapped(agent_title(*row.agent));
  ImGui::PopFont();
  provider_badge(provider_identity(config, provider),
                 entry.turn ? turn_model(*row.agent, entry.turn) : current_model(run, *row.agent));
  small_text(content.colour, time_text(entry.time_ms - run.started_ms) + "  " + content.label, true);
  if (entry.kind == EntryKind::text || entry.kind == EntryKind::message_in ||
      entry.kind == EntryKind::message_out) {
    draw_markdown("body", content.body);
  } else if (entry.kind == EntryKind::tool) {
    ImGui::PushFont(fonts().mono, kMonoSize);
    ImGui::TextUnformatted(fit_text(first_line(content.body), ImGui::GetContentRegionAvail().x).c_str());
    ImGui::PopFont();
    ImGui::SetItemTooltip("%s", entry.text.c_str());
  } else {
    wrapped(content.body);
  }
  if (!entry.detail.empty()) {
    ImGui::SetNextItemOpen(entry.error, ImGuiCond_Once);
    if (ImGui::TreeNodeEx(entry.error ? "Result###failed_result" : "Result", ImGuiTreeNodeFlags_SpanAvailWidth)) {
      draw_code("result", entry.detail, {}, px(240));
      ImGui::TreePop();
    }
  }
  if (entry.kind == EntryKind::message_out) {
    const auto message = std::ranges::find_if(run.messages, [&](const MessageState& state) {
      return state.message.id == entry.ref;
    });
    if (message != run.messages.end() && message->state == MessageState::State::dropped) {
      small_text(gold_light, message->reason, true);
    }
  }
  ImGui::BeginDisabled(content.body.empty() && entry.detail.empty());
  if (cut_button("Copy", ButtonKind::normal)) {
    std::string copy(content.body);
    if (!entry.detail.empty()) {
      if (!copy.empty()) copy += '\n';
      copy += entry.detail;
    }
    ImGui::SetClipboardText(copy.c_str());
  }
  ImGui::EndDisabled();
  ImGui::PopID();
  ImGui::PopID();
}

void draw_subagent(const RunState& run, const AgentState& agent, const ProviderIdentity& provider, std::int64_t elapsed_ms,
                   std::int64_t now_ms, std::string& selected) {
  ImGui::PushID(agent.id.c_str());
  const bool is_selected = selected == agent.id;
  const float width = ImGui::GetContentRegionAvail().x;
  const float height = ImGui::GetFrameHeight();
  if (width > 0) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("agent", {width, height}, ImGuiButtonFlags_EnableNav)) {
      selected = is_selected ? "" : agent.id;
      if (!is_selected) ImGui::SetWindowFocus("Agent");
    }
    const bool hot = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    ImDrawList* list = ImGui::GetWindowDrawList();
    draw_cut_rect(list, at, {at.x + width, at.y + height}, px(7),
                  is_selected ? packed(violet, 0.28f) : packed(navy, hot ? 0.95f : 0.5f),
                  focused ? packed(cyan) : is_selected ? packed(violet) : 0);
    draw_status(list, {at.x + px(14), at.y + height / 2}, px(6), agent.status, now_ms);
    list->AddText({at.x + px(27), at.y + (height - ImGui::GetTextLineHeight()) / 2}, packed(ivory),
                  fit_text(agent_title(agent), width - px(34)).c_str());
    if (hot || focused) ImGui::SetTooltip("%s", agent_title(agent).c_str());
  }
  const auto model = current_model(run, agent);
  provider_badge(provider, model);
  const ModelText text = model_text(model);
  small_text(ivory_shade, text.model + " · " + text.effort, true);
  std::string status(to_string(agent.status));
  status.front() = static_cast<char>(status.front() - 'a' + 'A');
  small_text(status_colour(agent.status), status + "  " + time_text(elapsed_ms), true);
  small_text(ivory_shade, subagent_detail(agent), true);
  small_text(ivory_shade, "Run tokens: " + agent_tokens_text(agent), true);
  ImGui::Separator();
  ImGui::PopID();
}

}

void AgentWindows::menu() {
  if (ImGui::BeginMenu("Windows")) {
    if (ImGui::MenuItem("Activity", nullptr, &output_open_)) focus_output_ = output_open_;
    if (ImGui::MenuItem("Running Subagents", nullptr, &subagents_open_)) {
      focus_subagents_ = subagents_open_;
    }
    ImGui::EndMenu();
  }
}

void AgentWindows::sync_run(const RunState& run) {
  if (started_ms_ != run.started_ms || (!filter_.empty() && !run.agent(filter_))) {
    started_ms_ = run.started_ms;
    filter_.clear();
    follow_ = reset_scroll_ = true;
  }
}

void AgentWindows::open_activity(const RunState& run, std::string_view agent, bool focus) {
  sync_run(run);
  if (!agent.empty()) {
    const std::string previous = filter_;
    if (!select_activity_view(agent, run, filter_)) return;
    if (filter_ != previous) {
      follow_ = false;
      reset_scroll_ = true;
    }
  }
  output_open_ = true;
  focus_output_ |= focus;
}

void AgentWindows::take_windows(const AgentWindows& other) {
  output_open_ = other.output_open_ || focus_output_;
  subagents_open_ = other.subagents_open_ || focus_subagents_;
}

void AgentWindows::draw(const RunState& run, const Config& config, std::int64_t now_ms,
                        std::string& selected, int slot) {
  sync_run(run);
  if (output_open_) {
    ImGui::SetNextWindowSize({px(408), px(460)}, ImGuiCond_FirstUseEver);
    if (focus_output_) ImGui::SetNextWindowFocus();
    focus_output_ = false;
    if (ImGui::Begin(activity_window, &output_open_,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing)) {
      const OfficeIds ids(slot);
      decorate_panel();
      output(run, config);
    }
    ImGui::End();
  }
  if (subagents_open_) {
    ImGui::SetNextWindowSize({px(320), px(410)}, ImGuiCond_FirstUseEver);
    if (focus_subagents_) ImGui::SetNextWindowFocus();
    focus_subagents_ = false;
    if (ImGui::Begin("Running Subagents", &subagents_open_, ImGuiWindowFlags_NoCollapse)) {
      const OfficeIds ids(slot);
      decorate_panel();
      subagents(run, config, now_ms, selected);
    }
    ImGui::End();
  }
}

void AgentWindows::output(const RunState& run, const Config& config) {
  const AgentState* filtered = filter_.empty() ? nullptr : run.agent(filter_);
  ImGui::SetNextItemWidth(-1);
  ImGui::BeginDisabled(run.agents.empty());
  if (ImGui::BeginCombo("##agent_filter", filtered ? agent_title(*filtered).c_str() : "All agents")) {
    if (ImGui::Selectable("All agents", !filtered)) {
      filter_.clear();
      follow_ = false;
      reset_scroll_ = true;
    }
    if (!filtered) ImGui::SetItemDefaultFocus();
    for (const AgentState& agent : run.agents) {
      ImGui::PushID(agent.id.c_str());
      const std::string label = agent_title(agent) + " (" + agent.id + ")";
      provider_tag(config, agent.provider);
      if (ImGui::Selectable(label.c_str(), filtered == &agent)) {
        filter_ = agent.id;
        follow_ = false;
        reset_scroll_ = true;
      }
      if (filtered == &agent) ImGui::SetItemDefaultFocus();
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Filter activity by agent");

  if (const auto* agent = run.agent(filter_)) {
    small_text(ivory_shade, "Run tokens: " + agent_tokens_text(*agent), true);
  }
  const std::vector<OutputEntry> feed = output_feed(run, filter_);
  const bool show_steering = filter_.empty() || filter_ == "lead";
  const bool empty = feed.empty() && (!show_steering || run.steering.empty());
  ImGui::BeginDisabled(empty);
  const bool toggled_follow = ImGui::Checkbox("Follow latest", &follow_);
  ImGui::EndDisabled();
  if (ImGui::BeginChild("feed", {0, 0})) {
    const bool at_end = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
    if (!reset_scroll_ && !toggled_follow && follow_ && !at_end) follow_ = false;
    if (reset_scroll_ && !follow_) ImGui::SetScrollY(0);
    reset_scroll_ = false;

    if (empty) {
      small_text(ivory_shade, output_empty_text(run, filter_), true);
    } else {
      // Scope expansion and copy widgets to this run, even when another run uses the same agent ids.
      const std::string run_scope = std::to_string(run.started_ms);
      ImGui::PushID(run_scope.c_str());
      heights_.begin(follow_);
      for (const OutputEntry& row : feed) {
        const TranscriptEntry& entry = *row.entry;
        const std::uint64_t signature =
            row_signature({run.id, row.agent->id}, {static_cast<std::size_t>(run.started_ms), row.entry_index,
                                                    entry.text.size(), entry.detail.size(), entry.finished,
                                                    entry.error});
        if (heights_.skip(signature, entry.finished)) continue;
        draw_output_entry(run, config, row);
        heights_.done();
      }
      heights_.end(feed.size());
      if (show_steering) {
        const AgentState* lead = run.agent("lead");
        for (const SteeringEntry& steer : run.steering) {
          if (lead && std::ranges::any_of(lead->transcript, [&](const TranscriptEntry& entry) {
                return entry.kind == EntryKind::notice && entry.ref == steer.id;
              })) continue;
          ImGui::PushID(steer.id.c_str());
          draw_steering(config, steer, steering_state_text(steer.state), steer.provider,
                        lead ? turn_model(*lead, steer.turn) : std::nullopt, steer.detail);
          ImGui::PopID();
        }
      }
      ImGui::PopID();
    }
    if (follow_) ImGui::SetScrollHereY(1);
  }
  ImGui::EndChild();
}

void AgentWindows::subagents(const RunState& run, const Config& config, std::int64_t now_ms,
                            std::string& selected) {
  const SubagentsView view = running_subagents(run, now_ms);
  const SubagentCounts& counts = view.counts;
  small_text(ivory_shade,
             std::to_string(counts.active) + " active, " + std::to_string(counts.done) + " done, " +
                 std::to_string(counts.failed) + " failed, " + std::to_string(counts.cancelled) +
                 " cancelled, " + std::to_string(counts.skipped) + " skipped",
             true);
  if (view.active.empty()) small_text(ivory_shade, view.empty_text, true);
  for (const SubagentRow& row : view.active) {
    draw_subagent(run, *row.agent, provider_identity(config, row.agent->provider), row.elapsed_ms, now_ms, selected);
  }
}
}
