#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <nexus/terminal.h>
#include <nexus/process.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace nexus::app {
namespace {

struct CloseHandleOnExit {
  void operator()(void* handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

bool pipe(Handle& read, Handle& write) {
  HANDLE r{}, w{};
  if (!CreatePipe(&r, &w, nullptr, 0)) return false;
  read.reset(r);
  write.reset(w);
  return true;
}

COORD console_size(TerminalSize size) {
  size = TerminalScreen::bounded_size(size);
  return {static_cast<SHORT>(size.cols), static_cast<SHORT>(size.rows)};
}

constexpr std::size_t output_limit = 1024 * 1024;
constexpr std::size_t input_limit = 1024 * 1024;

std::filesystem::path powershell() {
  std::wstring directory(32768, L'\0');
  auto length = GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
  if (!length || length >= directory.size()) return {};
  directory.resize(length);
  return std::filesystem::path(directory) / L"WindowsPowerShell\\v1.0\\powershell.exe";
}

std::filesystem::path shell_directory(const std::filesystem::path& workspace) {
  const auto& path = workspace.native();
  if (path.size() < MAX_PATH) {
    if (path.starts_with(L"\\\\?\\UNC\\")) return L"\\\\" + path.substr(8);
    if (path.starts_with(L"\\\\?\\")) return path.substr(4);
  }
  return workspace;
}

}  // namespace

TerminalSpec user_shell(const std::filesystem::path& workspace) {
  return {shell_directory(workspace), powershell(), {"-NoLogo", "-NoProfile"}};
}

struct Terminal::State {
  std::mutex mutex;
  std::condition_variable changed;
  Handle stop_event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  Handle input, output, job, process;
  HPCON console{};
  std::thread reader, writer, lifecycle;
  std::string pending;
  struct Command {
    std::string bytes;
    std::optional<COORD> size;
  };
  std::deque<Command> commands;
  std::size_t queued = 0;
  bool stopping = false;
  TerminalUpdate update{TerminalPhase::stopped, {}, {}, {}};

  ~State() {
    stop();
    if (lifecycle.joinable()) lifecycle.join();
  }

  void stop() {
    {
      std::lock_guard lock(mutex);
      stopping = true;
    }
    if (stop_event) SetEvent(stop_event.get());
    changed.notify_all();
  }

  void read_output() {
    std::array<char, 8192> bytes;
    DWORD count = 0;
    while (ReadFile(output.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count,
                    nullptr) && count) {
      std::unique_lock lock(mutex);
      changed.wait(lock, [&] { return stopping || pending.size() + count <= output_limit; });
      const auto retained = std::min<std::size_t>(count, output_limit - pending.size());
      pending.append(bytes.data(), retained);
    }
    output.reset();
  }

  void write_input() {
    for (;;) {
      Command command;
      {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return stopping || !commands.empty(); });
        if (stopping) break;
        command = std::move(commands.front());
        commands.pop_front();
        queued -= command.bytes.size();
      }
      if (command.size) {
        ResizePseudoConsole(console, *command.size);
        continue;
      }
      std::size_t offset = 0;
      while (offset != command.bytes.size()) {
        DWORD count = 0;
        if (!WriteFile(input.get(), command.bytes.data() + offset,
                       static_cast<DWORD>(command.bytes.size() - offset), &count,
                       nullptr) || !count) return;
        offset += count;
      }
    }
  }

