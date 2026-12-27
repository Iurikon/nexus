// Source Control window-free model tests: rows, selection, prompts, blocks, wording, polling
// and tab state. Spec: docs/design/source-control.md sections 2.4, 6 and checks 26-32.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <app/editor_tab.h>
#include <app/source_control_model.h>

using namespace nexus;
using namespace nexus::app;

namespace {

const std::string kOid = "0123456789abcdef0123456789abcdef01234567";

GitFile git_file(const std::string& path) {
  GitFile file;
  file.path = path;
  return file;
}

GitFile modified_file(const std::string& path, GitChange staged = GitChange::none,
                      GitChange unstaged = GitChange::none) {
  GitFile file = git_file(path);
  file.staged = staged;
  file.unstaged = unstaged;
  return file;
}

const FileRow* find_row(const std::vector<FileRow>& rows, FileSection section,
                        std::string_view path) {
  for (const FileRow& row : rows)
    if (row.section == section && row.path == path) return &row;
  return nullptr;
}

FileRow require_row(const std::vector<FileRow>& rows, FileSection section,
                    std::string_view path) {
  const FileRow* row = find_row(rows, section, path);
  INFO("section: " << static_cast<int>(section));
  INFO("path: " << std::string(path));
  REQUIRE(row != nullptr);
  return *row;
}

GitSnapshot ready_snapshot() {
  GitSnapshot snapshot;
  snapshot.workspace = "C:/work";
  snapshot.root = "C:/work";
  snapshot.state = GitRepoState::ready;
  snapshot.status.oid = kOid;
  snapshot.status.branch = "main";
  snapshot.status.upstream = "origin/main";
  snapshot.status.upstream_gone = false;
  snapshot.status.ahead = 1;
  snapshot.status.behind = 0;
  GitFile staged = modified_file("staged.txt", GitChange::modified, GitChange::none);
  GitFile changed = modified_file("changed.txt", GitChange::none, GitChange::modified);
  snapshot.status.files = {staged, changed};
  snapshot.remotes = {"origin"};
  snapshot.progress = GitProgress::none;
  return snapshot;
}

FileRow direct_row(FileSection section, const std::string& path) {
  FileRow row;
  row.section = section;
  row.path = path;
  row.name = path;
  return row;
}

std::optional<std::size_t> keep(const std::vector<FileRow>& now, const FileRow& selected,
                                std::size_t old_index) {
  return keep_selection(now, selected, old_index);
}

void check_tab(const EditorTabState& state, bool open, bool docked_in_centre,
               bool dock_pending, bool focus_pending) {
  CHECK(state.open == open);
  CHECK(state.docked_in_centre == docked_in_centre);
  CHECK(state.dock_pending == dock_pending);
  CHECK(state.focus_pending == focus_pending);
}

}  // namespace

// ---- Check 26: rows ------------------------------------------------------------------

