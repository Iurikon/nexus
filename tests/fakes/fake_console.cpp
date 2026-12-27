// Stands in for the interactive shell in Terminal tests. It runs inside the real ConPTY/PTY
// created by Terminal.
//
//   fake_console [shell]   reads key events; on Enter writes "cwd=<start>:<line>". The line
//                          "size" instead writes "size <cols>x<rows>".
//   fake_console tree      starts a grandchild holding stdout open, prints its pid, then sleeps.
//   fake_console sleep     sleeps until the job/tree is torn down.
#include "fake_util.h"

#include <string>

#ifndef _WIN32
#include <csignal>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

void drop_last_character(std::string& text) {
  while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
    text.pop_back();
  if (!text.empty()) text.pop_back();
}

#ifdef _WIN32

void write_out(std::string_view text) {
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD written = 0;
  WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

void append_utf8(std::string& text, wchar_t character) {
  const wchar_t pair[2] = {character, 0};
  text += fake::narrow(pair);
}

void report_size() {
  CONSOLE_SCREEN_BUFFER_INFO info{};
  int cols = 0, rows = 0;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
    cols = info.srWindow.Right - info.srWindow.Left + 1;
    rows = info.srWindow.Bottom - info.srWindow.Top + 1;
  }
  write_out("size " + std::to_string(cols) + "x" + std::to_string(rows) + "\r\n");
}

#else

volatile sig_atomic_t g_resized = 0;

void on_winch(int) { g_resized = 1; }

void write_out(std::string_view text) {
  const char* p = text.data();
  std::size_t left = text.size();
  while (left > 0) {
    const ssize_t n = write(STDOUT_FILENO, p, left);
    if (n <= 0) break;
    p += n;
    left -= static_cast<std::size_t>(n);
  }
}

void report_size() {
  winsize ws{};
  int cols = 0, rows = 0;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
    cols = ws.ws_col;
    rows = ws.ws_row;
  }
  write_out("size " + std::to_string(cols) + "x" + std::to_string(rows) + "\r\n");
}

#endif

}  // namespace

int main(int argc, char** argv) {
  const auto args = fake::arguments(argc, argv);
  const std::string mode = args.empty() ? "shell" : args[0];

  if (mode == "sleep") {
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree") {
    const unsigned long grandchild = fake::spawn_self("sleep", true);
    write_out("grandchild " + std::to_string(grandchild) + "\r\n");
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }

  const std::string cwd = fake::current_directory();

#ifdef _WIN32
  SetConsoleCP(CP_UTF8);
  SetConsoleOutputCP(CP_UTF8);
  const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  DWORD input_mode = 0;
  if (GetConsoleMode(input, &input_mode))
    SetConsoleMode(input, input_mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                                         ENABLE_PROCESSED_INPUT));

  std::string line;
  INPUT_RECORD record{};
  DWORD count = 0;
  for (;;) {
    if (!ReadConsoleInputW(input, &record, 1, &count)) {
      if (GetLastError() == ERROR_BROKEN_PIPE) return 0;
      fake::sleep_ms(5);
      continue;
    }
    if (count == 0) continue;
    if (record.EventType == WINDOW_BUFFER_SIZE_EVENT) {
      report_size();
      continue;
    }
    if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;
    const wchar_t ch = record.Event.KeyEvent.uChar.UnicodeChar;
    if (ch == 0) continue;
    if (ch == L'\r' || ch == L'\n') {
      if (line == "size") report_size();
      else write_out("cwd=" + cwd + ":" + line + "\r\n");
      line.clear();
    } else if (ch == L'\b') {
      drop_last_character(line);
    } else if (ch == 3) {   // Ctrl+C
      write_out("^C\r\n");
    } else {
      append_utf8(line, ch);
    }
  }
#else
  termios term{};
  if (tcgetattr(STDIN_FILENO, &term) == 0) {
    term.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO | ISIG);
    term.c_iflag &= ~static_cast<tcflag_t>(ICRNL | IXON);
    term.c_cc[VMIN] = 1;
    term.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &term);
  }
  struct sigaction sa {};
  sa.sa_handler = on_winch;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGWINCH, &sa, nullptr);

  std::string line;
  char ch = 0;
  for (;;) {
    if (g_resized) {
      g_resized = 0;
      report_size();
    }
    const ssize_t n = read(STDIN_FILENO, &ch, 1);
    if (n == 0) return 0;
    if (n < 0) {
      if (errno == EINTR) continue;
      return 0;
    }
    if (ch == '\r' || ch == '\n') {
      if (line == "size") report_size();
      else write_out("cwd=" + cwd + ":" + line + "\r\n");
      line.clear();
    } else if (ch == '\b' || static_cast<unsigned char>(ch) == 0x7f) {
      drop_last_character(line);
    } else if (ch == 3) {   // Ctrl+C
      write_out("^C\r\n");
    } else {
      line.push_back(ch);
    }
  }
#endif
}
