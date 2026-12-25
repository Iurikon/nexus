#include <app/chrome.h>

#include <algorithm>
#include <cmath>

namespace nexus::app::chrome {
namespace {

double luminance(std::uint32_t rgb) {
  const auto channel = [rgb](int shift) {
    const double value = (rgb >> shift & 255) / 255.0;
    return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(16) + 0.7152 * channel(8) + 0.0722 * channel(0);
}

}  // namespace

float tab_cut(float width, float height, float scale) {
  return std::min({kCut * scale, width / 4, height / 3});
}

double contrast(std::uint32_t a, std::uint32_t b) {
  const auto [low, high] = std::minmax({luminance(a), luminance(b)});
  return (high + 0.05) / (low + 0.05);
}

}  // namespace nexus::app::chrome
