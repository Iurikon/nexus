// Sprite manifest. Spec: docs/design/nexus.md, section 6 "sprite_manifest", checks A3 to A4;
// the example is the one in docs/design/art.md, section 6 "Manifest".
#include <doctest/doctest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <app/sprite_manifest.h>

using nexus::app::frame_at;
using nexus::app::Manifest;
using nexus::app::parse_manifest;
using nexus::app::Sprite;
using nlohmann::json;

namespace {

const char* const kExample = R"({
  "schema": 1,
  "tile": { "w": 128, "h": 64 },
  "sprites": {
    "tile_floor_a": {
      "file": "tile_floor_a.png",
      "frame_w": 128, "frame_h": 64, "frames": 1, "fps": 1, "loop": true,
      "anchor": [64, 32]
    }
  }
})";

// The example plus one more good entry, "pylon", and the entry under test, "odd".
json with_entry(const json& odd) {
  json manifest = json::parse(kExample);
  manifest["sprites"]["pylon"] = {{"file", "pylon.png"}, {"frame_w", 96}, {"frame_h", 176},
                                  {"frames", 8},         {"fps", 6},      {"loop", true},
                                  {"anchor", {48, 144}}};
  manifest["sprites"]["odd"] = odd;
  return manifest;
}

json good_entry() {
  return {{"file", "odd.png"}, {"frame_w", 224}, {"frame_h", 176},      {"frames", 8},
          {"fps", 8},          {"loop", false},  {"anchor", {112, 120}}};
}

bool starts_with(const std::string& text, const std::string& start) {
  return text.rfind(start, 0) == 0;
}

}  // namespace

TEST_CASE("A3: the example manifest gives one sprite") {
  const Manifest manifest = parse_manifest(kExample);
  CHECK(manifest.warnings.empty());
  REQUIRE(manifest.sprites.size() == 1);
  REQUIRE(manifest.sprites.count("tile_floor_a") == 1);
  const Sprite& sprite = manifest.sprites.at("tile_floor_a");
  CHECK(sprite.file == "tile_floor_a.png");
  CHECK(sprite.frame_w == 128);
  CHECK(sprite.frame_h == 64);
  CHECK(sprite.frames == 1);
  CHECK(sprite.fps == doctest::Approx(1));
  CHECK(sprite.loop);
  CHECK(sprite.anchor_x == doctest::Approx(64));
  CHECK(sprite.anchor_y == doctest::Approx(32));
}

TEST_CASE("A3: values that differ from the defaults are read") {
  const Manifest manifest = parse_manifest(with_entry(good_entry()).dump());
  CHECK(manifest.warnings.empty());
  REQUIRE(manifest.sprites.size() == 3);
  const Sprite& sprite = manifest.sprites.at("odd");
  CHECK(sprite.file == "odd.png");
  CHECK(sprite.frame_w == 224);
  CHECK(sprite.frame_h == 176);
  CHECK(sprite.frames == 8);
  CHECK(sprite.fps == doctest::Approx(8));
  CHECK_FALSE(sprite.loop);
  CHECK(sprite.anchor_x == doctest::Approx(112));
  CHECK(sprite.anchor_y == doctest::Approx(120));
}

TEST_CASE("A3: a manifest that is wrong as a whole gives no sprites and one warning") {
  json schema = json::parse(kExample);
  schema["schema"] = 2;
  json tile_w = json::parse(kExample);
  tile_w["tile"]["w"] = 64;
  json tile_h = json::parse(kExample);
  tile_h["tile"]["h"] = 128;
  json everything = schema;  // the first text that fits
  everything["tile"]["w"] = 64;
  everything.erase("sprites");

  const std::vector<std::pair<std::string, std::string>> cases = {
      {"{ not json", "manifest: not valid JSON"},
      {"", "manifest: not valid JSON"},
      {schema.dump(), "manifest: unsupported schema"},
      {tile_w.dump(), "manifest: unsupported tile size"},
      {tile_h.dump(), "manifest: unsupported tile size"},
      {everything.dump(), "manifest: unsupported schema"},
  };
  for (const auto& [text, warning] : cases) {
    CAPTURE(text);
    const Manifest manifest = parse_manifest(text);
    CHECK(manifest.sprites.empty());
    CHECK(manifest.warnings.size() == 1);
    CHECK((manifest.warnings.empty() ? "" : manifest.warnings[0]) == warning);
  }
}

