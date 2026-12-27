#include <app/prompt_notice.h>

namespace nexus::app {

bool prompt_actionable(const UserPrompt& prompt, std::int64_t now_ms) {
  return prompt.state == PromptState::pending && (prompt.deadline_ms == 0 || prompt.deadline_ms > now_ms);
}

PromptNoticeView prompt_notice(PromptNoticeState& state, const RunState& run, bool busy, bool stopping,
                               std::int64_t now_ms) {
  if (!busy || !run.live || run.viewing_history) {
    state = {};
    return {};
  }
  if (stopping) return {};

  PromptNoticeView view;
  bool unseen = false;
  for (const UserPrompt& prompt : run.prompts) {
    if (!prompt_actionable(prompt, now_ms)) continue;
    if (view.waiting++ == 0) view.id = prompt.id;
    if (state.seen.insert(prompt.id).second) unseen = true;
  }
  if (view.waiting == 0) {
    state.shown.clear();
    state.minimized = false;
    return view;
  }
  if (unseen && state.minimized) restore_notice(state, now_ms);
  if (state.shown != view.id) {
    // A double click on one request must not approve the next.
    state.shown = view.id;
    state.armed_at_ms = now_ms + kPromptArmMs;
  }
  view.mode = state.minimized ? PromptNoticeMode::strip : PromptNoticeMode::card;
  view.armed = !state.minimized && now_ms >= state.armed_at_ms;
  return view;
}

void minimize_notice(PromptNoticeState& state) { state.minimized = true; }

void restore_notice(PromptNoticeState& state, std::int64_t now_ms) {
  state.minimized = false;
  state.armed_at_ms = now_ms + kPromptArmMs;
}

void rearm_notice(PromptNoticeState& state, std::int64_t now_ms) {
  state.armed_at_ms = now_ms + kPromptArmMs;
}

}  // namespace nexus::app
