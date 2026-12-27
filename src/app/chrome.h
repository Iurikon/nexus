#pragma once
#include <app/palette.h>

// Numbers of the tab bars and buttons. No ImGui. See docs/design/chat-markdown-chrome.md, section 3.
namespace nexus::app::chrome {

inline constexpr const std::uint32_t& strip = palette::detail::active.strip;      // void_blue with 35% navy
inline constexpr const std::uint32_t& tab = palette::detail::active.tab;        // strip with 45% navy
inline constexpr const std::uint32_t& hover = palette::detail::active.hover;      // navy with 45% slate
inline constexpr float kCut = 7, kShelf = 2, kEdge = 1.5f;     // at 100%

float tab_cut(float width, float height, float scale);  // the size of the cut upper corners
double contrast(std::uint32_t a, std::uint32_t b);      // WCAG ratio of two opaque colours

}  // namespace nexus::app::chrome
