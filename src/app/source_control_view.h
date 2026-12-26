#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>

namespace nexus::app {

// Draws the window. Creates its GitService on the first visible frame, not in demo.
class SourceControlView {
 public:
  explicit SourceControlView(bool demo);
  ~SourceControlView();
  void set_workspace(std::filesystem::path);
  void draw(bool& open, bool run_active, std::int64_t now_ms);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app