TEST_CASE("check 26: rows, sections, letters, permissions, old paths and display names") {
  GitStatus status;
  status.oid = kOid;
  status.branch = "main";
  GitFile conflict = git_file("conflict.txt");
  conflict.conflicted = true;
  conflict.conflict = "UU";
  GitFile staged_mod = modified_file("staged.txt", GitChange::modified);
  GitFile changed_mod = modified_file("changed.txt", GitChange::none, GitChange::modified);
  GitFile both = modified_file("both.txt", GitChange::modified, GitChange::modified);
  both.old_path = "hidden-old.txt";
  GitFile untracked = git_file("new dir/u file.txt");
  untracked.untracked = true;
  GitFile nested = git_file("nested/");
  nested.untracked = true;
  GitFile intent = modified_file("intent.txt", GitChange::none, GitChange::added);
  GitFile staged_del = modified_file("gone-staged.txt", GitChange::deleted);
  GitFile changed_del = modified_file("gone.txt", GitChange::none, GitChange::deleted);
  GitFile changed_type = modified_file("type.txt", GitChange::none, GitChange::type_changed);
  GitFile submodule = modified_file("submod", GitChange::none, GitChange::modified);
  submodule.submodule = true;
  GitFile staged_rename = modified_file("renamed new.txt", GitChange::renamed);
  staged_rename.old_path = "renamed old.txt";
  GitFile rename_then_edit =
      modified_file("edit new.txt", GitChange::renamed, GitChange::modified);
  rename_then_edit.old_path = "edit old.txt";
  GitFile changed_rename = modified_file("work new.txt", GitChange::none, GitChange::renamed);
  changed_rename.old_path = "work old.txt";
  GitFile staged_copy = modified_file("copied.txt", GitChange::copied);
  staged_copy.old_path = "origin.txt";
  GitFile changed_copy = modified_file("work copy.txt", GitChange::none, GitChange::copied);
  changed_copy.old_path = "copy source.txt";
  GitFile weird = git_file("dir/\x01\xFF.txt");
  weird.untracked = true;
  GitFile unstaged_add = modified_file("added in worktree.txt", GitChange::none,
                                       GitChange::added);
  status.files = {conflict,     staged_mod,     changed_mod,   both,
                  untracked,    nested,         intent,        staged_del,
                  changed_del,  changed_type,   submodule,     staged_rename,
                  rename_then_edit, changed_rename, staged_copy, changed_copy,
                  weird,        unstaged_add};

  const std::vector<FileRow> rows = source_control_rows(status);
  CHECK(rows.size() == 20);
  std::vector<FileSection> sections;
  for (const FileRow& row : rows) sections.push_back(row.section);
  std::vector<FileSection> expected_sections;
  expected_sections.push_back(FileSection::conflicts);
  for (int i = 0; i < 6; ++i) expected_sections.push_back(FileSection::staged);
  for (int i = 0; i < 10; ++i) expected_sections.push_back(FileSection::changes);
  for (int i = 0; i < 3; ++i) expected_sections.push_back(FileSection::untracked);
  CHECK(sections == expected_sections);

  const std::vector<std::string> staged_order = {
      "staged.txt", "both.txt", "gone-staged.txt", "renamed new.txt", "edit new.txt",
      "copied.txt"};
  const std::vector<std::string> changes_order = {
      "changed.txt", "both.txt", "intent.txt", "gone.txt", "type.txt", "submod",
      "edit new.txt", "work new.txt", "work copy.txt", "added in worktree.txt"};
  const std::vector<std::string> untracked_order = {"new dir/u file.txt", "nested/",
                                                    "dir/\x01\xFF.txt"};
  {
    std::size_t i = 1;
    CHECK(rows[0].section == FileSection::conflicts);
    CHECK(rows[0].path == "conflict.txt");
    for (const std::string& path : staged_order) {
      CAPTURE(path);
      REQUIRE(i < rows.size());
      CHECK(rows[i].section == FileSection::staged);
      CHECK(rows[i].path == path);
      ++i;
    }
    for (const std::string& path : changes_order) {
      CAPTURE(path);
      REQUIRE(i < rows.size());
      CHECK(rows[i].section == FileSection::changes);
      CHECK(rows[i].path == path);
      ++i;
    }
    for (const std::string& path : untracked_order) {
      CAPTURE(path);
      REQUIRE(i < rows.size());
      CHECK(rows[i].section == FileSection::untracked);
      CHECK(rows[i].path == path);
      ++i;
    }
    CHECK(i == rows.size());
  }

  const FileRow conflict_row = require_row(rows, FileSection::conflicts, "conflict.txt");
  CHECK(conflict_row.letter == '!');
  CHECK(conflict_row.name == "conflict.txt");
  CHECK(conflict_row.folder.empty());
  CHECK(conflict_row.can_stage);
  CHECK_FALSE(conflict_row.can_unstage);
  CHECK_FALSE(conflict_row.can_discard);
  {
    const GitAction action = stage_action(conflict_row);
    CHECK(action.op == GitOp::stage);
    CHECK(action.path == "conflict.txt");
    CHECK(action.old_path.empty());
    CHECK_FALSE(action.untracked);
  }

  const FileRow staged_row = require_row(rows, FileSection::staged, "staged.txt");
  CHECK(staged_row.letter == 'M');
  CHECK_FALSE(staged_row.can_stage);
  CHECK(staged_row.can_unstage);
  CHECK_FALSE(staged_row.can_discard);
  {
    const GitAction action = unstage_action(staged_row);
    CHECK(action.op == GitOp::unstage);
    CHECK(action.path == "staged.txt");
    CHECK(action.old_path.empty());
    CHECK(diff_request(staged_row) ==
          DiffRequest{"staged.txt", "", DiffSide::staged});
  }

  const FileRow staged_deleted = require_row(rows, FileSection::staged, "gone-staged.txt");
  CHECK(staged_deleted.letter == 'D');
  CHECK(staged_deleted.can_unstage);
  CHECK_FALSE(staged_deleted.can_stage);
  const FileRow staged_rename_row =
      require_row(rows, FileSection::staged, "renamed new.txt");
  CHECK(staged_rename_row.letter == 'R');
  CHECK(staged_rename_row.old_path == "renamed old.txt");
  CHECK(staged_rename_row.can_unstage);
  CHECK_FALSE(staged_rename_row.can_discard);
  CHECK(diff_request(staged_rename_row) ==
        DiffRequest{"renamed new.txt", "renamed old.txt", DiffSide::staged});
  {
    const GitAction action = unstage_action(staged_rename_row);
    CHECK(action.op == GitOp::unstage);
    CHECK(action.path == "renamed new.txt");
    CHECK(action.old_path == "renamed old.txt");
  }
  const FileRow staged_copy_row = require_row(rows, FileSection::staged, "copied.txt");
  CHECK(staged_copy_row.letter == 'C');
  CHECK(staged_copy_row.old_path == "origin.txt");
  CHECK(staged_copy_row.can_unstage);
  {
    const GitAction unstage = unstage_action(staged_copy_row);
    CHECK(unstage.op == GitOp::unstage);
    CHECK(unstage.path == "copied.txt");
    CHECK(unstage.old_path.empty());
    const GitAction stage = stage_action(staged_copy_row);
    CHECK(stage.op == GitOp::stage);
    CHECK(stage.path == "copied.txt");
    CHECK(stage.old_path.empty());
  }

  const FileRow changed_row = require_row(rows, FileSection::changes, "changed.txt");
  CHECK(changed_row.letter == 'M');
  CHECK(changed_row.can_stage);
  CHECK_FALSE(changed_row.can_unstage);
  CHECK(changed_row.can_discard);
  CHECK(diff_request(changed_row) ==
        DiffRequest{"changed.txt", "", DiffSide::unstaged});
  {
    const GitAction stage = stage_action(changed_row);
    CHECK(stage.op == GitOp::stage);
    CHECK(stage.path == "changed.txt");
    CHECK(stage.old_path.empty());
    CHECK_FALSE(stage.untracked);
    const GitAction discard = discard_action(changed_row);
    CHECK(discard.op == GitOp::discard);
    CHECK(discard.path == "changed.txt");
    CHECK(discard.old_path.empty());
    CHECK_FALSE(discard.untracked);
  }

  const FileRow both_staged = require_row(rows, FileSection::staged, "both.txt");
  const FileRow both_changed = require_row(rows, FileSection::changes, "both.txt");
  CHECK(both_staged.old_path.empty());
  CHECK(both_changed.old_path.empty());
  CHECK(both_staged.letter == 'M');
  CHECK(both_changed.letter == 'M');
  CHECK(both_changed.can_stage);
  CHECK(both_changed.can_discard);

  const FileRow edit_staged = require_row(rows, FileSection::staged, "edit new.txt");
  const FileRow edit_changed = require_row(rows, FileSection::changes, "edit new.txt");
  CHECK(edit_staged.old_path == "edit old.txt");
  CHECK(edit_changed.old_path.empty());

  const FileRow intent_row = require_row(rows, FileSection::changes, "intent.txt");
  CHECK(intent_row.letter == 'A');
  CHECK(intent_row.can_stage);
  CHECK_FALSE(intent_row.can_discard);
  const FileRow added_row = require_row(rows, FileSection::changes, "added in worktree.txt");
  CHECK(added_row.letter == 'A');
  CHECK(added_row.can_stage);
  CHECK_FALSE(added_row.can_discard);

  const FileRow deleted_row = require_row(rows, FileSection::changes, "gone.txt");
  CHECK(deleted_row.letter == 'D');
  CHECK(deleted_row.can_stage);
  CHECK(deleted_row.can_discard);
  const FileRow type_row = require_row(rows, FileSection::changes, "type.txt");
  CHECK(type_row.letter == 'T');
  CHECK(type_row.can_stage);
  CHECK(type_row.can_discard);
  const FileRow sub_row = require_row(rows, FileSection::changes, "submod");
  CHECK(sub_row.letter == 'M');
  CHECK(sub_row.can_stage);
  CHECK_FALSE(sub_row.can_discard);
  const FileRow changed_rename_row = require_row(rows, FileSection::changes, "work new.txt");
  CHECK(changed_rename_row.letter == 'R');
  CHECK(changed_rename_row.old_path == "work old.txt");
  CHECK(changed_rename_row.can_stage);
  CHECK_FALSE(changed_rename_row.can_discard);
  {
    const GitAction action = stage_action(changed_rename_row);
    CHECK(action.op == GitOp::stage);
    CHECK(action.path == "work new.txt");
    CHECK(action.old_path == "work old.txt");
  }
  const FileRow changed_copy_row = require_row(rows, FileSection::changes, "work copy.txt");
  CHECK(changed_copy_row.letter == 'C');
  CHECK(changed_copy_row.old_path == "copy source.txt");
  CHECK(changed_copy_row.can_stage);
  CHECK_FALSE(changed_copy_row.can_discard);
  CHECK(stage_action(changed_copy_row).old_path.empty());

  const FileRow untracked_row =
      require_row(rows, FileSection::untracked, "new dir/u file.txt");
  CHECK(untracked_row.letter == '?');
  CHECK(untracked_row.name == "u file.txt");
  CHECK(untracked_row.folder == "new dir");
  CHECK(untracked_row.can_stage);
  CHECK_FALSE(untracked_row.can_unstage);
  CHECK(untracked_row.can_discard);
  CHECK(diff_request(untracked_row) ==
        DiffRequest{"new dir/u file.txt", "", DiffSide::untracked});
  {
    const GitAction stage = stage_action(untracked_row);
    CHECK(stage.op == GitOp::stage);
    CHECK(stage.path == "new dir/u file.txt");
    CHECK_FALSE(stage.untracked);
    const GitAction discard = discard_action(untracked_row);
    CHECK(discard.op == GitOp::discard);
    CHECK(discard.path == "new dir/u file.txt");
    CHECK(discard.untracked);
  }

  const FileRow nested_row = require_row(rows, FileSection::untracked, "nested/");
  CHECK(nested_row.letter == '?');
  CHECK(nested_row.name == "nested/");
  CHECK(nested_row.folder.empty());
  CHECK_FALSE(nested_row.can_stage);
  CHECK_FALSE(nested_row.can_unstage);
  CHECK_FALSE(nested_row.can_discard);
  CHECK_FALSE(diff_request(nested_row).has_value());

  const FileRow weird_row = require_row(rows, FileSection::untracked, "dir/\x01\xFF.txt");
  CHECK(weird_row.path == "dir/\x01\xFF.txt");
  CHECK(weird_row.name == " \xEF\xBF\xBD.txt");
  CHECK(weird_row.folder == "dir");

  CHECK(std::string(section_title(FileSection::conflicts)) == "CONFLICTS");
  CHECK(std::string(section_title(FileSection::staged)) == "STAGED");
  CHECK(std::string(section_title(FileSection::changes)) == "CHANGES");
  CHECK(std::string(section_title(FileSection::untracked)) == "UNTRACKED");
}

