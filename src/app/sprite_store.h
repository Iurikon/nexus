#pragma once
#include <filesystem>
#include <map>
#include <string>

#include <raylib.h>

#include <app/sprite_manifest.h>

namespace nexus::app {

struct Strip {
  Texture2D texture{};
  Sprite sprite;
  bool placeholder = false;
};

// Every sprite the floor needs: from the manifest where it is valid, else a shape
// drawn here. Needs an open window; stays empty of gaps, so callers never check.
class SpriteStore {
 public:
  explicit SpriteStore(const std::filesystem::path& folder);   // assets/floor, may not exist
  ~SpriteStore();
  SpriteStore(const SpriteStore&) = delete;
  SpriteStore& operator=(const SpriteStore&) = delete;
  const Strip& get(const std::string& name) const;
 private:
  std::map<std::string, Strip> strips_;
};

Color colour(unsigned rgb, float alpha = 1);     // from 0xRRGGBB
void begin_layer_blend();                        // straight alpha, keeps the target opaque
}
