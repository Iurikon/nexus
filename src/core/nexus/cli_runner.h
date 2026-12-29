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
bool program_on_path(const HostEnv&, std::string_view name, const std::filesystem::path& exe);
std::map<std::string, std::string> child_environment(const Config&, std::string_view provider,
                                                     const HostEnv&);
enum class PermissionChannel { host, refuse };
std::vector<std::string> cli_arguments(const Config&, const TurnRequest&,
                                       const std::filesystem::path& schema_file,
                                       PermissionChannel = PermissionChannel::host);

enum class AccountMeter { none, claude_limits, codex_limits, antigravity_limits, deepseek_balance };
AccountMeter account_meter(const ProviderConfig&);
bool reads_usage(AccountMeter);   // Nexus can ask for it at any time, without a turn

struct AccountReply {
  std::vector<UsageWindow> windows;
  bool complete = false;
  std::string problem;
};
AccountReply parse_codex_account(std::string_view line, std::int64_t now_ms);
// The output of `agy usage --json`.
AccountReply parse_antigravity_account(std::string_view output, std::int64_t now_ms);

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

struct NativeApprovalOperation {
  PromptKind kind;
  std::string text, cwd;
  std::vector<std::string> paths;
};

enum class PermissionVerdict { allow, ask, deny };
struct PermissionCheck {
  PermissionVerdict verdict = PermissionVerdict::deny;
  std::string reason;
  NativeApprovalOperation operation{};
};
// `tool` and `input_json` as the provider's CLI names them: "Bash" for Claude,
// "run_command" for Antigravity.
PermissionCheck check_permission(const Config&, const TurnRequest&, std::string_view tool,
                                 std::string_view input_json,
                                 const std::vector<std::string>& secrets);

// A null operation asks whether this Codex turn can open a card. Specific operations
// are checked again before sending. The user decides whether the approved command
// may run beyond the sandbox, including beyond the task's folders.
using NativeApprovalPolicy = std::function<bool(const TurnRequest&, const NativeApprovalOperation*)>;

class CliTurnRunner final : public TurnRunner {
 public:
  CliTurnRunner(Config, HostEnv, AccountHttpGet http = {}, NativeApprovalPolicy approval = {});
  ~CliTurnRunner() override;               // ends all children, then returns
  void start(std::uint64_t id, const TurnRequest&) override;
  void cancel(std::uint64_t id) override;
  std::vector<TurnEvent> poll() override;
  bool respond_to_approval(std::uint64_t turn, std::string_view handle, ApprovalDecision) override;
  SteerOffer steer(std::uint64_t turn, std::string_view id, std::string_view text) override;
  void refresh_account(std::string_view provider) override;
  void refresh_account_now(std::string_view provider) override;
  std::vector<AccountTelemetry> poll_account() override;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
