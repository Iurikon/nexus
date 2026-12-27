// Pure git contract tests: parsing, argument construction, branch names, environment and
// failure wording. Spec: docs/design/source-control.md sections 2.2, 3, 4.1, 5 and checks 2-10.
#include "platform_support.h"
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nexus/git.h>
#include <nexus/process.h>

using namespace nexus;
namespace fs = std::filesystem;

namespace {

const std::string kOid = "0123456789abcdef0123456789abcdef01234567";
const std::string kOid2 = "89abcdef0123456789abcdef0123456789abcdef";

std::string with_nul(std::initializer_list<std::string_view> fields) {
  std::string out;
  for (const std::string_view field : fields) {
    out.append(field);
    out.push_back('\0');
  }
  return out;
}

std::string header(std::string_view name, std::string_view value) {
  std::string out = "# ";
  out += name;
  out += ' ';
  out += value;
  return out;
}

GitStatus parsed_status(std::string_view bytes) {
  GitStatus status;
  const bool ok = parse_git_status(bytes, status);
  INFO("status bytes: " << std::string(bytes));
  REQUIRE(ok);
  return status;
}

const GitFile* find_file(const GitStatus& status, std::string_view path) {
  for (const GitFile& file : status.files)
    if (file.path == path) return &file;
  return nullptr;
}

const GitFile& require_file(const GitStatus& status, std::string_view path) {
  const GitFile* file = find_file(status, path);
  INFO("path: " << std::string(path));
  REQUIRE(file != nullptr);
  return *file;
}

ProcessExit failed_exit(std::string stderr_text,
                        ProcessExit::Reason reason = ProcessExit::Reason::exited) {
  ProcessExit exit;
  exit.reason = reason;
  exit.code = reason == ProcessExit::Reason::exited ? 1 : 0;
  exit.stderr_tail = std::move(stderr_text);
  return exit;
}

struct TempDir {
  fs::path path;
  TempDir() {
    static int count = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() /
           ("nexus-git-pure-" + std::to_string(stamp) + "-" + std::to_string(++count));
    std::error_code error;
    fs::create_directories(path, error);
  }
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

void write_file(const fs::path& path, std::string_view text = "x") {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

std::string lower(std::string text) {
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
  return lower(sa) == lower(sb);
}

}  // namespace

// ---- Status parsing ------------------------------------------------------------------

TEST_CASE("check 2: initial branch and an untracked Unicode path with a space") {
  const std::string bytes = with_nul({"# branch.oid (initial)", "# branch.head main",
                                      "? \xC3\xBC b.txt"});
  const GitStatus status = parsed_status(bytes);
  CHECK(status.oid.empty());
  CHECK(status.branch == "main");
  CHECK(status.upstream.empty());
  CHECK_FALSE(status.upstream_gone);
  CHECK(status.ahead == 0);
  CHECK(status.behind == 0);
  CHECK(status.untracked_total == 1);
  REQUIRE(status.files.size() == 1);
  GitFile expected;
  expected.path = "\xC3\xBC b.txt";
  expected.untracked = true;
  CHECK(status.files[0] == expected);
}

TEST_CASE("check 3: rename record keeps both paths and maps staged and unstaged letters") {
  const std::string bytes =
      with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                "2 RM N... 100644 100644 100644 " + kOid + " " + kOid2 +
                    " R100 t 2.txt",
                "t.txt"});
  const GitStatus status = parsed_status(bytes);
  REQUIRE(status.files.size() == 1);
  const GitFile& file = status.files[0];
  CHECK(file.path == "t 2.txt");
  CHECK(file.old_path == "t.txt");
  CHECK(file.staged == GitChange::renamed);
  CHECK(file.unstaged == GitChange::modified);
  CHECK_FALSE(file.untracked);
  CHECK_FALSE(file.conflicted);
  CHECK_FALSE(file.submodule);
}

TEST_CASE("check 4: conflicts, detached HEAD, upstream gone and the untracked cap") {
  SUBCASE("u record is a conflict and keeps its code") {
    const std::string bytes =
        with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                  "u UU N... 100644 100644 100644 100644 " + kOid + " " + kOid2 + " " +
                      kOid + " conflicted file.txt"});
    const GitStatus status = parsed_status(bytes);
    REQUIRE(status.files.size() == 1);
    const GitFile& file = status.files[0];
    CHECK(file.path == "conflicted file.txt");
    CHECK(file.conflicted);
    CHECK(file.conflict == "UU");
    CHECK_FALSE(file.untracked);
    CHECK(file.staged == GitChange::none);
    CHECK(file.unstaged == GitChange::none);
    CHECK_FALSE(file.submodule);
  }

  SUBCASE("detached HEAD has an empty branch") {
    const GitStatus status =
        parsed_status(with_nul({header("branch.oid", kOid),
                                header("branch.head", "(detached)")}));
    CHECK(status.oid == kOid);
    CHECK(status.branch.empty());
    CHECK(status.files.empty());
    CHECK(status.untracked_total == 0);
  }

  SUBCASE("upstream without branch.ab is gone once there is a commit") {
    const GitStatus gone =
        parsed_status(with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                                header("branch.upstream", "origin/main")}));
    CHECK(gone.upstream == "origin/main");
    CHECK(gone.upstream_gone);
    CHECK(gone.ahead == 0);
    CHECK(gone.behind == 0);

    const GitStatus unborn =
        parsed_status(with_nul({header("branch.oid", "(initial)"),
                                header("branch.head", "main"),
                                header("branch.upstream", "origin/main")}));
    CHECK(unborn.oid.empty());
    CHECK(unborn.upstream == "origin/main");
    CHECK_FALSE(unborn.upstream_gone);
  }

  SUBCASE("branch.ab sets ahead and behind and clears upstream_gone") {
    const GitStatus status =
        parsed_status(with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                                header("branch.upstream", "origin/main"),
                                header("branch.ab", "+2 -1")}));
    CHECK(status.upstream == "origin/main");
    CHECK_FALSE(status.upstream_gone);
    CHECK(status.ahead == 2);
    CHECK(status.behind == 1);
  }

  SUBCASE("5001 untracked files keep 5000, count all 5001 and never cut tracked files") {
    std::string bytes = with_nul({header("branch.oid", kOid), header("branch.head", "main")});
    bytes += "1 .M N... 100644 100644 100644 " + kOid + " " + kOid + " tracked.txt";
    bytes.push_back('\0');
    for (int i = 1; i <= 5001; ++i) {
      bytes += "? f" + std::to_string(i) + ".txt";
      bytes.push_back('\0');
    }
    bytes += "! ignored.txt";  // ignored entries are skipped, not counted
    bytes.push_back('\0');
    const GitStatus status = parsed_status(bytes);
    CHECK(status.untracked_total == 5001);
    REQUIRE(status.files.size() == 5001);  // one tracked plus 5000 untracked
    CHECK(status.files[0].path == "tracked.txt");
    CHECK(status.files[0].unstaged == GitChange::modified);
    CHECK(status.files[5000].path == "f5000.txt");
    CHECK(status.files[5000].untracked);
    CHECK(find_file(status, "f5001.txt") == nullptr);
  }

  SUBCASE("empty, cut and malformed input return false and leave out unchanged") {
    GitStatus out;
    out.oid = "keep";
    out.branch = "keep";
    out.files.push_back(GitFile{.path = "keep"});
    auto check_unchanged = [&] {
      CHECK(out.oid == "keep");
      CHECK(out.branch == "keep");
      REQUIRE(out.files.size() == 1);
      CHECK(out.files[0].path == "keep");
    };
    CHECK_FALSE(parse_git_status("", out));
    check_unchanged();
    CHECK_FALSE(parse_git_status("# branch.oid " + kOid, out));  // no NUL
    check_unchanged();
    CHECK_FALSE(parse_git_status(with_nul({header("branch.oid", kOid)}) + "? cut.txt", out));
    check_unchanged();
    CHECK_FALSE(parse_git_status(
        with_nul({header("branch.oid", kOid), "1 ZM N... 100644 100644 100644 h h bad.txt"}),
        out));
    check_unchanged();
    CHECK_FALSE(parse_git_status(
        with_nul({header("branch.oid", kOid), "2 RM N... 100644 100644 100644 h h R100 only.txt"}),
        out));
    check_unchanged();
  }
}

