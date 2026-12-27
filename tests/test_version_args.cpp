// Release version CLI and app_version() contract tests (checks B11, B12).
// Spec: docs/design/releases-ports-scores.md sections 2.2 and 2.6.
#include "platform_support.h"

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <app/app_args.h>
#include <app/version.h>
#include <nexus/process.h>

namespace fs = std::filesystem;
using nexus::app::AppArgs;
using nexus::app::app_version;
using nexus::app::parse_args;

namespace {

// Reads NEXUS_VERSION independently from CMakeCache.txt (or CI's VERSION env var),
// defaulting to "0.0.0" for local builds.
std::string expected_version() {
  const fs::path fakes = fs::path(NEXUS_FAKES);
  const fs::path build_root = fakes.parent_path().parent_path();
  std::ifstream cache(build_root / "CMakeCache.txt");
  const std::string prefix = "NEXUS_VERSION:STRING=";
  for (std::string line; std::getline(cache, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.starts_with(prefix) && line.size() > prefix.size()) return line.substr(prefix.size());
  }
  const std::string ci_version = nexus_test::variable("VERSION");
  if (!ci_version.empty()) return ci_version;
  return "0.0.0";
}

}  // namespace

TEST_CASE("B11: --version sets AppArgs::version without error") {
  const AppArgs empty = parse_args({});
  CHECK_FALSE(empty.version);
  CHECK(empty.error.empty());

  const AppArgs args = parse_args({"--version"});
  CHECK(args.version);
  CHECK(args.error.empty());
}

TEST_CASE("B12: build reports configured version via app_version and nexus --version") {
  const std::string expected = expected_version();
  CHECK(std::string(app_version()) == expected);

  const fs::path exe = nexus_test::nexus_executable();
  const bool in_ci =
      !nexus_test::variable("CI").empty() || !nexus_test::variable("GITHUB_ACTIONS").empty();
  if (in_ci) {
    REQUIRE(fs::exists(exe));
  } else if (!fs::exists(exe)) {
    // Allow running this suite locally when only test targets were built.
    MESSAGE("nexus binary not built at " << exe.string() << "; skipping subprocess check");
    return;
  }

  std::string out;
  nexus::ProcessSpec spec;
  spec.exe = exe;
  spec.args = {"--version"};
  spec.cwd = exe.parent_path();
  nexus_test::add_base_env(spec.env);
  spec.total_timeout = std::chrono::seconds{10};
  const nexus::ProcessExit exit = nexus::run_process(spec, {}, [&](std::string_view line) {
    if (!out.empty()) out.push_back('\n');
    out.append(line);
  });
  CHECK(exit.reason == nexus::ProcessExit::Reason::exited);
  CHECK(exit.code == 0);
  CHECK(out == "nexus " + expected);
}
