#include <app/row_heights.h>

#include <functional>

#include <imgui.h>

#include <app/theme.h>

namespace nexus::app {

std::uint64_t row_signature(std::initializer_list<std::string_view> names,
                            std::initializer_list<std::size_t> numbers) {
  std::uint64_t hash = 1469598103934665603ull;
  const auto add = [&hash](std::uint64_t value) {
    hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
  };
  for (const std::string_view name : names) add(std::hash<std::string_view>{}(name));
  for (const std::size_t number : numbers) add(number);
  return hash;
}

void RowHeights::begin(bool follow) {
  const float width = ImGui::GetContentRegionAvail().x, scale = px(1);
  if (width != width_ || scale != scale_) rows_.clear();
  width_ = width;
  scale_ = scale;
  follow_ = follow;
  next_ = 0;
  shift_ = 0;
}

bool RowHeights::skip(std::uint64_t signature, bool settled) {
  signature_ = signature;
  top_ = ImGui::GetCursorPosY();
  if (next_ >= rows_.size() || rows_[next_].signature != signature || !settled) return false;
  const float height = rows_[next_].height, y = top_ - ImGui::GetScrollY();
  if (y + height >= -px(50) && y <= ImGui::GetWindowHeight() + px(50)) return false;
  ImGui::Dummy({0, height - ImGui::GetStyle().ItemSpacing.y});
  ++next_;
  return true;
}

void RowHeights::done() {
  const float height = ImGui::GetCursorPosY() - top_;
  if (next_ < rows_.size()) {
    const float old = rows_[next_].height;
    if (top_ + old < ImGui::GetScrollY()) shift_ += height - old;
    rows_[next_] = {signature_, height};
  } else {
    rows_.push_back({signature_, height});
  }
  ++next_;
}

void RowHeights::end(std::size_t rows) {
  if (rows_.size() > rows) rows_.resize(rows);
  if (!follow_ && shift_ != 0) ImGui::SetScrollY(ImGui::GetScrollY() + shift_);
}

}  // namespace nexus::app
