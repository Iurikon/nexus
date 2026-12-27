// The committed art of the two new themes, read the way the app reads it.
// Spec: docs/design/themes.md, sections 3.2, 4.2 and 4.4 (validator); the size rule is the one
// of the app's sprite store: the strip is frames * frame_w wide and frame_h high.
// Fails with "theme art is missing" until assets/themes/<id>/ exists.
#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include <app/sprite_manifest.h>
#include <app/theme_model.h>

using namespace nexus::app;
namespace fs = std::filesystem;

namespace {

fs::path assets() { return fs::path(NEXUS_FIXTURES) / ".." / ".." / "assets"; }

std::string read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Timing {
  int frames;
  double fps;
};

// The table of section 3.2. An agent is found by its state.
Timing timing(const std::string& name) {
  static const std::map<std::string, Timing> table = {
      {"tile_floor_a", {1, 1}},     {"tile_floor_b", {1, 1}}, {"tile_floor_glow", {16, 10}},
      {"desk", {1, 1}},             {"desk_screen_on", {16, 12}}, {"nexus_core", {16, 10}},
      {"pylon", {12, 8}},           {"plant", {12, 8}},       {"wall_segment", {1, 1}},
      {"fx_ambient", {12, 8}},      {"idle", {12, 8}},        {"work", {16, 14}},
      {"talk", {12, 10}},           {"done", {12, 15}},       {"error", {10, 8}},
  };
  const std::string key =
      name.starts_with("agent_") ? name.substr(name.rfind('_') + 1) : name;
  const auto found = table.find(key);
  return found == table.end() ? Timing{0, 0} : found->second;
}

std::uint32_t big_endian(const std::string& bytes, std::size_t at) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    value = value << 8 | static_cast<unsigned char>(bytes[at + i]);
  }
  return value;
}

void check_theme(ThemeId theme) {
  const fs::path folder = assets() / theme_folder(theme);
  REQUIRE_MESSAGE(fs::is_regular_file(folder / "manifest.json"),
                  "theme art is missing: ", folder.generic_string());
  const Manifest manifest = parse_manifest(read(folder / "manifest.json"));
  for (const std::string& warning : manifest.warnings) FAIL_CHECK(warning);

  // The default set plus fx_ambient, with the frames, anchors and loops of the default.
  const Manifest standard = parse_manifest(read(assets() / "floor" / "manifest.json"));
  REQUIRE(standard.sprites.size() == 39);
  std::map<std::string, Sprite> expected = standard.sprites;
  Sprite ambient;
  ambient.frame_w = ambient.frame_h = 64;
  ambient.anchor_x = ambient.anchor_y = 32;
  ambient.loop = true;
  expected["fx_ambient"] = ambient;
  CHECK(manifest.sprites.size() == 40);
  for (const auto& [name, sprite] : manifest.sprites) {
    CAPTURE(name);
    CHECK(expected.count(name) == 1);
  }

  int frames = 0;
  for (const auto& [name, like] : expected) {
    CAPTURE(name);
    const auto found = manifest.sprites.find(name);
    if (found == manifest.sprites.end()) {
      FAIL_CHECK("sprite is missing");
      continue;
    }
    const Sprite& sprite = found->second;
    CHECK(sprite.file == name + ".png");
    CHECK(sprite.frame_w == like.frame_w);
    CHECK(sprite.frame_h == like.frame_h);
    CHECK(sprite.anchor_x == doctest::Approx(like.anchor_x));
    CHECK(sprite.anchor_y == doctest::Approx(like.anchor_y));
    CHECK(sprite.loop == like.loop);
    CHECK(sprite.frames == timing(name).frames);
    CHECK(sprite.fps == doctest::Approx(timing(name).fps));
    if (name.ends_with("_done")) CHECK(sprite.frames * 1000.0 / sprite.fps <= 800.0);
    frames += sprite.frames;

    const std::string png = read(folder / sprite.file);
    if (png.size() < 24 || png.compare(0, 8, "\x89PNG\r\n\x1a\n") != 0) {
      FAIL_CHECK("the strip is not a readable PNG");
      continue;
    }
    CHECK(big_endian(png, 16) == static_cast<std::uint32_t>(sprite.frame_w * sprite.frames));
    CHECK(big_endian(png, 20) == static_cast<std::uint32_t>(sprite.frame_h));
    CHECK(big_endian(png, 16) <= 8192);
  }
  CHECK(frames == 460);
}

}  // namespace

TEST_CASE("The Nerazim art is complete and accepted by the app") { check_theme(ThemeId::nerazim); }

TEST_CASE("The Tal'darim art is complete and accepted by the app") {
  check_theme(ThemeId::taldarim);
}
