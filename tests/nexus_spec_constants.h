// Expected values that docs/design/chat-markdown-chrome.md marks [V] (to be verified against the
// installed CLI) or repeats in more than one test. Change a value here when a builder verifies a
// different one; no test spells these out anywhere else.
#pragma once

namespace nexus_test {

// Section 5, defaults table.
inline constexpr const char* kClaudeModel = "claude-opus-5-6";
inline constexpr const char* kClaudeEffort = "medium";
inline constexpr int kClaudeAutoCompact = 300000;

inline constexpr const char* kCodexModel = "gpt-6.2-sol";   // [V] confirm with model/list
inline constexpr const char* kCodexEffort = "medium";       // [V]
inline constexpr int kCodexAutoCompact = 300000;

inline constexpr const char* kGeminiModel = "gemini-helium";
inline constexpr const char* kGeminiEffort = "medium";

inline constexpr const char* kDeepSeekModel = "deepseek-flash";  // [V] exact Flash V4.1 id
inline constexpr const char* kDeepSeekEffort = "max";            // [V]
inline constexpr int kDeepSeekAutoCompact = 1000000;             // fixed

// Section 5, environment variables and the Codex setting.
inline constexpr const char* kAutoCompactWindowVar = "CLAUDE_CODE_AUTO_COMPACT_WINDOW";
inline constexpr const char* kMaxContextTokensVar = "CLAUDE_CODE_MAX_CONTEXT_TOKENS";
inline constexpr const char* kCodexCompactConfig = "model_auto_compact_token_limit";

// Section 6.3, Claude host arguments.
inline constexpr const char* kInputFormatFlag = "--input-format";
inline constexpr const char* kInputFormatValue = "stream-json";
inline constexpr const char* kPermissionPromptsFlag = "--permission-prompts";
inline constexpr const char* kPermissionPromptsHost = "host";
inline constexpr const char* kPermissionPromptToolFlag = "--permission-prompt-tool";
inline constexpr const char* kPermissionPromptToolValue = "stdio";
inline constexpr const char* kPermissionModeFlag = "--permission-mode";
inline constexpr const char* kPermissionModeHost = "manual";
inline constexpr const char* kPermissionPromptsNone = "none";

// Section 1.3, the CLI's unknown-session message prefix (Claude).
inline constexpr const char* kClaudeUnknownSession = "No conversation found";
// Section 1.3, the Codex App Server reply naming a missing thread.
inline constexpr const char* kCodexUnknownThread = "no rollout found for thread id";

// Section 6, exact notices and reasons.
inline constexpr const char* kRefusedPrefix = "Refused without asking: ";
inline constexpr const char* kEarlierTimedOut = "No one answered an earlier request in this turn";
inline constexpr const char* kClaudeCannotAsk =
    "This Claude version cannot ask for permission. Requests beyond the task's rights are refused.";
inline constexpr const char* kCodexCannotAsk =
    "This Codex connection cannot ask for permission. Requests beyond the sandbox are refused.";
inline constexpr const char* kCommandsNotLimited =
    "Commands are not limited to the task's folders";
inline constexpr const char* kFreshSessionNotice =
    "The provider no longer has this session. The earlier messages were sent as text.";
inline constexpr const char* kEarlierUnavailable = "Earlier messages are not available";

// Section 1.2, continuation reasons and submit errors.
inline constexpr const char* kCannotContinue = "This conversation cannot be continued";
inline constexpr const char* kFolderMissingPrefix = "The folder of this chat does not exist: ";
inline constexpr const char* kSessionNotSaved =
    "The provider session was not saved. The earlier messages are sent as text.";
inline constexpr const char* kNoProvider = "No provider is available";
inline constexpr const char* kRunActive = "A run is active";
inline constexpr const char* kRunNotFound = "Run not found";

// Section 6.1, the task prompt sentence replacing the old one.
inline constexpr const char* kTaskPermissionRule =
    "A request for something you may not do goes to the user, who may be away. Ask only if you "
    "need it. A refusal is final: do not work around it, and say in your report what you could not do.";

// Environment switches the fakes read.
inline constexpr const char* kFakeRejectHostEnv = "NEXUS_FAKE_CLAUDE_REJECT_HOST";
inline constexpr const char* kFakeCodexMissingThreadEnv = "NEXUS_FAKE_CODEX_THREAD_MISSING";

}  // namespace nexus_test
