#pragma once
#include <string>
#include <string_view>
#include <vector>

#include <nexus/workspace.h>

// What the app says about a workspace of one or more folders. No ImGui, no disk.
namespace nexus::app {

// For office_names, which stays as it is: the folder; the file without its extension;
// for an untitled workspace or a run elsewhere the folders_title.
std::string office_place(const Workspace&);
// For the prompt area: the path of one folder, else the folders_title.
std::string target_text(const std::vector<WorkspaceFolder>&);
// For the path field of the prompt area, and what it says while it is empty.
std::string field_text(const Workspace&);
std::string field_hint(const Workspace&);
// For tooltips: the path of a single folder, else "<name>  <path>" in one line per folder.
std::string folder_lines(const std::vector<WorkspaceFolder>&);

// Why an entry of the menu is disabled. Empty: it is not.
struct WorkspaceBlocks { std::string open, add, remove, save_as; };
WorkspaceBlocks workspace_blocks(const Workspace&, bool busy, bool demo);
// The question before a workspace file is opened for the first time.
bool must_confirm(const std::vector<std::string>& recent, std::string_view file);
std::string save_name(const Workspace&);                 // for the save dialog, with extension

// Paths as text: '\' is '/', separators at the end and ASCII letter case do not count.
bool same_path(std::string_view a, std::string_view b);
std::vector<WorkspaceFolder> existing_folders(const std::vector<WorkspaceFolder>&);

}  // namespace nexus::app
