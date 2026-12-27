#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app {

struct FolderChoice { std::vector<std::string> names; int chosen = 0; };

// Draws the window. Creates its GitService on the first visible frame, not in demo.
class SourceControlView {
 public:
  explicit SourceControlView(bool demo);
  ~SourceControlView();
  void set_workspace(std::filesystem::path);
  std::filesystem::path root() const;       // top folder of the repository; empty unless ready
  // choice: the folders of the workspace if it has several, for the list at the top. This view is
  // the one of the chosen folder; another choice counts from the next frame.
  void draw(bool& open, bool run_active, std::int64_t now_ms, int slot = 0, FolderChoice* choice = nullptr);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app
