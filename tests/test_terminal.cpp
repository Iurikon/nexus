// Interactive terminal headless seams: ConPTY lifecycle with a fake console and the VT screen.
// Spec: docs/design/nexus-live-workspace.md, tools.
#include "platform_support.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>

#include <app/terminal.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace nexus::app;

namespace {

std::string utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

struct Pumped {
  TerminalPhase phase = TerminalPhase::stopped;
  std::string output, error;
  std::optional<int> exit_code;
};

bool pump_until(Terminal& terminal, const std::function<bool(const Pumped&)>& reached,
                Pumped& state, std::chrono::milliseconds limit = 12s) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    const TerminalUpdate update = terminal.poll();
    state.phase = update.phase;
    state.output += update.output;
    if (!update.error.empty()) state.error = update.error;
    if (update.exit_code) state.exit_code = update.exit_code;
    if (reached(state)) return true;
    std::this_thread::sleep_for(5ms);
  }
  return reached(state);
}

bool stopped_after_poll(Terminal& terminal, Pumped& state, std::chrono::milliseconds limit = 8s) {
  return pump_until(
      terminal,
      [](const Pumped& p) {
        return p.phase == TerminalPhase::exited || p.phase == TerminalPhase::failed ||
               p.phase == TerminalPhase::stopped;
      },
      state, limit);
}

struct Scratch {
  fs::path root, a, b;

  Scratch() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-terminal-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++count));
    a = root / "A";
    b = root / "B";
    fs::create_directories(a);
    fs::create_directories(b);
  }
  ~Scratch() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
};

TerminalSpec spec_for(const fs::path& cwd, std::vector<std::string> args = {}) {
  TerminalSpec spec;
  spec.cwd = cwd;
  spec.exe = nexus_test::fake_program("fake_console");
  spec.args = std::move(args);
  return spec;
}

}  // namespace

TEST_CASE("Terminal: a fake console receives Unicode input, reports cwd and size, and stops") {
  Scratch scratch;
  const fs::path a = fs::canonical(scratch.a);
  const fs::path b = fs::canonical(scratch.b);
  Terminal terminal;
  REQUIRE(terminal.start(spec_for(a), {80, 24}));
  CHECK(terminal.write("\xC4\x8D\r"));
  Pumped state;
  REQUIRE(pump_until(terminal, [&](const Pumped& p) {
    return p.output.find("cwd=" + utf8(a) + ":\xC4\x8D") != std::string::npos;
  }, state));

  // Writes and reads continue across draws.
  CHECK(terminal.write("second\r"));
  REQUIRE(pump_until(terminal, [&](const Pumped& p) {
    return p.output.find("cwd=" + utf8(a) + ":second") != std::string::npos;
  }, state));

  terminal.resize({100, 30});
  CHECK(terminal.write("size\r"));
  REQUIRE(pump_until(terminal, [&](const Pumped& p) {
    return p.output.find("size 100x30") != std::string::npos;
  }, state));

  Terminal other;
  REQUIRE(other.start(spec_for(b), {80, 24}));
  CHECK(other.write("x\r"));
  Pumped other_state;
  REQUIRE(pump_until(other, [&](const Pumped& p) {
    return p.output.find("cwd=" + utf8(b) + ":x") != std::string::npos;
  }, other_state));

  terminal.stop();
  other.stop();
  CHECK(stopped_after_poll(terminal, state));
  CHECK(stopped_after_poll(other, other_state));
}

TEST_CASE("Terminal: explicit stop ends a shell that has a descendant holding stdout") {
  Scratch scratch;
  Terminal terminal;
  REQUIRE(terminal.start(spec_for(fs::canonical(scratch.a), {"tree"}), {80, 24}));
  Pumped state;
  REQUIRE(pump_until(terminal, [&](const Pumped& p) {
    return p.output.find("grandchild ") != std::string::npos;
  }, state));
  std::size_t at = state.output.find("grandchild ");
  at += std::string("grandchild ").size();
  std::size_t end = at;
  while (end < state.output.size() && state.output[end] >= '0' && state.output[end] <= '9') ++end;
  REQUIRE(end > at);
  const unsigned long pid = std::stoul(state.output.substr(at, end - at));
  REQUIRE(nexus_test::process_alive(pid));
  terminal.stop();
  CHECK(stopped_after_poll(terminal, state));
  const bool gone = nexus_test::wait_process_gone(pid, 3s);
  if (!gone) nexus_test::kill_process(pid);
  CHECK(gone);
}

