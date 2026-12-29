#pragma once
#include <cstdint>
#include <optional>
#include <nexus/session.h>
#include <nexus/setup.h>

namespace nexus::app {

class SetupView {
 public:
  SetupView(const Config&, const SessionOptions&);
  void update();                           // also while minimized
  bool draw(Session&, Config* settings_draft, std::int64_t now_ms);   // true: closed

 private:
  void check();
  void command_box(const std::string&);
  void row(const SetupItem&, ProviderConfig*, std::int64_t now_ms);
  bool save(Session&, Config* settings_draft);

  const SessionOptions& options_;
  Config choices_;
  SetupCheck check_;
  std::vector<SetupItem> items_;
  SetupItem git_;
  std::string wanted_, error_;
  std::optional<double> away_;
  bool recheck_ = false;
  unsigned copied_ = 0;
  double copied_until_ = 0;
};

}  // namespace nexus::app
