#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include <app/row_heights.h>

namespace nexus {
struct Config;
struct RunState;

namespace app {

class AgentWindows {
 public:
  static constexpr const char* activity_window = "Activity###Output";
  void menu();
  void open_activity(const RunState&, std::string_view agent = {}, bool focus = true);
  void draw(const RunState&, const Config&, std::int64_t now_ms, std::string& selected, int slot = 0);
  // On a switch from the office with `other`: its two windows stay open or closed. A window that
  // was just asked for here opens in any case.
  void take_windows(const AgentWindows& other);

 private:
  void sync_run(const RunState&);
  void output(const RunState&, const Config&);
  void subagents(const RunState&, const Config&, std::int64_t now_ms, std::string& selected);

  bool output_open_ = false, subagents_open_ = false;
  bool focus_output_ = false, focus_subagents_ = false;
  bool follow_ = true, reset_scroll_ = true;
  std::int64_t started_ms_ = 0;
  std::string filter_;
  RowHeights heights_;
};
}
}
