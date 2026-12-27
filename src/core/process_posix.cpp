#include <nexus/process.h>

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <utility>

#include "process_output.h"
#include "process_tree_posix.h"
#include "spawn_posix.h"

namespace nexus {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr std::size_t kPipeBytes = 64 * 1024;

// Pipes of a child, and our ends of them.
struct Pipes {
  Fd child_in, child_out, child_err;
  Fd in, out, err;

  bool open() {
    return make_pipe(child_in, in) && make_pipe(out, child_out) && make_pipe(err, child_err) &&
           do_not_block(in.get()) && do_not_block(out.get()) && do_not_block(err.get());
  }
  void close_child_ends() {
    child_in.reset();
    child_out.reset();
    child_err.reset();
  }
};

// What there is to read, or nothing. Closes the pipe at its end.
std::string_view read_some(Fd& pipe, std::vector<char>& buffer) {
  if (!pipe) return {};
  const auto count = read(pipe.get(), buffer.data(), buffer.size());
  if (count > 0) return {buffer.data(), static_cast<std::size_t>(count)};
  if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) pipe.reset();
  return {};
}

// The bytes that were written. Closes the pipe if nobody reads it any more.
std::size_t write_some(Fd& pipe, std::string_view bytes) {
  const auto count = write(pipe.get(), bytes.data(), std::min(bytes.size(), kPipeBytes));
  if (count >= 0) return static_cast<std::size_t>(count);
  if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) pipe.reset();
  return 0;
}

