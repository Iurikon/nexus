#pragma once
#include <map>
#include <memory>
#include <optional>
#include <nexus/config.h>
#include <nexus/process.h>
#include <nexus/turn.h>

namespace nexus {

struct Secret { std::string value; std::string source; };    // "process", "user", "machine"
std::optional<Secret> find_secret(const HostEnv&, std::string_view name);
std::string redact(std::string text, const std::vector<std::string>& secrets);

std::vector<ProviderStatus> discover_providers(const Config&, const HostEnv&);
std::map<std::string, std::string> child_environment(const Config&, std::string_view provider,
                                                     const HostEnv&);
std::vector<std::string> cli_arguments(const Config&, const TurnRequest&,
                                       const std::filesystem::path& schema_file);

std::vector<UsageWindow> parse_claude_windows(std::string_view line, std::int64_t now_ms);
std::vector<UsageWindow> parse_codex_windows(std::string_view line, std::int64_t now_ms);
std::optional<AccountTelemetry> parse_deepseek_balance(std::string_view body, std::int64_t now_ms);

struct HttpReply { int status = 0; std::string body; };
using AccountHttpGet = std::function<HttpReply(std::string_view url, std::string_view bearer,
                                               std::stop_token)>;

// Turns stdout lines into events. `turn` is left 0.
class StreamParser {
 public:
  explicit StreamParser(CliKind);
  ~StreamParser();
  std::vector<TurnEvent> feed(std::string_view line);   // unknown or broken: nothing
  TurnEvent finish(const ProcessExit&);                 // call once, last
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

class CliTurnRunner final : public TurnRunner {
 public:
  CliTurnRunner(Config, HostEnv, AccountHttpGet http = {});
  ~CliTurnRunner() override;               // ends all children, then returns
  void start(std::uint64_t id, const TurnRequest&) override;
  void cancel(std::uint64_t id) override;
  std::vector<TurnEvent> poll() override;
  SteerOffer steer(std::uint64_t turn, std::string_view id, std::string_view text) override;
  void refresh_account(std::string_view provider) override;
  std::vector<AccountTelemetry> poll_account() override;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
