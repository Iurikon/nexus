// Shared by the fake programs. Standard library and platform APIs only.
#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#pragma comment(lib, "shell32.lib")
#else
#include <fcntl.h>
#include <unistd.h>
#ifdef __APPLE__
#include <limits.h>
#include <mach-o/dyld.h>
#endif
extern char** environ;
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fake {

// No fake lives longer than this, so a failing test leaves nothing behind for long.
inline constexpr unsigned long kMaxLifeMs = 20'000;

#ifdef _WIN32
inline std::string narrow(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  std::string s(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr,
                      nullptr);
  return s;
}

inline std::wstring widen(std::string_view s) {
  if (s.empty()) return {};
  const int n =
      MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}
#endif

inline std::filesystem::path path_from_utf8(std::string_view s) {
  std::u8string u8;
  u8.reserve(s.size());
  for (const char c : s) u8.push_back(static_cast<char8_t>(c));
  return std::filesystem::path(u8);
}

inline unsigned long pid() {
#ifdef _WIN32
  return static_cast<unsigned long>(GetCurrentProcessId());
#else
  return static_cast<unsigned long>(getpid());
#endif
}

inline void sleep_ms(unsigned long ms) {
#ifdef _WIN32
  Sleep(static_cast<DWORD>(ms));
#else
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

inline std::uint64_t ticks_ms() {
#ifdef _WIN32
  return static_cast<std::uint64_t>(GetTickCount64());
#else
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
#endif
}

[[noreturn]] inline void exit_now(int code) {
#ifdef _WIN32
  ExitProcess(static_cast<UINT>(code));
#else
  _exit(code);
#endif
}

// Arguments after the program name.
inline std::vector<std::string> arguments(int argc, char** argv) {
#ifdef _WIN32
  (void)argc;
  (void)argv;
  int count = 0;
  wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count);
  std::vector<std::string> out;
  for (int i = 1; i < count; ++i) out.push_back(narrow(list[i]));
  LocalFree(list);
  return out;
#else
  std::vector<std::string> out;
  for (int i = 1; i < argc; ++i) out.emplace_back(argv[i]);
  return out;
#endif
}

inline std::string env(const char* name) {
  if (!name || !*name) return {};
#ifdef _WIN32
  const std::wstring wname = widen(name);
  const DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
  if (n == 0) return {};
  std::wstring w(n, L'\0');
  w.resize(GetEnvironmentVariableW(wname.c_str(), w.data(), n));
  return narrow(w);
#else
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
#endif
}

// The whole environment, without Windows's hidden "=C:" entries.
inline std::vector<std::pair<std::string, std::string>> environment() {
  std::vector<std::pair<std::string, std::string>> out;
#ifdef _WIN32
  wchar_t* block = GetEnvironmentStringsW();
  for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
    const std::wstring_view entry(p);
    const auto eq = entry.find(L'=');
    if (eq == 0 || eq == std::wstring_view::npos) continue;
    out.emplace_back(narrow(entry.substr(0, eq)), narrow(entry.substr(eq + 1)));
  }
  FreeEnvironmentStringsW(block);
#else
  if (environ) {
    for (char** p = environ; *p; ++p) {
      const std::string_view entry(*p);
      const auto eq = entry.find('=');
      if (eq == 0 || eq == std::string_view::npos) continue;
      out.emplace_back(std::string(entry.substr(0, eq)), std::string(entry.substr(eq + 1)));
    }
  }
#endif
  return out;
}

inline std::string current_directory() {
#ifdef _WIN32
  std::wstring w(32768, L'\0');
  w.resize(GetCurrentDirectoryW(static_cast<DWORD>(w.size()), w.data()));
  return narrow(w);
#else
  std::error_code ec;
  const auto p = std::filesystem::current_path(ec);
  if (ec) return {};
  const auto u8 = p.u8string();
  return {u8.begin(), u8.end()};
#endif
}

inline void binary_streams() {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
#endif
}

inline void close_stdin() {
#ifdef _WIN32
  CloseHandle(GetStdHandle(STD_INPUT_HANDLE));
#else
  close(0);
#endif
}

inline void put(FILE* stream, std::string_view text) {
  std::fwrite(text.data(), 1, text.size(), stream);
  std::fflush(stream);
}
inline void out(std::string_view text) { put(stdout, text); }
inline void err(std::string_view text) { put(stderr, text); }

