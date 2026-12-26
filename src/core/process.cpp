#include <nexus/process.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <random>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "text_util.h"

namespace nexus {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr DWORD kPipeBytes = 64 * 1024;
constexpr std::size_t kMaxLine = 16 * 1024 * 1024;
constexpr std::size_t kStderrTail = 8 * 1024;
constexpr std::size_t kMaxCommandLine = 32'767;   // of Windows, the final zero included
constexpr milliseconds kDrainTime{2000};
constexpr milliseconds kKillTime{5000};

class Handle {
 public:
  Handle() = default;
  explicit Handle(HANDLE h) : handle_(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
  Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Handle& operator=(Handle&& other) noexcept {
    if (this != &other) {
      reset();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  ~Handle() { reset(); }
  void reset() {
    if (handle_) CloseHandle(handle_);
    handle_ = nullptr;
  }
  HANDLE get() const { return handle_; }
  explicit operator bool() const { return handle_ != nullptr; }

 private:
  HANDLE handle_ = nullptr;
};

std::string windows_error(DWORD code) {
  wchar_t* text = nullptr;
  const DWORD size = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  const std::string out(trim(utf8_from_wide(std::wstring_view(text ? text : L"", size))));
  LocalFree(text);
  return out.empty() ? "Windows error " + std::to_string(code) : out;
}

std::string with_valid_utf8(std::string text) {
  if (text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                          static_cast<int>(text.size()), nullptr, 0) > 0) {
    return text;
  }
  return utf8_from_wide(wide_from_utf8(text));
}

// ---- Pipes ---------------------------------------------------------------------------

// Our end of one pipe. It works without blocking, which only named pipes can do.
class PipeEnd {
 public:
  ~PipeEnd() { close(); }
  PipeEnd() = default;
  PipeEnd(const PipeEnd&) = delete;
  PipeEnd& operator=(const PipeEnd&) = delete;

  // Opens the pipe and gives the child's end, or a null handle.
  Handle open(bool child_reads) {
    static std::atomic<std::uint64_t> next{0};
    static const std::uint64_t secret = (std::uint64_t{std::random_device{}()} << 32) |
                                        std::random_device{}();
    const std::wstring name = L"\\\\.\\pipe\\nexus-" + std::to_wstring(GetCurrentProcessId()) +
                              L"-" + std::to_wstring(secret) + L"-" + std::to_wstring(++next);
    event_ = Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    pipe_ = Handle(CreateNamedPipeW(
        name.c_str(),
        (child_reads ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) | FILE_FLAG_OVERLAPPED |
            FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeBytes, kPipeBytes, 0,
        nullptr));
    if (!event_ || !pipe_) return {};
    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    return Handle(CreateFileW(name.c_str(),
                              child_reads ? GENERIC_READ | FILE_WRITE_ATTRIBUTES
                                          : GENERIC_WRITE | FILE_READ_ATTRIBUTES,
                              0, &inheritable, OPEN_EXISTING, 0, nullptr));
  }

  void close() {
    if (pending_) {
      // The system writes to our memory until the operation has really ended.
      CancelIoEx(pipe_.get(), &operation_);
      DWORD ignored = 0;
      GetOverlappedResult(pipe_.get(), &operation_, &ignored, TRUE);
      pending_ = false;
    }
    pipe_.reset();
  }

  bool is_open() const { return static_cast<bool>(pipe_); }
  bool pending() const { return pending_; }
  HANDLE event() const { return event_.get(); }

  void read(char* to, DWORD size) {
    prepare();
    begun(ReadFile(pipe_.get(), to, size, nullptr, &operation_));
  }
  void write(const char* from, DWORD size) {
    prepare();
    begun(WriteFile(pipe_.get(), from, size, nullptr, &operation_));
  }

  // The number of bytes if the operation has ended well. Closes the pipe if it failed,
  // which is how the end of the stream shows.
  std::optional<DWORD> take_result() {
    if (!pending_ || WaitForSingleObject(event_.get(), 0) != WAIT_OBJECT_0) return std::nullopt;
    pending_ = false;
    DWORD bytes = 0;
    if (GetOverlappedResult(pipe_.get(), &operation_, &bytes, FALSE)) return bytes;
    close();
    return std::nullopt;
  }

 private:
  void prepare() {
    operation_ = {};
    operation_.hEvent = event_.get();
  }
  void begun(BOOL done) {
    if (done || GetLastError() == ERROR_IO_PENDING) {
      pending_ = true;   // the event is set in both cases
    } else {
      close();
    }
  }

  Handle event_, pipe_;
  OVERLAPPED operation_{};
  bool pending_ = false;
};

// Cuts a stream of bytes into lines.
class LineSplitter {
 public:
  explicit LineSplitter(const std::function<void(std::string_view)>& on_line)
      : on_line_(on_line) {}

  void add(std::string_view bytes) {
    while (!bytes.empty()) {
      const std::size_t end = bytes.find('\n');
      append(bytes.substr(0, end));
      if (end == std::string_view::npos) return;
      finish();
      bytes.remove_prefix(end + 1);
    }
  }

  void finish() {
    std::string line = std::exchange(line_, {});
    if (std::exchange(dropping_, false)) return;
    if (line.ends_with('\r')) line.pop_back();
    if (line.empty() || line.size() > kMaxLine) return;
    if (on_line_) on_line_(with_valid_utf8(std::move(line)));
  }

 private:
  void append(std::string_view part) {
    // One more byte than allowed, as it can be the \r of the ending.
    if (!dropping_ && line_.size() + part.size() <= kMaxLine + 1) {
      line_ += part;
      return;
    }
    dropping_ = true;
    std::string().swap(line_);
  }

  const std::function<void(std::string_view)>& on_line_;
  std::string line_;
  bool dropping_ = false;
};

// ---- Starting ------------------------------------------------------------------------

std::wstring environment_block(const std::map<std::string, std::string>& env) {
  std::vector<std::pair<std::wstring, std::wstring>> vars;
  for (const auto& [name, value] : env) {
    // A zero would end the entry early and make the rest a variable of its own.
    if (name.empty() || name.find('\0') != std::string::npos ||
        value.find('\0') != std::string::npos) {
      continue;
    }
    vars.emplace_back(wide_from_utf8(name), wide_from_utf8(value));
  }
  std::sort(vars.begin(), vars.end(), [](const auto& a, const auto& b) {
    return CompareStringOrdinal(a.first.c_str(), static_cast<int>(a.first.size()),
                                b.first.c_str(), static_cast<int>(b.first.size()),
                                TRUE) == CSTR_LESS_THAN;
  });
  std::wstring block;
  for (const auto& [name, value] : vars) block += name + L'=' + value + L'\0';
  if (block.empty()) block += L'\0';
  block += L'\0';
  return block;
}

// The attribute list of a process start: which handles it inherits, and its job.
class StartAttributes {
 public:
  StartAttributes(std::vector<HANDLE> inherited, HANDLE job)
      : inherited_(std::move(inherited)), job_(job) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    memory_.resize(size);
    auto* const list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory_.data());
    if (!InitializeProcThreadAttributeList(list, 2, 0, &size)) return;
    list_ = list;
    good_ = UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      inherited_.data(), inherited_.size() * sizeof(HANDLE),
                                      nullptr, nullptr) &&
            UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_,
                                      sizeof job_, nullptr, nullptr);
  }
  ~StartAttributes() {
    if (list_) DeleteProcThreadAttributeList(list_);
  }
  StartAttributes(const StartAttributes&) = delete;
  StartAttributes& operator=(const StartAttributes&) = delete;

  bool good() const { return good_; }
  LPPROC_THREAD_ATTRIBUTE_LIST get() const { return list_; }

 private:
  std::vector<HANDLE> inherited_;
  HANDLE job_;
  std::vector<std::byte> memory_;
  LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
  bool good_ = false;
};