// ---- Check 27: keep_selection --------------------------------------------------------

TEST_CASE("check 27: keep_selection moves to the next row, the previous row, or nullopt") {
  SUBCASE("staging the first of two changed files selects the second") {
    GitStatus before_status;
    before_status.files = {modified_file("a.txt", GitChange::none, GitChange::modified),
                           modified_file("b.txt", GitChange::none, GitChange::modified)};
    const std::vector<FileRow> before_rows = source_control_rows(before_status);
    REQUIRE(before_rows.size() == 2);
    REQUIRE(before_rows[0].path == "a.txt");
    const FileRow selected = before_rows[0];

    GitStatus after_status;
    GitFile staged = modified_file("a.txt", GitChange::modified);
    staged.untracked = false;
    after_status.files = {staged,
                          modified_file("b.txt", GitChange::none, GitChange::modified)};
    const std::vector<FileRow> after_rows = source_control_rows(after_status);
    REQUIRE(after_rows.size() == 2);
    const auto index = keep(after_rows, selected, 0);
    REQUIRE(index.has_value());
    CHECK(*index == 1);
    CHECK(after_rows[*index].section == FileSection::changes);
    CHECK(after_rows[*index].path == "b.txt");
  }

  SUBCASE("staging the last of two changed files selects the one before") {
    GitStatus before_status;
    before_status.files = {modified_file("a.txt", GitChange::none, GitChange::modified),
                           modified_file("b.txt", GitChange::none, GitChange::modified)};
    const std::vector<FileRow> before_rows = source_control_rows(before_status);
    REQUIRE(before_rows.size() == 2);
    REQUIRE(before_rows[1].path == "b.txt");
    const FileRow selected = before_rows[1];

    GitStatus after_status;
    after_status.files = {modified_file("a.txt", GitChange::none, GitChange::modified),
                          modified_file("b.txt", GitChange::modified)};
    const std::vector<FileRow> after_rows = source_control_rows(after_status);
    REQUIRE(after_rows.size() == 2);
    const auto index = keep(after_rows, selected, 1);
    REQUIRE(index.has_value());
    CHECK(*index == 1);
    CHECK(after_rows[*index].section == FileSection::changes);
    CHECK(after_rows[*index].path == "a.txt");
  }

  SUBCASE("an empty list gives nullopt") {
    const FileRow selected = direct_row(FileSection::changes, "a.txt");
    CHECK_FALSE(keep({}, selected, 0).has_value());
  }

  SUBCASE("the rule order of the same section and path fallbacks") {
    const FileRow selected = direct_row(FileSection::changes, "a.txt");
    {
      const std::vector<FileRow> now = {direct_row(FileSection::changes, "b.txt"),
                                        direct_row(FileSection::changes, "a.txt")};
      CHECK(keep(now, selected, 0) == std::optional<std::size_t>(1));
    }
    {
      const std::vector<FileRow> now = {direct_row(FileSection::changes, "a.txt"),
                                        direct_row(FileSection::changes, "b.txt"),
                                        direct_row(FileSection::changes, "c.txt")};
      CHECK(keep(now, direct_row(FileSection::changes, "gone.txt"), 1) ==
            std::optional<std::size_t>(1));
    }
    {
      // old_index is not in the selected section, so the last row of that section wins.
      const std::vector<FileRow> now = {direct_row(FileSection::staged, "a.txt"),
                                        direct_row(FileSection::changes, "b.txt"),
                                        direct_row(FileSection::changes, "c.txt")};
      CHECK(keep(now, selected, 0) == std::optional<std::size_t>(2));
    }
    {
      // old_index out of range also falls back to the last row of the section.
      const std::vector<FileRow> now = {direct_row(FileSection::staged, "x.txt"),
                                        direct_row(FileSection::changes, "b.txt")};
      CHECK(keep(now, selected, 99) == std::optional<std::size_t>(1));
    }
    {
      // The last row of the section is checked before the same path in another section.
      const std::vector<FileRow> now = {direct_row(FileSection::staged, "a.txt"),
                                        direct_row(FileSection::changes, "b.txt")};
      CHECK(keep(now, selected, 0) == std::optional<std::size_t>(1));
    }
    {
      // No rows left in the old section: the same path in another section wins over row 0.
      const std::vector<FileRow> now = {direct_row(FileSection::staged, "x.txt"),
                                        direct_row(FileSection::staged, "a.txt")};
      CHECK(keep(now, selected, 0) == std::optional<std::size_t>(1));
    }
    {
      // Nothing matches: row 0.
      const std::vector<FileRow> now = {direct_row(FileSection::staged, "x.txt")};
      CHECK(keep(now, selected, 0) == std::optional<std::size_t>(0));
    }
  }
}

