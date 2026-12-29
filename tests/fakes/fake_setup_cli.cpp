// Stands in for claude, codex and agy in tests/test_setup.cpp. No network, no real provider.
//
// Recognizes sign-in status arguments:
//   claude: auth status       -> $NEXUS_FAKE_SETUP_CLAUDE (or $NEXUS_FAKE_SETUP_MODE)
//   codex:  login status      -> $NEXUS_FAKE_SETUP_CODEX  (or $NEXUS_FAKE_SETUP_MODE)
//   agy:    login --status    -> $NEXUS_FAKE_SETUP_AGY    (or $NEXUS_FAKE_SETUP_MODE)
//
// Modes:
//   "yes"                 print email text on stdout/stderr, exit 0
//   "no"                  print email text on stdout/stderr, exit 1
//   "odd"                 print email text on stdout/stderr, exit 2
//   "exit:<N>"            print email text on stdout/stderr, exit N
//   "hang"                print email text, sleep kMaxLifeMs, exit 0
//   "hang:<MS>"           print email text, sleep min(MS, kMaxLifeMs), exit 0
//   "delay:<MS>:<CODE>"   sleep min(MS, kMaxLifeMs), print email text, exit CODE
//
// When $NEXUS_FAKE_SETUP_LOG is set, atomically writes <dir>/<pid>.json before sleeping/exiting:
//   {"pid":..., "cwd":..., "args":[...], "mode":...}
#include "fake_util.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

unsigned long parse_ms(std::string_view text) {
  if (text.empty()) return fake::kMaxLifeMs;
  try {
    return std::min(std::stoul(std::string(text)), fake::kMaxLifeMs);
  } catch (...) {
    return fake::kMaxLifeMs;
  }
}

int parse_code(std::string_view text, int fallback) {
  if (text.empty()) return fallback;
  try {
    return std::stoi(std::string(text));
  } catch (...) {
    return fallback;
  }
}

std::string mode_for(const std::vector<std::string>& args) {
  std::string specific;
  if (args.size() == 2 && args[0] == "auth" && args[1] == "status") {
    specific = fake::env("NEXUS_FAKE_SETUP_CLAUDE");
  } else if (args.size() == 2 && args[0] == "login" && args[1] == "status") {
    specific = fake::env("NEXUS_FAKE_SETUP_CODEX");
  } else if (args.size() == 2 && args[0] == "login" && args[1] == "--status") {
    specific = fake::env("NEXUS_FAKE_SETUP_AGY");
  } else {
    return "bad-args";
  }
  if (!specific.empty()) return specific;
  const std::string fallback = fake::env("NEXUS_FAKE_SETUP_MODE");
  return fallback.empty() ? "yes" : fallback;
}

void print_account(const std::string& email) {
  fake::out("Logged in as " + email + "\n");
  fake::err("account: " + email + "\n");
}

}  // namespace

int main(int argc, char** argv) {
  fake::binary_streams();
  const auto args = fake::arguments(argc, argv);
  const std::string mode = mode_for(args);
  std::string email = fake::env("NEXUS_FAKE_SETUP_EMAIL");
  if (email.empty()) email = "user@example.invalid";

  if (const std::string dir = fake::env("NEXUS_FAKE_SETUP_LOG"); !dir.empty()) {
    const nlohmann::json entry{
        {"pid", fake::pid()},
        {"cwd", fake::current_directory()},
        {"args", args},
        {"mode", mode},
    };
    fake::write_atomic_file(dir + "/" + std::to_string(fake::pid()) + ".json", entry.dump());
  }

  if (mode == "bad-args") {
    fake::err("unexpected sign-in arguments\n");
    return 97;
  }
  if (mode == "yes") {
    print_account(email);
    return 0;
  }
  if (mode == "no") {
    print_account(email);
    return 1;
  }
  if (mode == "odd") {
    print_account(email);
    return 2;
  }
  if (mode.starts_with("exit:")) {
    print_account(email);
    return parse_code(std::string_view(mode).substr(5), 2);
  }
  if (mode == "hang") {
    print_account(email);
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode.starts_with("hang:")) {
    print_account(email);
    fake::sleep_ms(parse_ms(std::string_view(mode).substr(5)));
    return 0;
  }
  if (mode.starts_with("delay:")) {
    const std::string_view rest = std::string_view(mode).substr(6);
    const std::size_t sep = rest.find(':');
    const unsigned long ms = parse_ms(rest.substr(0, sep));
    const int code = sep == std::string_view::npos ? 0 : parse_code(rest.substr(sep + 1), 0);
    fake::sleep_ms(ms);
    print_account(email);
    return code;
  }
  fake::err("unknown fake setup mode: " + mode + "\n");
  return 98;
}