TEST_CASE("A3a: sprites that are missing or not an object") {
  json missing = json::parse(kExample);
  missing.erase("sprites");
  json array = json::parse(kExample);
  array["sprites"] = json::array();
  for (const json& manifest_json : {missing, array}) {
    CAPTURE(manifest_json.dump());
    const Manifest manifest = parse_manifest(manifest_json.dump());
    CHECK(manifest.sprites.empty());
    CHECK(manifest.warnings.size() == 1);
    CHECK((manifest.warnings.empty() ? "" : manifest.warnings[0]) == "manifest: no sprites object");
  }
}

// Green against the stub, which never warns. It fails for a parser that takes an empty object
// for a missing one.
TEST_CASE("A3a: an empty sprites object is fine") {
  json empty = json::parse(kExample);
  empty["sprites"] = json::object();
  const Manifest manifest = parse_manifest(empty.dump());
  CHECK(manifest.sprites.empty());
  CHECK(manifest.warnings.empty());
}

TEST_CASE("A3: a bad entry is left out with a warning, the others are kept") {
  struct Case {
    std::string what;
    json entry;
  };
  std::vector<Case> cases;
  for (const char* field : {"file", "frame_w", "frame_h", "frames", "fps", "loop", "anchor"}) {
    json entry = good_entry();
    entry.erase(field);
    cases.push_back({std::string("without ") + field, entry});
  }
  const auto change = [&cases](const char* field, const json& value) {
    json entry = good_entry();
    entry[field] = value;
    cases.push_back({std::string(field) + " = " + value.dump(), entry});
  };
  change("file", 5);
  change("frame_w", "224");
  change("frames", "8");
  change("fps", "8");
  change("loop", 1);
  change("anchor", "112,120");
  change("anchor", json::array({112}));
  change("anchor", json::array({"112", "120"}));
  change("frame_w", 0);
  change("frame_h", 0);
  change("frame_h", -176);
  change("frames", 0);
  change("fps", 0);
  change("fps", -1);
  change("file", "../x.png");
  change("file", "a/../../x.png");
  change("file", "..\\x.png");
  change("file", "/x.png");
  change("file", "C:/x.png");
  change("file", "C:\\x.png");
  cases.push_back({"not an object", json("odd.png")});

  for (const Case& c : cases) {
    CAPTURE(c.what);
    const Manifest manifest = parse_manifest(with_entry(c.entry).dump());
    CHECK(manifest.sprites.count("odd") == 0);
    CHECK(manifest.sprites.count("tile_floor_a") == 1);
    CHECK(manifest.sprites.count("pylon") == 1);
    CHECK(manifest.warnings.size() == 1);
    CHECK(starts_with(manifest.warnings.empty() ? "" : manifest.warnings[0], "odd"));
  }
}

TEST_CASE("A4: the frame at a time") {
  Sprite loop;
  loop.frames = 8;
  loop.fps = 8;
  loop.loop = true;
  CHECK(frame_at(loop, 0) == 0);
  CHECK(frame_at(loop, 124) == 0);
  CHECK(frame_at(loop, 125) == 1);
  CHECK(frame_at(loop, 875) == 7);
  CHECK(frame_at(loop, 1000) == 0);
  CHECK(frame_at(loop, 1125) == 1);
  CHECK(frame_at(loop, -5) == 0);
  CHECK(frame_at(loop, -1000) == 0);

  Sprite once = loop;
  once.loop = false;
  CHECK(frame_at(once, 125) == 1);
  CHECK(frame_at(once, 875) == 7);
  CHECK(frame_at(once, 1000) == 7);
  CHECK(frame_at(once, 5000) == 7);
  CHECK(frame_at(once, -5) == 0);
}

TEST_CASE("A4: Unix times are not too large") {
  // sprite_elapsed counts from 0 in most states, so real times arrive here.
  // 1,800,000,000,125 ms at 8 fps is frame 14,400,000,001, which is 1 of 8.
  Sprite sprite;
  sprite.frames = 8;
  sprite.fps = 8;
  CHECK(frame_at(sprite, 1'800'000'000'125) == 1);
  sprite.loop = false;
  CHECK(frame_at(sprite, 1'800'000'000'125) == 7);
}