TEST_CASE("status: all change letters, submodule, ignored entries, unknown headers, raw paths") {
  SUBCASE("single-record letter mapping") {
    const std::string bytes =
        with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                  header("branch.ignore me", "x"),
                  "1 .M N... 100644 100644 100644 h h mod.txt",
                  "1 M. N... 100644 100644 100644 h h staged-mod.txt",
                  "1 .A N... 000000 000000 100644 h h intent.txt",
                  "1 A. N... 000000 100644 100644 h h added.txt",
                  "1 .D N... 100644 100644 000000 h h deleted.txt",
                  "1 D. N... 100644 000000 000000 h h staged-deleted.txt",
                  "1 .T N... 100644 100644 100644 h h type.txt",
                  "1 T. N... 100644 100644 100644 h h staged-type.txt",
                  "1 .M S.M. 160000 160000 160000 h h submod.txt",
                  "! ignored.txt"});
    const GitStatus status = parsed_status(bytes);
    CHECK(status.untracked_total == 0);
    CHECK(require_file(status, "mod.txt").unstaged == GitChange::modified);
    CHECK(require_file(status, "mod.txt").staged == GitChange::none);
    CHECK(require_file(status, "staged-mod.txt").staged == GitChange::modified);
    CHECK(require_file(status, "staged-mod.txt").unstaged == GitChange::none);
    const GitFile& intent = require_file(status, "intent.txt");
    CHECK(intent.staged == GitChange::none);
    CHECK(intent.unstaged == GitChange::added);
    CHECK_FALSE(intent.untracked);
    CHECK(require_file(status, "added.txt").staged == GitChange::added);
    CHECK(require_file(status, "deleted.txt").unstaged == GitChange::deleted);
    CHECK(require_file(status, "staged-deleted.txt").staged == GitChange::deleted);
    CHECK(require_file(status, "type.txt").unstaged == GitChange::type_changed);
    CHECK(require_file(status, "staged-type.txt").staged == GitChange::type_changed);
    const GitFile& sub = require_file(status, "submod.txt");
    CHECK(sub.submodule);
    CHECK(sub.unstaged == GitChange::modified);
    CHECK(find_file(status, "ignored.txt") == nullptr);
  }

  SUBCASE("copy record uses the second record as old_path and maps C") {
    const std::string bytes =
        with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                  "2 C. N... 100644 100644 100644 " + kOid + " " + kOid2 +
                      " C75 new name.txt",
                  "old name.txt"});
    const GitStatus status = parsed_status(bytes);
    REQUIRE(status.files.size() == 1);
    CHECK(status.files[0].path == "new name.txt");
    CHECK(status.files[0].old_path == "old name.txt");
    CHECK(status.files[0].staged == GitChange::copied);
    CHECK(status.files[0].unstaged == GitChange::none);
    CHECK_FALSE(status.files[0].submodule);
  }

  SUBCASE("paths keep their bytes and need not be UTF-8") {
    const std::string bytes =
        with_nul({header("branch.oid", kOid), header("branch.head", "main"),
                  "? \xFF\xFE.txt"});
    const GitStatus status = parsed_status(bytes);
    REQUIRE(status.files.size() == 1);
    CHECK(status.files[0].path == std::string("\xFF\xFE.txt"));
    CHECK(status.files[0].untracked);
  }

  SUBCASE("constants match the contract") {
    CHECK(kGitMaxUntracked == 5000);
    CHECK(kGitMaxDiffBytes == 2u * 1024u * 1024u);
    CHECK(kGitMaxDiffLines == 20000);
    CHECK(kGitMaxDiffLineBytes == 4096);
  }
}

// ---- Diff parsing --------------------------------------------------------------------

