#pragma once
#include <memory>
#include <nexus/config.h>
#include <nexus/process.h>

namespace nexus {

enum class SignIn { unknown, checking, yes, no };
enum class SetupState { ready, checking, not_installed, signed_out, no_key, off, problem };
enum class SetupSystem { windows, macos, linux };
SetupSystem this_system();

struct SetupStep {
  std::string text;
  std::string command;                     // to copy; empty: none
};
struct SetupItem {
  std::string id, label;
  SetupState state = SetupState::checking;
  std::string detail;
  std::vector<SetupStep> steps;
  std::string url;
};

std::vector<std::string> sign_in_arguments(const ProviderConfig&);
SignIn read_sign_in(const ProcessExit&);
SetupItem provider_setup(const ProviderConfig&, const ProviderStatus&, SignIn, bool on_path, SetupSystem);
SetupItem git_setup(bool found, SetupSystem);
std::string setup_lead(const std::vector<SetupItem>&, const std::vector<ProviderConfig>&,
                       std::string_view wanted);

// One owner. Only poll publishes the results of a check.
class SetupCheck {
 public:
  SetupCheck();
  ~SetupCheck();                           // cancels and waits for all the children
  void start(const Config&, const HostEnv&);
  void poll();
  bool running() const;
  const std::vector<SetupItem>& providers() const { return providers_; }
  const SetupItem& git() const { return git_; }

 private:
  struct Job;
  std::vector<std::unique_ptr<Job>> cancelled_;
  std::unique_ptr<Job> current_;
  std::vector<SetupItem> providers_;
  SetupItem git_;
};
}
