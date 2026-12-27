#pragma once
#include <cstdint>

namespace nexus::app {

struct Palette {
  std::uint32_t void_blue, obsidian, navy, slate, slate_light;
  std::uint32_t gold_deep, gold, gold_light, ivory, ivory_shade;
  std::uint32_t teal, leaf, violet, violet_cloth, violet_light;
  std::uint32_t cyan_deep, cyan, cyan_core, success, error;
  std::uint32_t strip, tab, hover, field_dark, danger_fill;
  std::uint32_t syntax_type;
};

namespace palette {
namespace detail {
inline constexpr Palette nexus{
    0x070B18, 0x0E1730, 0x1B2A52, 0x34509A, 0x4A6BC4, 0x8A5A1E,
    0xE9B44C, 0xFFE2A0, 0xE6ECF8, 0xC9D4EE, 0x2F8F95, 0x1FA58A,
    0x8B5CFF, 0x7A5BD6, 0xC9A8FF, 0x1B8FC9, 0x35D6FF, 0xC8F6FF,
    0x6BFFB0, 0xFF4D5E, 0x0E162C, 0x141F3D, 0x263B72, 0x0A1226,
    0x5A1F33, 0xA1B3C9,
};
inline constinit Palette active = nexus;
}
inline constexpr const std::uint32_t& void_blue = detail::active.void_blue;
inline constexpr const std::uint32_t& obsidian = detail::active.obsidian;
inline constexpr const std::uint32_t& navy = detail::active.navy;
inline constexpr const std::uint32_t& slate = detail::active.slate;
inline constexpr const std::uint32_t& slate_light = detail::active.slate_light;
inline constexpr const std::uint32_t& gold_deep = detail::active.gold_deep;
inline constexpr const std::uint32_t& gold = detail::active.gold;
inline constexpr const std::uint32_t& gold_light = detail::active.gold_light;
inline constexpr const std::uint32_t& ivory = detail::active.ivory;
inline constexpr const std::uint32_t& ivory_shade = detail::active.ivory_shade;
inline constexpr const std::uint32_t& teal = detail::active.teal;
inline constexpr const std::uint32_t& leaf = detail::active.leaf;
inline constexpr const std::uint32_t& violet = detail::active.violet;
inline constexpr const std::uint32_t& violet_cloth = detail::active.violet_cloth;
inline constexpr const std::uint32_t& violet_light = detail::active.violet_light;
inline constexpr const std::uint32_t& cyan_deep = detail::active.cyan_deep;
inline constexpr const std::uint32_t& cyan = detail::active.cyan;
inline constexpr const std::uint32_t& cyan_core = detail::active.cyan_core;
inline constexpr const std::uint32_t& success = detail::active.success;
inline constexpr const std::uint32_t& error = detail::active.error;
inline constexpr const std::uint32_t& field_dark = detail::active.field_dark;
inline constexpr const std::uint32_t& danger_fill = detail::active.danger_fill;
inline constexpr const std::uint32_t& syntax_type = detail::active.syntax_type;
}

}  // namespace nexus::app
