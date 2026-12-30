// Stand-in git.exe for GitService tests: call log, hangs, delayed commands, ownership error
// and scripted status. Never reads real repository data.
// Environment variables (none may start with GIT_, which the service removes):
//   NEXUS_FAKE_GIT_MODE      basic (default), dubious, hang-fetch, hang-commit, switch-slow-status
//   NEXUS_FAKE_GIT_LOG       append "call <pid> <args...>" and "done <pid> <code>" lines
//   NEXUS_FAKE_GIT_STARTED   overwrite with the pid when the target command begins
//   NEXUS_FAKE_GIT_SLOW_COMMAND / NEXUS_FAKE_GIT_DELAY_MS  sleep before a matching command
//   NEXUS_FAKE_GIT_OLD_DIR / NEXUS_FAKE_GIT_NEW_DIR  status output in switch-slow-status
#include "fake_util.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string lower_ascii(std::string text) {
  for (char& c : text)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return text;
}

std::string normalize_path(std::string text) {
  for (char& c : text)
    if (c == '\\') c = '/';
  text = lower_ascii(text);
  while (text.size() > 1 && text.back() == '/') text.pop_back();
  return text;
}

std::string resolve_path(const std::string& text) {
  std::error_code error;
  const std::filesystem::path raw = fake::path_from_utf8(text);
  const std::filesystem::path resolved = std::filesystem::weakly_canonical(raw, error);
  if (error) return normalize_path(text);
  const auto u8 = resolved.u8string();
  return normalize_path(std::string(u8.begin(), u8.end()));
}

bool same_path(const std::string& a, const std::string& b) {
  return !a.empty() && !b.empty() && resolve_path(a) == resolve_path(b);
}

void append_log(const std::string& path, const std::string& line) {
  fake::append_file(path, line);
}

void write_marker(const std::string& path, const std::string& text) {
  fake::overwrite_file(path, text);
}

std::size_t command_index(const std::vector<std::string>& args) {
  std::size_t i = 0;
  while (i < args.size()) {
    const std::string& a = args[i];
    if (a == "-c" || a == "-C" || a == "--git-dir" || a == "--work-tree" ||
        a == "--namespace") {
      i += 2;
      continue;
    }
    if (a == "--no-pager" || a == "--literal-pathspecs" || a == "--no-optional-locks" ||
        a == "--no-replace-objects" || a == "--no-lazy-fetch") {
      ++i;
      continue;
    }
    break;
  }
  return i;
}

std::string status_bytes(const std::string& untracked, bool staged = false) {
  std::string out = "# branch.oid 0123456789abcdef0123456789abcdef01234567";
  out.push_back('\0');
  out += "# branch.head main";
  out.push_back('\0');
  if (staged) {
    out += "1 M. N... 100644 100644 100644 "
           "0123456789abcdef0123456789abcdef01234567 "
           "0123456789abcdef0123456789abcdef01234567 staged.txt";
    out.push_back('\0');
  }
  if (!untracked.empty()) {
    out += "? " + untracked;
    out.push_back('\0');
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  fake::binary_streams();
  const std::vector<std::string> args = fake::arguments(argc, argv);
  const std::size_t command_at = command_index(args);
  const std::string command = command_at < args.size() ? args[command_at] : "";
  const std::string mode = fake::env("NEXUS_FAKE_GIT_MODE");
  const std::string log_path = fake::env("NEXUS_FAKE_GIT_LOG");
  const std::string started_path = fake::env("NEXUS_FAKE_GIT_STARTED");
  const std::string pid = std::to_string(fake::pid());

  std::string joined = command;
  for (std::size_t i = command_at + 1; i < args.size(); ++i) joined += " " + args[i];
  append_log(log_path, "call " + pid + " " + joined + "\n");
  auto finish = [&](int code) {
    append_log(log_path, "done " + pid + " " + std::to_string(code) + "\n");
    return code;
  };

  const std::string cwd = fake::current_directory();

  if (mode == "dubious") {
    if (command == "rev-parse") {
      fake::err(
          "fatal: detected dubious ownership in repository at 'C:/nexus-fake/repo'\n"
          "'C:/nexus-fake/repo' is owned by:\n"
          "\t'S-1-5-21-0'\n"
          "but the current user is:\n"
          "\t'S-1-5-21-1'\n"
          "To add an exception for this directory, call:\n"
          "\n"
          "\tgit config --global --add safe.directory C:/nexus-fake/repo\n");
      return finish(128);
    }
    return finish(0);
  }

  if (mode == "hang-fetch" && command == "fetch") {
    write_marker(started_path, pid);
    fake::sleep_ms(5000);
    return finish(0);
  }
  if (mode == "hang-commit" && command == "commit") {
    write_marker(started_path, pid);
    fake::sleep_ms(5000);
    return finish(0);
  }
  if (mode == "switch-slow-status" && command == "status") {
    const std::string old_dir = fake::env("NEXUS_FAKE_GIT_OLD_DIR");
    const std::string new_dir = fake::env("NEXUS_FAKE_GIT_NEW_DIR");
    if (same_path(cwd, old_dir)) {
      write_marker(started_path, pid);
      fake::sleep_ms(5000);
      fake::out(status_bytes("old.txt"));
      return finish(0);
    }
    if (same_path(cwd, new_dir)) {
      fake::out(status_bytes("new.txt"));
      return finish(0);
    }
  }

  const std::string slow_command = fake::env("NEXUS_FAKE_GIT_SLOW_COMMAND");
  if (!slow_command.empty() && command == slow_command) {
    const std::string delay = fake::env("NEXUS_FAKE_GIT_DELAY_MS");
    if (!delay.empty()) fake::sleep_ms(std::stoul(delay));
  }

  if (command == "rev-parse") {
    fake::out(cwd + "\n" + cwd + "/.git\n");
    return finish(0);
  }
  if (command == "status") {
    fake::out(status_bytes("", mode == "hang-commit"));
    return finish(0);
  }
  if (command == "remote") {
    fake::out("origin\n");
    return finish(0);
  }
  if (command == "for-each-ref") {
    const bool asks_tags = std::any_of(args.begin() + static_cast<std::ptrdiff_t>(command_at),
                                       args.end(), [](const std::string& a) {
                                         return a == "refs/tags" || a.starts_with("refs/tags/");
                                       });
    if (asks_tags) {
      const std::string tag_name = fake::env("NEXUS_FAKE_GIT_TAG");
      if (!tag_name.empty()) {
        std::string rec = tag_name;
        rec.push_back('\0');
        rec += "0123456789abcdef0123456789abcdef01234567";
        rec.push_back('\0');
        rec.push_back('\0');
        rec.push_back('\n');
        fake::out(rec);
      }
    }
    return finish(0);
  }
  // log, show and every mutation succeed with no output.
  return finish(0);
}
