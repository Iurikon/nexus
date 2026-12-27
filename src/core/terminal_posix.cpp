#include <nexus/terminal.h>

#include <fcntl.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

#include "platform.h"
#include "process_tree_posix.h"
#include "spawn_posix.h"

namespace nexus::app {
namespace {

constexpr std::size_t output_limit = 1024 * 1024;
constexpr std::size_t input_limit = 1024 * 1024;

winsize console_size(TerminalSize size) {
  size = TerminalScreen::bounded_size(size);
  winsize out{};
  out.ws_col = static_cast<unsigned short>(size.cols);
  out.ws_row = static_cast<unsigned short>(size.rows);
  return out;
}

bool open_terminal(Fd& master, Fd& slave, TerminalSize size) {
  {
    const std::lock_guard lock(start_mutex());   // also because ptsname has one buffer for all
    master = Fd(posix_openpt(O_RDWR | O_NOCTTY));
    if (!master || !close_on_exec(master.get()) || grantpt(master.get()) != 0 ||
        unlockpt(master.get()) != 0) return false;
    const char* const name = ptsname(master.get());
    if (!name) return false;
    slave = Fd(open(name, O_RDWR | O_NOCTTY | O_CLOEXEC));
  }
  if (!slave || !do_not_block(master.get())) return false;
#ifdef IUTF8
  termios mode{};
  if (tcgetattr(slave.get(), &mode) == 0) {
    mode.c_iflag |= IUTF8;   // so that backspace erases whole characters
    tcsetattr(slave.get(), TCSANOW, &mode);
  }
#endif
  const winsize cells = console_size(size);
  return ioctl(master.get(), TIOCSWINSZ, &cells) == 0;
}

std::vector<std::string> terminal_environment() {
  auto env = own_environment();
  std::erase_if(env, [](const std::string& entry) {
    // The size is the one of the terminal, not of a shell that started Nexus.
    return entry.starts_with("TERM=") || entry.starts_with("COLUMNS=") || entry.starts_with("LINES=");
  });
  env.push_back("TERM=xterm-256color");
  return env;
}

}  // namespace

TerminalSpec user_shell(const std::filesystem::path& workspace) {
  TerminalSpec spec;
  spec.cwd = workspace;
  if (const char* const shell = getenv("SHELL")) spec.exe = shell;
  if (!spec.exe.is_absolute() || !is_program(spec.exe)) spec.exe = "/bin/bash";
  if (!is_program(spec.exe)) spec.exe = "/bin/sh";
#ifdef __APPLE__
  spec.args = {"-l"};   // programs of the desktop get no PATH of the user
#endif
  return spec;
}

struct Terminal::State {
  std::mutex mutex;
  const Wake changed;
  // The slave stays open here: else output that was not read yet can be lost when the shell ends.
  Fd master, slave;
  std::optional<ProcessTree> tree;
  std::thread worker;
  std::string pending;
  struct Command {
    std::string bytes;
    std::optional<winsize> size;
  };
  std::deque<Command> commands;
  std::size_t queued = 0;
  bool stopping = false;
  TerminalUpdate update{TerminalPhase::stopped, {}, {}, {}};

  ~State() {
    stop();
    if (worker.joinable()) worker.join();
  }

  void stop() {
    {
      const std::lock_guard lock(mutex);
      stopping = true;
    }
    changed.wake();
  }

  bool room() {
    const std::lock_guard lock(mutex);
    return pending.size() < output_limit;
  }

  // False: there is nothing more now.
  bool read_output() {
    char bytes[8192];
    const auto count = ::read(master.get(), bytes, sizeof bytes);
    if (count < 0 && errno == EINTR) return true;
    if (count <= 0) return false;
    const std::lock_guard lock(mutex);
    pending.append(bytes, std::min<std::size_t>(static_cast<std::size_t>(count),
                                                output_limit - std::min(output_limit, pending.size())));
    return true;
  }

