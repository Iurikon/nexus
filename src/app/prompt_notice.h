#pragma once
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>

#include <nexus/events.h>

// When the floating notice shows a user prompt, and which one. No ImGui.
// See docs/design/chat-markdown-chrome.md, section 6.5.
namespace nexus::app {

inline constexpr std::int64_t kPromptArmMs = 500;

struct PromptNoticeState {
  std::string shown;                        // id of the prompt on the card, empty if none
  bool minimized = false;
  std::int64_t armed_at_ms = 0;             // the answer buttons work from this time on
  std::set<std::string> seen;               // prompts already known in this run
};

enum class PromptNoticeMode { hidden, strip, card };

struct PromptNoticeView {
  PromptNoticeMode mode = PromptNoticeMode::hidden;
  std::string id;                           // the prompt to show, empty when hidden
  std::size_t waiting = 0;                  // number of actionable prompts
  bool armed = false;
};

bool prompt_actionable(const UserPrompt&, std::int64_t now_ms);
PromptNoticeView prompt_notice(PromptNoticeState&, const RunState&, bool busy, bool stopping,
                               std::int64_t now_ms);   // once per frame
void minimize_notice(PromptNoticeState&);
void restore_notice(PromptNoticeState&, std::int64_t now_ms);
// After a switch to this office: a click meant for something else must not answer.
void rearm_notice(PromptNoticeState&, std::int64_t now_ms);   // stays minimized if it was

}  // namespace nexus::app
