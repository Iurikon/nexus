// Stands in for the interactive PowerShell in Terminal tests. It is a console program, so it
// runs inside the real ConPTY created by Terminal.
//
//   fake_console [shell]   reads key events; on Enter writes "cwd=<start>:<line>". The line
//                          "size" instead writes "size <cols>x<rows>".
//   fake_console tree      starts a grandchild holding stdout open, prints its pid, then sleeps.
//   fake_console sleep     sleeps until the job is torn down.
#include "fake_util.h"

#include <string>

namespace {

std::string utf8_of(const std::wstring& wide) {
  if (wide.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                    nullptr, 0, nullptr, nullptr);
  std::string text(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), n,
                      nullptr, nullptr);
  return text;
}

void write_out(std::string_view text) {
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD written = 0;
  WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

void append_utf8(std::string& text, wchar_t character) {
  const wchar_t pair[2] = {character, 0};
  text += utf8_of(pair);
}

void drop_last_character(std::string& text) {
  while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
    text.pop_back();
  if (!text.empty()) text.pop_back();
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

DWORD start_grandchild() {
  std::wstring exe(32768, L'\0');
  exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
  std::wstring command = L"\"" + exe + L"\" sleep";
  STARTUPINFOW start{};
  start.cb = sizeof start;
  start.dwFlags = STARTF_USESTDHANDLES;
  start.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  for (HANDLE handle : {start.hStdInput, start.hStdOutput, start.hStdError})
    if (handle && handle != INVALID_HANDLE_VALUE)
      SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &start, &info))
    return 0;
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return info.dwProcessId;
}

}  // namespace

int main() {
  const auto args = fake::arguments();
  const std::string mode = args.empty() ? "shell" : args[0];

  if (mode == "sleep") {
    Sleep(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree") {
    const DWORD grandchild = start_grandchild();
    write_out("grandchild " + std::to_string(grandchild) + "\r\n");
    Sleep(fake::kMaxLifeMs);
    return 0;
  }

  SetConsoleCP(CP_UTF8);
  SetConsoleOutputCP(CP_UTF8);
  const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  DWORD input_mode = 0;
  if (GetConsoleMode(input, &input_mode))
    SetConsoleMode(input, input_mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                                         ENABLE_PROCESSED_INPUT));

  std::wstring wide_cwd(32768, L'\0');
  wide_cwd.resize(GetCurrentDirectoryW(static_cast<DWORD>(wide_cwd.size()), wide_cwd.data()));
  const std::string cwd = utf8_of(wide_cwd);

  std::string line;
  INPUT_RECORD record{};
  DWORD count = 0;
  for (;;) {
    if (!ReadConsoleInputW(input, &record, 1, &count)) {
      if (GetLastError() == ERROR_BROKEN_PIPE) return 0;
      Sleep(5);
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
}