// ---- Check 28: discard prompts -------------------------------------------------------

TEST_CASE("check 28: discard prompts have the exact texts and name the path") {
  SUBCASE("tracked discard") {
    GitStatus status;
    status.files = {modified_file("src/a.txt", GitChange::none, GitChange::modified)};
    const std::vector<FileRow> rows = source_control_rows(status);
    const FileRow& row = require_row(rows, FileSection::changes, "src/a.txt");
    const DiscardPrompt prompt = discard_prompt(row, status);
    CHECK(prompt.title == "Discard changes?");
    CHECK(prompt.text ==
          "Discard the unstaged changes in src/a.txt? This cannot be undone.");
    CHECK(prompt.button == "Discard");
  }

  SUBCASE("tracked discard that is also staged says the staged changes are kept") {
    GitStatus status;
    status.files = {modified_file("src/a.txt", GitChange::modified, GitChange::modified)};
    const std::vector<FileRow> rows = source_control_rows(status);
    const FileRow& row = require_row(rows, FileSection::changes, "src/a.txt");
    const DiscardPrompt prompt = discard_prompt(row, status);
    CHECK(prompt.title == "Discard changes?");
    CHECK(prompt.text ==
          "Discard the unstaged changes in src/a.txt? This cannot be undone. The staged "
          "changes are kept.");
    CHECK(prompt.button == "Discard");
  }

  SUBCASE("untracked delete names the path and uses display text") {
    GitStatus status;
    GitFile plain = git_file("notes file.txt");
    plain.untracked = true;
    GitFile nested = git_file("dir/x.txt");
    nested.untracked = true;
    GitFile odd = git_file("a\x01" "b.txt");
    odd.untracked = true;
    status.files = {plain, nested, odd};
    const std::vector<FileRow> rows = source_control_rows(status);
    {
      const FileRow& row = require_row(rows, FileSection::untracked, "notes file.txt");
      const DiscardPrompt prompt = discard_prompt(row, status);
      CHECK(prompt.title == "Delete untracked file?");
      CHECK(prompt.text ==
            "notes file.txt is not in git. Delete it from disk? This cannot be undone.");
      CHECK(prompt.button == "Delete file");
    }
    {
      const FileRow& row = require_row(rows, FileSection::untracked, "dir/x.txt");
      const DiscardPrompt prompt = discard_prompt(row, status);
      CHECK(prompt.title == "Delete untracked file?");
      CHECK(prompt.text ==
            "dir/x.txt is not in git. Delete it from disk? This cannot be undone.");
      CHECK(prompt.button == "Delete file");
    }
    {
      const FileRow& row = require_row(rows, FileSection::untracked, "a\x01" "b.txt");
      const DiscardPrompt prompt = discard_prompt(row, status);
      CHECK(prompt.text ==
            "a b.txt is not in git. Delete it from disk? This cannot be undone.");
    }
  }
}