Handle create_job() {
  Handle job(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  // Without a breakaway flag, no descendant can leave the job.
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits,
                                       sizeof limits)) {
    return {};
  }
  return job;
}

struct Child {
  Handle job;            // closing it ends whatever is left
  Handle process;
  PipeEnd in, out, err;
};

// Lets one CreateProcessW run at a time. When calls overlap, Windows can hold some of
// them, or the start of their children, for exactly 5 s.
class StartTurn {
 public:
  // Waits for its turn, or until the event is set.
  explicit StartTurn(HANDLE stop_event) {
    const HANDLE events[] = {stop_event, mutex()};
    const DWORD result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    // Abandoned: a thread ended while it held the mutex. It is ours then too.
    mine_ = result == WAIT_OBJECT_0 + 1 || result == WAIT_ABANDONED_0 + 1;
  }
  ~StartTurn() {
    if (mine_) ReleaseMutex(mutex());
  }
  StartTurn(const StartTurn&) = delete;
  StartTurn& operator=(const StartTurn&) = delete;
  bool mine() const { return mine_; }

 private:
  static HANDLE mutex() {
    static const Handle handle(CreateMutexW(nullptr, FALSE, nullptr));
    return handle.get();
  }
  bool mine_ = false;
};

// "" or why it could not start. Without a process and a reason, it was stopped.
std::string start_child(const ProcessSpec& spec, HANDLE stop_event, Child& child) {
  // Windows runs .bat and .cmd files through cmd.exe, which reads the arguments by other
  // rules: text from a model could then become a command.
  if (!equal_ignoring_case(utf8_from_wide(spec.exe.extension().native()), ".exe")) {
    return "Only .exe files can be started";
  }
  for (const std::string& arg : spec.args) {
    if (arg.find('\0') != std::string::npos) return "An argument contains a zero character";
  }
  std::wstring command = quote_arguments(spec.exe, spec.args);
  if (command.size() >= kMaxCommandLine) return "Command line too long";
  std::wstring environment = environment_block(spec.env);

  child.job = create_job();
  if (!child.job) return windows_error(GetLastError());
  const Handle in = child.in.open(true);
  if (!in) return windows_error(GetLastError());
  const Handle out = child.out.open(false);
  if (!out) return windows_error(GetLastError());
  const Handle err = child.err.open(false);
  if (!err) return windows_error(GetLastError());

  const StartAttributes attributes({in.get(), out.get(), err.get()}, child.job.get());
  if (!attributes.good()) return windows_error(GetLastError());

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = in.get();
  startup.StartupInfo.hStdOutput = out.get();
  startup.StartupInfo.hStdError = err.get();
  startup.lpAttributeList = attributes.get();
  PROCESS_INFORMATION info{};
  DWORD code = ERROR_SUCCESS;
  {
    const StartTurn turn(stop_event);
    if (!turn.mine()) return {};
    if (!CreateProcessW(spec.exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                            EXTENDED_STARTUPINFO_PRESENT,
                        environment.data(), spec.cwd.empty() ? nullptr : spec.cwd.c_str(),
                        &startup.StartupInfo, &info)) {
      code = GetLastError();
    }
  }
  if (code != ERROR_SUCCESS) {
    return "Cannot start " + utf8_from_wide(spec.exe.native()) + ": " + windows_error(code);
  }
  CloseHandle(info.hThread);
  child.process = Handle(info.hProcess);
  return {};
}

