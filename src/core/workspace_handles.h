// The disk below WorkspaceFiles. Every call stays inside the folder `root.root`, and checks that it
// is still the folder with `root.identity`. The error texts are the ones the user sees.
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

#include <nexus/workspace_files.h>

namespace nexus::app {

inline constexpr char kOutside[] = "File is outside the workspace";
inline constexpr char kOpenError[] = "Could not open file";
inline constexpr char kSaveError[] = "Could not save file";
inline constexpr char kChanged[] = "File changed on disk";
inline constexpr char kOversized[] = "File exceeds 2 MiB";
inline constexpr char kListError[] = "Could not list folder";

// Where a file really is, and which one it is.
struct FilePlace {
  std::filesystem::path relative;   // from the root, without links
  std::filesystem::path final;
  std::string identity;             // empty: unknown
};

// The place of a file that exists in the root.
std::optional<FilePlace> find_place(const PreparedWorkspaceRoot& root,
                                    const std::filesystem::path& relative);

struct OpenedFile {
  FilePlace place;
  std::function<const char*(std::string& bytes)> read;   // null, or why not
};

// Opens an ordinary file for reading. Null, or why not.
const char* open_place(const PreparedWorkspaceRoot& root, const std::filesystem::path& relative,
                       OpenedFile& file);

// Replaces the file in one step if it is still `old` with the text `old_bytes`. Null, or why not:
// kChanged or kSaveError. `identity`: of the new file.
const char* save_place(const PreparedWorkspaceRoot& root, const std::filesystem::path& requested,
                       const FilePlace& old, std::string_view old_bytes, std::string_view bytes,
                       std::string& identity);

// Calls `found` for every file and folder that is no link. Null, or why not.
const char* list_place(const PreparedWorkspaceRoot& root, const std::filesystem::path& relative,
                       const std::function<void(std::string name, bool directory)>& found);

// With `/`; empty if the name is not valid text.
std::string display_path(const std::filesystem::path& path);

}  // namespace nexus::app
