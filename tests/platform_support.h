// Shared platform helpers for tests. The only test header that includes system headers.
// Spec: docs/design/releases-ports-scores.md section 3.6.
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
#include <tlhelp32.h>
#pragma comment(lib, "shell32.lib")
#else
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif
#endif

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace nexus_test {

inline std::filesystem::path fake_program(std::string_view name) {
  std::string filename(name);
#ifdef _WIN32
  if (!filename.ends_with(".exe")) filename += ".exe";
#endif
  return std::filesystem::path(NEXUS_FAKES) / filename;
}

inline std::string program_filename(std::string_view name) {
  std::string filename(name);
#ifdef _WIN32
  if (!filename.ends_with(".exe")) filename += ".exe";
#endif
  return filename;
}

inline std::string absolute_text(std::string_view tail) {
  while (!tail.empty() && (tail.front() == '/' || tail.front() == '\\')) tail.remove_prefix(1);
#ifdef _WIN32
  return "C:/" + std::string(tail);
#else
  return "/" + std::string(tail);
#endif
}

inline bool make_folder_link(const std::filesystem::path& link,
                             const std::filesystem::path& target) {
#ifdef _WIN32
  std::wstring command =
      L"cmd.exe /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\"";
  STARTUPINFOW start{};
  start.cb = sizeof start;
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &start, &info))
    return false;
  const DWORD wait = WaitForSingleObject(info.hProcess, 5000);
  if (wait == WAIT_TIMEOUT) TerminateProcess(info.hProcess, 1);
  DWORD code = 1;
  GetExitCodeProcess(info.hProcess, &code);
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  std::error_code error;
  return wait == WAIT_OBJECT_0 && code == 0 && std::filesystem::exists(link, error);
#else
  std::error_code error;
  std::filesystem::create_directory_symlink(target, link, error);
  return !error;
#endif
}

inline void remove_folder_link(const std::filesystem::path& link) {
#ifdef _WIN32
  RemoveDirectoryW(link.c_str());
#else
  std::error_code ignored;
  std::filesystem::remove(link, ignored);
#endif
}

inline unsigned long test_process_id() {
#ifdef _WIN32
  return static_cast<unsigned long>(GetCurrentProcessId());
#else
  return static_cast<unsigned long>(getpid());
#endif
}

inline bool process_alive(unsigned long pid) {
  if (pid == 0) return false;
#ifdef _WIN32
  HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                               static_cast<DWORD>(pid));
  if (process == nullptr) return false;
  const DWORD state = WaitForSingleObject(process, 0);
  CloseHandle(process);
  return state == WAIT_TIMEOUT;
#else
  const pid_t p = static_cast<pid_t>(pid);
  int status = 0;
  if (waitpid(p, &status, WNOHANG) == p) return false;
  if (kill(p, 0) != 0 && errno == ESRCH) return false;
#ifdef __APPLE__
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, p};
  kinfo_proc info{};
  std::size_t size = sizeof info;
  if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0) return false;
  return info.kp_proc.p_stat != SZOMB;
#else
  std::ifstream stat_file("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  if (!std::getline(stat_file, line)) return false;
  const auto close = line.rfind(')');
  if (close == std::string::npos || close + 2 >= line.size()) return false;
  const char state = line[close + 2];
  return state != 'Z' && state != 'X';
#endif
#endif
}

inline void kill_process(unsigned long pid) {
  if (pid == 0) return;
#ifdef _WIN32
  if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
    TerminateProcess(h, 98);
    CloseHandle(h);
  }
#else
  kill(static_cast<pid_t>(pid), SIGKILL);
#endif
}

