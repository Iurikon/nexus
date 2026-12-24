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

}  // namespace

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

namespace {

constexpr std::uint32_t ansi[] = {
    0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x548DED, 0x881798, 0x3A96DD, 0xCCCCCC,
    0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x74ABFF, 0xB4009E, 0x61D6D6, 0xF2F2F2};

std::uint32_t colour(int i) {
  i = std::clamp(i, 0, 255);
  if (i < 16) return ansi[i];
  if (i >= 232) return static_cast<unsigned>(8 + 10 * (i - 232)) * 0x010101;
  const auto level = [](int v) { return static_cast<unsigned>(v ? 55 + 40 * v : 0); };
  i -= 16;
  return (level(i / 36) << 16) | (level(i / 6 % 6) << 8) | level(i % 6);
}

int width(unsigned c) {
  if ((c >= 0x300 && c <= 0x36F) || (c >= 0xFE00 && c <= 0xFE0F) || c == 0x200D) return 0;
  if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF && c != 0x303F) ||
      (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) ||
      (c >= 0xFE10 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) ||
      (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1FAFF) ||
      (c >= 0x20000 && c <= 0x3FFFD)) return 2;
  return 1;
}

}  // namespace

TerminalSize TerminalScreen::bounded_size(TerminalSize size) {
  return {std::clamp(size.cols, 2, 400), std::clamp(size.rows, 1, 200)};
}

TerminalScreen::TerminalScreen(TerminalSize size) { resize(size); }

void TerminalScreen::resize(TerminalSize size) {
  size_ = bounded_size(size);
  const auto fit = [&](Grid& buffer) {
    buffer.rows.resize(size_.rows);
    for (auto& row : buffer.rows) row.resize(size_.cols);
    buffer.x = std::clamp(buffer.x, 0, size_.cols - 1);
    buffer.y = std::clamp(buffer.y, 0, size_.rows - 1);
    buffer.wrapped = false;
  };
  fit(primary_);
  fit(secondary_);
  top_ = 0;
  bottom_ = size_.rows - 1;
}

void TerminalScreen::reset() {
  alternate_ = origin_ = bracketed_paste_ = application_cursor_ = native_keys_ = report_focus_ = false;
  cursor_visible_ = auto_wrap_ = true;
  primary_ = {};
  secondary_ = {};
  style_ = {};
  resize(size_);
}

int TerminalScreen::history_size() const { return alternate_ ? 0 : static_cast<int>(history_.size()); }
int TerminalScreen::cursor_col() const { return grid().x; }
int TerminalScreen::cursor_row() const { return grid().y; }

const TerminalScreen::Row& TerminalScreen::display_row(int row) const {
  if (row < history_size()) return history_[row];
  return grid().rows[row - history_size()];
}

std::string TerminalScreen::line(int row) const {
  if (row < 0 || row >= size_.rows) return {};
  std::string text;
  for (const auto& cell : grid().rows[row]) {
    if (!cell.continuation) text += cell.text.empty() ? " " : cell.text;
  }
  const auto end = text.find_last_not_of(' ');
  text.resize(end == std::string::npos ? 0 : end + 1);
  return text;
}

void TerminalScreen::scroll(int lines) {
  auto& rows = grid().rows;
  TerminalCell blank = style_;
  const int count = std::min(std::abs(lines), bottom_ - top_ + 1);
  for (int i = 0; i < count; ++i) {
    if (lines > 0) {
      if (!alternate_ && top_ == 0 && bottom_ == size_.rows - 1) {
        history_.push_back(std::move(rows.front()));
        if (history_.size() > 5000) history_.pop_front();
      }
      std::move(rows.begin() + top_ + 1, rows.begin() + bottom_ + 1, rows.begin() + top_);
      rows[bottom_] = Row(size_.cols, blank);
    } else {
      std::move_backward(rows.begin() + top_, rows.begin() + bottom_, rows.begin() + bottom_ + 1);
      rows[top_] = Row(size_.cols, blank);
    }
  }
}

void TerminalScreen::index(bool reverse) {
  auto& g = grid();
  if (reverse && g.y == top_) scroll(-1);
  else if (!reverse && g.y == bottom_) scroll(1);
  else g.y = std::clamp(g.y + (reverse ? -1 : 1), 0, size_.rows - 1);
  g.wrapped = false;
}

void TerminalScreen::erase(int from, int to) {
  auto& row = grid().rows[grid().y];
  if (row[from].continuation && from > 0) --from;
  if (to + 1 < size_.cols && row[to + 1].continuation) ++to;
  std::fill(row.begin() + from, row.begin() + to + 1, style_);
}

