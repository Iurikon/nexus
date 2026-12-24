// Shared by the fake programs. Standard library and Win32 only.
#pragma once
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "shell32.lib")

namespace fake {

// No fake lives longer than this, so a failing test leaves nothing behind for long.
inline constexpr DWORD kMaxLifeMs = 20'000;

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

// Arguments after the program name, as CommandLineToArgvW reads them.
inline std::vector<std::string> arguments() {
  int count = 0;
  wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count);
  std::vector<std::string> out;
  for (int i = 1; i < count; ++i) out.push_back(narrow(list[i]));
  LocalFree(list);
  return out;
}

inline std::string env(const wchar_t* name) {
  const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
  if (n == 0) return {};
  std::wstring w(n, L'\0');
  w.resize(GetEnvironmentVariableW(name, w.data(), n));
  return narrow(w);
}

// The whole environment, without the hidden "=C:" entries.
inline std::vector<std::pair<std::string, std::string>> environment() {
  std::vector<std::pair<std::string, std::string>> out;
  wchar_t* block = GetEnvironmentStringsW();
  for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
    const std::wstring_view entry(p);
    const auto eq = entry.find(L'=');
    if (eq == 0 || eq == std::wstring_view::npos) continue;
    out.emplace_back(narrow(entry.substr(0, eq)), narrow(entry.substr(eq + 1)));
  }
  FreeEnvironmentStringsW(block);
  return out;
}

inline std::string current_directory() {
  std::wstring w(32768, L'\0');
  w.resize(GetCurrentDirectoryW(static_cast<DWORD>(w.size()), w.data()));
  return narrow(w);
}

inline void binary_streams() {
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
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
  if (_wfopen_s(&f, widen(path).c_str(), L"rb") != 0 || !f) return all;
  char buffer[65536];
  for (std::size_t n; (n = std::fread(buffer, 1, sizeof buffer, f)) > 0;) all.append(buffer, n);
  std::fclose(f);
  return all;
}

}  // namespace fake
