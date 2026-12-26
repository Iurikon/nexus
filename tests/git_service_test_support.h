// Shared helpers for the GitService test executables.
// Spec: docs/design/source-control.md sections 2.3, 3, 4, 5 and checks 11-25.
#pragma once
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nexus/git.h>
#include <nexus/git_service.h>
#include <nexus/process.h>

using namespace nexus;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

std::wstring env_wide(const wchar_t* name) {
  const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
  if (n == 0) return {};
  std::wstring value(n, L'\0');
  value.resize(GetEnvironmentVariableW(name, value.data(), n));
  return value;
}

std::string wide_utf8(std::wstring_view text) {
  if (text.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                    nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n,
                      nullptr, nullptr);
  return out;
}

std::string env_utf8(const wchar_t* name) { return wide_utf8(env_wide(name)); }

fs::path find_installed_git() {
  static const fs::path cached = [] {
    const std::wstring path = env_wide(L"PATH");
    std::size_t start = 0;
    while (start <= path.size()) {
      const std::size_t end = path.find(L';', start);
      std::wstring entry =
          path.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
      auto is_space = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'"'; };
      while (!entry.empty() && is_space(entry.front())) entry.erase(entry.begin());
      while (!entry.empty() && is_space(entry.back())) entry.pop_back();
      if (!entry.empty()) {
        std::error_code error;
        const fs::path candidate = fs::path(entry) / L"git.exe";
        if (fs::is_regular_file(candidate, error)) return candidate;
      }
      if (end == std::wstring::npos) break;
      start = end + 1;
    }
    return fs::path();
  }();
  return cached;
}

const bool kGitAvailable = !find_installed_git().empty();

struct SkipNotice {
  SkipNotice() {
    if (!kGitAvailable) {
      std::fputs(
          "test_git_service: SKIP: git.exe was not found on PATH; source control service "
          "tests need Git for Windows.\n",
          stdout);
      std::fflush(stdout);
    }
  }
} skip_notice;

std::string utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

fs::path from_utf8(std::string_view text) {
  std::u8string converted;
  converted.reserve(text.size());
  for (const char c : text) converted.push_back(static_cast<char8_t>(c));
  return fs::path(converted);
}

std::string read_bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_bytes(const fs::path& path, std::string_view text) {
  if (path.has_parent_path()) fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string trim_ascii(std::string text) {
  auto trim = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!text.empty() && trim(text.front())) text.erase(text.begin());
  while (!text.empty() && trim(text.back())) text.pop_back();
  return text;
}

std::string lower_ascii(std::string text) {
  for (char& c : text)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return text;
}

bool same_path(const fs::path& a, const fs::path& b) {
  std::error_code error;
  fs::path ca = fs::weakly_canonical(a, error);
  if (error) ca = a;
  fs::path cb = fs::weakly_canonical(b, error);
  if (error) cb = b;
  std::string sa = utf8(ca), sb = utf8(cb);
  for (char& c : sa)
    if (c == '\\') c = '/';
  for (char& c : sb)
    if (c == '\\') c = '/';
  return lower_ascii(sa) == lower_ascii(sb);
}

bool wait_until(const std::function<bool()>& done, std::chrono::milliseconds limit = 10s,
                std::chrono::milliseconds step = 5ms) {
  const auto end = std::chrono::steady_clock::now() + limit;
  for (;;) {
    if (done()) return true;
    if (std::chrono::steady_clock::now() >= end) return done();
    std::this_thread::sleep_for(step);
  }
}

bool process_alive(DWORD pid) {
  if (pid == 0) return false;
  HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr) return false;
  const DWORD state = WaitForSingleObject(process, 0);
  CloseHandle(process);
  return state == WAIT_TIMEOUT;
}

std::set<DWORD> child_git_pids() {
  std::set<DWORD> out;
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof entry;
  for (BOOL more = Process32FirstW(snapshot, &entry); more;
       more = Process32NextW(snapshot, &entry)) {
    if (entry.th32ParentProcessID != GetCurrentProcessId()) continue;
    if (_wcsicmp(entry.szExeFile, L"git.exe") == 0) out.insert(entry.th32ProcessID);
  }
  CloseHandle(snapshot);
  return out;
}

