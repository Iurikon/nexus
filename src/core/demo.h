// The run that demo mode plays. Not part of the interface of the core.
#pragma once
#include <vector>

#include <nexus/turn.h>

namespace nexus {

extern const char* const kDemoPrompt;
extern const char* const kDemoWorkspace;

// Plays the same run for every prompt. The times are those of "Demo mode" in section 4 of
// docs/design/nexus.md: agents talk at the end of their turns, so the length of a turn
// decides when a message is seen.
std::vector<ScriptStep> demo_script(const TurnRequest&);

}  // namespace nexus
