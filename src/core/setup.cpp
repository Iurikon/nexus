#include <nexus/setup.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>

#include <nexus/cli_runner.h>
#include <nexus/git.h>

namespace nexus {
namespace {

struct Cli {
  const char* name;
  const char* install_windows;
  const char* install_posix;
  const char* login;
  const char* url;
};

Cli cli_for(CliKind kind) {
  if (kind == CliKind::codex)
    return {"codex", "irm https://chatgpt.com/codex/install.ps1 | iex",
            "curl -fsSL https://chatgpt.com/codex/install.sh | sh", " login",
            "https://developers.openai.com/codex/cli"};
  if (kind == CliKind::antigravity)
    return {"agy", "irm https://antigravity.google/cli/install.ps1 | iex",
            "curl -fsSL https://antigravity.google/cli/install.sh | bash", " login",
            "https://antigravity.google/docs"};
  return {"claude", "irm https://claude.ai/install.ps1 | iex",
          "curl -fsSL https://claude.ai/install.sh | bash", " auth login",
          "https://code.claude.com/docs/en/setup"};
}

std::string quoted_program(const std::filesystem::path& exe, SetupSystem system) {
  const auto path = path_to_utf8(exe);
  if (system == SetupSystem::windows) {
    std::string text = "& \"";
    for (char c : path) {
      if (c == '`' || c == '$' || c == '"') text += '`';
      text += c;
    }
    return text + '"';
  }
  constexpr auto plain = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 /._-";
  if (path.find_first_not_of(plain) == path.npos) return '"' + path + '"';
  std::string text = "'";
  for (char c : path) {
    if (c == '\'') text += "'\\''";
    else text += c;
  }
  return text + '\'';
}

SetupStep key_step(const std::string& name, SetupSystem system) {
  SetupStep step;
  step.text = "Replace paste-your-key-here with your API key. The Nexus never saves the key.";
  if (system == SetupSystem::linux) {
    step.text += " Add this line to ~/.config/environment.d/nexus.conf and sign out of the desktop and in again.";
    step.command = name + "=paste-your-key-here";
  } else {
    const bool mac = system == SetupSystem::macos;
    if (mac) step.text += " This lasts until the next restart.";
    step.command = (mac ? "launchctl setenv " : "setx ") + name + " \"paste-your-key-here\"";
  }
  return step;
}

SetupState state_for(ProviderProblem problem, SignIn login) {
  switch (problem) {
    case ProviderProblem::off: return SetupState::off;
    case ProviderProblem::settings: return SetupState::problem;
    case ProviderProblem::program_missing: return SetupState::not_installed;
    case ProviderProblem::key_missing: return SetupState::no_key;
    case ProviderProblem::none: break;
  }
  if (login == SignIn::no) return SetupState::signed_out;
  if (login == SignIn::checking) return SetupState::checking;
  return SetupState::ready;
}

}  // namespace

SetupSystem this_system() {
#ifdef _WIN32
  return SetupSystem::windows;
#elif defined(__APPLE__)
  return SetupSystem::macos;
#else
  return SetupSystem::linux;
#endif
}

std::vector<std::string> sign_in_arguments(const ProviderConfig& provider) {
  if (!provider.api_key_env.empty()) return {};
  if (provider.kind == CliKind::codex) return {"login", "status"};
  if (provider.kind == CliKind::antigravity) return {"login", "--status"};
  return {"auth", "status"};
}

SignIn read_sign_in(const ProcessExit& result) {
  if (result.reason != ProcessExit::Reason::exited) return SignIn::unknown;
  if (result.code == 0) return SignIn::yes;
  if (result.code == 1) return SignIn::no;
  return SignIn::unknown;
}

SetupItem provider_setup(const ProviderConfig& provider, const ProviderStatus& status, SignIn login,
                         bool on_path, SetupSystem system) {
  const bool key = !provider.api_key_env.empty();
  const Cli cli = cli_for(key ? CliKind::claude : provider.kind);
  SetupItem item;
  item.id = provider.id;
  item.label = provider.label;
  item.state = state_for(status.problem, login);
  if (provider.id == "deepseek") item.url = "https://platform.deepseek.com/api_keys";
  else if (!key) item.url = cli.url;

  item.detail = status.reason;
  switch (item.state) {
    case SetupState::ready:
      item.detail = login == SignIn::unknown ? "Found. Could not check the sign-in." : "Ready";
      break;
    case SetupState::checking: item.detail.clear(); break;
    case SetupState::off: item.detail = "Turned off"; break;
    case SetupState::problem:
      item.steps.push_back({"Open Settings and correct this provider.", {}});
      break;
    case SetupState::no_key: item.steps.push_back(key_step(provider.api_key_env, system)); break;
    case SetupState::not_installed: {
      const bool windows = system == SetupSystem::windows;
      std::string text = "Install the Claude CLI.";
      if (!key && provider.kind == CliKind::codex) text = "Install the Codex CLI.";
      if (!key && provider.kind == CliKind::antigravity) text = "Install the Antigravity CLI for Gemini.";
      if (windows && provider.kind != CliKind::antigravity)
        text += " The Nexus starts only .exe files and cannot find a copy installed with npm.";
      item.steps.push_back({text, windows ? cli.install_windows : cli.install_posix});
      if (key) item.steps.push_back(key_step(provider.api_key_env, system));
      else item.steps.push_back({"Open a new terminal and sign in.", std::string(cli.name) + cli.login});
      break;
    }
    case SetupState::signed_out:
      item.detail = "Installed, but not signed in";
      item.steps.push_back({"Sign in to your account.",
                            (on_path ? cli.name : quoted_program(status.exe, system)) + cli.login});
      break;
  }
  return item;
}

SetupItem git_setup(bool found, SetupSystem system) {
  SetupItem item;
  item.id = "git";
  item.label = "Git";
  item.url = "https://git-scm.com/downloads";
  item.state = found ? SetupState::ready : SetupState::not_installed;
  item.detail = found ? "Ready" : "Optional. Needed for the Source Control panel.";
  if (!found) {
    if (system == SetupSystem::windows)
      item.steps.push_back({"Install Git.", "winget install --id Git.Git -e"});
    else if (system == SetupSystem::macos)
      item.steps.push_back({"Install the command line tools.", "xcode-select --install"});
    else item.steps.push_back({"Install Git with your distribution's package manager.", {}});
  }
  return item;
}

std::string setup_lead(const std::vector<SetupItem>& items, const std::vector<ProviderConfig>& providers,
                       std::string_view wanted) {
  const SetupItem *first = nullptr, *own_login = nullptr;
  for (const auto& item : items) {
    if (item.state != SetupState::ready) continue;
    if (item.id == wanted) return item.id;
    if (!first) first = &item;
    const auto row = std::ranges::find(providers, item.id, &ProviderConfig::id);
    if (!own_login && row != providers.end() && row->api_key_env.empty()) own_login = &item;
  }
  return own_login ? own_login->id : first ? first->id : std::string(wanted);
}

// A cancelled job keeps its own mailbox until its workers have returned. Starting another
// never waits for a slow disk or for the previous processes to stop.
struct SetupCheck::Job {
  std::mutex mutex;
  std::vector<std::pair<std::size_t, SetupItem>> results;
  std::atomic<bool> done = false;
  std::jthread worker;                       // destroyed first, while the mailbox still exists

