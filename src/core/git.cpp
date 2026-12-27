#include <nexus/git.h>

#include "platform.h"
#include "text_util.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <optional>

#include <nexus/config.h>

namespace nexus {
namespace {

namespace fs = std::filesystem;
using namespace std::string_view_literals;

bool take(std::string_view& input, char delimiter, std::string_view& field) {
  const auto end = input.find(delimiter);
  if (end == input.npos) return false;
  field = input.substr(0, end);
  input.remove_prefix(end + 1);
  return true;
}

template <std::size_t N>
bool fields(std::string_view& input, char delimiter, std::array<std::string_view, N>& out) {
  for (auto& field : out)
    if (!take(input, delimiter, field)) return false;
  return true;
}

template <typename T>
bool number(std::string_view input, T& out) {
  if (input.empty()) return false;
  const auto end = input.data() + input.size();
  const auto result = std::from_chars(input.data(), end, out);
  return result.ec == std::errc{} && result.ptr == end;
}

std::optional<GitChange> change(char c) {
  switch (c) {
    case '.': return GitChange::none;
    case 'M': return GitChange::modified;
    case 'A': return GitChange::added;
    case 'D': return GitChange::deleted;
    case 'R': return GitChange::renamed;
    case 'C': return GitChange::copied;
    case 'T': return GitChange::type_changed;
    default: return std::nullopt;
  }
}

bool status_header(std::string_view record, GitStatus& status, bool& has_ab) {
  record.remove_prefix(2);
  std::string_view name;
  if (!take(record, ' ', name))
    return record != "branch.oid" && record != "branch.head" &&
           record != "branch.upstream" && record != "branch.ab";
  if (name == "branch.oid" || name == "branch.head" || name == "branch.upstream") {
    if (record.empty()) return false;
    if (name == "branch.oid") status.oid = record == "(initial)" ? ""sv : record;
    if (name == "branch.head") status.branch = record == "(detached)" ? ""sv : record;
    if (name == "branch.upstream") status.upstream = record;
  } else if (name == "branch.ab") {
    std::string_view ahead;
    has_ab = take(record, ' ', ahead) && ahead.starts_with('+') && record.starts_with('-') &&
             number(ahead.substr(1), status.ahead) && number(record.substr(1), status.behind) &&
             status.ahead >= 0 && status.behind >= 0;
    return has_ab;
  }
  return true;
}

bool tracked_file(char kind, std::string_view record, std::string_view& bytes, GitFile& file) {
  const int count = kind == '1' ? 7 : kind == '2' ? 8 : 9;
  for (int i = 0; i < count; ++i) {
    std::string_view field;
    if (!take(record, ' ', field) || field.empty()) return false;
    if (i == 0) {
      if (field.size() != 2) return false;
      if (kind == 'u') {
        constexpr std::array codes{"DD"sv, "AU"sv, "UD"sv, "UA"sv, "DU"sv, "AA"sv, "UU"sv};
        if (std::ranges::find(codes, field) == codes.end()) return false;
        file.conflicted = true;
        file.conflict = field;
      } else {
        const auto staged = change(field[0]), unstaged = change(field[1]);
        if (!staged || !unstaged) return false;
        file.staged = *staged;
        file.unstaged = *unstaged;
      }
    }
    if (i == 1) file.submodule = !field.starts_with('N');
  }
  if (record.empty()) return false;
  file.path = record;
  if (kind == '2') {
    std::string_view old;
    if (!take(bytes, '\0', old) || old.empty()) return false;
    file.old_path = old;
  }
  return true;
}

std::string display(std::string_view text, bool keep_tabs = false) {
  auto wide = wide_from_utf8(text);
  for (auto& c : wide)
    if ((c < 32 || (c >= 127 && c <= 159)) && !(keep_tabs && c == '\t')) c = ' ';
  return utf8_from_wide(wide);
}

std::vector<std::string> parents(std::string_view text) {
  std::vector<std::string> result;
  std::string_view field;
  while (take(text, ' ', field))
    if (!field.empty()) result.emplace_back(field);
  if (!text.empty()) result.emplace_back(text);
  return result;
}

struct DiffRange {
  std::int64_t next = 0;
  int remaining = 0;