TEST_CASE("check 5: diff markers, hunk numbering, CR, no-newline meta, binary and combined") {
  SUBCASE("outside-hunk lines, a removed line starting with dashes and binary markers") {
    std::string bytes;
    bytes += "diff --git a/f b/f\n";
    bytes += "index 1234567..89abcde 100644\n";
    bytes += "\n";
    bytes += "diff --cc g\n";
    bytes += "diff --combined h\n";
    bytes += "@@ -1,2 +1,1 @@\n";
    bytes += "--- x\n";
    bytes += " ctx\n";
    bytes += "Binary files a/b and b/b differ\n";
    bytes += "GIT binary patch\n";
    const GitDiff diff = parse_git_diff(bytes);
    REQUIRE(diff.lines.size() == 9);
    CHECK(diff.lines[0].kind == DiffLineKind::file);
    CHECK(diff.lines[0].text == "diff --git a/f b/f");
    CHECK(diff.lines[1].kind == DiffLineKind::meta);
    CHECK(diff.lines[1].text == "index 1234567..89abcde 100644");
    CHECK(diff.lines[2].kind == DiffLineKind::file);
    CHECK(diff.lines[2].text == "diff --cc g");
    CHECK(diff.lines[3].kind == DiffLineKind::file);
    CHECK(diff.lines[3].text == "diff --combined h");
    CHECK(diff.lines[4].kind == DiffLineKind::hunk);
    CHECK(diff.lines[4].text == "@@ -1,2 +1,1 @@");
    CHECK(diff.lines[5].kind == DiffLineKind::removed);
    CHECK(diff.lines[5].text == "-- x");
    CHECK(diff.lines[5].old_line == 1);
    CHECK(diff.lines[5].new_line == 0);
    CHECK(diff.lines[6].kind == DiffLineKind::context);
    CHECK(diff.lines[6].text == "ctx");
    CHECK(diff.lines[6].old_line == 2);
    CHECK(diff.lines[6].new_line == 1);
    CHECK(diff.lines[7].kind == DiffLineKind::meta);
    CHECK(diff.lines[7].text == "Binary files a/b and b/b differ");
    CHECK(diff.lines[8].kind == DiffLineKind::meta);
    CHECK(diff.lines[8].text == "GIT binary patch");
    CHECK(diff.binary);
    CHECK(diff.added == 0);
    CHECK(diff.removed == 1);
    CHECK_FALSE(diff.truncated);
  }

  SUBCASE("missing hunk counts are 1, no-newline meta counts for nothing, CR sets the flag") {
    std::string bytes = "@@ -1 +1,2 @@\n";
    bytes += " a\n";
    bytes += "\\ No newline at end of file\n";
    bytes += "+b\r\n";
    const GitDiff diff = parse_git_diff(bytes);
    REQUIRE(diff.lines.size() == 4);
    CHECK(diff.lines[0].kind == DiffLineKind::hunk);
    CHECK(diff.lines[1].kind == DiffLineKind::context);
    CHECK(diff.lines[1].text == "a");
    CHECK(diff.lines[1].old_line == 1);
    CHECK(diff.lines[1].new_line == 1);
    CHECK(diff.lines[2].kind == DiffLineKind::meta);
    CHECK(diff.lines[2].text == "\\ No newline at end of file");
    CHECK(diff.lines[3].kind == DiffLineKind::added);
    CHECK(diff.lines[3].text == "b");
    CHECK(diff.lines[3].old_line == 0);
    CHECK(diff.lines[3].new_line == 2);
    CHECK(diff.lines[3].carriage_return);
    CHECK(diff.added == 1);
    CHECK(diff.removed == 0);
  }

  SUBCASE("tabs stay, controls become spaces and invalid UTF-8 becomes U+FFFD") {
    std::string bytes = "@@ -0,0 +1,2 @@\n";
    bytes += "+a\r\n";
    bytes += "+b\t\x01\xFF\n";
    const GitDiff diff = parse_git_diff(bytes);
    REQUIRE(diff.lines.size() == 3);
    CHECK(diff.lines[1].text == "a");
    CHECK(diff.lines[1].carriage_return);
    CHECK(diff.lines[2].text == "b\t \xEF\xBF\xBD");
    CHECK_FALSE(diff.lines[2].carriage_return);
    CHECK(diff.added == 2);
  }

  SUBCASE("combined hunk strips every marker column and numbers only new lines") {
    std::string bytes = "diff --cc f\n";
    bytes += "@@@ -1,2 -1,2 +1,6 @@@\n";
    bytes += "--gone\n";
    bytes += "  ctx\n";
    bytes += "++a\n";
    bytes += "++b\n";
    bytes += "++c\n";
    bytes += "++d\n";
    bytes += "++e\n";
    const GitDiff diff = parse_git_diff(bytes);
    REQUIRE(diff.lines.size() == 9);
    CHECK(diff.lines[0].kind == DiffLineKind::file);
    CHECK(diff.lines[0].text == "diff --cc f");
    CHECK(diff.lines[1].kind == DiffLineKind::hunk);
    CHECK(diff.lines[1].text == "@@@ -1,2 -1,2 +1,6 @@@");
    CHECK(diff.lines[2].kind == DiffLineKind::removed);
    CHECK(diff.lines[2].text == "gone");
    CHECK(diff.lines[2].old_line == 0);
    CHECK(diff.lines[2].new_line == 0);
    CHECK(diff.lines[3].kind == DiffLineKind::context);
    CHECK(diff.lines[3].text == "ctx");
    CHECK(diff.lines[3].old_line == 0);
    CHECK(diff.lines[3].new_line == 1);
    const std::vector<std::string> added_text = {"a", "b", "c", "d", "e"};
    for (std::size_t i = 0; i < added_text.size(); ++i) {
      const DiffLine& line = diff.lines[4 + i];
      CHECK(line.kind == DiffLineKind::added);
      CHECK(line.text == added_text[i]);
      CHECK(line.old_line == 0);
      CHECK(line.new_line == static_cast<int>(2 + i));
    }
    CHECK(diff.added == 5);
    CHECK(diff.removed == 1);
  }

  SUBCASE("empty diff") {
    const GitDiff diff = parse_git_diff("");
    CHECK(diff.lines.empty());
    CHECK(diff.added == 0);
    CHECK(diff.removed == 0);
    CHECK_FALSE(diff.binary);
    CHECK_FALSE(diff.truncated);
  }
}