inline bool wait_process_gone(unsigned long pid, std::chrono::milliseconds limit) {
  const auto end = std::chrono::steady_clock::now() + limit;
  for (;;) {
    if (!process_alive(pid)) return true;
    if (std::chrono::steady_clock::now() >= end) return !process_alive(pid);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

inline std::string variable(const char* name) {
#ifdef _WIN32
  if (!name || !*name) return {};
  const int wlen = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
  if (wlen <= 0) return {};
  std::wstring wname(static_cast<std::size_t>(wlen - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, name, -1, wname.data(), wlen);
  const DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
  if (n == 0) return {};
  std::wstring value(n, L'\0');
  value.resize(GetEnvironmentVariableW(wname.c_str(), value.data(), n));
  if (value.empty()) return {};
  const int ulen = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                       nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<std::size_t>(ulen), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), ulen,
                      nullptr, nullptr);
  return out;
#else
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
#endif
}

inline void set_variable(const char* name, const std::string& value) {
#ifdef _WIN32
  auto widen = [](std::string_view s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
  };
  SetEnvironmentVariableW(widen(name).c_str(), widen(value).c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

inline void unset_variable(const char* name) {
#ifdef _WIN32
  const int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
  if (n <= 0) return;
  std::wstring w(static_cast<std::size_t>(n - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, name, -1, w.data(), n);
  SetEnvironmentVariableW(w.c_str(), nullptr);
#else
  unsetenv(name);
#endif
}

[[noreturn]] inline void end_now(int code) {
#ifdef _WIN32
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#endif
  _exit(code);
}

inline void make_executable(const std::filesystem::path& path) {
#ifndef _WIN32
  chmod(path.c_str(), 0755);
#else
  (void)path;
#endif
}

inline void set_file_mode(const std::filesystem::path& path, unsigned int mode) {
#ifndef _WIN32
  chmod(path.c_str(), static_cast<mode_t>(mode));
#else
  (void)path;
  (void)mode;
#endif
}

inline unsigned int file_mode(const std::filesystem::path& path) {
#ifndef _WIN32
  struct stat info {};
  if (stat(path.c_str(), &info) != 0) return 0;
  return static_cast<unsigned int>(info.st_mode & 0777);
#else
  (void)path;
  return 0;
#endif
}

inline void add_base_env(std::map<std::string, std::string>& env) {
#ifdef _WIN32
  const std::string sr = variable("SystemRoot");
  if (!sr.empty()) env["SystemRoot"] = sr;
#else
  (void)env;
#endif
}

inline std::filesystem::path current_executable() {
#ifdef _WIN32
  std::wstring exe(32768, L'\0');
  exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
  return std::filesystem::path(exe);
#elif defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buf(size, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
  std::error_code ec;
  const auto p = std::filesystem::canonical(std::filesystem::path(buf.c_str()), ec);
  return ec ? std::filesystem::path(buf.c_str()) : p;
#else
  std::error_code ec;
  return std::filesystem::canonical("/proc/self/exe", ec);
#endif
}

inline std::filesystem::path nexus_executable() {
  // NEXUS_FAKES is <build>/fakes/<config> (multi-config) or <build>/fakes/ (single-config).
  const std::filesystem::path fakes = std::filesystem::path(NEXUS_FAKES);
  const std::filesystem::path config = fakes.filename();
  const std::filesystem::path build_root =
      config.empty() ? fakes.parent_path().parent_path() : fakes.parent_path().parent_path();
  std::vector<std::filesystem::path> candidates;
#ifdef _WIN32
  if (!config.empty()) candidates.push_back(build_root / config / "nexus.exe");
  candidates.push_back(build_root / "nexus.exe");
#elif defined(__APPLE__)
  candidates.push_back(build_root / "nexus.app" / "Contents" / "MacOS" / "nexus");
  if (!config.empty())
    candidates.push_back(build_root / config / "nexus.app" / "Contents" / "MacOS" / "nexus");
  candidates.push_back(build_root / "nexus");
#else
  candidates.push_back(build_root / "nexus");
  if (!config.empty()) candidates.push_back(build_root / config / "nexus");
#endif
  std::error_code ec;
  for (const auto& candidate : candidates)
    if (std::filesystem::is_regular_file(candidate, ec)) return candidate;
  return candidates.front();
}

inline std::vector<unsigned long> child_pids_named(std::string_view exe_name) {
  std::vector<unsigned long> out;
#ifdef _WIN32
  std::wstring target;
  for (const char c : program_filename(exe_name)) target.push_back(static_cast<wchar_t>(c));
  const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (all == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof entry;
  for (BOOL more = Process32FirstW(all, &entry); more; more = Process32NextW(all, &entry)) {
    if (entry.th32ParentProcessID == GetCurrentProcessId() &&
        _wcsicmp(entry.szExeFile, target.c_str()) == 0)
      out.push_back(static_cast<unsigned long>(entry.th32ProcessID));
  }
  CloseHandle(all);
#elif defined(__APPLE__)
  const pid_t me = getpid();
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
  std::size_t size = 0;
  if (sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size == 0) return out;
  std::vector<kinfo_proc> procs(size / sizeof(kinfo_proc) + 16);
  size = procs.size() * sizeof(kinfo_proc);
  if (sysctl(mib, 3, procs.data(), &size, nullptr, 0) != 0) return out;
  const std::size_t count = size / sizeof(kinfo_proc);
  for (std::size_t i = 0; i < count; ++i) {
    if (procs[i].kp_eproc.e_ppid != me) continue;
    if (procs[i].kp_proc.p_stat == SZOMB) continue;
    if (exe_name.empty() || std::string_view(procs[i].kp_proc.p_comm) == exe_name)
      out.push_back(static_cast<unsigned long>(procs[i].kp_proc.p_pid));
  }
#else
  const unsigned long me = test_process_id();
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
    const std::string name = entry.path().filename().string();
    if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) continue;
    std::ifstream f(entry.path() / "stat");
    std::string line;
    if (!std::getline(f, line)) continue;
    const auto open = line.find('(');
    const auto close = line.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close + 2 >= line.size())
      continue;
    const std::string comm = line.substr(open + 1, close - open - 1);
    const char state = line[close + 2];
    if (state == 'Z' || state == 'X') continue;
    unsigned long ppid = 0;
    if (std::sscanf(line.c_str() + close + 4, "%lu", &ppid) == 1 && ppid == me) {
      if (exe_name.empty() || comm == exe_name) out.push_back(std::stoul(name));
    }
  }
#endif
  return out;
}

}  // namespace nexus_test
