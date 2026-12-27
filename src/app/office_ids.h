#pragma once
#include <atomic>
#include <string>

#include <imgui.h>

namespace nexus::app {

// IDs for folder tools are allocated independently of their names and paths.
inline int next_folder_tool_id() {
  static std::atomic<int> next{0};
  return ++next;
}

// Keeps the ids of the offices apart inside one window: scrolling, open nodes, tabs, popups.
// Slot 0 adds nothing, so that its ids and what layout.ini saved for them stay. By slot and
// not by office, or layout.ini would grow. Make it after Begin and end it before End.
class OfficeIds {
 public:
  explicit OfficeIds(int slot) : pushed_(slot > 0) {
    if (pushed_) ImGui::PushID(("office" + std::to_string(slot)).c_str());
  }
  ~OfficeIds() {
    if (pushed_) ImGui::PopID();
  }
  OfficeIds(const OfficeIds&) = delete;
  OfficeIds& operator=(const OfficeIds&) = delete;

 private:
  const bool pushed_;
};

}  // namespace nexus::app