void TerminalScreen::put(std::string text, unsigned character) {
  auto& g = grid();
  auto advance = width(character);
  if (!advance) {
    int col = g.x - (g.wrapped ? 0 : 1);
    auto& row = g.rows[g.y];
    if (col > 0 && row[col].continuation) --col;
    if (col >= 0 && row[col].text.size() < 64) row[col].text += text;
    return;
  }
  if (g.wrapped || (advance == 2 && g.x == size_.cols - 1)) {
    if (auto_wrap_) {
      g.x = 0;
      index();
    } else {
      advance = 1;
    }
  }
  erase(g.x, g.x + advance - 1);
  auto& row = g.rows[g.y];
  row[g.x].text = std::move(text);
  if (advance == 2) row[g.x + 1].continuation = true;
  g.x += advance;
  g.wrapped = g.x == size_.cols && auto_wrap_;
  g.x = std::min(g.x, size_.cols - 1);
}

void TerminalScreen::csi(char final) {
  const bool private_mode = sequence_.starts_with('?');
  std::string_view parameters = sequence_;
  if (private_mode) parameters.remove_prefix(1);
  std::vector<int> args(1, 0);
  for (const auto digit : parameters) {
    if (digit == ';' || digit == ':') args.push_back(0);
    else if (digit >= '0' && digit <= '9')
      args.back() = std::min(args.back() * 10 + digit - '0', 10000);
    else return;
  }
  if (private_mode) {
    if (final != 'h' && final != 'l') return;
    const bool set = final == 'h';
    for (const int mode : args) {
      switch (mode) {
        case 1: application_cursor_ = set; break;
        case 6:
          origin_ = set;
          grid().x = 0;
          grid().y = origin_ ? top_ : 0;
          grid().wrapped = false;
          break;
        case 7: auto_wrap_ = set; break;
        case 25: cursor_visible_ = set; break;
        case 47: case 1047: case 1049:
          if (alternate_ != set) {
            alternate_ = set;
            if (set) secondary_ = {};
            resize(size_);
          }
          break;
        case 1004: report_focus_ = set; break;
        case 2004: bracketed_paste_ = set; break;
        case 9001: native_keys_ = set; break;
      }
    }
    return;
  }

  auto& g = grid();
  const int first = args.front();
  const int distance = std::max(first, 1);
  const int lower = origin_ ? top_ : 0;
  const int upper = origin_ ? bottom_ : size_.rows - 1;
  if (std::string_view("ABCDEFGHJKLMPSTX`adfgru@").find(final) != std::string_view::npos)
    g.wrapped = false;
  switch (final) {
    case 'A': g.y = std::max(lower, g.y - distance); break;
    case 'B': case 'e': g.y = std::min(upper, g.y + distance); break;
    case 'C': case 'a': g.x = std::min(size_.cols - 1, g.x + distance); break;
    case 'D': g.x = std::max(0, g.x - distance); break;
    case 'E': g.y = std::min(upper, g.y + distance); g.x = 0; break;
    case 'F': g.y = std::max(lower, g.y - distance); g.x = 0; break;
    case 'G': case '`': g.x = std::min(size_.cols - 1, distance - 1); break;
    case 'H': case 'f':
      g.y = std::min(upper, lower + distance - 1);
      g.x = args.size() < 2 ? 0 : std::clamp(args[1] - 1, 0, size_.cols - 1);
      break;
    case 'd': g.y = std::min(upper, lower + distance - 1); break;
    case 's': g.saved_x = g.x; g.saved_y = g.y; break;
    case 'u':
      g.x = std::clamp(g.saved_x, 0, size_.cols - 1);
      g.y = std::clamp(g.saved_y, lower, upper);
      break;
    case 'J': {
      if (first == 3) { history_.clear(); break; }
      const int y = g.y;
      if (first == 0 || first == 1) erase(first == 0 ? g.x : 0, first == 1 ? g.x : size_.cols - 1);
      for (int row = 0; row < size_.rows; ++row) {
        if (first == 2 || (first == 0 && row > y) || (first == 1 && row < y)) {
          g.y = row;
          erase(0, size_.cols - 1);
        }
      }
      g.y = y;
      break;
    }
    case 'K':
      if (first <= 2) erase(first == 0 ? g.x : 0, first == 1 ? g.x : size_.cols - 1);
      break;
    case 'X': erase(g.x, std::min(size_.cols - 1, g.x + distance - 1)); break;
    case 'L': case 'M':
      if (g.y >= top_ && g.y <= bottom_) {
        const int old_top = top_;
        top_ = g.y;
        scroll(final == 'M' ? distance : -distance);
        top_ = old_top;
      }
      break;
    case 'P': case '@': {
      auto& row = g.rows[g.y];
      const int count = std::min(distance, size_.cols - g.x);
      if (final == 'P') {
        std::move(row.begin() + g.x + count, row.end(), row.begin() + g.x);
        erase(size_.cols - count, size_.cols - 1);
      } else {
        std::move_backward(row.begin() + g.x, row.end() - count, row.end());
        erase(g.x, g.x + count - 1);
      }
      break;
    }
    case 'S': scroll(distance); break;
    case 'T': scroll(-distance); break;
    case 'r': {
      const int bottom = args.size() > 1 && args[1] ? std::min(size_.rows, args[1]) : size_.rows;
      if (distance < bottom) {
        top_ = distance - 1;
        bottom_ = bottom - 1;
        g.x = 0;
        g.y = origin_ ? top_ : 0;
      }
      break;
    }
    case 'm':
      for (std::size_t i = 0; i < args.size(); ++i) {
        const int n = args[i];
        if (n == 0) style_ = {};
        else if (n == 1 || n == 22) style_.bold = n == 1;
        else if (n == 7 || n == 27) style_.inverse = n == 7;
        else if (n == 39) style_.foreground.reset();
        else if (n == 49) style_.background.reset();
        else if (n >= 30 && n <= 37) style_.foreground = colour(n - 30);
        else if (n >= 40 && n <= 47) style_.background = colour(n - 40);
        else if (n >= 90 && n <= 97) style_.foreground = colour(n - 82);
        else if (n >= 100 && n <= 107) style_.background = colour(n - 92);
        else if ((n == 38 || n == 48) && i + 1 < args.size()) {
          auto& target = n == 38 ? style_.foreground : style_.background;
          const int mode = args[++i];
          if (mode == 5 && i + 1 < args.size()) target = colour(args[++i]);
          else if (mode == 2 && i + 3 < args.size()) {
            const auto part = [&](std::size_t j) { return static_cast<unsigned>(std::min(args[j], 255)); };
            target = (part(i + 1) << 16) | (part(i + 2) << 8) | part(i + 3);
            i += 3;
          }
        }
      }
      break;
  }
}