TEST_CASE("check 6: diff line limit and the 4096-byte line cap") {
  SUBCASE("20001 changed lines keep 20000 lines and set truncated") {
    std::string bytes = "@@ -0,0 +1,20001 @@\n";
    for (int i = 0; i < 20001; ++i) bytes += "+x\n";
    const GitDiff diff = parse_git_diff(bytes);
    CHECK(diff.truncated);
    CHECK(diff.lines.size() == kGitMaxDiffLines);
    CHECK(diff.added == static_cast<int>(kGitMaxDiffLines) - 1);
  }

  SUBCASE("exactly 20000 diff lines are not truncated") {
    std::string bytes = "@@ -0,0 +1,19999 @@\n";
    for (int i = 0; i < 19999; ++i) bytes += "+x\n";
    const GitDiff diff = parse_git_diff(bytes);
    CHECK_FALSE(diff.truncated);
    CHECK(diff.lines.size() == kGitMaxDiffLines);
    CHECK(diff.added == 19999);
  }

  SUBCASE("a 10000 byte line keeps 4096 bytes ending in three dots") {
    std::string bytes = "@@ -0,0 +1,2 @@\n";
    bytes += "+" + std::string(10000, 'x') + "\n";
    bytes += "+" + std::string(4096, 'y') + "\n";
    const GitDiff diff = parse_git_diff(bytes);
    REQUIRE(diff.lines.size() == 3);
    const std::string& long_text = diff.lines[1].text;
    CHECK(long_text.size() == kGitMaxDiffLineBytes);
    CHECK(long_text.ends_with("..."));
    CHECK(long_text.substr(0, kGitMaxDiffLineBytes - 3) ==
          std::string(kGitMaxDiffLineBytes - 3, 'x'));
    CHECK(diff.lines[2].text == std::string(4096, 'y'));
    CHECK_FALSE(diff.truncated);
  }

  SUBCASE("a cut between characters never splits UTF-8") {
    std::string content;
    for (int i = 0; i < 3000; ++i) content += "\xC3\xA9";
    const std::string bytes = "@@ -0,0 +1 @@\n+" + content + "\n";
    const GitDiff diff = parse_git_diff(bytes);
    REQUIRE(diff.lines.size() == 2);
    const std::string& text = diff.lines[1].text;
    CHECK(text.size() <= kGitMaxDiffLineBytes);
    CHECK(text.ends_with("..."));
    const std::size_t prefix = text.size() - 3;
    CHECK(prefix % 2 == 0);
    for (std::size_t i = 0; i < prefix; i += 2)
      CHECK(text.substr(i, 2) == "\xC3\xA9");
    CHECK_FALSE(diff.truncated);
  }

  SUBCASE("cut drops an incomplete last line and sets truncated") {
    const std::string bytes =
        "diff --git a/f b/f\n@@ -0,0 +1,2 @@\n+first\n+part";
    const GitDiff diff = parse_git_diff(bytes, true);
    CHECK(diff.truncated);
    CHECK(diff.added == 1);
    int added = 0;
    for (const DiffLine& line : diff.lines) {
      if (line.kind != DiffLineKind::added) continue;
      ++added;
      CHECK(line.text == "first");
    }
    CHECK(added == 1);
  }

  SUBCASE("cut sets truncated even when the input ends on a line break") {
    const std::string bytes = "diff --git a/f b/f\n@@ -0,0 +1 @@\n+one\n";
    const GitDiff diff = parse_git_diff(bytes, true);
    CHECK(diff.truncated);
    CHECK(diff.added == 1);
  }
}

// ---- Branches, log, show and display text -------------------------------------------

TEST_CASE("branches: five NUL fields then newline, and empty input") {
  auto record = [](std::string_view name, std::string_view oid, std::string_view head,
                   std::string_view upstream, std::string_view worktree) {
    return with_nul({name, oid, head, upstream, worktree}) + "\n";
  };
  const std::string bytes =
      record("main", kOid, "*", "origin/main", "C:/work/repo") +
      record("feat/x", kOid2, "", "", "C:/work/wt");
  std::vector<GitBranch> branches;
  branches.push_back(GitBranch{.name = "stale"});
  REQUIRE(parse_git_branches(bytes, branches));
  REQUIRE(branches.size() == 2);
  CHECK(branches[0].name == "main");
  CHECK(branches[0].oid == kOid);
  CHECK(branches[0].current);
  CHECK(branches[0].upstream == "origin/main");
  CHECK(branches[0].worktree == "C:/work/repo");
  CHECK(branches[1].name == "feat/x");
  CHECK(branches[1].oid == kOid2);
  CHECK_FALSE(branches[1].current);
  CHECK(branches[1].upstream.empty());
  CHECK(branches[1].worktree == "C:/work/wt");

  std::vector<GitBranch> empty_list;
  empty_list.push_back(GitBranch{.name = "stale"});
  CHECK(parse_git_branches("", empty_list));
  CHECK(empty_list.empty());
}

TEST_CASE("log: eight NUL fields per commit, display text, parents and time") {
  auto record = [](std::string_view oid, std::string_view short_oid,
                   std::string_view parents, std::string_view author,
                   std::string_view email, std::string_view time,
                   std::string_view refs, std::string_view subject) {
    return with_nul({oid, short_oid, parents, author, email, time, refs, subject});
  };
  const std::string bytes =
      record(kOid, "abcdef1", "", "Auth\x01or", "a@example.invalid", "1700000000",
             "HEAD -> main, origin/main", "Sub\xFFject") +
      record(kOid2, "89abcde", "p1 p2", "Second", "b@example.invalid", "0", "", "Plain");
  std::vector<GitCommit> commits;
  commits.push_back(GitCommit{.oid = "stale"});
  REQUIRE(parse_git_log(bytes, commits));
  REQUIRE(commits.size() == 2);
  CHECK(commits[0].oid == kOid);
  CHECK(commits[0].short_oid == "abcdef1");
  CHECK(commits[0].parents.empty());
  CHECK(commits[0].author == "Auth or");
  CHECK(commits[0].email == "a@example.invalid");
  CHECK(commits[0].time_s == 1700000000);
  CHECK(commits[0].refs == "HEAD -> main, origin/main");
  CHECK(commits[0].subject == "Sub\xEF\xBF\xBDject");
  CHECK(commits[1].oid == kOid2);
  CHECK(commits[1].short_oid == "89abcde");
  CHECK(commits[1].parents == std::vector<std::string>{"p1", "p2"});
  CHECK(commits[1].author == "Second");
  CHECK(commits[1].email == "b@example.invalid");
  CHECK(commits[1].time_s == 0);
  CHECK(commits[1].refs.empty());
  CHECK(commits[1].subject == "Plain");

  std::vector<GitCommit> empty_list;
  empty_list.push_back(GitCommit{.oid = "stale"});
  CHECK(parse_git_log("", empty_list));
  CHECK(empty_list.empty());
}

TEST_CASE("show: six NUL fields, CRLF message ending and the diff after them") {
  std::string bytes =
      with_nul({kOid, "p1 p2", "Author", "e@example.invalid", "1700000000",
                "Subject\r\n\r\nBody line\r\n\r\n"});
  bytes += "diff --git a/f b/f\n@@ -0,0 +1 @@\n+one\n";
  GitCommitDetails details;
  REQUIRE(parse_git_show(bytes, false, details));
  CHECK(details.commit.oid == kOid);
  CHECK(details.commit.short_oid.empty());
  CHECK(details.commit.refs.empty());
  CHECK(details.commit.parents == std::vector<std::string>{"p1", "p2"});
  CHECK(details.commit.author == "Author");
  CHECK(details.commit.email == "e@example.invalid");
  CHECK(details.commit.time_s == 1700000000);
  CHECK(details.message == "Subject\n\nBody line");
  CHECK(details.diff.added == 1);
  CHECK(details.diff.lines.size() == 3);
  CHECK(details.diff.lines[2].text == "one");

  GitCommitDetails cut_details;
  REQUIRE(parse_git_show(bytes, true, cut_details));
  CHECK(cut_details.diff.truncated);

  const std::string missing = std::string(kOid) + '\0';
  GitCommitDetails out;
  out.message = "keep";
  CHECK_FALSE(parse_git_show(missing, true, out));
  CHECK(out.message == "keep");
}