  int advance() {
    if (remaining > 0) --remaining;
    const auto line = next++;
    return line <= INT_MAX ? static_cast<int>(line) : 0;
  }
};

bool range(std::string_view text, char sign, DiffRange& out) {
  if (!text.starts_with(sign)) return false;
  text.remove_prefix(1);
  std::string_view start;
  out.remaining = 1;
  if (take(text, ',', start)) {
    if (!number(text, out.remaining) || out.remaining < 0) return false;
  } else {
    start = text;
  }
  int line = 0;
  if (!number(start, line) || line < 0) return false;
  out.next = line;
  return true;
}

struct Hunk {
  std::vector<DiffRange> old_sides;   // one per parent, so one per marker column
  DiffRange new_side;

  bool open() const {
    return new_side.remaining > 0 ||
           std::ranges::any_of(old_sides, [](const DiffRange& side) { return side.remaining > 0; });
  }

  bool read(std::string_view line) {
    const auto markers = line.find_first_not_of('@');
    if (markers == line.npos || markers < 2 || line[markers] != ' ') return false;
    const auto delimiter = line.substr(0, markers);
    line.remove_prefix(markers + 1);
    Hunk parsed;
    std::string_view field;
    for (std::size_t i = 0; i + 1 < markers; ++i) {
      DiffRange side;
      if (!take(line, ' ', field) || !range(field, '-', side)) return false;
      parsed.old_sides.push_back(side);
    }
    if (!take(line, ' ', field) || !range(field, '+', parsed.new_side) ||
        !line.starts_with(delimiter) ||
        (line.size() > markers && line[markers] != ' ')) return false;
    *this = std::move(parsed);
    return true;
  }

