#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app {

enum class DirtyChoice { save_all, discard, cancel };
enum class ToolResult { ok, needs_decision, cancelled, error };
struct EditorDocument { std::string path, text; bool dirty = false; };

// A folder as WorkspaceFiles needs it, looked up beforehand.
struct PreparedWorkspaceRoot {
  std::filesystem::path requested;   // input folder path, matched by same_path
  std::filesystem::path root;        // final path from the directory handle; empty if invalid
  std::string identity;              // names the folder on disk; empty if invalid
  bool operator==(const PreparedWorkspaceRoot&) const = default;
};

// Opens the folder, which can take long, so it can run on any thread.
PreparedWorkspaceRoot prepare_workspace_root(const std::filesystem::path& path);

class WorkspaceFiles {
 public:
  static constexpr std::size_t max_file_size = 2 * 1024 * 1024;
  bool set_workspace(const std::filesystem::path&);
  bool set_workspace(const PreparedWorkspaceRoot& prepared);   // no disk access
  const std::filesystem::path& workspace() const { return workspace_; }
  PreparedWorkspaceRoot prepared_root() const { return {workspace_, workspace_, workspace_identity_}; }
  ToolResult resolve_dirty(DirtyChoice, std::string& error);
  bool has_dirty() const;
  ToolResult open_file(std::string_view, std::string& error);
  bool edit_file(std::string_view, std::string_view utf8);
  ToolResult save_file(std::string_view, std::string& error);
  ToolResult close_file(std::string_view, std::optional<DirtyChoice>, std::string& error);
  ToolResult reload_file(std::string_view, std::string& error);
  const std::vector<EditorDocument>& documents() const { return documents_; }
  std::optional<std::size_t> find_document(std::string_view) const;
  std::string_view opened_path() const { return opened_path_; }
  struct Entry { std::string name, path; bool directory; };
  std::vector<Entry> list(std::string_view directory, std::string& error) const;

 private:
  struct Snapshot {
    std::filesystem::path relative, final;
    std::string bytes, normal;
    std::string identity;
    bool conflicted = false;
  };

  std::filesystem::path workspace_;
  std::string workspace_identity_;
  std::vector<EditorDocument> documents_;
  std::vector<Snapshot> snapshots_;
  std::string opened_path_;
};

// What WorkspaceFiles::list does, for any thread.
std::vector<WorkspaceFiles::Entry> list_directory(const PreparedWorkspaceRoot& root,
                                                  std::string_view directory, std::string& error);

}