TEST_CASE("git_display_text turns controls into spaces and invalid UTF-8 into U+FFFD") {
  CHECK(git_display_text("plain ü") == "plain \xC3\xBC");
  CHECK(git_display_text("a\x01\n\rb") == "a   b");
  CHECK(git_display_text("a\xFF" "b") == "a\xEF\xBF\xBD" "b");
}

// ---- Arguments, branch names, environment and failures ------------------------------

TEST_CASE("check 7: global, diff and every action argument row are exact") {
  const std::vector<std::string> global_without_read = {
      "--no-pager",          "--literal-pathspecs",     "-c",
      "core.fsmonitor=false", "-c",                     "core.quotePath=false",
      "-c",                  "color.ui=false",          "-c",
      "gc.auto=0",           "-c",                      "maintenance.auto=false",
      "-c",                  "i18n.commitEncoding=UTF-8"};
  CHECK(git_global_args(false) == global_without_read);
  std::vector<std::string> global_read = global_without_read;
  global_read.insert(global_read.begin() + 2, "--no-optional-locks");
  CHECK(git_global_args(true) == global_read);

  const std::vector<std::string> diff_base = {
      "diff", "--no-color", "--no-ext-diff", "--no-textconv",
      "--submodule=short", "--find-renames", "--src-prefix=a/", "--dst-prefix=b/",
      "-U3"};
  {
    DiffRequest request;
    request.path = "src/a b.txt";
    request.side = DiffSide::unstaged;
    auto expected = diff_base;
    expected.insert(expected.end(), {"--", "src/a b.txt"});
    CHECK(git_diff_args(request) == expected);
  }
  {
    DiffRequest request;
    request.path = "src/a b.txt";
    request.side = DiffSide::unstaged;
    request.old_path = "old.txt";
    auto expected = diff_base;
    expected.insert(expected.end(), {"--", "src/a b.txt"});
    CHECK(git_diff_args(request) == expected);
  }
  {
    DiffRequest request;
    request.path = "src/a b.txt";
    request.side = DiffSide::staged;
    auto expected = diff_base;
    expected.insert(expected.end(), {"--cached", "--", "src/a b.txt"});
    CHECK(git_diff_args(request) == expected);
  }
  {
    DiffRequest request;
    request.path = "src/new name.txt";
    request.old_path = "src/old name.txt";
    request.side = DiffSide::staged;
    auto expected = diff_base;
    expected.insert(expected.end(),
                    {"--cached", "--", "src/new name.txt", "src/old name.txt"});
    CHECK(git_diff_args(request) == expected);
  }
  {
    DiffRequest request;
    request.path = "u.txt";
    request.old_path = "ignored-for-untracked.txt";
    request.side = DiffSide::untracked;
    auto expected = diff_base;
    expected.insert(expected.end(), {"--no-index", "--", "/dev/null", "u.txt"});
    CHECK(git_diff_args(request) == expected);
  }

  auto args = [](GitOp op) {
    GitAction action;
    action.op = op;
    return action;
  };

  CHECK(git_action_args(args(GitOp::init)) ==
        std::vector<std::vector<std::string>>{{"init", "-q"}});
  CHECK(git_action_args(args(GitOp::stage_all)) ==
        std::vector<std::vector<std::string>>{{"add", "-A", "--", "."}});
  CHECK(git_action_args(args(GitOp::unstage_all)) ==
        std::vector<std::vector<std::string>>{{"reset", "-q", "--", "."}});
  CHECK(git_action_args(args(GitOp::fetch)) ==
        std::vector<std::vector<std::string>>{{"fetch", "--no-progress"}});
  CHECK(git_action_args(args(GitOp::pull)) ==
        std::vector<std::vector<std::string>>{
            {"fetch", "--no-progress"},
            {"merge", "--ff-only", "--no-autostash", "--no-stat", "@{upstream}"}});
  CHECK(git_action_args(args(GitOp::commit)) ==
        std::vector<std::vector<std::string>>{
            {"commit", "-q", "--cleanup=whitespace", "-F", "-"}});

  {
    GitAction action = args(GitOp::stage);
    action.path = "a b.txt";
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{{"add", "-A", "--", "a b.txt"}});
    action.old_path = "old name.txt";
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{
              {"add", "-A", "--", "a b.txt", "old name.txt"}});
    action.path = "-x";
    action.old_path.clear();
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{{"add", "-A", "--", "-x"}});
  }
  {
    GitAction action = args(GitOp::unstage);
    action.path = "[x].txt";
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{{"reset", "-q", "--", "[x].txt"}});
    action.old_path = "x.txt";
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{
              {"reset", "-q", "--", "[x].txt", "x.txt"}});
  }
  {
    GitAction action = args(GitOp::discard);
    action.path = "deleted file.txt";
    CHECK(git_action_args(action) == std::vector<std::vector<std::string>>{
                                         {"restore", "--worktree", "--", "deleted file.txt"}});
    action.untracked = true;
    CHECK(git_action_args(action).empty());
  }
  {
    GitAction action = args(GitOp::create_branch);
    action.text = "feat/ü-1";
    CHECK(git_action_args(action) == std::vector<std::vector<std::string>>{
                                         {"switch", "--no-track", "-c", "feat/ü-1"}});
  }
  {
    GitAction action = args(GitOp::switch_branch);
    action.text = "main";
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{{"switch", "--no-guess", "--", "main"}});
  }
  {
    GitAction action = args(GitOp::push);
    action.branch = "main";
    action.remote = "origin";
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{
              {"push", "--porcelain", "--no-progress", "--", "origin",
               "refs/heads/main:refs/heads/main"}});
    action.set_upstream = true;
    CHECK(git_action_args(action) ==
          std::vector<std::vector<std::string>>{
              {"push", "--porcelain", "--no-progress", "--set-upstream", "--", "origin",
               "refs/heads/main:refs/heads/main"}});
  }
}

