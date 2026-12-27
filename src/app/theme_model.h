#pragma once
#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

#include <app/floor_model.h>
#include <app/palette.h>

namespace nexus::app {

enum class ThemeId { nexus, nerazim, taldarim };
inline constexpr std::array<ThemeId, 3> kThemes{ThemeId::nexus, ThemeId::nerazim, ThemeId::taldarim};

std::string_view theme_key(ThemeId);
std::string_view theme_name(ThemeId);
std::optional<ThemeId> parse_theme(std::string_view key);
ThemeId theme_or_default(std::string_view key);
std::filesystem::path theme_folder(ThemeId);
const Palette& palette_of(ThemeId);
ThemeId active_theme();
void set_active_theme(ThemeId);

enum class Corner { cut, crescent, barbed };
struct ThemeShape { Corner corner; float line; bool barbs; };
ThemeShape theme_shape(ThemeId);

struct CornerPath { std::array<Vec2, 20> points{}; int count = 0; };
CornerPath corner_path(Corner, Vec2 min, Vec2 max, float cut);

}  // namespace nexus::app