struct TestEnv {
  fs::path root, home, tmp, config;
  std::map<std::string, std::string> vars;
  fs::path git_exe;

  explicit TestEnv(const char* tag) {
    static int count = 0;
    root = fs::temp_directory_path() / ("nexus-gitsvc-" +
                                        std::to_string(GetCurrentProcessId()) + "-" +
                                        std::to_string(++count) + "-" + tag);
    home = root / "home";
    tmp = root / "tmp";
    config = root / ".gitconfig";
    fs::create_directories(home);
    fs::create_directories(tmp);
    write_bytes(config,
                "[init]\n"
                "\tdefaultBranch = main\n"
                "[core]\n"
                "\tautocrlf = false\n"
                "\tquotepath = false\n"
                "[commit]\n"
                "\tgpgsign = false\n"
                "[advice]\n"
                "\tdetachedHead = false\n"
                "[user]\n"
                "\tname = Nexus Test\n"
                "\temail = nexus@example.invalid\n");
    vars["SystemRoot"] = env_utf8(L"SystemRoot");
    vars["PATH"] = env_utf8(L"PATH");
    vars["TEMP"] = utf8(tmp);
    vars["TMP"] = utf8(tmp);
    vars["HOME"] = utf8(home);
    vars["USERPROFILE"] = utf8(home);
    vars["GIT_CONFIG_GLOBAL"] = utf8(config);
    vars["GIT_CONFIG_NOSYSTEM"] = "1";
    vars["GIT_CEILING_DIRECTORIES"] = utf8(root);
    git_exe = find_installed_git();
  }
  ~TestEnv() {
    std::error_code ignored;
    for (int attempt = 0; attempt < 20; ++attempt) {
      fs::remove_all(root, ignored);
      if (!fs::exists(root)) break;
      std::this_thread::sleep_for(20ms);
    }
  }
  TestEnv(const TestEnv&) = delete;
  TestEnv& operator=(const TestEnv&) = delete;

  fs::path workspace(const std::string& name) const {
    const fs::path path = root / name;
    fs::create_directories(path);
    return path;
  }

  GitServiceOptions service_options(const fs::path& exe = {},
                                    const std::function<void(GitLimits&)>& tweak = {}) const {
    GitServiceOptions options;
    options.vars = vars;
    options.exe = exe.empty() ? git_exe : exe;
    if (tweak) tweak(options.limits);
    return options;
  }

  ProcessExit git_run(const fs::path& cwd, const std::vector<std::string>& args,
                      std::string* stdout_text = nullptr,
                      std::string stdin_text = {}) const {
    ProcessSpec spec;
    spec.exe = git_exe;
    spec.args = args;
    spec.cwd = cwd;
    spec.env = vars;
    spec.stdin_text = std::move(stdin_text);
    spec.total_timeout = 15s;
    std::string output;
    const ProcessExit exit = run_process(spec, {}, [&](std::string_view line) {
      if (!line.empty()) {
        if (!output.empty()) output.push_back('\n');
        output.append(line);
      }
    });
    if (stdout_text != nullptr) *stdout_text = output;
    return exit;
  }

  std::string git_ok(const fs::path& cwd, const std::vector<std::string>& args,
                     std::string stdin_text = {}) const {
    std::string output;
    const ProcessExit exit = git_run(cwd, args, &output, std::move(stdin_text));
    std::string command;
    for (const std::string& arg : args) command += arg + " ";
    INFO("git " << command << " in " << utf8(cwd) << " -> " << exit.code << " "
                << exit.stderr_tail);
    REQUIRE(static_cast<int>(exit.reason) ==
            static_cast<int>(ProcessExit::Reason::exited));
    REQUIRE(exit.code == 0);
    return output;
  }

  fs::path make_repo(const std::string& name, const std::string& file = "base.txt",
                     std::string_view content = "base\n") const {
    const fs::path repo = root / name;
    fs::create_directories(repo);
    git_ok(repo, {"init", "-q"});
    if (!file.empty()) {
      write_bytes(repo / from_utf8(file), content);
      git_ok(repo, {"add", "-A"});
      git_ok(repo, {"commit", "-q", "-m", "base"});
    }
    return repo;
  }

