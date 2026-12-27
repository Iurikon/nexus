#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

inline constexpr std::string_view kWorkspaceExtension = ".code-workspace";
inline constexpr std::size_t kMaxWorkspaceFolders = 16;

struct WorkspaceFolder {
  std::string name;                        // unique in its workspace, one path part
  std::string path;                        // canonical; missing: absolute and normal
  bool missing = false;                    // not an existing folder when it was loaded
  bool operator==(const WorkspaceFolder&) const = default;
};

struct Workspace {
  std::string file;                        // the workspace file; empty: a plain folder or nothing
  bool untitled = false;                   // the file is Nexus's own
  std::vector<WorkspaceFolder> folders;    // in the order of the file, also the missing ones
  bool operator==(const Workspace&) const = default;
};

// ---- The file. `error` is a complete text for the user. ----

bool is_workspace_file(std::string_view path);            // by its extension, ignoring case
// Leaves `untitled` false. Fails if no folder of it exists.
std::optional<Workspace> load_workspace(const std::filesystem::path& file, std::string& error);
// A new file with these folders. Fails if the file exists.
bool create_workspace(const std::filesystem::path& file, const std::vector<std::string>& folders,
                      bool absolute_paths, std::string& error);
struct WorkspaceChange {
  std::string add, remove;                 // absolute folders; empty: none
  std::filesystem::path save_as;           // empty: the same file. An existing one is replaced
  bool absolute_paths = false;
};
// Writes nothing if the result could not be loaded, or no folder that exists is left after `remove`.
bool change_workspace(const std::filesystem::path& file, const WorkspaceChange&, std::string& error);

// ---- Names. No disk access. `folders` are those of a run, none missing. ----

// Gives each folder its unique name, from `name` if it has one, else from its path.
void name_folders(std::vector<WorkspaceFolder>& folders);
// "app/src" -> "C:/Work/app/src". Nullopt: empty, not allowed, or no such folder.
std::optional<std::string> folder_path(const std::vector<WorkspaceFolder>& folders,
                                       std::string_view named);
// What an agent reported -> its named path. Unchanged, but with '/', if it is in no folder.
std::string name_path(const std::vector<WorkspaceFolder>& folders, std::string_view file);
// Like paths_overlap, for named paths. Without folders it is paths_overlap.
bool scopes_overlap(const std::vector<WorkspaceFolder>& folders, const std::vector<std::string>& a,
                    const std::vector<std::string>& b);
// "app", "app + server", "app + 2 more"
std::string folders_title(const std::vector<WorkspaceFolder>& folders);

}  // namespace nexus
