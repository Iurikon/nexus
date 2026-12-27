#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <app/editor_tab.h>
#include <nexus/git_service.h>

namespace nexus::app {

inline constexpr const char* kSourceControlWindowName = "Source Control";

// The dock tab uses EditorTabState and its functions, with one state per window.
// At the first frame. saved_place: the layout file knows the window.
EditorTabState source_control_start(bool demo, bool saved_place);
// After dock_layout() because of Reset panel layout.
EditorTabState source_control_reset(bool demo, const EditorTabState&);

// ---- Changes list ----

enum class FileSection { conflicts, staged, changes, untracked };   // in this order

struct FileRow {
  FileSection section = FileSection::changes;
  std::string path, old_path;            // as git knows them
  std::string name, folder;              // for display; folder without final '/'
  char letter = 'M';                     // M A D R C T, ? untracked, ! conflicted
  bool can_stage = false, can_unstage = false, can_discard = false;
  bool operator==(const FileRow&) const = default;
};

std::vector<FileRow> source_control_rows(const GitStatus&);
const char* section_title(FileSection);  // CONFLICTS, STAGED, CHANGES, UNTRACKED

// Index in `now` of the row to select after the list changed, or nullopt if empty.
// old_index is the index of `selected` in the previous list.
std::optional<std::size_t> keep_selection(const std::vector<FileRow>& now, const FileRow& selected,
                                          std::size_t old_index);

std::optional<DiffRequest> diff_request(const FileRow&);   // nullopt: nested repository
GitAction stage_action(const FileRow&);
GitAction unstage_action(const FileRow&);
GitAction discard_action(const FileRow&);

struct DiscardPrompt { std::string title, text, button; };
DiscardPrompt discard_prompt(const FileRow&, const GitStatus&);

GitAction create_tag_action(const GitSnapshot&, std::string name);
GitAction push_tag_action(const GitTag&, std::string remote);
DiscardPrompt push_tag_prompt(const GitTag&, const std::string& remote);

// ---- Actions ----

// "" means enabled, otherwise the tooltip that says why not. state must be ready.
struct ActionBlocks {
  std::string create_tag, push_tag;
  std::string stage_all, unstage_all, commit, create_branch, switch_branch, fetch, pull, push;
};
ActionBlocks action_blocks(const GitSnapshot&, bool run_active, std::string_view message);

// ---- Wording ----

struct EmptyState {
  std::string title, detail;
  std::string button;                    // "": no button
};
std::optional<EmptyState> empty_state(const GitSnapshot&, bool demo);   // nullopt: ready

std::string branch_label(const GitStatus&);
std::string sync_label(const GitStatus&);
const char* push_label(const GitStatus&);          // "Push" or "Publish"
std::string busy_label(const GitAction&);
std::string done_label(const GitAction&);          // "" where the list shows it
std::string progress_notice(GitProgress);          // "" for none

// ---- Polling ----

inline constexpr std::int64_t kPollMs = 5000;
// idle_ms: since the last refresh ended.
bool poll_due(const GitSnapshot&, bool visible, std::int64_t idle_ms);

}  // namespace nexus::app