  fs::path make_bare(const std::string& name) const {
    const fs::path bare = root / name;
    fs::create_directories(bare);
    git_ok(bare, {"init", "--bare", "-q"});
    return bare;
  }

  void commit_all(const fs::path& repo, const std::string& message) const {
    git_ok(repo, {"add", "-A"});
    git_ok(repo, {"commit", "-q", "-m", message});
  }

  std::string remote_head(const fs::path& bare, const std::string& ref = "refs/heads/main") const {
    return trim_ascii(git_ok(root, {"--git-dir", utf8(bare), "rev-parse", ref}));
  }
};

using Snap = std::shared_ptr<const GitSnapshot>;

const GitFile* find_file(const GitStatus& status, std::string_view path) {
  for (const GitFile& file : status.files)
    if (file.path == path) return &file;
  return nullptr;
}

const GitBranch* find_branch(const std::vector<GitBranch>& branches, std::string_view name) {
  for (const GitBranch& branch : branches)
    if (branch.name == name) return &branch;
  return nullptr;
}

GitAction make_action(GitOp op) {
  GitAction action;
  action.op = op;
  return action;
}

GitAction path_action(GitOp op, const std::string& path) {
  GitAction action = make_action(op);
  action.path = path;
  return action;
}

GitAction commit_action(const std::string& branch, const std::string& message) {
  GitAction action = make_action(GitOp::commit);
  action.branch = branch;
  action.text = message;
  return action;
}

GitAction text_action(GitOp op, const std::string& text) {
  GitAction action = make_action(op);
  action.text = text;
  return action;
}

Snap wait_refresh(GitService& service, GitRefresh kind = GitRefresh::full,
                  std::chrono::milliseconds limit = 10s) {
  const Snap before = service.snapshot();
  const std::uint64_t before_version = before->version;
  const GitRepoState before_state = before->state;
  bool saw_refreshing = false;
  service.refresh(kind);
  wait_until(
      [&] {
        const Snap now = service.snapshot();
        if (now->refreshing) saw_refreshing = true;
        return !now->refreshing &&
               (now->version != before_version || now->state != before_state ||
                saw_refreshing);
      },
      limit);
  return service.snapshot();
}

struct ActionResult {
  std::uint64_t id = 0;
  std::string refused;
  Snap snapshot;

  const GitResult* last() const {
    return snapshot != nullptr && snapshot->last.has_value() ? &*snapshot->last : nullptr;
  }
};

ActionResult run_action(GitService& service, const GitAction& action,
                        std::chrono::milliseconds limit = 10s) {
  ActionResult out;
  out.id = service.start(action, out.refused);
  if (out.id == 0) {
    out.snapshot = service.snapshot();
    return out;
  }
  const std::uint64_t id = out.id;
  wait_until(
      [&] {
        const Snap now = service.snapshot();
        return now->running == 0 && now->last.has_value() && now->last->id == id &&
               !now->refreshing;
      },
      limit);
  out.snapshot = service.snapshot();
  return out;
}

void require_ok(const ActionResult& result, const char* what = "") {
  INFO("action: " << what);
  INFO("refused: " << result.refused);
  REQUIRE(result.id != 0);
  REQUIRE(result.refused.empty());
  const GitResult* last = result.last();
  REQUIRE(last != nullptr);
  CHECK(last->ok);
  CHECK(last->error.kind == GitErrorKind::none);
}

Snap load_diff(GitService& service, const DiffRequest& request,
               std::chrono::milliseconds limit = 10s) {
  service.show_diff(request);
  wait_until(
      [&] {
        const Snap now = service.snapshot();
        return now->diff.has_value() && now->diff->request == request &&
               !now->diff->loading;
      },
      limit);
  return service.snapshot();
}

Snap load_commit(GitService& service, std::string_view oid,
                 std::chrono::milliseconds limit = 10s) {
  service.show_commit(oid);
  wait_until(
      [&] {
        const Snap now = service.snapshot();
        return now->commit.has_value() && now->commit->oid == std::string(oid) &&
               !now->commit->loading;
      },
      limit);
  return service.snapshot();
}

}  // namespace

