#include <app/theme_model.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace nexus::app {
namespace {
constexpr Palette nerazim{
    0x07060D, 0x120F1E, 0x221C38, 0x443A66, 0x6F609C, 0x776F5C,
    0xDCC088, 0xF4EACB, 0xE4E1EC, 0xB9B2CE, 0x3C5F66, 0x4B7F6C,
    0x9A7BE0, 0x5B4688, 0xCBB8F2, 0x14806F, 0x2FE0B8, 0xCFFFF0,
    0xDDF25A, 0xFF5A6E, 0x0F0C1A, 0x181428, 0x332A54, 0x0B0915,
    0x571B30, 0xA3A0BC,
};
constexpr Palette taldarim{
    0x0A0607, 0x170C0E, 0x2B1417, 0x57262B, 0xA44A4E, 0x86603F,
    0xDE9F5E, 0xF6D9AE, 0xF0E4DE, 0xC8BCC0, 0x6E3A2E, 0x7A2A22,
    0xB565D8, 0x5E2B52, 0xE3BDF2, 0xA81A2A, 0xFF3B4A, 0xFFD8CC,
    0x7DF0A8, 0xFFD028, 0x130A0B, 0x1E1012, 0x3E1C20, 0x100809,
    0x5C4410, 0xBBA8A2,
};
constexpr std::array<std::string_view, 3> keys{"nexus", "nerazim", "taldarim"};
constexpr std::array<std::string_view, 3> names{"Nexus", "Nerazim", "Tal'darim"};
ThemeId current = ThemeId::nexus;
}

std::string_view theme_key(ThemeId id) { return keys.at(static_cast<std::size_t>(id)); }
std::string_view theme_name(ThemeId id) { return names.at(static_cast<std::size_t>(id)); }

std::optional<ThemeId> parse_theme(std::string_view key) {
  for (const ThemeId id : kThemes) {
    if (theme_key(id) == key) return id;
  }
  return std::nullopt;
}

ThemeId theme_or_default(std::string_view key) { return parse_theme(key).value_or(ThemeId::nexus); }

std::filesystem::path theme_folder(ThemeId id) {
  if (id == ThemeId::nexus) return "floor";
  return std::filesystem::path("themes") / theme_key(id);
}

const Palette& palette_of(ThemeId id) {
  switch (id) {
    case ThemeId::nerazim: return nerazim;
    case ThemeId::taldarim: return taldarim;
    default: return palette::detail::nexus;
  }
}

ThemeId active_theme() { return current; }
void set_active_theme(ThemeId id) {
  palette::detail::active = palette_of(id);
  current = id;
}

ThemeShape theme_shape(ThemeId id) {
  switch (id) {
    case ThemeId::nerazim: return {Corner::crescent, 1, false};
    case ThemeId::taldarim: return {Corner::barbed, 2, true};
    default: return {Corner::cut, 1, false};
  }
}

CornerPath corner_path(Corner corner, Vec2 min, Vec2 max, float cut) {
  CornerPath path;
  max.x = std::max(max.x, min.x);
  max.y = std::max(max.y, min.y);
  const float half = std::min(max.x - min.x, max.y - min.y) / 2;
  cut = std::clamp(cut, 0.0f, half);
  const auto point = [&](float x, float y) {
    path.points[static_cast<std::size_t>(path.count++)] = {x, y};
  };
  if (corner == Corner::crescent) {
    const float r = std::min(1.6f * cut, half);
    const auto arc = [&](float x, float y, float from) {
      for (int i = 0; i <= 6; ++i) {
        const float angle = from + static_cast<float>(i) * std::numbers::pi_v<float> / 12;
        point(std::clamp(x + r * std::cos(angle), min.x, max.x),
              std::clamp(y + r * std::sin(angle), min.y, max.y));
      }
    };
    point(min.x, min.y);
    arc(max.x - r, min.y + r, -std::numbers::pi_v<float> / 2);
    point(max.x, max.y);
    arc(min.x + r, max.y - r, std::numbers::pi_v<float> / 2);
  } else {
    const bool barbed = corner == Corner::barbed;
    point(min.x + cut, min.y);
    if (barbed) point(max.x - cut, min.y);
    point(max.x, min.y + (barbed ? cut : 0));
    point(max.x, max.y - cut);
    point(max.x - cut, max.y);
    point(min.x + (barbed ? cut : 0), max.y);
    if (barbed) point(min.x, max.y - cut);
    point(min.x, min.y + cut);
  }
  return path;
}

}  // namespace nexus::app