// ---- Check 29: action blocks ---------------------------------------------------------

namespace {

void check_all_blocks(const ActionBlocks& blocks, std::string_view expected) {
  CHECK(blocks.stage_all == expected);
  CHECK(blocks.unstage_all == expected);
  CHECK(blocks.commit == expected);
  CHECK(blocks.create_branch == expected);
  CHECK(blocks.switch_branch == expected);
  CHECK(blocks.fetch == expected);
  CHECK(blocks.pull == expected);
  CHECK(blocks.push == expected);
}

void check_all_enabled(const ActionBlocks& blocks) { check_all_blocks(blocks, ""); }

}  // namespace

TEST_CASE("check 29: every action block reason, and the order of reasons") {
  SUBCASE("running blocks every action first") {
    GitSnapshot snap = ready_snapshot();
    snap.running = 42;
    GitFile conflict = git_file("c.txt");
    conflict.conflicted = true;
    snap.status.files.push_back(conflict);
    snap.remotes.clear();
    snap.progress = GitProgress::rebase;
    check_all_blocks(action_blocks(snap, true, ""), "Wait for the current git command.");
  }

  SUBCASE("the baseline ready snapshot enables every action") {
    const GitSnapshot snap = ready_snapshot();
    check_all_enabled(action_blocks(snap, false, "message"));
  }

  SUBCASE("a conflict blocks stage_all, unstage_all and commit first") {
    GitSnapshot snap = ready_snapshot();
    GitFile conflict = git_file("c.txt");
    conflict.conflicted = true;
    conflict.conflict = "UU";
    snap.status.files.push_back(conflict);
    const ActionBlocks blocks = action_blocks(snap, false, "message");
    CHECK(blocks.stage_all == "Resolve the conflicts first.");
    CHECK(blocks.unstage_all == "Resolve the conflicts first.");
    CHECK(blocks.commit == "Resolve the conflicts first.");
    CHECK(blocks.create_branch.empty());
    CHECK(blocks.switch_branch.empty());
    CHECK(blocks.fetch.empty());
    CHECK(blocks.pull.empty());
    CHECK(blocks.push.empty());

    // Conflict wins over progress and a blank message.
    snap.progress = GitProgress::rebase;
    snap.status.files = {conflict};
    const ActionBlocks ordered = action_blocks(snap, false, "");
    CHECK(ordered.commit == "Resolve the conflicts first.");
    CHECK(ordered.stage_all == "Resolve the conflicts first.");
    CHECK(ordered.unstage_all == "Resolve the conflicts first.");
  }

  SUBCASE("stage_all and unstage_all empty-state reasons") {
    {
      GitSnapshot snap = ready_snapshot();
      snap.status.files = {modified_file("staged.txt", GitChange::modified)};
      const ActionBlocks blocks = action_blocks(snap, false, "message");
      CHECK(blocks.stage_all == "Nothing to stage.");
      CHECK(blocks.unstage_all.empty());
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.status.files = {modified_file("changed.txt", GitChange::none, GitChange::modified)};
      const ActionBlocks blocks = action_blocks(snap, false, "message");
      CHECK(blocks.stage_all.empty());
      CHECK(blocks.unstage_all == "Nothing is staged.");
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.status.files.clear();
      snap.status.untracked_total = 0;
      const ActionBlocks blocks = action_blocks(snap, false, "message");
      CHECK(blocks.stage_all == "Nothing to stage.");
      CHECK(blocks.unstage_all == "Nothing is staged.");
    }
  }

  SUBCASE("commit: progress, nothing staged and blank message in order") {
    for (const auto& [progress, expected] :
         std::vector<std::pair<GitProgress, std::string>>{
             {GitProgress::rebase, "Finish the rebase in the Terminal tab first."},
             {GitProgress::cherry_pick, "Finish the cherry-pick in the Terminal tab first."},
             {GitProgress::revert, "Finish the revert in the Terminal tab first."}}) {
      CAPTURE(expected);
      GitSnapshot snap = ready_snapshot();
      snap.progress = progress;
      CHECK(action_blocks(snap, false, "message").commit == expected);
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.progress = GitProgress::merge;
      CHECK(action_blocks(snap, false, "message").commit.empty());
      snap.status.files = {modified_file("changed.txt", GitChange::none, GitChange::modified)};
      CHECK(action_blocks(snap, false, "message").commit.empty());  // merge allows nothing staged
      CHECK(action_blocks(snap, false, "   ").commit == "Enter a commit message.");
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.status.files = {modified_file("changed.txt", GitChange::none, GitChange::modified)};
      CHECK(action_blocks(snap, false, "message").commit == "Stage a file first.");
      CHECK(action_blocks(snap, false, "").commit == "Stage a file first.");
    }
    {
      GitSnapshot snap = ready_snapshot();
      CHECK(action_blocks(snap, false, "").commit == "Enter a commit message.");
      CHECK(action_blocks(snap, false, "  \n\t").commit == "Enter a commit message.");
      CHECK(action_blocks(snap, false, "message").commit.empty());
    }
  }

  SUBCASE("create_branch and switch_branch: run_active before progress") {
    for (const auto& [progress, expected] :
         std::vector<std::pair<GitProgress, std::string>>{
             {GitProgress::merge, "Finish the merge first."},
             {GitProgress::rebase, "Finish the rebase first."},
             {GitProgress::cherry_pick, "Finish the cherry-pick first."},
             {GitProgress::revert, "Finish the revert first."}}) {
      CAPTURE(expected);
      GitSnapshot snap = ready_snapshot();
      snap.progress = progress;
      CHECK(action_blocks(snap, false, "message").create_branch == expected);
      CHECK(action_blocks(snap, false, "message").switch_branch == expected);
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.progress = GitProgress::merge;
      CHECK(action_blocks(snap, true, "message").switch_branch == "A run is active.");
      snap.progress = GitProgress::none;
      const ActionBlocks blocks = action_blocks(snap, true, "message");
      CHECK(blocks.switch_branch == "A run is active.");
      CHECK(blocks.pull == "A run is active.");
      CHECK(blocks.stage_all.empty());
      CHECK(blocks.unstage_all.empty());
      CHECK(blocks.commit.empty());
      CHECK(blocks.create_branch.empty());
      CHECK(blocks.fetch.empty());
      CHECK(blocks.push.empty());
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.progress = GitProgress::none;
      CHECK(action_blocks(snap, true, "message").switch_branch == "A run is active.");
      CHECK(action_blocks(snap, false, "message").switch_branch.empty());
    }
  }

  SUBCASE("fetch, pull and push reasons") {
    {
      GitSnapshot snap = ready_snapshot();
      snap.remotes.clear();
      CHECK(action_blocks(snap, false, "message").fetch ==
            "This repository has no remote.");
    }
    {
      GitSnapshot snap = ready_snapshot();
      CHECK(action_blocks(snap, false, "message").fetch.empty());

      snap = ready_snapshot();
      snap.status.branch.clear();
      CHECK(action_blocks(snap, false, "message").pull == "Switch to a branch first.");

      snap = ready_snapshot();
      snap.status.oid.clear();
      snap.status.upstream.clear();
      CHECK(action_blocks(snap, false, "message").pull == "There is no commit yet.");

      snap = ready_snapshot();
      snap.status.upstream.clear();
      CHECK(action_blocks(snap, false, "message").pull == "This branch has no upstream.");

      snap = ready_snapshot();
      snap.status.upstream_gone = true;
      CHECK(action_blocks(snap, false, "message").pull == "This branch has no upstream.");

      for (const auto& [progress, expected] :
           std::vector<std::pair<GitProgress, std::string>>{
               {GitProgress::merge, "Finish the merge first."},
               {GitProgress::rebase, "Finish the rebase first."},
               {GitProgress::cherry_pick, "Finish the cherry-pick first."},
               {GitProgress::revert, "Finish the revert first."}}) {
        CAPTURE(expected);
        GitSnapshot with_progress = ready_snapshot();
        with_progress.progress = progress;
        CHECK(action_blocks(with_progress, false, "message").pull == expected);
      }

      snap = ready_snapshot();
      snap.status.branch.clear();
      snap.status.oid.clear();
      snap.status.upstream.clear();
      snap.remotes.clear();
      snap.progress = GitProgress::rebase;
      CHECK(action_blocks(snap, true, "message").pull == "A run is active.");
    }
    {
      GitSnapshot snap = ready_snapshot();
      snap.status.branch.clear();
      snap.status.oid.clear();
      snap.remotes.clear();
      CHECK(action_blocks(snap, false, "message").push == "Switch to a branch first.");

      snap = ready_snapshot();
      snap.status.oid.clear();
      snap.remotes.clear();
      CHECK(action_blocks(snap, false, "message").push == "There is no commit yet.");

      snap = ready_snapshot();
      snap.remotes.clear();
      CHECK(action_blocks(snap, false, "message").push ==
            "This repository has no remote.");

      snap = ready_snapshot();
      snap.status.ahead = 0;
      CHECK(action_blocks(snap, false, "message").push == "Nothing to push.");

      snap = ready_snapshot();
      snap.status.ahead = 0;
      snap.status.upstream_gone = true;
      CHECK(action_blocks(snap, false, "message").push.empty());

      snap = ready_snapshot();
      snap.status.ahead = 0;
      snap.status.upstream.clear();
      CHECK(action_blocks(snap, false, "message").push.empty());

      snap = ready_snapshot();
      snap.status.ahead = 2;
      CHECK(action_blocks(snap, false, "message").push.empty());

      snap = ready_snapshot();
      CHECK(action_blocks(snap, true, "message").push.empty());  // a run does not block push
    }
  }
}

