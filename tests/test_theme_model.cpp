// Themes without a window: ids, folders, palettes, the active palette and corner shapes.
// Spec: docs/design/themes.md, sections 2, 7.2 and 7.3, checks C3, C4, C6 to C9.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <app/agent_windows.h>
#include <app/chrome.h>
#include <app/palette.h>
#include <app/theme_model.h>
#include <nexus/config.h>

using namespace nexus::app;

namespace {

// The active theme is global, so every test that changes it puts it back.
struct RestoreTheme {
  ~RestoreTheme() { set_active_theme(ThemeId::nexus); }
};

struct Token {
  const char* name;
  std::uint32_t Palette::*member;
  std::uint32_t nexus, nerazim, taldarim;
};

// The table of section 2, value by value.
const std::vector<Token> kTokens = {
    {"void_blue", &Palette::void_blue, 0x070B18, 0x07060D, 0x0A0607},
    {"obsidian", &Palette::obsidian, 0x0E1730, 0x120F1E, 0x170C0E},
    {"navy", &Palette::navy, 0x1B2A52, 0x221C38, 0x2B1417},
    {"slate", &Palette::slate, 0x34509A, 0x443A66, 0x57262B},
    {"slate_light", &Palette::slate_light, 0x4A6BC4, 0x6F609C, 0xA44A4E},
    {"gold_deep", &Palette::gold_deep, 0x8A5A1E, 0x776F5C, 0x86603F},
    {"gold", &Palette::gold, 0xE9B44C, 0xDCC088, 0xDE9F5E},
    {"gold_light", &Palette::gold_light, 0xFFE2A0, 0xF4EACB, 0xF6D9AE},
    {"ivory", &Palette::ivory, 0xE6ECF8, 0xE4E1EC, 0xF0E4DE},
    {"ivory_shade", &Palette::ivory_shade, 0xC9D4EE, 0xB9B2CE, 0xC8BCC0},
    {"teal", &Palette::teal, 0x2F8F95, 0x3C5F66, 0x6E3A2E},
    {"leaf", &Palette::leaf, 0x1FA58A, 0x4B7F6C, 0x7A2A22},
    {"violet", &Palette::violet, 0x8B5CFF, 0x9A7BE0, 0xB565D8},
    {"violet_cloth", &Palette::violet_cloth, 0x7A5BD6, 0x5B4688, 0x5E2B52},
    {"violet_light", &Palette::violet_light, 0xC9A8FF, 0xCBB8F2, 0xE3BDF2},
    {"cyan_deep", &Palette::cyan_deep, 0x1B8FC9, 0x14806F, 0xA81A2A},
    {"cyan", &Palette::cyan, 0x35D6FF, 0x2FE0B8, 0xFF3B4A},
    {"cyan_core", &Palette::cyan_core, 0xC8F6FF, 0xCFFFF0, 0xFFD8CC},
    {"success", &Palette::success, 0x6BFFB0, 0xDDF25A, 0x7DF0A8},
    {"error", &Palette::error, 0xFF4D5E, 0xFF5A6E, 0xFFD028},
    {"strip", &Palette::strip, 0x0E162C, 0x0F0C1A, 0x130A0B},
    {"tab", &Palette::tab, 0x141F3D, 0x181428, 0x1E1012},
    {"hover", &Palette::hover, 0x263B72, 0x332A54, 0x3E1C20},
    {"field_dark", &Palette::field_dark, 0x0A1226, 0x0B0915, 0x100809},
    {"danger_fill", &Palette::danger_fill, 0x5A1F33, 0x571B30, 0x5C4410},
    {"syntax_type", &Palette::syntax_type, 0xA1B3C9, 0xA3A0BC, 0xBBA8A2},
};

struct Lab {
  double l, a, b;
};

// sRGB, D65, CIE 1976.
Lab lab(std::uint32_t rgb) {
  const auto linear = [rgb](int shift) {
    const double value = (rgb >> shift & 255) / 255.0;
    return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
  };
  const double r = linear(16), g = linear(8), b = linear(0);
  const auto f = [](double t) {
    return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116;
  };
  const double x = f((0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047);
  const double y = f(0.2126729 * r + 0.7151522 * g + 0.0721750 * b);
  const double z = f((0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883);
  return {116 * y - 16, 500 * (x - y), 200 * (y - z)};
}

double distance(std::uint32_t one, std::uint32_t two) {
  const Lab a = lab(one), b = lab(two);
  return std::sqrt((a.l - b.l) * (a.l - b.l) + (a.a - b.a) * (a.a - b.a) +
                   (a.b - b.b) * (a.b - b.b));
}

void check_points(const CornerPath& path, const std::vector<Vec2>& expected) {
  REQUIRE(path.count == static_cast<int>(expected.size()));
  for (std::size_t i = 0; i < expected.size(); ++i) {
    CAPTURE(i);
    CHECK(path.points[i].x == doctest::Approx(expected[i].x));
    CHECK(path.points[i].y == doctest::Approx(expected[i].y));
  }
}

// Finite, inside the rectangle, convex, and clockwise with y pointing down. Points that fall
// together are taken as one, so a cut of 0 and an empty rectangle are fine.
void check_shape(const CornerPath& path, Vec2 min, Vec2 max) {
  constexpr float kSlack = 0.001f;
  REQUIRE(path.count >= 0);
  REQUIRE(path.count <= static_cast<int>(path.points.size()));
  std::vector<Vec2> corners;
  for (int i = 0; i < path.count; ++i) {
    const Vec2 p = path.points[static_cast<std::size_t>(i)];
    CAPTURE(i);
    REQUIRE(std::isfinite(p.x));
    REQUIRE(std::isfinite(p.y));
    CHECK(p.x >= min.x - kSlack);
    CHECK(p.x <= max.x + kSlack);
    CHECK(p.y >= min.y - kSlack);
    CHECK(p.y <= max.y + kSlack);
    if (corners.empty() || std::hypot(p.x - corners.back().x, p.y - corners.back().y) > kSlack) {
      corners.push_back(p);
    }
  }
  while (corners.size() > 1 && std::hypot(corners.front().x - corners.back().x,
                                          corners.front().y - corners.back().y) <= kSlack) {
    corners.pop_back();
  }
  if (max.x - min.x <= kSlack || max.y - min.y <= kSlack) return;  // no area, no direction

  REQUIRE(corners.size() >= 3);
  double turned = 0;
  for (std::size_t i = 0; i < corners.size(); ++i) {
    const Vec2 a = corners[i], b = corners[(i + 1) % corners.size()],
               c = corners[(i + 2) % corners.size()];
    const double x1 = b.x - a.x, y1 = b.y - a.y, x2 = c.x - b.x, y2 = c.y - b.y;
    const double cross = x1 * y2 - y1 * x2;
    CAPTURE(i);
    CHECK(cross >= -0.01);
    turned += std::atan2(cross, x1 * x2 + y1 * y2);
  }
  // Exactly one turn: a path that crosses itself can pass the test of each corner.
  CHECK(turned == doctest::Approx(2 * 3.14159265358979).epsilon(0.001));
}

}  // namespace

// ---- Ids, names, folders ------------------------------------------------------------------

TEST_CASE("C3 the three themes have their keys and display names, in the order of the design") {
  REQUIRE(kThemes.size() == 3);
  CHECK((kThemes[0] == ThemeId::nexus));
  CHECK((kThemes[1] == ThemeId::nerazim));
  CHECK((kThemes[2] == ThemeId::taldarim));

  CHECK(std::string(theme_key(ThemeId::nexus)) == "nexus");
  CHECK(std::string(theme_key(ThemeId::nerazim)) == "nerazim");
  CHECK(std::string(theme_key(ThemeId::taldarim)) == "taldarim");

  CHECK(std::string(theme_name(ThemeId::nexus)) == "Nexus");
  CHECK(std::string(theme_name(ThemeId::nerazim)) == "Nerazim");
  CHECK(std::string(theme_name(ThemeId::taldarim)) == "Tal'darim");
}

TEST_CASE("C3 a key is found only if it is exact, everything else is nexus by default") {
  CHECK((parse_theme("nexus") == ThemeId::nexus));
  CHECK((parse_theme("nerazim") == ThemeId::nerazim));
  CHECK((parse_theme("taldarim") == ThemeId::taldarim));
  CHECK((theme_or_default("nexus") == ThemeId::nexus));
  CHECK((theme_or_default("nerazim") == ThemeId::nerazim));
  CHECK((theme_or_default("taldarim") == ThemeId::taldarim));

  for (const std::string key : {"", "NEXUS", "Nerazim", "zerg", "Tal'darim", "tal'darim",
                                "nerazim ", " nerazim", "nera", "nerazim2"}) {
    CAPTURE(key);
    CHECK_FALSE(parse_theme(key).has_value());
    CHECK((theme_or_default(key) == ThemeId::nexus));
  }
}

TEST_CASE("C4 each theme has its folder below assets") {
  CHECK(theme_folder(ThemeId::nexus).generic_string() == "floor");
  CHECK(theme_folder(ThemeId::nerazim).generic_string() == "themes/nerazim");
  CHECK(theme_folder(ThemeId::taldarim).generic_string() == "themes/taldarim");
}

// ---- Palettes -----------------------------------------------------------------------------

TEST_CASE("Section 2: every colour of every theme, the default ones unchanged") {
  // A colour added later must get a row above.
  CHECK(sizeof(Palette) == kTokens.size() * sizeof(std::uint32_t));
  for (const Token& token : kTokens) {
    CAPTURE(token.name);
    CHECK(palette_of(ThemeId::nexus).*token.member == token.nexus);
    CHECK(palette_of(ThemeId::nerazim).*token.member == token.nerazim);
    CHECK(palette_of(ThemeId::taldarim).*token.member == token.taldarim);
  }
}

TEST_CASE("Section 7.2: the app starts with the default theme") {
  CHECK((active_theme() == ThemeId::nexus));
  CHECK(palette::gold == 0xE9B44C);
  CHECK(chrome::strip == 0x0E162C);
}

TEST_CASE("Section 7.3: the colour names follow the active theme, and come back") {
  const RestoreTheme restore;
  // The names as the call sites spell them. The references are taken once, before any switch.
  struct Name {
    const char* name;
    const std::uint32_t& colour;
  };
  const std::array<Name, 26> names{{{"void_blue", palette::void_blue},
                                    {"obsidian", palette::obsidian},
                                    {"navy", palette::navy},
                                    {"slate", palette::slate},
                                    {"slate_light", palette::slate_light},
                                    {"gold_deep", palette::gold_deep},
                                    {"gold", palette::gold},
                                    {"gold_light", palette::gold_light},
                                    {"ivory", palette::ivory},
                                    {"ivory_shade", palette::ivory_shade},
                                    {"teal", palette::teal},
                                    {"leaf", palette::leaf},
                                    {"violet", palette::violet},
                                    {"violet_cloth", palette::violet_cloth},
                                    {"violet_light", palette::violet_light},
                                    {"cyan_deep", palette::cyan_deep},
                                    {"cyan", palette::cyan},
                                    {"cyan_core", palette::cyan_core},
                                    {"success", palette::success},
                                    {"error", palette::error},
                                    {"strip", chrome::strip},
                                    {"tab", chrome::tab},
                                    {"hover", chrome::hover},
                                    {"field_dark", palette::field_dark},
                                    {"danger_fill", palette::danger_fill},
                                    {"syntax_type", palette::syntax_type}}};
  REQUIRE(names.size() == kTokens.size());
  for (const ThemeId theme : {ThemeId::nerazim, ThemeId::taldarim, ThemeId::nexus}) {
    set_active_theme(theme);
    CHECK((active_theme() == theme));
    for (std::size_t i = 0; i < names.size(); ++i) {
      const Token& token = kTokens[i];
      REQUIRE(std::string(names[i].name) == token.name);
      CAPTURE(token.name);
      CHECK(names[i].colour == (theme == ThemeId::nexus     ? token.nexus
                                : theme == ThemeId::nerazim ? token.nerazim
                                                            : token.taldarim));
    }
  }
}

TEST_CASE("C8 the contrast targets hold in all three palettes") {
  nexus::Config config = nexus::Config::defaults();
  for (const char* id : {"other-1", "other-2", "other-3"}) {  // the three colours for other ids
    nexus::ProviderConfig other;
    other.id = id;
    config.providers.push_back(other);
  }
  for (const ThemeId theme : kThemes) {
    const std::string name(theme_key(theme));
    CAPTURE(name);
    const Palette& p = palette_of(theme);
    for (const std::uint32_t surface : {p.strip, p.tab, p.hover, p.navy}) {
      CAPTURE(surface);
      CHECK(chrome::contrast(p.ivory, surface) >= 7.0);
      CHECK(chrome::contrast(p.gold, surface) >= 4.5);
      CHECK(chrome::contrast(p.ivory_shade, surface) >= 4.5);
    }
    CHECK(chrome::contrast(p.gold_deep, p.strip) >= 3.0);
    CHECK(chrome::contrast(p.void_blue, p.gold) >= 4.5);
    CHECK(chrome::contrast(p.ivory, p.danger_fill) >= 4.5);
    for (const std::uint32_t state : {p.cyan, p.success, p.error}) {
      CAPTURE(state);
      CHECK(chrome::contrast(state, p.obsidian) >= 4.5);
      CHECK(chrome::contrast(state, p.strip) >= 4.5);
    }
    for (const nexus::ProviderConfig& provider : config.providers) {
      CAPTURE(provider.id);
      CHECK(chrome::contrast(provider_identity(config, provider.id).colour, p.navy) >= 3.0);
    }
  }
}

TEST_CASE("C9 energy, trim, success and error stay apart in the new themes") {
  REQUIRE(distance(0x000000, 0xFFFFFF) == doctest::Approx(100).epsilon(0.001));
  for (const ThemeId theme : {ThemeId::nerazim, ThemeId::taldarim}) {
    const std::string name(theme_key(theme));
    CAPTURE(name);
    const Palette& p = palette_of(theme);
    const std::array<std::uint32_t, 4> colours{p.cyan, p.gold, p.success, p.error};
    for (std::size_t i = 0; i < colours.size(); ++i) {
      for (std::size_t j = i + 1; j < colours.size(); ++j) {
        CAPTURE(i);
        CAPTURE(j);
        CHECK(distance(colours[i], colours[j]) >= 40.0);
      }
    }
  }
}

// ---- Shapes -------------------------------------------------------------------------------

TEST_CASE("Section 7.2: corner, line and barbs of each theme") {
  const ThemeShape nexus = theme_shape(ThemeId::nexus);
  CHECK((nexus.corner == Corner::cut));
  CHECK(nexus.line == doctest::Approx(1));
  CHECK_FALSE(nexus.barbs);
  const ThemeShape nerazim = theme_shape(ThemeId::nerazim);
  CHECK((nerazim.corner == Corner::crescent));
  CHECK(nerazim.line == doctest::Approx(1));
  CHECK_FALSE(nerazim.barbs);
  const ThemeShape taldarim = theme_shape(ThemeId::taldarim);
  CHECK((taldarim.corner == Corner::barbed));
  CHECK(taldarim.line == doctest::Approx(2));
  CHECK(taldarim.barbs);
}

TEST_CASE("C6 the default corners are the six points of today") {
  check_points(corner_path(Corner::cut, {0, 0}, {100, 40}, 8),
               {{8, 0}, {100, 0}, {100, 32}, {92, 40}, {0, 40}, {0, 8}});
  // The place of the rectangle counts too.
  check_points(corner_path(Corner::cut, {10, 20}, {110, 60}, 8),
               {{18, 20}, {110, 20}, {110, 52}, {102, 60}, {10, 60}, {10, 28}});
}

TEST_CASE("C7 crescent: two sharp corners and two arcs of seven points") {
  // r = min(1.6 * 8, 20) = 12.8
  const CornerPath path = corner_path(Corner::crescent, {10, 20}, {110, 60}, 8);
  REQUIRE(path.count == 16);
  const auto at = [&path](std::size_t i, float x, float y) {
    CAPTURE(i);
    CHECK(path.points[i].x == doctest::Approx(x));
    CHECK(path.points[i].y == doctest::Approx(y));
  };
  at(0, 10, 20);
  at(1, 97.2f, 20);
  at(7, 110, 32.8f);
  at(8, 110, 60);
  at(9, 22.8f, 60);
  at(15, 10, 47.2f);
  for (std::size_t i = 1; i <= 7; ++i) {
    CAPTURE(i);
    CHECK(std::hypot(path.points[i].x - 97.2f, path.points[i].y - 32.8f) ==
          doctest::Approx(12.8).epsilon(0.001));
    CHECK(std::hypot(path.points[i + 8].x - 22.8f, path.points[i + 8].y - 47.2f) ==
          doctest::Approx(12.8).epsilon(0.001));
  }
  check_shape(path, {10, 20}, {110, 60});
}

TEST_CASE("C7 barbed: all four corners cut, from the upper left clockwise") {
  const CornerPath path = corner_path(Corner::barbed, {0, 0}, {100, 40}, 8);
  check_points(path, {{8, 0}, {92, 0}, {100, 8}, {100, 32}, {92, 40}, {8, 40}, {0, 32}, {0, 8}});
  check_shape(path, {0, 0}, {100, 40});
}

TEST_CASE("C7 every corner stays a proper shape with a large cut, no cut and no room") {
  struct Case {
    const char* what;
    Vec2 min, max;
    float cut;
  };
  const std::vector<Case> cases = {
      {"as in C6", {0, 0}, {100, 40}, 8},      {"cut 100", {0, 0}, {100, 40}, 100},
      {"cut 0", {0, 0}, {100, 40}, 0},         {"negative cut", {0, 0}, {100, 40}, -5},
      {"upright", {-30, 7}, {-10, 90}, 6},     {"empty", {5, 6}, {5, 6}, 8},
      {"no width", {5, 6}, {5, 46}, 8},        {"no height", {5, 6}, {105, 6}, 8},
  };
  for (const Case& c : cases) {
    CAPTURE(c.what);
    const CornerPath cut = corner_path(Corner::cut, c.min, c.max, c.cut);
    CHECK(cut.count == 6);
    check_shape(cut, c.min, c.max);
    const CornerPath crescent = corner_path(Corner::crescent, c.min, c.max, c.cut);
    CHECK(crescent.count == 16);
    check_shape(crescent, c.min, c.max);
    const CornerPath barbed = corner_path(Corner::barbed, c.min, c.max, c.cut);
    CHECK(barbed.count == 8);
    check_shape(barbed, c.min, c.max);
  }
}

TEST_CASE("C7 a cut is at most half of the shorter side, and never below 0") {
  check_points(corner_path(Corner::cut, {0, 0}, {100, 40}, 100),
               {{20, 0}, {100, 0}, {100, 20}, {80, 40}, {0, 40}, {0, 20}});
  check_points(corner_path(Corner::cut, {0, 0}, {100, 40}, -5),
               {{0, 0}, {100, 0}, {100, 40}, {100, 40}, {0, 40}, {0, 0}});
  // 1.6 * 20 is more than half of the height, so r is 20.
  const CornerPath crescent = corner_path(Corner::crescent, {0, 0}, {100, 40}, 100);
  REQUIRE(crescent.count == 16);
  CHECK(crescent.points[1].x == doctest::Approx(80));
  CHECK(crescent.points[7].y == doctest::Approx(20));
}
