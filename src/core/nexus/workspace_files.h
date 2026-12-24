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

class WorkspaceFiles {
 public:
  static constexpr std::size_t max_file_size = 2 * 1024 * 1024;
  bool set_workspace(const std::filesystem::path&);
  const std::filesystem::path& workspace() const { return workspace_; }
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

}