// ---- Check 30: empty states, labels and wording --------------------------------------

namespace {

void check_empty(const GitSnapshot& snap, bool demo, std::string_view title,
                 std::string_view detail, std::string_view button) {
  const std::optional<EmptyState> state = empty_state(snap, demo);
  REQUIRE(state.has_value());
  CHECK(state->title == title);
  CHECK(state->detail == detail);
  CHECK(state->button == button);
}

}  // namespace

TEST_CASE("check 30: empty states, labels, busy, done and progress wording") {
  SUBCASE("empty states in first-match order") {
    GitSnapshot ready;
    ready.state = GitRepoState::ready;
    CHECK_FALSE(empty_state(ready, false).has_value());
    ready.refresh_error = "Could not read the repository: x";
    CHECK_FALSE(empty_state(ready, false).has_value());

    GitSnapshot snap;
    snap.state = GitRepoState::ready;
    check_empty(snap, true, "Source Control is unavailable in demo", "", "");
    snap.state = GitRepoState::no_workspace;
    check_empty(snap, true, "Source Control is unavailable in demo", "", "");
    check_empty(snap, false, "Choose a workspace folder",
                "Pick one in the Command panel.", "");

    snap = GitSnapshot{};
    snap.state = GitRepoState::unknown;
    check_empty(snap, false, "Reading the repository...", "", "");

    snap = GitSnapshot{};
    snap.state = GitRepoState::git_missing;
    check_empty(snap, false, "Git was not found",
#ifdef _WIN32
                "Install Git for Windows, then restart The Nexus.",
#else
                "Install git, then restart The Nexus.",
#endif
                "Try again");

    snap = GitSnapshot{};
    snap.state = GitRepoState::not_repository;
    snap.workspace = std::filesystem::path("C:/work/project");
    check_empty(snap, false, "This folder is not a git repository", "C:/work/project",
                "Initialize repository");

    snap = GitSnapshot{};
    snap.state = GitRepoState::untrusted;
    snap.detail = "Git does not trust this folder because another user owns it.";
    snap.fix_command = "git config --global --add safe.directory C:/work";
    check_empty(snap, false, "Git does not trust this folder", snap.detail,
                "Copy command");
    snap.fix_command.clear();
    check_empty(snap, false, "Git does not trust this folder", snap.detail, "");

    snap = GitSnapshot{};
    snap.state = GitRepoState::unsupported;
    snap.detail = "This folder is a bare repository or inside a .git folder.";
    check_empty(snap, false, "This repository has no files to show", snap.detail, "");

    snap = GitSnapshot{};
    snap.state = GitRepoState::error;
    snap.detail = "fatal: something broke";
    check_empty(snap, false, "Could not read the repository", "fatal: something broke",
                "Try again");
  }

  SUBCASE("branch, sync and push labels") {
    GitStatus status;
    status.branch = "main";
    CHECK(branch_label(status) == "main");
    status.branch.clear();
    status.oid = "abcdef1234567890";
    CHECK(branch_label(status) == "Detached at abcdef1");
    status.branch = "feat/ü-1";
    CHECK(branch_label(status) == "feat/ü-1");

    status = GitStatus{};
    status.branch = "main";
    status.oid = kOid;
    status.upstream = "origin/main";
    CHECK(sync_label(status) == "Up to date");
    status.ahead = 2;
    status.behind = 0;
    CHECK(sync_label(status) == "2 ahead");
    status.ahead = 0;
    status.behind = 1;
    CHECK(sync_label(status) == "1 behind");
    status.ahead = 2;
    status.behind = 1;
    CHECK(sync_label(status) == "2 ahead, 1 behind");
    status.ahead = 1;
    status.behind = 1;
    CHECK(sync_label(status) == "1 ahead, 1 behind");
    status.ahead = 0;
    status.behind = 2;
    CHECK(sync_label(status) == "2 behind");

    status = GitStatus{};
    status.branch = "main";
    status.oid = kOid;
    CHECK(sync_label(status) == "Not published");
    status.upstream = "origin/main";
    status.upstream_gone = true;
    CHECK(sync_label(status) == "Upstream is gone");
    status.ahead = 0;
    status.behind = 0;
    CHECK(sync_label(status) == "Upstream is gone");

    status = GitStatus{};
    status.branch = "main";
    status.upstream = "origin/main";
    CHECK(sync_label(status) == "No commits yet");

    status = GitStatus{};
    status.oid = kOid;
    status.branch.clear();
    CHECK(sync_label(status).empty());

    status = GitStatus{};
    CHECK(push_label(status) == "Publish");
    status.upstream = "origin/main";
    CHECK(push_label(status) == "Push");
    status.upstream_gone = true;
    CHECK(push_label(status) == "Publish");
  }

  SUBCASE("busy_label, done_label and progress_notice for every op") {
    for (const auto& [op, expected] :
         std::vector<std::pair<GitOp, std::string>>{
             {GitOp::init, "Initializing..."},
             {GitOp::stage, "Staging..."},
             {GitOp::stage_all, "Staging..."},
             {GitOp::unstage, "Unstaging..."},
             {GitOp::unstage_all, "Unstaging..."},
             {GitOp::discard, "Discarding..."},
             {GitOp::commit, "Committing..."},
             {GitOp::create_branch, "Creating branch..."},
             {GitOp::switch_branch, "Switching branch..."},
             {GitOp::fetch, "Fetching..."},
             {GitOp::pull, "Pulling..."},
             {GitOp::push, "Pushing..."}}) {
      CAPTURE(expected);
      GitAction action;
      action.op = op;
      CHECK(busy_label(action) == expected);
    }
    for (const auto& [op, expected] :
         std::vector<std::pair<GitOp, std::string>>{
             {GitOp::init, "Repository created."},
             {GitOp::commit, "Committed."},
             {GitOp::fetch, "Fetched."},
             {GitOp::pull, "Pulled."},
             {GitOp::push, "Pushed."},
             {GitOp::stage, ""},
             {GitOp::stage_all, ""},
             {GitOp::unstage, ""},
             {GitOp::unstage_all, ""},
             {GitOp::discard, ""}}) {
      CAPTURE(expected);
      GitAction action;
      action.op = op;
      CHECK(done_label(action) == expected);
    }
    {
      GitAction action;
      action.op = GitOp::create_branch;
      action.text = "feat/ü-1";
      CHECK(done_label(action) == "Created feat/ü-1.");
      action.op = GitOp::switch_branch;
      action.text = "main";
      CHECK(done_label(action) == "Switched to main.");
    }
    CHECK(progress_notice(GitProgress::none).empty());
    CHECK(progress_notice(GitProgress::merge) ==
          "A merge is in progress. Resolve the conflicts, stage the files, then commit.");
    CHECK(progress_notice(GitProgress::rebase) ==
          "A rebase is in progress. Finish it in the Terminal tab.");
    CHECK(progress_notice(GitProgress::cherry_pick) ==
          "A cherry-pick is in progress. Finish it in the Terminal tab.");
    CHECK(progress_notice(GitProgress::revert) ==
          "A revert is in progress. Finish it in the Terminal tab.");
  }
}