// Ends the child and all its descendants, and waits until they are gone.
void end_job(const Child& child) {
  const auto limit = Clock::now() + kKillTime;
  for (;;) {
    TerminateJobObject(child.job.get(), 1);
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    const bool known = QueryInformationJobObject(
        child.job.get(), JobObjectBasicAccountingInformation, &info, sizeof info, nullptr);
    if (known && info.ActiveProcesses == 0) break;
    if (Clock::now() >= limit) return;
    Sleep(2);
  }
  WaitForSingleObject(child.process.get(), static_cast<DWORD>(kKillTime.count()));
}

DWORD wait_time(Clock::time_point until) {
  if (until == Clock::time_point::max()) return INFINITE;
  const auto left = std::chrono::ceil<milliseconds>(until - Clock::now()).count();
  return static_cast<DWORD>(std::clamp<long long>(left, 0, 60'000));
}

// The last bytes of stderr, without half a character at the front.
std::string finished_tail(std::string tail, bool cut) {
  std::size_t begin = 0;
  while (cut && begin < 3 && begin < tail.size() &&
         (static_cast<unsigned char>(tail[begin]) & 0xC0) == 0x80) {
    ++begin;
  }
  return with_valid_utf8(tail.substr(begin));
}

}  // namespace

std::wstring quote_arguments(const std::filesystem::path& exe,
                             const std::vector<std::string>& args) {
  // The program name follows simpler rules: quotes, and nothing is escaped.
  std::wstring line = L"\"" + exe.native() + L"\"";
  for (const std::string& arg : args) {
    const std::wstring text = wide_from_utf8(arg);
    line += L' ';
    if (!text.empty() && text.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
      line += text;
      continue;
    }
    // Backslashes are doubled only in front of a quote.
    line += L'"';
    std::size_t backslashes = 0;
    for (const wchar_t c : text) {
      if (c == L'"') line.append(backslashes + 1, L'\\');
      backslashes = c == L'\\' ? backslashes + 1 : 0;
      line += c;
    }
    line.append(backslashes, L'\\');
    line += L'"';
  }
  return line;
}

// One thread serves everything: it waits for stop, the end of the process and the three
// pipes together, so no pipe can fill up while another one is waited for.
struct ProcessInput::Impl {
  const Handle ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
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
    SetEvent(impl_->ready.get());
  }
  return true;
}

