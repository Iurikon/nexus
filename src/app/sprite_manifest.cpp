#include <app/sprite_manifest.h>

#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

namespace nexus::app {
namespace {

using nlohmann::json;

bool is_int(const json& object, const char* key, std::int64_t value) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number_integer() && *it == value;
}

// Fills the sprite. Returns what is wrong, or "".
std::string read_sprite(const json& entry, Sprite& sprite) {
  if (!entry.is_object()) return "wrong type";
  for (const char* key : {"file", "frame_w", "frame_h", "frames", "fps", "loop", "anchor"}) {
    if (!entry.contains(key)) return std::string("missing field ") + key;
  }

  const json& file = entry["file"];
  if (!file.is_string()) return "wrong type of file";
  sprite.file = file.get<std::string>();
  // A colon covers drive letters and alternate streams.
  if (sprite.file.empty() || sprite.file.front() == '/' || sprite.file.front() == '\\' ||
      sprite.file.find(':') != std::string::npos || sprite.file.find("..") != std::string::npos) {
    return "file not allowed";
  }

  const auto whole = [&entry](const char* key, int& out) -> std::string {
    const json& value = entry[key];
    if (!value.is_number_integer()) return std::string("wrong type of ") + key;
    const double number = value.get<double>();
    if (number < 1 || number > 16384) return std::string(key) + " out of range";
    out = static_cast<int>(number);
    return "";
  };
  for (const auto& [key, out] : {std::pair{"frame_w", &sprite.frame_w},
                                 std::pair{"frame_h", &sprite.frame_h},
                                 std::pair{"frames", &sprite.frames}}) {
    if (std::string problem = whole(key, *out); !problem.empty()) return problem;
  }

  if (!entry["fps"].is_number()) return "wrong type of fps";
  sprite.fps = entry["fps"].get<double>();
  if (!(sprite.fps > 0)) return "fps out of range";

  if (!entry["loop"].is_boolean()) return "wrong type of loop";
  sprite.loop = entry["loop"].get<bool>();

  const json& anchor = entry["anchor"];
  if (!anchor.is_array() || anchor.size() != 2 || !anchor[0].is_number() ||
      !anchor[1].is_number()) {
    return "wrong type of anchor";
  }
  sprite.anchor_x = anchor[0].get<double>();
  sprite.anchor_y = anchor[1].get<double>();
  return "";
}

}  // namespace

Manifest parse_manifest(std::string_view text) {
  Manifest manifest;
  const auto refuse = [&manifest](const char* why) {
    manifest.warnings.push_back(std::string("manifest: ") + why);
    return manifest;
  };

  const json root = json::parse(text, nullptr, false);
  if (root.is_discarded()) return refuse("not valid JSON");
  if (!root.is_object() || !is_int(root, "schema", 1)) return refuse("unsupported schema");
  const auto tile = root.find("tile");
  if (tile == root.end() || !tile->is_object() || !is_int(*tile, "w", 128) ||
      !is_int(*tile, "h", 64)) {
    return refuse("unsupported tile size");
  }
  const auto sprites = root.find("sprites");
  if (sprites == root.end() || !sprites->is_object()) return refuse("no sprites object");

  for (const auto& [name, entry] : sprites->items()) {
    Sprite sprite;
    const std::string problem = read_sprite(entry, sprite);
    if (problem.empty()) {
      manifest.sprites[name] = sprite;
    } else {
      manifest.warnings.push_back(name + ": " + problem);
    }
  }
  return manifest;
}

int frame_at(const Sprite& sprite, std::int64_t elapsed_ms) {
  if (elapsed_ms <= 0 || sprite.frames <= 1) return 0;
  const double frame = std::floor(static_cast<double>(elapsed_ms) * sprite.fps / 1000.0);
  if (sprite.loop) return static_cast<int>(std::fmod(frame, sprite.frames));
  return static_cast<int>(std::min<double>(frame, sprite.frames - 1));
}

}  // namespace nexus::app