void TerminalScreen::byte(unsigned char c) {
  if (parser_ == Parser::osc || parser_ == Parser::string) {
    if ((osc_escape_ && c == '\\') || (parser_ == Parser::osc && c == 7) || c == 0x18 || c == 0x1A)
      parser_ = Parser::text;
    osc_escape_ = c == 27;
    return;
  }
  if (c == 0x18 || c == 0x1A) {
    parser_ = Parser::text;
    remaining_ = 0;
    return;
  }
  if (parser_ == Parser::csi) {
    if (c >= 0x40 && c <= 0x7E) {
      if (sequence_.size() < 128) csi(static_cast<char>(c));
      parser_ = Parser::text;
    } else if (c == 27) parser_ = Parser::escape;
    else if (sequence_.size() < 128) sequence_ += static_cast<char>(c);
    return;
  }
  if (parser_ == Parser::intermediate) {
    if (c >= 0x30) parser_ = Parser::text;
    return;
  }
  if (parser_ == Parser::escape) {
    parser_ = Parser::text;
    switch (c) {
      case '[': sequence_.clear(); parser_ = Parser::csi; break;
      case ']': parser_ = Parser::osc; osc_escape_ = false; break;
      case 'P': case '_': case '^': case 'X': parser_ = Parser::string; osc_escape_ = false; break;
      case 'D': index(); break;
      case 'E': grid().x = 0; index(); break;
      case 'M': index(true); break;
      case '7': sequence_.clear(); csi('s'); break;
      case '8': sequence_.clear(); csi('u'); break;
      case 'c': reset(); break;
      case 27: parser_ = Parser::escape; break;
      default: if (c >= 0x20 && c <= 0x2F) parser_ = Parser::intermediate;
    }
    return;
  }
  if (remaining_) {
    if ((c & 0xC0) == 0x80) {
      utf8_ += static_cast<char>(c);
      character_ = (character_ << 6) | (c & 0x3F);
      if (--remaining_ == 0) {
        if (character_ >= minimum_ && character_ <= 0x10FFFF &&
            !(character_ >= 0xD800 && character_ <= 0xDFFF)) put(std::move(utf8_), character_);
        else put("�", 0xFFFD);
      }
      return;
    }
    remaining_ = 0;
    put("�", 0xFFFD);
  }
  auto& g = grid();
  switch (c) {
    case 27: parser_ = Parser::escape; return;
    case '\r': g.x = 0; g.wrapped = false; return;
    case '\n': case '\v': case '\f': index(); return;
    case '\b': if (!g.wrapped) g.x = std::max(g.x - 1, 0); g.wrapped = false; return;
    case '\t': g.x = std::min((g.x / 8 + 1) * 8, size_.cols - 1); g.wrapped = false; return;
  }
  if (c < 32 || c == 127) return;
  if (c < 128) put(std::string(1, static_cast<char>(c)), c);
  else if (c >= 0xC2 && c <= 0xF4) {
    remaining_ = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    minimum_ = remaining_ == 1 ? 0x80 : remaining_ == 2 ? 0x800 : 0x10000;
    character_ = c & (0x7F >> (remaining_ + 1));
    utf8_.assign(1, static_cast<char>(c));
  } else put("�", 0xFFFD);
}

void TerminalScreen::feed(std::string_view bytes) {
  for (unsigned char c : bytes) byte(c);
}

}  // namespace nexus::app