  void publish(std::size_t index, SetupItem item) {
    std::lock_guard lock(mutex);
    results.emplace_back(index, std::move(item));
  }

  void check(const Config& config, const HostEnv& host, std::stop_token stop) {
    namespace fs = std::filesystem;
    auto statuses = discover_providers(config, host);
    if (stop.stop_requested()) return;
    publish(statuses.size(), git_setup(!find_git(host.vars, {}).empty(), this_system()));
    std::error_code error;
    const auto cwd = fs::is_directory(host.home, error) ? host.home : fs::current_path(error);
    std::atomic<std::size_t> next = 0;
    const auto probe = [&] {
      while (!stop.stop_requested()) {
        const auto i = next++;
        if (i >= statuses.size()) break;
        const auto& provider = config.providers[i];
        auto& status = statuses[i];
        SignIn login = SignIn::yes;
        bool on_path = true;
        ProcessSpec spec;
        spec.args = sign_in_arguments(provider);
        if (status.available && !spec.args.empty()) {
          if (status.exe.is_relative()) {
            std::error_code ec;
            auto path = fs::absolute(status.exe, ec);
            if (!ec) status.exe = std::move(path);
          }
          spec.exe = status.exe;
          spec.cwd = cwd;
          spec.env = child_environment(config, provider.id, host);
          spec.total_timeout = std::chrono::seconds(20);
          // The output may include an email. Discard it as it arrives.
          spec.on_bytes = [](std::string_view) {};
          login = read_sign_in(run_process(spec, stop, {}));
          if (login == SignIn::no)
            on_path = program_on_path(host, cli_for(provider.kind).name, spec.exe);
        }
        publish(i, provider_setup(provider, status, login, on_path, this_system()));
      }
    };
    std::vector<std::jthread> workers;
    for (std::size_t i = 1; i < std::min<std::size_t>(4, statuses.size()); ++i)
      workers.emplace_back(probe);
    probe();
  }
};

SetupCheck::SetupCheck() = default;
SetupCheck::~SetupCheck() = default;

void SetupCheck::start(const Config& config, const HostEnv& host) {
  if (current_) {
    current_->worker.request_stop();
    cancelled_.push_back(std::move(current_));
  }
  providers_.clear();
  for (const auto& provider : config.providers)
    providers_.push_back(provider_setup(provider, {}, SignIn::checking, true, this_system()));
  git_ = git_setup(true, this_system());
  git_.state = SetupState::checking;
  git_.detail.clear();
  current_ = std::make_unique<Job>();
  current_->worker = std::jthread([job = current_.get(), config, host](std::stop_token stop) {
    job->check(config, host.reload ? host.reload() : host, stop);
    job->done = true;
  });
}

bool SetupCheck::running() const {
  return current_ != nullptr;
}

void SetupCheck::poll() {
  std::erase_if(cancelled_, [](const auto& job) { return job->done.load(); });
  if (!current_) return;
  const bool finished = current_->done.load();
  {
    std::lock_guard lock(current_->mutex);
    for (auto& [index, item] : current_->results)
      (index == providers_.size() ? git_ : providers_[index]) = std::move(item);
    current_->results.clear();
  }
  if (finished) current_.reset();
}

}  // namespace nexus