  void run() {
    using Clock = std::chrono::steady_clock;
    Command command;
    std::size_t offset = 0;
    auto next_look = Clock::now() + kLookTime;
    for (;;) {
      changed.clear();
      {
        const std::lock_guard lock(mutex);
        if (stopping) break;
        if (offset == command.bytes.size()) {
          offset = 0;
          command = {};
          if (!commands.empty()) {
            command = std::move(commands.front());
            commands.pop_front();
            queued -= command.bytes.size();
          }
        }
      }
      if (command.size) {
        ioctl(master.get(), TIOCSWINSZ, &*command.size);
        command = {};
        continue;
      }
      if (offset < command.bytes.size()) {
        const auto count = ::write(master.get(), command.bytes.data() + offset, command.bytes.size() - offset);
        if (count > 0) offset += static_cast<std::size_t>(count);
        else if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
          offset = command.bytes.size();
        if (offset == command.bytes.size()) continue;
      }
      if (tree->exited()) break;
      const auto now = Clock::now();
      if (now >= next_look) {
        tree->look();
        next_look = Clock::now() + kLookTime;
      }
      const bool reads = room();
      const auto wanted = static_cast<short>((reads ? POLLIN : 0) |
                                             (offset < command.bytes.size() ? POLLOUT : 0));
      pollfd events[] = {{changed.fd(), POLLIN, 0}, {tree->exit_fd(), POLLIN, 0},
                         {wanted ? master.get() : -1, wanted, 0}};
      wait_for(events, std::max(std::chrono::milliseconds(0),
                                std::chrono::ceil<std::chrono::milliseconds>(next_look - Clock::now())));
      if (reads) read_output();
    }
    stop();
    // macOS lets a process end only after its output was read.
    const auto drain = [this] {
      for (int i = 0; i < 256 && read_output(); ++i) {}
    };
    const int code = tree->end(drain);
    drain();
    const std::lock_guard lock(mutex);
    update.phase = TerminalPhase::exited;
    update.exit_code = code;
  }
};

Terminal::Terminal() : state_(std::make_unique<State>()) {}
Terminal::~Terminal() = default;

bool Terminal::start(const TerminalSpec& spec, TerminalSize size) {
  state_.reset();
  state_ = std::make_unique<State>();
  auto& state = *state_;
  state.update.phase = TerminalPhase::starting;
  const auto fail = [&] {
    state.stop();
    state.tree.reset();
    state.update.phase = TerminalPhase::failed;
    state.update.error = "Could not start terminal";
    return false;
  };
  if (!state.changed || !spec.exe.is_absolute() || !spec.cwd.is_absolute()) return fail();
  if (!open_terminal(state.master, state.slave, size)) return fail();

  ChildStart start;
  start.exe = spec.exe;
  start.args = spec.args;
  start.cwd = spec.cwd;
  start.env = terminal_environment();
  start.in = start.out = start.err = state.slave.get();
  start.terminal = true;
  std::string ignored;
  const pid_t child = start_process(start, ignored);
  if (child < 0) return fail();
  try {
    state.tree.emplace(child);
    state.update.phase = TerminalPhase::running;
    state.worker = std::thread([&state] { state.run(); });
  } catch (const std::exception&) {
    return fail();
  }
  return true;
}

bool Terminal::write(std::string_view bytes) {
  auto& state = *state_;
  const std::lock_guard lock(state.mutex);
  if (state.stopping || state.update.phase != TerminalPhase::running ||
      bytes.size() > input_limit - state.queued) return false;
  if (bytes.empty()) return true;
  if (state.commands.empty() || state.commands.back().size) state.commands.push_back({});
  state.commands.back().bytes.append(bytes);
  state.queued += bytes.size();
  state.changed.wake();
  return true;
}

void Terminal::resize(TerminalSize size) {
  auto& state = *state_;
  const std::lock_guard lock(state.mutex);
  if (state.stopping || state.update.phase != TerminalPhase::running) return;
  if (state.commands.empty() || !state.commands.back().size) state.commands.push_back({});
  state.commands.back().size = console_size(size);
  state.changed.wake();
}

TerminalUpdate Terminal::poll() {
  auto& state = *state_;
  const std::lock_guard lock(state.mutex);
  auto update = state.update;
  const bool was_full = state.pending.size() >= output_limit;
  update.output.swap(state.pending);
  if (was_full) state.changed.wake();
  return update;
}

void Terminal::stop() { state_->stop(); }

}  // namespace nexus::app