void ProcessInput::close() {
  const std::lock_guard lock(impl_->mutex);
  impl_->closed = true;
  if (impl_->ready) SetEvent(impl_->ready.get());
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
  const Handle stop_event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!stop_event) {
    result.reason = Reason::start_failed;
    result.error = windows_error(GetLastError());
    return result;
  }
  const std::stop_callback on_stop(stop, [&] { SetEvent(stop_event.get()); });

  // Before the child, because pending reads write into them until it is destroyed.
  std::vector<char> out_buffer(kPipeBytes), err_buffer(kPipeBytes);
  std::string incoming;
  Child child;
  result.error = start_child(spec, stop_event.get(), child);
  if (!child.process) {
    result.reason = result.error.empty() ? Reason::cancelled : Reason::start_failed;
    return result;
  }
  // The limits do not count the wait for other starts.
  const auto started = Clock::now();

  LineSplitter lines(on_line);
  std::string tail;
  bool tail_cut = false;
  std::size_t written = 0;
  std::size_t input_written = 0;
  auto last_output = started;
  std::optional<Clock::time_point> drain_until;   // set when the process has exited
  const auto deadline = [](Clock::time_point from, milliseconds limit) {
    return limit.count() > 0 ? from + limit : Clock::time_point::max();
  };
  auto total_until = deadline(started, spec.total_timeout);
  std::optional<Clock::time_point> paused;

  for (;;) {
    if (const auto bytes = child.in.take_result()) {
      if (incoming.empty()) {
        written += *bytes;
      } else {
        input_written += *bytes;
        const std::lock_guard lock(input->mutex);
        input->queued -= *bytes;
      }
    }
    if (child.in.is_open() && !child.in.pending()) {
      const std::size_t left = spec.stdin_text.size() - written;
      if (drain_until || stop.stop_requested()) {
        child.in.close();
      } else if (left != 0) {
        child.in.write(spec.stdin_text.data() + written,
                       static_cast<DWORD>(std::min<std::size_t>(left, kPipeBytes)));
      } else if (input) {
        if (input_written == incoming.size()) {
          const std::lock_guard lock(input->mutex);
          incoming.clear();
          input_written = 0;
          if (!input->queue.empty()) {
            incoming = std::move(input->queue.front());
            input->queue.pop_front();
          } else if (input->closed) {
            child.in.close();
          }
          ResetEvent(input->ready.get());
        }
        if (!incoming.empty())
          child.in.write(incoming.data() + input_written,
                         static_cast<DWORD>(std::min<std::size_t>(incoming.size() - input_written,
                                                                  kPipeBytes)));
      } else {
        child.in.close();
      }
    }
    if (input && !child.in.is_open()) input->end();
    if (const auto bytes = child.out.take_result()) {
      last_output = Clock::now();
      if (spec.on_bytes) spec.on_bytes({out_buffer.data(), *bytes});
      else lines.add({out_buffer.data(), *bytes});
    }
    if (child.out.is_open() && !child.out.pending()) child.out.read(out_buffer.data(), kPipeBytes);
    if (const auto bytes = child.err.take_result()) {
      last_output = Clock::now();
      tail.append(err_buffer.data(), *bytes);
      if (tail.size() > kStderrTail) {
        tail.erase(0, tail.size() - kStderrTail);
        tail_cut = true;
      }
    }
    if (child.err.is_open() && !child.err.pending()) child.err.read(err_buffer.data(), kPipeBytes);

    if (stop.stop_requested()) {
      result.reason = Reason::cancelled;
      break;
    }
    const auto now = Clock::now();
    auto until = Clock::time_point::max();
    if (!drain_until && WaitForSingleObject(child.process.get(), 0) == WAIT_OBJECT_0) {
      drain_until = now + kDrainTime;
    }
    if (drain_until) {
      until = *drain_until;
      if (now >= until || (!child.out.is_open() && !child.err.is_open())) break;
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

    HANDLE events[6];
    DWORD count = 0;
    events[count++] = stop_event.get();
    if (!drain_until) events[count++] = child.process.get();
    if (input && !drain_until && child.in.is_open() && !child.in.pending())
      events[count++] = input->ready.get();
    for (const PipeEnd* pipe : {&child.in, &child.out, &child.err}) {
      if (pipe->pending()) events[count++] = pipe->event();
    }
    WaitForMultipleObjects(count, events, FALSE, wait_time(until));
  }

  if (result.reason == Reason::exited) {
    DWORD code = 0;
    GetExitCodeProcess(child.process.get(), &code);
    result.code = static_cast<int>(code);
  }
  end_job(child);
  if (result.reason == Reason::exited && !spec.on_bytes) lines.finish();
  result.stderr_tail = finished_tail(std::move(tail), tail_cut);
  return result;
}

ProcessExit run_process(const ProcessSpec& spec, std::stop_token stop,
                        const std::function<void(std::string_view)>& on_line) {
  return ProcessInput::run(spec, stop, on_line, nullptr);
}

ProcessExit run_process(const ProcessSpec& spec, std::stop_token stop,
                        const std::function<void(std::string_view)>& on_line, ProcessInput& input) {
  return ProcessInput::run(spec, stop, on_line, input.impl_.get());
}

}  // namespace nexus
