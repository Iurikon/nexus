#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nexus/workspace.h>

namespace nexus {

// Writes `text` in one step. `detail`: why not, without a path.
bool replace_file(const std::filesystem::path& file, std::string_view text, std::string& detail);

// Shared by create_workspace (overwrite=false) and Save As from a plain folder (overwrite=true).
bool write_workspace_file(const std::filesystem::path& file,
                          const std::vector<std::string>& folders, bool absolute_paths,
                          bool overwrite, std::string& error);

// The text of a new workspace file with absolute paths. Looks up the folders.
std::string workspace_text(const std::vector<std::string>& folders);
// Writes a new file. Uses no disk but that of `file`.
bool write_workspace_text(const std::filesystem::path& file, std::string_view text, std::string& error);

// change_workspace, giving the workspace as it was written: it is made before the write, from the
// same read, so nothing that others do to the file meanwhile gets into it. `untitled` is false.
// `keep`: folders that must be in the result and exist, else nothing is written.
std::optional<Workspace> change_workspace_file(const std::filesystem::path& file,
                                               const WorkspaceChange& change,
                                               const std::vector<std::string>& keep, std::string& error);

inline constexpr const char* kWorkspaceChanged = "The workspace changed before this action could be applied";

}  // namespace nexus