milliseconds wait_time(Clock::time_point until) {
  return std::clamp(std::chrono::ceil<milliseconds>(until - Clock::now()), milliseconds(0),
                    milliseconds(60'000));
}

std::vector<std::string> environment_list(const std::map<std::string, std::string>& env) {
  std::vector<std::string> out;
  for (const auto& [name, value] : env) {
    // A zero would end the entry early, and `=` the name.
    if (name.empty() || name.find('\0') != name.npos || name.find('=') != name.npos ||
        value.find('\0') != value.npos) continue;
    out.push_back(name + '=' + value);
  }
  return out;
}

}  // namespace

// One thread serves everything: it waits for stop, the end of the process and the three
// pipes together, so no pipe can fill up while another one is waited for.
struct ProcessInput::Impl {
  const Wake ready;
  std::mutex mutex;
  std::deque<std::string> queue;
  std::size_t queued = 0;
  bool closed = false;
  bool used = false;

  void end() {
    const std::lock_guard lock(mutex);
    closed = true;
    queue.clear();
    queued = 0;
  }
};

ProcessInput::ProcessInput() : impl_(std::make_unique<Impl>()) {}
ProcessInput::~ProcessInput() = default;

bool ProcessInput::write(std::string_view bytes) {
  const std::lock_guard lock(impl_->mutex);
  if (!impl_->ready || impl_->closed || bytes.size() > (1u << 20) - impl_->queued) return false;
  if (!bytes.empty()) {
    impl_->queue.emplace_back(bytes);
    impl_->queued += bytes.size();
    impl_->ready.wake();
  }
  return true;
}

void ProcessInput::close() {
  const std::lock_guard lock(impl_->mutex);
  impl_->closed = true;
  if (impl_->ready) impl_->ready.wake();
}

ProcessExit ProcessInput::run(const ProcessSpec& spec, std::stop_token stop,
                              const std::function<void(std::string_view)>& on_line, Impl* input) {
  using Reason = ProcessExit::Reason;
  ProcessExit result;
  if (input) {
    const std::lock_guard lock(input->mutex);
    if (!input->ready || input->used)
      return {Reason::start_failed, 0, "Process input is unavailable", {}};
    input->used = true;
  }
  struct EndInput {
    Impl* input;
    ~EndInput() { if (input) input->end(); }
  } end_input{input};
  if (stop.stop_requested()) {
    result.reason = Reason::cancelled;
    return result;
  }
  const auto start_failed = [&](std::string reason) {
    result.reason = Reason::start_failed;
    result.error = std::move(reason);
    return result;
  };
  const Wake stopped;
  Pipes pipes;
  if (!stopped || !pipes.open()) return start_failed(system_error_text(errno));
  const std::stop_callback on_stop(stop, [&] { stopped.wake(); });

  ChildStart start;
  start.exe = spec.exe;
  start.args = spec.args;
  start.cwd = spec.cwd;
  start.env = environment_list(spec.env);
  start.in = pipes.child_in.get();
  start.out = pipes.child_out.get();
  start.err = pipes.child_err.get();
  const pid_t child = start_process(start, result.error);
  if (child < 0) {
    result.reason = Reason::start_failed;
    return result;
  }
  pipes.close_child_ends();
  std::optional<ProcessTree> tree;
  try {
    tree.emplace(child);
  } catch (const std::exception& error) {
    return start_failed(error.what());
  }
  const auto started = Clock::now();

  std::vector<char> buffer(kPipeBytes);
  LineSplitter lines(on_line);
  StderrTail tail;
  std::string incoming;
  std::size_t written = 0;
  std::size_t input_written = 0;
  auto last_output = started;
  auto next_look = started + kLookTime;
  std::optional<Clock::time_point> drain_until;   // set when the process has exited
  const auto deadline = [](Clock::time_point from, milliseconds limit) {
    return limit.count() > 0 ? from + limit : Clock::time_point::max();
  };
  auto total_until = deadline(started, spec.total_timeout);
  std::optional<Clock::time_point> paused;

  for (;;) {
    bool more_to_write = false;
    if (pipes.in) {
      if (drain_until || stop.stop_requested()) {
        pipes.in.reset();
      } else if (written < spec.stdin_text.size()) {
        written += write_some(pipes.in, std::string_view(spec.stdin_text).substr(written));
        // Then once more, for the queue or to close the pipe.
        more_to_write = true;
      } else if (input) {
        if (input_written == incoming.size()) {
          input->ready.clear();
          const std::lock_guard lock(input->mutex);
          incoming.clear();
          input_written = 0;
          if (!input->queue.empty()) {
            incoming = std::move(input->queue.front());
            input->queue.pop_front();
          } else if (input->closed) {
            pipes.in.reset();
          }
        }
        if (!incoming.empty()) {
          const std::size_t count = write_some(pipes.in, std::string_view(incoming).substr(input_written));
          input_written += count;
          const std::lock_guard lock(input->mutex);
          input->queued -= count;
          more_to_write = true;
        }
      } else {
        pipes.in.reset();
      }
    }
    if (input && !pipes.in) input->end();
    if (const auto bytes = read_some(pipes.out, buffer); !bytes.empty()) {
      last_output = Clock::now();
      if (spec.on_bytes) spec.on_bytes(bytes);
      else lines.add(bytes);
    }
    if (const auto bytes = read_some(pipes.err, buffer); !bytes.empty()) {
      last_output = Clock::now();
      tail.add(bytes);
    }

    if (stop.stop_requested()) {
      result.reason = Reason::cancelled;
      break;
    }
    auto now = Clock::now();
    auto until = Clock::time_point::max();
    if (!drain_until && tree->exited()) {
      tree->look();   // while the child still tells who belongs to it
      drain_until = now + kDrainTime;
    }
    if (now >= next_look) {
      tree->look();
      now = Clock::now();
      next_look = now + kLookTime;
    }
    if (drain_until) {
      until = *drain_until;
      if (now >= until || (!pipes.out && !pipes.err)) break;
    } else {
      const bool waiting = spec.waiting && spec.waiting();
      if (waiting || paused) {
        const auto began = paused.value_or(now);
        if (spec.total_timeout.count() > 0) total_until += now - began;
        last_output = now;
      }
      paused = waiting ? std::optional(now) : std::nullopt;
      const auto idle_until = deadline(last_output, spec.idle_timeout);
      until = std::min(total_until, idle_until);
      if (!waiting && now >= until) {
        result.reason = now >= total_until ? Reason::total_timeout : Reason::idle_timeout;
        break;
      }
      if (spec.waiting) {
        const auto next_check = now + milliseconds(50);
        until = waiting ? next_check : std::min(until, next_check);
      }
    }

    // A pipe that is asked for nothing is left out: poll reports its end again and again.
    pollfd events[6];
    std::size_t count = 0;
    const auto watch = [&](int fd, short what) { events[count++] = {fd, what, 0}; };
    watch(stopped.fd(), POLLIN);
    if (!drain_until) watch(tree->exit_fd(), POLLIN);
    if (pipes.in && more_to_write) watch(pipes.in.get(), POLLOUT);
    else if (pipes.in && input) watch(input->ready.fd(), POLLIN);
    if (pipes.out) watch(pipes.out.get(), POLLIN);
    if (pipes.err) watch(pipes.err.get(), POLLIN);
    wait_for({events, count}, wait_time(std::min(until, next_look)));
  }

  const int code = tree->end();
  if (result.reason == Reason::exited) {
    result.code = code;
    if (!spec.on_bytes) lines.finish();
  }
  result.stderr_tail = std::move(tail).finish();
  return result;
}

}  // namespace nexus