TEST_CASE("C15 Terminal: user_shell runs echo hi and exits with code 3") {
  Scratch scratch;
  const TerminalSpec shell = user_shell(fs::canonical(scratch.a));
  REQUIRE_FALSE(shell.exe.empty());
  CHECK(fs::exists(shell.exe));
  Terminal terminal;
  REQUIRE(terminal.start(shell, {80, 24}));
  Pumped state;
#ifdef _WIN32
  std::size_t prompt_pos = 0;
  // Wait for PowerShell's prompt; dismiss any ExecutionPolicy publisher prompt on AllSigned hosts.
  pump_until(
      terminal,
      [&](const Pumped& p) {
        const auto ask = p.output.find("(default is \"D\"):", prompt_pos);
        if (ask != std::string::npos) {
          prompt_pos = ask + 17;
          terminal.write("D\r");
        }
        return p.output.find("PS ") != std::string::npos;
      },
      state, 10s);
#endif
  // Assemble the marker in the shell so input echo alone cannot satisfy the assertion.
#ifdef _WIN32
  CHECK(terminal.write("echo (\"h\" + \"i\" + \"_c15\"); exit 3\r"));
#else
  CHECK(terminal.write("echo h''i''_c15; exit 3\r"));
#endif
  const bool exited = pump_until(
      terminal, [](const Pumped& p) { return p.phase == TerminalPhase::exited; }, state, 12s);
  INFO("phase=" << static_cast<int>(state.phase) << " output=" << state.output);
  REQUIRE(exited);
  CHECK(state.output.find("hi_c15") != std::string::npos);
  CHECK(state.exit_code == 3);
}

TEST_CASE("Terminal: a program that cannot start reports Could not start terminal") {
  Scratch scratch;
  TerminalSpec spec;
  spec.cwd = scratch.a;
  spec.exe = scratch.root / nexus_test::program_filename("missing-console");
  Terminal terminal;
  const bool started = terminal.start(spec, {80, 24});
  Pumped state;
  pump_until(terminal,
             [](const Pumped& p) { return p.phase == TerminalPhase::failed || !p.error.empty(); },
             state, 3s);
  CHECK_FALSE(started);
  CHECK(state.phase == TerminalPhase::failed);
  CHECK(state.error == "Could not start terminal");
}

TEST_CASE("TerminalScreen: wrapping overwrite, erase, alternate screen and unsafe OSC") {
  TerminalScreen screen({80, 24});
  screen.feed("abc\r");
  screen.feed("Z");
  screen.feed("\xC4");
  screen.feed("\x8D");
  CHECK(screen.line(0) == "Z\xC4\x8D" "c");

  screen.feed("\x1b[2K");
  CHECK(screen.line(0).empty());

  TerminalScreen alternate({80, 24});
  alternate.feed("main");
  alternate.feed("\x1b[?1049h");
  alternate.feed("alt");
  CHECK(alternate.line(0) == "alt");
  alternate.feed("\x1b[?1049l");
  CHECK(alternate.line(0) == "main");

  TerminalScreen osc({80, 24});
  osc.feed("A");
  osc.feed("\x1b]52;c;SGVsbG8=\x07");  // clipboard write
  osc.feed("B");
  osc.feed("\x1b]0;Evil title\x07");   // window title
  CHECK(osc.line(0) == "AB");
  CHECK(osc.line(0).find("Evil") == std::string::npos);

  TerminalScreen resized({80, 24});
  resized.feed("hello");
  resized.resize({100, 30});
  CHECK(resized.line(0) == "hello");
  CHECK(resized.line(29).empty());
}
