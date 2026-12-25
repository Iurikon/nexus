#pragma once
#include <cstdint>

// No ImGui here, so that window-free code can use the colours too.
namespace nexus::app {

// Palette of docs/design/art.md, section 1, as 0xRRGGBB.
namespace palette {
inline constexpr std::uint32_t void_blue = 0x070B18, obsidian = 0x0E1730, navy = 0x1B2A52,
                               slate = 0x34509A, slate_light = 0x4A6BC4, gold_deep = 0x8A5A1E,
                               gold = 0xE9B44C, gold_light = 0xFFE2A0, ivory = 0xE6ECF8,
                               ivory_shade = 0xC9D4EE, teal = 0x2F8F95, leaf = 0x1FA58A,
                               violet = 0x8B5CFF, violet_cloth = 0x7A5BD6, violet_light = 0xC9A8FF,
                               cyan_deep = 0x1B8FC9, cyan = 0x35D6FF, cyan_core = 0xC8F6FF,
                               success = 0x6BFFB0, error = 0xFF4D5E;
}

}  // namespace nexus::app