TEST_CASE("check 7 and 8: check_git_action refuses bad paths, names, messages and remotes") {
  auto action = [](GitOp op) {
    GitAction out;
    out.op = op;
    return out;
  };
  const std::vector<std::string> bad_paths = {
      "", "/absolute.txt", "C:/absolute.txt", "C:\\absolute.txt", "..", "a/../b",
      std::string("a\0b", 3)};
  for (const GitOp op : {GitOp::stage, GitOp::unstage, GitOp::discard}) {
    for (const std::string& path : bad_paths) {
      CAPTURE(op);
      CAPTURE(path);
      GitAction a = action(op);
      a.path = path;
      CHECK(check_git_action(a) == "That file is not in the repository.");
    }
  }
  for (const std::string& path : {"-x", "--option", "[x]*.txt", ":(top)", "a..b",
                                  "dir/..hidden"}) {
    CAPTURE(path);
    GitAction a = action(GitOp::stage);
    a.path = path;
    CHECK(check_git_action(a) == "");
  }
  CHECK(check_git_action(action(GitOp::init)) == "");
  CHECK(check_git_action(action(GitOp::stage_all)) == "");
  CHECK(check_git_action(action(GitOp::unstage_all)) == "");
  CHECK(check_git_action(action(GitOp::fetch)) == "");

  {
    GitAction a = action(GitOp::create_branch);
    a.text = "";
    CHECK(check_git_action(a) == "That is not a valid branch name.");
    a.text = "a b";
    CHECK(check_git_action(a) == "That is not a valid branch name.");
    a.text = "HEAD";
    CHECK(check_git_action(a) == "That is not a valid branch name.");
    a.text = "feat/ü-1";
    CHECK(check_git_action(a) == "");
  }
  {
    GitAction a = action(GitOp::switch_branch);
    a.text = "a..b";
    CHECK(check_git_action(a) == "That is not a valid branch name.");
    a.text = "main";
    CHECK(check_git_action(a) == "");
  }
  {
    GitAction a = action(GitOp::commit);
    a.text = "";
    CHECK(check_git_action(a) == "Enter a commit message.");
    a.text = "   \n\t";
    CHECK(check_git_action(a) == "Enter a commit message.");
    a.text = "message";
    a.branch = "main";
    CHECK(check_git_action(a) == "");
    a.branch.clear();  // detached commits are allowed
    CHECK(check_git_action(a) == "");
  }
  {
    GitAction a = action(GitOp::pull);
    a.branch = "";
    CHECK(check_git_action(a) == "Switch to a branch first.");
    a.branch = "main";
    CHECK(check_git_action(a) == "");
  }
  {
    GitAction a = action(GitOp::push);
    a.branch = "main";
    a.remote = "";
    CHECK(check_git_action(a) == "");
    a.remote = "origin";
    CHECK(check_git_action(a) == "");
    a.remote = "-origin";
    CHECK(check_git_action(a) == "Choose a remote.");
    a.remote = "--upload-pack=x";
    CHECK(check_git_action(a) == "Choose a remote.");
    a.branch = "";
    a.remote = "origin";
    CHECK(check_git_action(a) == "Switch to a branch first.");
    a.remote = "-origin";
    CHECK(check_git_action(a) == "Choose a remote.");  // remote is checked first
  }
}

TEST_CASE("check 8: valid_git_branch_name accepts and refuses the exact list") {
  for (const std::string& name :
       {"main", "feat/ü-1", "a", "feature-x", "release/v1.0", "a/b.c", "a.locked",
        "a.lock.c"}) {
    CAPTURE(name);
    CHECK(valid_git_branch_name(name));
  }
  for (const std::string& name :
       {"", "-x", "HEAD", "@", "a b", "a..b", "a/", "/a", "a//b", ".a", "a/.b",
        "a.lock", "a.", "@{-1}", "a~1", "a\\b", "a^b", "a:b", "a?b", "a*b", "a[b",
        "a\tb", "a\nb", "a/b.lock", "a.lock/b", "..", ".", "a@{b}", "a/b."}) {
    CAPTURE(name);
    CHECK_FALSE(valid_git_branch_name(name));
  }
  CHECK(valid_git_branch_name(std::string(200, 'a')));
  CHECK_FALSE(valid_git_branch_name(std::string(201, 'a')));
  std::string two_hundred;
  for (int i = 0; i < 100; ++i) two_hundred += "\xC3\xBC";
  CHECK(two_hundred.size() == 200);
  CHECK(valid_git_branch_name(two_hundred));
  CHECK_FALSE(valid_git_branch_name(two_hundred + "a"));
}