inline std::string read_stdin() {
  std::string all;
  char buffer[65536];
  for (std::size_t n; (n = std::fread(buffer, 1, sizeof buffer, stdin)) > 0;) all.append(buffer, n);
  return all;
}

inline std::string read_file(const std::string& path) {
  std::string all;
  FILE* f = nullptr;
#ifdef _WIN32
  if (_wfopen_s(&f, widen(path).c_str(), L"rb") != 0 || !f) return all;
#else
  f = std::fopen(path.c_str(), "rb");
  if (!f) return all;
#endif
  char buffer[65536];
  for (std::size_t n; (n = std::fread(buffer, 1, sizeof buffer, f)) > 0;) all.append(buffer, n);
  std::fclose(f);
  return all;
}

inline std::FILE* open_shared_file(const std::string& path, bool append) {
#ifdef _WIN32
  return _wfsopen(widen(path).c_str(), append ? L"ab" : L"wb", _SH_DENYNO);
#else
  return std::fopen(path.c_str(), append ? "ab" : "wb");
#endif
}

inline bool write_atomic_file(const std::string& path, std::string_view text) {
  const std::string temporary = path + ".tmp";
  FILE* f = nullptr;
#ifdef _WIN32
  if (_wfopen_s(&f, widen(temporary).c_str(), L"wb") != 0 || !f) return false;
#else
  f = std::fopen(temporary.c_str(), "wb");
  if (!f) return false;
#endif
  const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  const bool closed = std::fclose(f) == 0;
#ifdef _WIN32
  if (written && closed &&
      MoveFileExW(widen(temporary).c_str(), widen(path).c_str(), MOVEFILE_REPLACE_EXISTING)) {
    return true;
  }
  DeleteFileW(widen(temporary).c_str());
  return false;
#else
  if (written && closed && std::rename(temporary.c_str(), path.c_str()) == 0) return true;
  std::remove(temporary.c_str());
  return false;
#endif
}

inline void append_file(const std::string& path, std::string_view text) {
  if (path.empty()) return;
#ifdef _WIN32
  HANDLE file = CreateFileW(widen(path).c_str(), FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
  CloseHandle(file);
#else
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd < 0) return;
  const char* p = text.data();
  std::size_t left = text.size();
  while (left > 0) {
    const ssize_t n = write(fd, p, left);
    if (n <= 0) break;
    p += n;
    left -= static_cast<std::size_t>(n);
  }
  close(fd);
#endif
}

inline void overwrite_file(const std::string& path, std::string_view text) {
  if (path.empty()) return;
#ifdef _WIN32
  HANDLE file = CreateFileW(widen(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
  CloseHandle(file);
#else
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
#endif
}

// Starts this program again with `mode` as its first argument.
// On POSIX, `new_session` calls setsid() in the child before exec.
inline unsigned long spawn_self(const std::string& mode, bool share_output,
                                bool new_session = false) {
#ifdef _WIN32
  (void)new_session;
  std::wstring exe(32768, L'\0');
  exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
  std::wstring command = L"\"" + exe + L"\" " + widen(mode);
  STARTUPINFOW start{};
  start.cb = sizeof start;
  if (share_output) {
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    for (HANDLE handle : {start.hStdInput, start.hStdOutput, start.hStdError})
      if (handle && handle != INVALID_HANDLE_VALUE)
        SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  }
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, share_output,
                      CREATE_NO_WINDOW, nullptr, nullptr, &start, &info))
    return 0;
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return static_cast<unsigned long>(info.dwProcessId);
#else
  std::string self;
#ifdef __APPLE__
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buf(size, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) == 0) self = buf.c_str();
#else
  std::error_code ec;
  const auto p = std::filesystem::canonical("/proc/self/exe", ec);
  if (!ec) self = p.string();
#endif
  if (self.empty()) return 0;
  const pid_t child = fork();
  if (child < 0) return 0;
  if (child == 0) {
    if (new_session) setsid();
    if (!share_output) {
      const int devnull = open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        dup2(devnull, 0);
        dup2(devnull, 1);
        dup2(devnull, 2);
        if (devnull > 2) close(devnull);
      }
    }
    char* argv[] = {self.data(), const_cast<char*>(mode.c_str()), nullptr};
    execv(self.c_str(), argv);
    _exit(127);
  }
  return static_cast<unsigned long>(child);
#endif
}

}  // namespace fake
