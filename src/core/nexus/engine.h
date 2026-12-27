#pragma once
#include <memory>
#include <nexus/config.h>
#include <nexus/turn.h>

namespace nexus {

struct RunRequest {
  std::string prompt;
  std::filesystem::path workspace;
  std::string lead_provider;
  std::string lead_session;                // empty: a new conversation
  std::string parent, context, resume_note;
  std::map<std::string, ModelInfo> models;
  std::string replay_notice;
  std::vector<WorkspaceFolder> folders;
  std::string workspace_file;              // only for the run_started event
};

struct EngineDeps {
  TurnRunner* runner = nullptr;            // outlives the engine
  std::function<std::int64_t()> now_ms;
  std::function<std::string(std::string_view role)> role_text;   // may be empty
  std::function<std::string(std::string_view)> redact;
};

// One run at a time, used from one thread. Never blocks.
class Engine {
 public:
  explicit Engine(EngineDeps);
  ~Engine();                               // cancels; does not wait
  bool start(const RunRequest&, const std::vector<ProviderStatus>&, const Limits&,
             std::string& error);
  void cancel();
  bool respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                         std::string& error);
  bool steer(std::string_view text, std::string& id, std::string& error);
  std::vector<Event> pump();               // call often; new events, oldest first
  bool active() const;                     // false once run_finished was returned
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