  void reap() {
    const HANDLE handles[] = {stop_event.get(), process.get()};
    WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    stop();
    TerminateJobObject(job.get(), 1);
    WaitForSingleObject(process.get(), INFINITE);

    // Keep draining while the PTY closes. Cancel synchronous writes until the
    // input worker exits, including a write that raced the cancellation.
    while (WaitForSingleObject(writer.native_handle(), 0) == WAIT_TIMEOUT) {
      CancelSynchronousIo(writer.native_handle());
      WaitForSingleObject(writer.native_handle(), 10);
    }
    writer.join();
    input.reset();
    ClosePseudoConsole(console);
    reader.join();

    DWORD code = 1;
    GetExitCodeProcess(process.get(), &code);
    std::lock_guard lock(mutex);
    update.phase = TerminalPhase::exited;
    update.exit_code = static_cast<int>(code);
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
    if (state.console) {
      if (!state.reader.joinable()) state.output.reset();
      state.input.reset();
      ClosePseudoConsole(state.console);
      if (state.reader.joinable()) state.reader.join();
    }
    state.update.phase = TerminalPhase::failed;
    state.update.error = "Could not start terminal";
    return false;
  };
  if (!state.stop_event || !spec.exe.is_absolute() || !spec.cwd.is_absolute()) return fail();

  state.job.reset(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!state.job || !SetInformationJobObject(state.job.get(), JobObjectExtendedLimitInformation,
                                              &limits, sizeof limits)) return fail();

  Handle console_input, console_output;
  if (!pipe(console_input, state.input) || !pipe(state.output, console_output) ||
      FAILED(CreatePseudoConsole(console_size(size), console_input.get(), console_output.get(),
                                 0, &state.console))) return fail();
  console_input.reset();
  console_output.reset();
  state.reader = std::thread([&state] { state.read_output(); });

  SIZE_T storage_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &storage_size);
  std::vector<std::byte> storage(storage_size);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &storage_size)) return fail();
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  // Explicit null handles let ConPTY supply all three streams even when
  // Nexus itself was launched with redirected standard handles.
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.lpAttributeList = attributes;
  PROCESS_INFORMATION info{};
  auto command = nexus::quote_arguments(spec.exe, spec.args);
  // A console launcher can pass its ignore-Ctrl+C flag to Nexus. Clear
  // that inherited process flag before it reaches the interactive shell.
  SetConsoleCtrlHandler(nullptr, FALSE);
  const bool created =
      UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                state.console, sizeof(HPCON), nullptr, nullptr) &&
      CreateProcessW(spec.exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                     EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, nullptr,
                     spec.cwd.c_str(), &startup.StartupInfo, &info);
  DeleteProcThreadAttributeList(attributes);
  if (!created) return fail();
  state.process.reset(info.hProcess);
  Handle thread(info.hThread);
  if (!AssignProcessToJobObject(state.job.get(), state.process.get()) ||
      ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
    TerminateProcess(state.process.get(), 1);
    WaitForSingleObject(state.process.get(), INFINITE);
    return fail();
  }
  state.update.phase = TerminalPhase::running;
  state.writer = std::thread([&state] { state.write_input(); });
  state.lifecycle = std::thread([&state] { state.reap(); });
  return true;
}

bool Terminal::write(std::string_view bytes) {
  auto& state = *state_;
  std::lock_guard lock(state.mutex);
  if (state.stopping || state.update.phase != TerminalPhase::running ||
      bytes.size() > input_limit - state.queued) return false;
  if (bytes.empty()) return true;
  if (state.commands.empty() || state.commands.back().size) state.commands.push_back({});
  state.commands.back().bytes.append(bytes);
  state.queued += bytes.size();
  state.changed.notify_all();
  return true;
}

void Terminal::resize(TerminalSize size) {
  auto& state = *state_;
  std::lock_guard lock(state.mutex);
  if (state.stopping || state.update.phase != TerminalPhase::running) return;
  if (state.commands.empty() || !state.commands.back().size) state.commands.push_back({});
  state.commands.back().size = console_size(size);
  state.changed.notify_all();
}

TerminalUpdate Terminal::poll() {
  auto& state = *state_;
  std::lock_guard lock(state.mutex);
  auto update = state.update;
  update.output.swap(state.pending);
  state.changed.notify_all();
  return update;
}

void Terminal::stop() { state_->stop(); }

}  // namespace nexus::app
