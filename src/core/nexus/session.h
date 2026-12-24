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
};

struct RunInfo {
  std::string id, prompt, workspace;       // prompt: first line
  std::int64_t started_ms = 0;
  RunStatus status = RunStatus::idle;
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
  bool steer(std::string_view text, std::string& id, std::string& error);
  bool select_workspace(std::string_view path, std::string& error);
  const std::string& workspace() const;
  const std::string& workspace_error() const;
  const std::vector<AccountTelemetry>& account_telemetry() const;
  bool can_continue() const;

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