TEST_CASE("check 9: find_git walks PATH safely and git_environment filters and sets") {
  SUBCASE("find_git skips bad entries and the workspace, accepts PATH and quotes") {
    TempDir temp;
    const fs::path ws = temp.path / "ws";
    const fs::path good = temp.path / "good scripts";
    const fs::path later = temp.path / "later";
    const fs::path missing = temp.path / "missing dir";
    const std::string git_name = nexus_test::program_filename("git");
    auto make_git = [&](const fs::path& dir) {
      const fs::path p = dir / git_name;
      write_file(p);
      nexus_test::make_executable(p);
    };
    make_git(ws);
    make_git(ws / "sub");
    make_git(good);
    make_git(later);
    make_git(temp.path / "relbin");
#ifdef _WIN32
    std::string ws_entry = utf8(ws);
    for (char& c : ws_entry)
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    const std::string sep = ";";
    const std::string path_var = "Path";
#else
    const std::string ws_entry = utf8(ws);
    const std::string sep = ":";
    const std::string path_var = "PATH";
#endif
    const std::string path_value =
        sep + "relbin" + sep + "   " + sep + "\"" + utf8(missing) + "\"" + sep + ws_entry + sep +
        utf8(ws / "sub") + sep + "  \"" + utf8(good) + "\"  " + sep + utf8(later);
    const std::map<std::string, std::string> vars = {{path_var, path_value}};
    struct CurrentPathGuard {
      fs::path old;
      explicit CurrentPathGuard(const fs::path& next) : old(fs::current_path()) {
        fs::current_path(next);
      }
      ~CurrentPathGuard() {
        std::error_code ignored;
        fs::current_path(old, ignored);
      }
    };
    fs::path found;
    {
      CurrentPathGuard guard(temp.path);
      found = find_git(vars, ws);
    }
    CHECK(same_path(found, good / git_name));

    const std::map<std::string, std::string> only_workspace = {
        {"PATH", utf8(ws) + sep + utf8(ws / "sub")}};
    CHECK(find_git(only_workspace, ws).empty());

    const std::map<std::string, std::string> quoted_missing = {
        {"PATH", "\"" + utf8(missing) + "\""}};
    CHECK(find_git(quoted_missing, ws).empty());
    CHECK(find_git({}, ws).empty());
  }

  SUBCASE("git_environment removes GIT_*, keeps the allowlist and sets the eight values") {
    const std::map<std::string, std::string> input = {
        {"GIT_DIR", "C:/bad"},
        {"GIT_INDEX_FILE", "C:/bad-index"},
        {"GIT_WORK_TREE", "C:/bad-work"},
        {"GIT_COMMON_DIR", "C:/bad-common"},
        {"GIT_OBJECT_DIRECTORY", "C:/bad-objects"},
        {"GIT_CONFIG_PARAMETERS", "x"},
        {"GIT_CONFIG_GLOBAL", "C:/cfg"},
        {"GIT_CONFIG_NOSYSTEM", "1"},
        {"GIT_CEILING_DIRECTORIES", "C:/ceil"},
        {"GIT_ALLOW_PROTOCOL", "file"},
        {"GIT_ASKPASS", "ask"},
        {"GIT_SSH", "ssh"},
        {"GIT_SSH_COMMAND", "ssh -i k"},
        {"GIT_SSH_VARIANT", "ssh"},
        {"GIT_AUTHOR_NAME", "A"},
        {"GIT_AUTHOR_EMAIL", "a@example.invalid"},
        {"GIT_COMMITTER_NAME", "C"},
        {"GIT_COMMITTER_EMAIL", "c@example.invalid"},
        {"GIT_SSL_NO_VERIFY", "1"},
        {"GIT_PROXY_SSL_CERT", "x"},
        {"GIT_TERMINAL_PROMPT", "1"},
        {"PAGER", "less"},
        {"GIT_PAGER", "more"},
        {"USERPROFILE", "C:/Users/x"},
        {"Custom", "keep"},
        {"GIT_EDITOR", "vim"},
        {"LANGUAGE", "de"},
        {"LC_ALL", "C"},
        {"SSH_ASKPASS_REQUIRE", "never"},
        {"NoDefaultCurrentDirectoryInExePath", "0"}};
    const std::map<std::string, std::string> out = git_environment(input);
    CHECK(input.size() == 30);  // the input map is not changed
    for (const char* removed : {"GIT_DIR", "GIT_INDEX_FILE", "GIT_WORK_TREE",
                                "GIT_COMMON_DIR", "GIT_OBJECT_DIRECTORY",
                                "GIT_CONFIG_PARAMETERS"}) {
      CAPTURE(removed);
      CHECK(out.count(removed) == 0);
    }
    const std::vector<std::pair<std::string, std::string>> kept = {
        {"GIT_CONFIG_GLOBAL", "C:/cfg"},     {"GIT_CONFIG_NOSYSTEM", "1"},
        {"GIT_CEILING_DIRECTORIES", "C:/ceil"}, {"GIT_ALLOW_PROTOCOL", "file"},
        {"GIT_ASKPASS", "ask"},              {"GIT_SSH", "ssh"},
        {"GIT_SSH_COMMAND", "ssh -i k"},     {"GIT_SSH_VARIANT", "ssh"},
        {"GIT_AUTHOR_NAME", "A"},            {"GIT_AUTHOR_EMAIL", "a@example.invalid"},
        {"GIT_COMMITTER_NAME", "C"},         {"GIT_COMMITTER_EMAIL", "c@example.invalid"},
        {"GIT_SSL_NO_VERIFY", "1"},          {"GIT_PROXY_SSL_CERT", "x"},
        {"USERPROFILE", "C:/Users/x"},       {"Custom", "keep"}};
    for (const auto& [name, value] : kept) {
      CAPTURE(name);
      REQUIRE(out.count(name) == 1);
      CHECK(out.at(name) == value);
    }
    const std::vector<std::pair<std::string, std::string>> set_values = {
        {"GIT_TERMINAL_PROMPT", "0"},
        {"GIT_PAGER", "cat"},
        {"PAGER", "cat"},
        {"GIT_EDITOR", ":"},
        {"SSH_ASKPASS_REQUIRE", "force"},
        {"LC_ALL", "en_US.UTF-8"},
        {"LANGUAGE", "en"},
        {"NoDefaultCurrentDirectoryInExePath", "1"}};
    for (const auto& [name, value] : set_values) {
      CAPTURE(name);
      REQUIRE(out.count(name) == 1);
      CHECK(out.at(name) == value);
    }
  }

#ifdef _WIN32
  // Windows-only: environment variable names are case-insensitive and folded to canonical spelling.
  SUBCASE("git_environment folds variable case on Windows") {
    const std::map<std::string, std::string> input = {
        {"git_index_file", "C:/bad-index"},
        {"git_config_nosystem", "1"},
        {"git_terminal_prompt", "1"},
        {"pager", "less"},
        {"git_pager", "more"},
        {"Language", "de"},
        {"lc_all", "C"},
        {"ssh_askpass_require", "never"},
        {"nodefaultcurrentdirectoryinexepath", "0"}};
    const std::map<std::string, std::string> out = git_environment(input);
    auto ci_find = [&](std::string_view name) -> std::vector<std::string> {
      std::vector<std::string> values;
      const std::string wanted = lower(std::string(name));
      for (const auto& [key, value] : out)
        if (lower(key) == wanted) values.push_back(value);
      return values;
    };
    CHECK(ci_find("GIT_INDEX_FILE").empty());
    REQUIRE(ci_find("GIT_CONFIG_NOSYSTEM").size() == 1);
    CHECK(ci_find("GIT_CONFIG_NOSYSTEM")[0] == "1");
    for (const char* gone : {"git_terminal_prompt", "pager", "git_pager", "Language",
                             "lc_all", "ssh_askpass_require",
                             "nodefaultcurrentdirectoryinexepath"}) {
      CAPTURE(gone);
      CHECK(out.count(gone) == 0);
    }
  }
#endif
}

