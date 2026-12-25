#pragma once
#include <memory>
#include <nexus/turn.h>
#include <nexus/config.h>
#include <nexus/events.h>

namespace nexus {

struct SessionOptions {
  bool demo = false;
  HostEnv host;                            // unused in demo mode
  std::function<std::int64_t()> now_ms;    // empty: system clock
  std::function<std::unique_ptr<TurnRunner>(const Config&, const HostEnv&)> make_runner;
};

struct SubmitRequest {
  std::string prompt;
  std::string workspace;                   // UTF-8 path of an existing folder
  std::string lead;                        // provider id; empty: from the config
  bool continue_conversation = false;
  bool fresh_session = false;
};

struct RunInfo {
  std::string id, prompt, workspace;       // prompt: first line
  std::int64_t started_ms = 0;
  RunStatus status = RunStatus::idle;
  std::string latest_prompt;
  int runs = 1;
};

enum class ContinueMode { none, resume, replay };
struct Continuation {
  ContinueMode mode = ContinueMode::none;
  std::string title, workspace, provider, reason;
};

// The app's only way into the core. One thread.
class Session {
 public:
  explicit Session(SessionOptions);
  ~Session();                              // no child is alive when it returns
  void update();                           // once per frame
  const RunState& run() const;             // the live run or the opened one
  bool busy() const;
  bool submit(const SubmitRequest&, std::string& error);
  void cancel();
  bool respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                         std::string& error);
  bool steer(std::string_view text, std::string& id, std::string& error);
  bool select_workspace(std::string_view path, std::string& error);
  const std::string& workspace() const;
  const std::string& workspace_error() const;
  const std::vector<AccountTelemetry>& account_telemetry() const;
  Continuation continuation() const;
  bool can_continue() const;
  bool new_chat(std::string& error);
  const std::vector<std::shared_ptr<const RunState>>& earlier_runs() const;
  const std::string& target_workspace() const;

  const Config& config() const;
  const std::string& config_error() const;
  bool save_config(const Config&, std::string& error);
  const std::vector<ProviderStatus>& providers() const;
  void refresh_providers();

  std::vector<RunInfo> history() const;    // newest first
  bool open_run(const std::string& id, std::string& error);
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
