#pragma once
#include <cstdint>

// Numbers of the tab bars and buttons. No ImGui. See docs/design/chat-markdown-chrome.md, section 3.
namespace nexus::app::chrome {

inline constexpr std::uint32_t strip = 0x0E162C;      // void_blue with 35% navy
inline constexpr std::uint32_t tab = 0x141F3D;        // strip with 45% navy
inline constexpr std::uint32_t hover = 0x263B72;      // navy with 45% slate
inline constexpr float kCut = 7, kShelf = 2, kEdge = 1.5f;     // at 100%

float tab_cut(float width, float height, float scale);  // the size of the cut upper corners
double contrast(std::uint32_t a, std::uint32_t b);      // WCAG ratio of two opaque colours

}  // namespace nexus::app::chrome