// ---- Check 31: poll_due --------------------------------------------------------------

TEST_CASE("check 31: poll_due waits for visibility, idle time and no running work") {
  GitSnapshot snap;
  snap.state = GitRepoState::ready;
  CHECK_FALSE(poll_due(snap, true, 4999));
  CHECK(poll_due(snap, true, 5000));
  CHECK(poll_due(snap, true, 5001));

  snap.refresh_ms = 2000;
  CHECK_FALSE(poll_due(snap, true, 19999));
  CHECK(poll_due(snap, true, 20000));
  snap.refresh_ms = 600;
  CHECK_FALSE(poll_due(snap, true, 5999));
  CHECK(poll_due(snap, true, 6000));

  snap.refresh_ms = 0;
  CHECK_FALSE(poll_due(snap, false, 5000));
  CHECK_FALSE(poll_due(snap, false, 100000));
  snap.refreshing = true;
  CHECK_FALSE(poll_due(snap, true, 10000));
  snap.refreshing = false;
  snap.running = 7;
  CHECK_FALSE(poll_due(snap, true, 10000));
  snap.running = 0;
  snap.state = GitRepoState::no_workspace;
  CHECK_FALSE(poll_due(snap, true, 10000));
  snap.state = GitRepoState::ready;
  CHECK(poll_due(snap, true, 5000));
}

// ---- Check 32: tab states ------------------------------------------------------------

TEST_CASE("check 32: Source Control tab start and reset states") {
  CHECK(std::string(kSourceControlWindowName) == "Source Control");

  check_tab(source_control_start(true, false), false, false, false, false);
  check_tab(source_control_start(true, true), false, false, false, false);
  check_tab(source_control_start(false, true), true, false, false, false);
  check_tab(source_control_start(false, false), true, false, true, false);

  check_tab(source_control_reset(true, EditorTabState{false, false, false, false}), false,
            false, false, false);
  check_tab(source_control_reset(true, EditorTabState{false, true, true, true}), false, false,
            false, false);

  check_tab(source_control_reset(false, EditorTabState{false, false, false, false}), true,
            false, true, false);
  check_tab(source_control_reset(false, EditorTabState{true, true, false, false}), true, true,
            true, false);
  check_tab(source_control_reset(false, EditorTabState{true, false, false, false}), true,
            false, true, false);
  check_tab(source_control_reset(false, EditorTabState{true, false, true, true}), true, false,
            true, false);
  check_tab(source_control_reset(false, EditorTabState{false, true, true, true}), true, true,
            true, false);
}
