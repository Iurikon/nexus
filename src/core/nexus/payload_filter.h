#pragma once
#include <string>
#include <string_view>

namespace nexus {

class PayloadFilter {
 public:
  std::string feed(std::string_view delta);
  std::string finish();
  bool hidden() const { return hidden_; }

 private:
  enum class Mode { text, object, ticks, inline_code, fence_header, fence_probe, fence };
  Mode mode_ = Mode::text;
  std::string held_;
  bool hidden_ = false, line_prefix_ = true, closing_fence_ = false, escaped_ = false;
  unsigned indent_ = 0;
  char marker_ = 0;
  std::size_t width_ = 0, closing_width_ = 0, content_ = 0;
};

}  // namespace nexus
