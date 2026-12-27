#include <app/workspace_model.h>

#include <algorithm>
#include <iterator>

namespace nexus::app {
namespace {

std::string normal(std::string_view path) {
#ifndef _WIN32
  while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
  return std::string(path);
#else
  while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.remove_suffix(1);
  std::string text(path);
  for (char& ch : text) {
    if (ch == '\\') ch = '/';
    else if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  return text;
#endif
}

}  // namespace

bool same_path(std::string_view a, std::string_view b) { return normal(a) == normal(b); }

std::vector<WorkspaceFolder> existing_folders(const std::vector<WorkspaceFolder>& folders) {
  std::vector<WorkspaceFolder> existing;
  std::ranges::copy_if(folders, std::back_inserter(existing),
                       [](const WorkspaceFolder& folder) { return !folder.missing; });
  return existing;
}

std::string office_place(const Workspace& workspace) {
  if (!workspace.file.empty() && !workspace.untitled) {
    std::string place = workspace.file;
    if (is_workspace_file(place)) place.resize(place.size() - kWorkspaceExtension.size());
    return place;
  }
  return target_text(workspace.folders);
}

std::string target_text(const std::vector<WorkspaceFolder>& folders) {
  return folders.size() == 1 ? folders.front().path : folders_title(folders);
}

std::string field_text(const Workspace& workspace) {
  if (workspace.untitled) return {};
  if (!workspace.file.empty()) return workspace.file;
  return workspace.folders.size() == 1 ? workspace.folders.front().path : std::string{};
}

std::string field_hint(const Workspace& workspace) {
  if (workspace.folders.empty()) return "Workspace folder";
  return folders_title(workspace.folders) + (workspace.untitled ? " (Untitled)" : "");
}

std::string folder_lines(const std::vector<WorkspaceFolder>& folders) {
  std::string lines;
  for (const WorkspaceFolder& folder : folders) {
    if (!lines.empty()) lines += '\n';
    lines += folder.name + "  " + folder.path;
    if (folder.missing) lines += "  (not found)";
  }
  return lines;
}

WorkspaceBlocks workspace_blocks(const Workspace& workspace, bool busy, bool demo) {
  if (demo || busy) {
    const std::string reason = demo ? "Not available in demo mode" : "A run is active";
    return {reason, reason, reason, reason};
  }
  WorkspaceBlocks blocks;
  if (workspace.folders.empty()) {
    blocks.remove = blocks.save_as = "Choose a workspace folder";
  } else if (existing_folders(workspace.folders).size() <= 1) {
    blocks.remove = "A workspace needs at least one folder that exists";
  }
  return blocks;
}

bool must_confirm(const std::vector<std::string>& recent, std::string_view file) {
  return std::ranges::none_of(recent, [&](const std::string& known) { return same_path(known, file); });
}

std::string save_name(const Workspace& workspace) {
  if (!workspace.file.empty() && !workspace.untitled) {
#ifdef _WIN32
    const std::size_t separator = workspace.file.find_last_of("/\\");
#else
    const std::size_t separator = workspace.file.rfind('/');
#endif
    return separator == std::string::npos ? workspace.file : workspace.file.substr(separator + 1);
  }
  return folders_title(workspace.folders) + std::string(kWorkspaceExtension);
}

}  // namespace nexus::app
