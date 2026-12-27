#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <nexus/events.h>
#include <nexus/provider_usage.h>

namespace nexus {

struct TurnRequest {
  std::string agent;                       // "lead" or task id
  TurnPurpose purpose = TurnPurpose::work;
  std::string provider;
  std::string prompt;
  std::string schema;
  std::string session;                     // empty: new session
  Access access = Access::read;
  std::filesystem::path workspace;
  bool live_lead = false;
  std::vector<std::string> paths;
  std::vector<WorkspaceFolder> folders;
};

enum class TurnOutcome { ok, failed, cancelled, timed_out, unavailable, limited };
enum class TurnEventKind {
  session, text, tool_started, tool_finished, usage, notice, finished,
  steer_accepted, steer_retry, steer_uncertain, text_delta, tokens, approval_opened, approval_closed, model
};
enum class ApprovalDecision { approve_once, deny };
enum class SteerOffer { submitted, unsupported, not_ready };

struct TurnEvent {
  std::uint64_t turn = 0;
  TurnEventKind kind = TurnEventKind::text;
  std::string text;                        // finished: the reason, unless ok
  std::string ref;                         // session id or tool call id
  bool error = false;
  Usage usage;
  TurnOutcome outcome = TurnOutcome::ok;   // finished only
  std::string result;                      // finished and ok: the final answer
  TokenSnapshot tokens;
  std::optional<UserPrompt> prompt;
  ModelInfo model;
  bool session_lost = false;
};

// Used from one thread. start and cancel return at once and do not throw.
// After start(id), poll gives that turn's events in order, and exactly one
// `finished`, which is the last. cancel of an unknown or ended turn does nothing.
class TurnRunner {
 public:
  virtual ~TurnRunner() = default;
  virtual void start(std::uint64_t id, const TurnRequest&) = 0;
  virtual void cancel(std::uint64_t id) = 0;
  virtual std::vector<TurnEvent> poll() = 0;
  virtual bool respond_to_approval(std::uint64_t turn, std::string_view handle, ApprovalDecision);
  virtual SteerOffer steer(std::uint64_t turn, std::string_view id, std::string_view text);
  virtual void refresh_account(std::string_view provider);
  virtual void refresh_account_now(std::string_view provider) { refresh_account(provider); }
  virtual std::vector<AccountTelemetry> poll_account();
};

struct ScriptStep { int delay_ms = 0; TurnEvent event; };   // delay after the previous step

// Plays the steps the script returns for each request. Sets `turn` itself.
// A script without `finished` never ends until cancelled. After cancel, the rest is
// skipped and the next poll gives `finished` with outcome cancelled.
class ScriptedRunner final : public TurnRunner {
 public:
  using Script = std::function<std::vector<ScriptStep>(const TurnRequest&)>;
  ScriptedRunner(Script, std::function<std::int64_t()> now_ms);
  ~ScriptedRunner() override;
  void start(std::uint64_t id, const TurnRequest&) override;
  void cancel(std::uint64_t id) override;
  std::vector<TurnEvent> poll() override;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