TEST_CASE("check 10: explain_git_failure maps every row and removes credentials") {
  auto explain = [](GitOp op, const ProcessExit& exit, std::string_view out = {}) {
    return explain_git_failure(op, exit, out);
  };
  auto expect = [&](GitOp op, const ProcessExit& exit, GitErrorKind kind,
                    std::string_view text, std::string_view detail = {},
                    std::optional<bool> check_detail = std::nullopt, std::string_view out = {}) {
    const GitError error = explain(op, exit, out);
    CHECK(error.kind == kind);
    CHECK(error.text == text);
    if (check_detail.value_or(!detail.empty())) CHECK(error.detail == detail);
    return error;
  };

  SUBCASE("reasons come before stderr and stdout") {
    expect(GitOp::push, failed_exit("Authentication failed", ProcessExit::Reason::cancelled),
           GitErrorKind::cancelled, "Cancelled.", "", false);
    for (const auto reason :
         {ProcessExit::Reason::total_timeout, ProcessExit::Reason::idle_timeout}) {
      const GitError error = expect(GitOp::fetch, failed_exit("Authentication failed", reason),
                                    GitErrorKind::timed_out,
                                    "Git took too long and was stopped.", "", false);
      CHECK(error.kind != GitErrorKind::none);
    }
    ProcessExit start;
    start.reason = ProcessExit::Reason::start_failed;
    start.error = "The system cannot find the file specified.";
    expect(GitOp::fetch, start, GitErrorKind::failed, "Could not start git.",
           "The system cannot find the file specified.");
  }

  SUBCASE("locked, identity, rejected and remote rejected") {
    expect(GitOp::stage,
           failed_exit("fatal: Unable to create 'C:/r/.git/index.lock': File exists.\n"),
           GitErrorKind::locked,
           "Another git process is using this repository. Try again in a moment.",
           "fatal: Unable to create 'C:/r/.git/index.lock': File exists.");
    expect(GitOp::stage, failed_exit("index.lock\n"), GitErrorKind::failed,
           "Git could not stage the file.", "index.lock");
    for (const char* text : {"Please tell me who you are",
                             "empty ident name (for <>) not allowed",
                             "unable to auto-detect email address"}) {
      CAPTURE(text);
      expect(GitOp::commit, failed_exit(std::string("fatal: ") + text + "\n"),
             GitErrorKind::missing_identity,
             "Git does not know your name and email. Set them in the Terminal tab, then "
             "commit again.");
    }
    expect(GitOp::push,
           failed_exit(" ! [rejected]        main -> main (fetch first)\n"
                       "error: failed to push some refs to 'C:/remote.git'\n"),
           GitErrorKind::rejected,
           "The remote has commits you do not have. Pull first, then push again.",
           "! [rejected]        main -> main (fetch first)\nerror: failed to push some refs to "
           "'C:/remote.git'");
    const std::string out_text = "remote: hook declined\n";
    const std::string err_text =
        "! [remote rejected] main -> main (pre-receive hook declined)\n"
        "error: failed to push some refs\n";
    const GitError remote_rejected =
        explain(GitOp::push, failed_exit(err_text), out_text);
    CHECK(remote_rejected.kind == GitErrorKind::rejected);
    CHECK(remote_rejected.text == "The remote refused the push.");
    const std::string out_trimmed = "remote: hook declined";
    const std::string err_trimmed =
        "! [remote rejected] main -> main (pre-receive hook declined)\n"
        "error: failed to push some refs";
    CHECK(remote_rejected.detail.starts_with(out_trimmed));
    CHECK(remote_rejected.detail.ends_with(err_trimmed));
    CHECK(remote_rejected.detail.find(out_trimmed) < remote_rejected.detail.find(err_trimmed));
    // [rejected] only maps for push.
    expect(GitOp::fetch, failed_exit(" ! [rejected] main -> main\n"), GitErrorKind::failed,
           "Git could not fetch.");
  }

  SUBCASE("fast-forward, overwrite, authentication and conflicts") {
    expect(GitOp::pull, failed_exit("fatal: Not possible to fast-forward, aborting.\n"),
           GitErrorKind::not_fast_forward,
           "Your branch and its upstream have both changed. Merge or rebase in the Terminal "
           "tab.");
    expect(GitOp::pull,
           failed_exit("error: Your local changes to the following files would be overwritten "
                       "by merge:\n\tf\n"),
           GitErrorKind::would_overwrite,
           "Your local changes would be overwritten. Commit or discard them first.");
    for (const char* text : {"Authentication failed", "could not read Username",
                             "could not read Password", "terminal prompts disabled",
                             "Permission denied (", "Host key verification failed"}) {
      CAPTURE(text);
      expect(GitOp::fetch, failed_exit(std::string("fatal: ") + text + " here\n"),
             GitErrorKind::authentication,
             "Could not sign in to the remote. Check your credentials in the Terminal tab.");
    }
    for (const char* text : {"unmerged files", "unresolved conflict", "while merging"}) {
      CAPTURE(text);
      expect(GitOp::commit, failed_exit(std::string("error: ") + text + "\n"),
             GitErrorKind::conflicts, "Finish the merge first.");
    }
  }

  SUBCASE("fallback verbs in enum order and stdout/detail rules") {
    const std::vector<std::pair<GitOp, std::string>> verbs = {
        {GitOp::init, "initialize the repository"},
        {GitOp::stage, "stage the file"},
        {GitOp::stage_all, "stage the files"},
        {GitOp::unstage, "unstage the file"},
        {GitOp::unstage_all, "unstage the files"},
        {GitOp::discard, "discard the changes"},
        {GitOp::commit, "commit"},
        {GitOp::create_branch, "create the branch"},
        {GitOp::switch_branch, "switch branches"},
        {GitOp::fetch, "fetch"},
        {GitOp::pull, "pull"},
        {GitOp::push, "push"}};
    for (const auto& [op, verb] : verbs) {
      CAPTURE(verb);
      expect(op, failed_exit("fatal: something else\n"), GitErrorKind::failed,
             "Git could not " + verb + ".", "fatal: something else");
    }
    expect(GitOp::fetch, failed_exit(""), GitErrorKind::failed, "Git could not fetch.",
           "fatal: only stdout", true, "  fatal: only stdout  \n");
    expect(GitOp::fetch, failed_exit(""), GitErrorKind::authentication,
           "Could not sign in to the remote. Check your credentials in the Terminal tab.",
           "Authentication failed", true, "Authentication failed\n");
    expect(GitOp::fetch, failed_exit("fatal: locked\n"), GitErrorKind::failed,
           "Git could not fetch.", "fatal: locked", true, "stdout is ignored\n");

    expect(GitOp::fetch,
           failed_exit("fatal: unable to access 'https://u:t@h/x': Authentication failed\n"),
           GitErrorKind::authentication,
           "Could not sign in to the remote. Check your credentials in the Terminal tab.",
           "fatal: unable to access 'https://h/x': Authentication failed");
    expect(GitOp::fetch, failed_exit("fatal: unable to access 'https://name:token@host/x'\n"),
           GitErrorKind::failed, "Git could not fetch.",
           "fatal: unable to access 'https://host/x'");
  }
}