  bool read_line(std::string_view& line, DiffLine& result) {
    const auto columns = old_sides.size();
    // diff.suppressBlankEmpty leaves out the markers of an empty context line.
    const std::string blank(line.empty() ? columns : 0, ' ');
    if (!open() || (blank.empty() && line.size() < columns)) return false;
    const auto markers = blank.empty() ? line.substr(0, columns) : std::string_view(blank);
    if (markers.find_first_not_of(" +-") != markers.npos) return false;
    if (markers.find('+') != markers.npos) result.kind = DiffLineKind::added;
    else if (markers.find('-') != markers.npos) result.kind = DiffLineKind::removed;
    else result.kind = DiffLineKind::context;
    // A parent has a removed line if its column says '-', any other line if it is blank.
    const char present = result.kind == DiffLineKind::removed ? '-' : ' ';
    for (std::size_t i = 0; i < columns; ++i) {
      if (markers[i] != present) continue;
      const int old_line = old_sides[i].advance();
      if (columns == 1) result.old_line = old_line;
    }
    if (result.kind != DiffLineKind::removed) result.new_line = new_side.advance();
    line.remove_prefix(std::min(columns, line.size()));
    return true;
  }
};

bool control(unsigned char c) { return c < 32 || c == 127; }

bool relative_path(std::string_view path) {
  if (path.empty() || path.find('\0') != path.npos || path.starts_with('/') ||
      path.starts_with('\\')) return false;
  if (path.size() >= 2 && path[1] == ':' &&
      ((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z')))
    return false;
  while (!path.empty()) {
    const auto end = path.find_first_of("/\\");
    if (path.substr(0, end) == "..") return false;
    if (end == path.npos) break;
    path.remove_prefix(end + 1);
  }
  return true;
}

// As upper case where the system ignores the case of variable names.
std::string variable_key(std::string text) {
#ifdef _WIN32
  for (char& c : text)
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
#endif
  return text;
}

fs::path canonical_path(const fs::path& path) {
  std::error_code error;
  auto result = weakly_real_path(path, error);
  return error ? path.lexically_normal() : result;
}

bool within(const fs::path& base, const fs::path& path) {
  if (base.empty()) return false;
  auto part = path.begin();
  for (const auto& parent : base) {
    if (parent.empty()) continue;
    if (part == path.end() || !same_path_part(parent, *part)) return false;
    ++part;
  }
  return true;
}

std::string redact_urls(std::string text) {
  std::size_t offset = 0;
  while ((offset = text.find("://", offset)) != text.npos) {
    offset += 3;
    const auto end = text.find_first_of("/?# \t\r\n'\"<>\\", offset);
    const auto host = std::string_view(text).substr(offset, end == text.npos ? end : end - offset);
    const auto at = host.rfind('@');
    if (at != host.npos) text.erase(offset, at + 1);
  }
  return text;
}

}  // namespace

bool parse_git_status(std::string_view bytes, GitStatus& out) {
  if (bytes.empty()) return false;
  GitStatus parsed;
  bool has_ab = false;
  while (!bytes.empty()) {
    std::string_view record;
    if (!take(bytes, '\0', record) || record.size() < 3 || record[1] != ' ') return false;
    const char kind = record[0];
    if (kind == '#') {
      if (!status_header(record, parsed, has_ab)) return false;
      continue;
    }
    if (kind == '!') continue;
    record.remove_prefix(2);
    GitFile file;
    if (kind == '?') {
      if (++parsed.untracked_total > kGitMaxUntracked) continue;
      file.path = record;
      file.untracked = true;
    } else if ((kind != '1' && kind != '2' && kind != 'u') ||
               !tracked_file(kind, record, bytes, file)) {
      return false;
    }
    parsed.files.push_back(std::move(file));
  }
  parsed.upstream_gone = !parsed.oid.empty() && !parsed.upstream.empty() && !has_ab;
  out = std::move(parsed);
  return true;
}

bool parse_git_branches(std::string_view bytes, std::vector<GitBranch>& out) {
  std::vector<GitBranch> parsed;
  while (!bytes.empty()) {
    std::array<std::string_view, 5> f;
    if (!fields(bytes, '\0', f) || !bytes.starts_with('\n')) return false;
    bytes.remove_prefix(1);
    parsed.push_back({std::string(f[0]), std::string(f[1]), std::string(f[3]), f[2] == "*",
                      std::string(f[4])});
  }
  out = std::move(parsed);
  return true;
}

bool parse_git_tags(std::string_view bytes, std::vector<GitTag>& out) {
  std::vector<GitTag> parsed;
  while (!bytes.empty()) {
    std::array<std::string_view, 3> f;
    if (parsed.size() == kGitMaxTags || !fields(bytes, '\0', f) || !bytes.starts_with('\n') ||
        f[0].empty() || f[1].empty() || std::ranges::any_of(f, [](std::string_view field) {
          return field.find('\n') != field.npos || field.find('\r') != field.npos;
        })) return false;
    bytes.remove_prefix(1);
    parsed.push_back({std::string(f[0]), std::string(f[1]), std::string(f[2].empty() ? f[1] : f[2])});
  }
  out = std::move(parsed);
  return true;
}

bool parse_git_log(std::string_view bytes, std::vector<GitCommit>& out) {
  std::vector<GitCommit> parsed;
  while (!bytes.empty()) {
    std::array<std::string_view, 8> f;
    GitCommit commit;
    if (!fields(bytes, '\0', f) || !number(f[5], commit.time_s)) return false;
    commit.oid = f[0];
    commit.short_oid = f[1];
    commit.parents = parents(f[2]);
    commit.author = git_display_text(f[3]);
    commit.email = f[4];
    commit.refs = git_display_text(f[6]);
    commit.subject = git_display_text(f[7]);
    parsed.push_back(std::move(commit));
  }
  out = std::move(parsed);
  return true;
}

GitDiff parse_git_diff(std::string_view bytes, bool cut) {
  GitDiff diff;
  diff.truncated = cut;
  if (bytes.size() > kGitMaxDiffBytes) {
    bytes = bytes.substr(0, kGitMaxDiffBytes);
    cut = diff.truncated = true;
  }
  Hunk hunk;
  while (!bytes.empty()) {
    std::string_view line;
    const bool ended = take(bytes, '\n', line);
    if (!ended) {
      if (cut) break;
      line = bytes;
      bytes = {};
    }
    DiffLine parsed;
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
      parsed.carriage_return = ended;
    }
    if (line.empty() && !hunk.open()) continue;
    if (line.starts_with('@') && hunk.read(line)) {
      parsed.kind = DiffLineKind::hunk;
    } else if (line.starts_with("\\ No newline") || !hunk.read_line(line, parsed)) {
      hunk = line.starts_with("\\ No newline") ? hunk : Hunk{};
      if (line.starts_with("diff --git ") || line.starts_with("diff --cc ") ||
          line.starts_with("diff --combined ")) {
        parsed.kind = DiffLineKind::file;
      } else {
        parsed.kind = DiffLineKind::meta;
        if (line.starts_with("Binary files ") || line == "GIT binary patch") diff.binary = true;
      }
    }
    if (diff.lines.size() == kGitMaxDiffLines) {
      diff.truncated = true;
      break;
    }
    parsed.text = cut_text(display(line, true), kGitMaxDiffLineBytes);
    diff.added += parsed.kind == DiffLineKind::added;
    diff.removed += parsed.kind == DiffLineKind::removed;
    diff.lines.push_back(std::move(parsed));
  }
  return diff;
}

bool parse_git_show(std::string_view bytes, bool cut, GitCommitDetails& out) {
  std::array<std::string_view, 6> f;
  GitCommitDetails parsed;
  if (!fields(bytes, '\0', f) || !number(f[4], parsed.commit.time_s)) return false;
  parsed.commit.oid = f[0];
  parsed.commit.parents = parents(f[1]);
  parsed.commit.author = git_display_text(f[2]);
  parsed.commit.email = f[3];
  for (std::size_t i = 0; i < f[5].size(); ++i)
    if (f[5][i] != '\r' || i + 1 == f[5].size() || f[5][i + 1] != '\n')
      parsed.message += f[5][i];
  const auto subject = first_line(parsed.message);
  parsed.commit.subject = git_display_text(subject);
  while (parsed.message.ends_with('\n')) {
    parsed.message.pop_back();
    const auto last = parsed.message.rfind('\n');
    if (!trim(std::string_view(parsed.message).substr(last + 1)).empty()) break;
    if (last == std::string::npos) {
      parsed.message.clear();
      break;
    }
    parsed.message.resize(last + 1);
  }
  parsed.diff = parse_git_diff(bytes, cut);
  out = std::move(parsed);
  return true;
}

std::string git_display_text(std::string_view text) { return display(text); }

bool valid_git_branch_name(std::string_view name) {
  if (name.empty() || name.size() > 200 || name == "HEAD" || name == "@" ||
      name.starts_with('-') || name.ends_with('.') || name.ends_with('/') ||
      name.find("..") != name.npos || name.find("@{") != name.npos ||
      name.find_first_of(" ~^:?*[\\") != name.npos ||
      std::ranges::any_of(name, control)) return false;
  std::string_view part;
  while (take(name, '/', part))
    if (part.empty() || part.starts_with('.') || part.ends_with(".lock")) return false;
  return !name.empty() && !name.starts_with('.') && !name.ends_with(".lock");
}

bool valid_git_tag_name(std::string_view name) { return valid_git_branch_name(name); }

namespace {
using Version = std::array<int, 3>;

std::optional<Version> tag_version(std::string_view name) {
  Version version{};
  for (std::size_t i = 0; i < version.size(); ++i) {
    std::string_view part;
    if (i + 1 == version.size()) part = name;
    else if (!take(name, '.', part)) return std::nullopt;
    if (part.empty() || part.size() > 9 || (part.size() > 1 && part.front() == '0') ||
        !std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; }) ||
        !number(part, version[i])) return std::nullopt;
  }
  return version;
}
}  // namespace

bool is_version_tag(std::string_view name) { return tag_version(name).has_value(); }

std::string suggested_git_tag(const std::vector<GitTag>& tags) {
  Version latest{};
  for (const auto& tag : tags) {
    if (const auto version = tag_version(tag.name)) latest = std::max(latest, *version);
  }
  return std::to_string(latest[0]) + "." + std::to_string(latest[1]) + "." +
         std::to_string(latest[2] + 1);
}

std::string check_git_action(const GitAction& action) {
  switch (action.op) {
    case GitOp::stage:
    case GitOp::unstage:
    case GitOp::discard:
      if (!relative_path(action.path) ||
          (!action.old_path.empty() && !relative_path(action.old_path)))
        return "That file is not in the repository.";
      break;
    case GitOp::create_branch:
    case GitOp::switch_branch:
      if (!valid_git_branch_name(action.text)) return "That is not a valid branch name.";
      break;
    case GitOp::create_tag:
    case GitOp::push_tag:
      if (!valid_git_tag_name(action.text)) return "That is not a valid tag name.";
      if (action.op == GitOp::create_tag) {
        if (action.oid.empty()) return "There is no commit yet.";
      } else {
        if (action.remote.empty() || action.remote.starts_with('-') ||
            action.remote.find('\0') != action.remote.npos) return "Choose a remote.";
        if (action.oid.empty()) return "Choose a tag.";
      }
      break;
    case GitOp::commit:
      if (trim(action.text).empty()) return "Enter a commit message.";
      break;
    case GitOp::push:
      if (action.remote.starts_with('-') || action.remote.find('\0') != action.remote.npos)
        return "Choose a remote.";
      [[fallthrough]];
    case GitOp::pull:
      if (action.branch.empty()) return "Switch to a branch first.";
      break;
    default: break;
  }
  return {};
}

std::vector<std::string> git_global_args(bool read) {
  std::vector<std::string> args{"--no-pager", "--literal-pathspecs"};
  if (read) args.emplace_back("--no-optional-locks");
  args.insert(args.end(), {"-c", "core.fsmonitor=false", "-c", "core.quotePath=false",
                          "-c", "color.ui=false", "-c", "gc.auto=0", "-c", "maintenance.auto=false",
                          "-c", "i18n.commitEncoding=UTF-8"});
  return args;
}

std::vector<std::vector<std::string>> git_action_args(const GitAction& action) {
  switch (action.op) {
    case GitOp::init: return {{"init", "-q"}};
    case GitOp::stage:
    case GitOp::unstage: {
      std::vector<std::string> args{action.op == GitOp::stage ? "add" : "reset",
                                    action.op == GitOp::stage ? "-A" : "-q", "--", action.path};
      if (!action.old_path.empty()) args.push_back(action.old_path);
      return {std::move(args)};
    }
    case GitOp::stage_all: return {{"add", "-A", "--", "."}};
    case GitOp::unstage_all: return {{"reset", "-q", "--", "."}};
    case GitOp::discard:
      if (action.untracked) return {};
      return {{"restore", "--worktree", "--", action.path}};
    case GitOp::commit: return {{"commit", "-q", "--cleanup=whitespace", "-F", "-"}};
    case GitOp::create_branch: return {{"switch", "--no-track", "-c", action.text}};
    case GitOp::switch_branch: return {{"switch", "--no-guess", "--", action.text}};
    case GitOp::create_tag: return {{"tag", "--no-sign", "--", action.text, action.oid}};
    case GitOp::push_tag: {
      const auto ref = "refs/tags/" + action.text;
      return {{"push", "--porcelain", "--no-progress", "--no-follow-tags", "--",
               action.remote, ref + ":" + ref}};
    }
    case GitOp::fetch: return {{"fetch", "--no-progress"}};
    case GitOp::pull:
      return {{"fetch", "--no-progress"}, {"merge", "--ff-only", "--no-autostash", "--no-stat",
                                           "@{upstream}"}};
    case GitOp::push: {
      std::vector<std::string> args{"push", "--porcelain", "--no-progress"};
      if (action.set_upstream) args.emplace_back("--set-upstream");
      const auto ref = "refs/heads/" + action.branch;
      args.insert(args.end(), {"--", action.remote, ref + ":" + ref});
      return {std::move(args)};
    }
  }
  return {};
}

std::vector<std::string> git_diff_args(const DiffRequest& request) {
  std::vector<std::string> args{"diff", "--no-color", "--no-ext-diff", "--no-textconv",
                                "--submodule=short", "--find-renames", "--src-prefix=a/",
                                "--dst-prefix=b/", "-U3"};
  if (request.side == DiffSide::staged) args.emplace_back("--cached");
  if (request.side == DiffSide::untracked) args.emplace_back("--no-index");
  args.emplace_back("--");
  if (request.side == DiffSide::untracked) args.emplace_back("/dev/null");
  args.push_back(request.path);
  if (request.side == DiffSide::staged && !request.old_path.empty())
    args.push_back(request.old_path);
  return args;
}

fs::path find_git(const std::map<std::string, std::string>& vars, const fs::path& workspace) {
  const auto path = std::ranges::find_if(vars, [](const auto& var) {
    return same_variable_name(var.first, "PATH");
  });
  if (path == vars.end()) return {};
  const auto base = workspace.empty() ? workspace : canonical_path(workspace);
  std::string_view entries = path->second;
  while (!entries.empty()) {
    std::string_view entry;
    if (!take(entries, kPathListSeparator, entry)) {
      entry = entries;
      entries = {};
    }
    entry = trim(entry);
    if (entry.size() >= 2 && entry.starts_with('"') && entry.ends_with('"'))
      entry = entry.substr(1, entry.size() - 2);
    if (entry.empty() || entry.find('\0') != entry.npos) continue;
    const fs::path dir = path_from_utf8(entry);
    if (!dir.is_absolute() || within(base, canonical_path(dir))) continue;
    auto exe = dir / program_name("git");
    if (is_program(exe) && !within(base, canonical_path(exe))) return exe;
  }
  return {};
}

std::map<std::string, std::string> git_environment(const std::map<std::string, std::string>& vars) {
  constexpr std::array allowed{
      "GIT_CONFIG_GLOBAL"sv, "GIT_CONFIG_SYSTEM"sv, "GIT_CONFIG_NOSYSTEM"sv,
      "GIT_CEILING_DIRECTORIES"sv, "GIT_ALLOW_PROTOCOL"sv, "GIT_ASKPASS"sv, "GIT_SSH"sv,
      "GIT_SSH_COMMAND"sv, "GIT_SSH_VARIANT"sv, "GIT_AUTHOR_NAME"sv, "GIT_AUTHOR_EMAIL"sv,
      "GIT_COMMITTER_NAME"sv, "GIT_COMMITTER_EMAIL"sv};
  const std::map<std::string, std::string> settings{
      {"GIT_TERMINAL_PROMPT", "0"}, {"GIT_PAGER", "cat"}, {"PAGER", "cat"}, {"GIT_EDITOR", ":"},
      {"SSH_ASKPASS_REQUIRE", "force"}, {"LC_ALL", "en_US.UTF-8"}, {"LANGUAGE", "en"},
      {"NoDefaultCurrentDirectoryInExePath", "1"}};
  auto result = settings;
  for (const auto& [key, value] : vars) {
    const auto name = variable_key(key);
    if (name.starts_with("GIT_") && !name.starts_with("GIT_SSL_") &&
        !name.starts_with("GIT_PROXY_SSL_") && std::ranges::find(allowed, name) == allowed.end())
      continue;
    if (std::ranges::any_of(settings, [&](const auto& setting) {
          return variable_key(setting.first) == name;
        })) continue;
    result.emplace(key, value);
  }
  return result;
}

GitError explain_git_failure(GitOp op, const ProcessExit& exit, std::string_view stdout_text) {
  using Kind = GitErrorKind;
  using Reason = ProcessExit::Reason;
  const auto err = trim(exit.stderr_tail);
  const auto out = trim(stdout_text);
  const auto has = [&](std::string_view text) {
    return err.find(text) != err.npos || out.find(text) != out.npos;
  };
  auto failure = [&](Kind kind, std::string text) {
    return GitError{kind, std::move(text), redact_urls(std::string(err.empty() ? out : err))};
  };
  if (exit.reason == Reason::cancelled) return failure(Kind::cancelled, "Cancelled.");
  if (exit.reason == Reason::total_timeout || exit.reason == Reason::idle_timeout)
    return failure(Kind::timed_out, "Git took too long and was stopped.");
  if (exit.reason == Reason::start_failed)
    return {Kind::failed, "Could not start git.", redact_urls(std::string(trim(exit.error)))};
  if (has("index.lock") && has("File exists"))
    return failure(Kind::locked, "Another git process is using this repository. Try again in a moment.");
  if (has("Please tell me who you are") || has("empty ident name") ||
      has("unable to auto-detect email address"))
    return failure(Kind::missing_identity,
                   "Git does not know your name and email. Set them in the Terminal tab, then commit again.");
  if (op == GitOp::push && has("[rejected]"))
    return failure(Kind::rejected, "The remote has commits you do not have. Pull first, then push again.");
  if (op == GitOp::create_tag && has("already exists"))
    return failure(Kind::exists, "There is already a tag with this name.");
  if (op == GitOp::push_tag && has("[rejected]") && has("already exists"))
    return failure(Kind::exists, "The remote already has another tag with this name. Choose the next version.");
  if (op == GitOp::push_tag && exit.code == 0 && has("[up to date]"))
    return {Kind::exists, "The remote already has this tag. Nothing was pushed, so no release build starts.", {}};
  if ((op == GitOp::push || op == GitOp::push_tag) && has("[remote rejected]"))
    return {Kind::rejected, "The remote refused the push.",
            redact_urls(std::string(out) + (out.empty() || err.empty() ? "" : "\n") + std::string(err))};
  if (has("Not possible to fast-forward"))
    return failure(Kind::not_fast_forward,
                   "Your branch and its upstream have both changed. Merge or rebase in the Terminal tab.");
  if (has("would be overwritten by"))
    return failure(Kind::would_overwrite, "Your local changes would be overwritten. Commit or discard them first.");
  if (has("Authentication failed") || has("could not read Username") ||
      has("could not read Password") || has("terminal prompts disabled") ||
      has("Permission denied (") || has("Host key verification failed"))
    return failure(Kind::authentication,
                   "Could not sign in to the remote. Check your credentials in the Terminal tab.");
  if (has("unmerged files") || has("unresolved conflict") || has("while merging"))
    return failure(Kind::conflicts, "Finish the merge first.");
  constexpr std::array verbs{
      "initialize the repository", "stage the file", "stage the files", "unstage the file",
      "unstage the files", "discard the changes", "commit", "create the branch", "switch branches",
      "fetch", "pull", "push", "create the tag", "push the tag"};
  const auto index = static_cast<std::size_t>(op);
  return failure(Kind::failed, std::string("Git could not ") +
                                   (index < verbs.size() ? verbs[index] : "run") + ".");
}

}  // namespace nexus
