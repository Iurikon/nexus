#include <app/sprite_store.h>
#include <app/theme_model.h>

#include <chrono>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string_view>
#include <vector>

#include <rlgl.h>

#include <app/theme.h>

namespace nexus::app {
namespace {

using namespace palette;

struct Shape {
  const char* name;
  int w, h, anchor_x, anchor_y;
};
constexpr std::array<Shape, 9> kRoomShapes = {{{"tile_floor_a", 128, 64, 64, 32},
                                               {"tile_floor_b", 128, 64, 64, 32},
                                               {"tile_floor_glow", 128, 64, 64, 32},
                                               {"desk", 224, 176, 112, 120},
                                               {"desk_screen_on", 224, 176, 112, 120},
                                               {"nexus_core", 320, 352, 160, 272},
                                               {"pylon", 96, 176, 48, 144},
                                               {"plant", 96, 128, 48, 100},
                                               {"wall_segment", 160, 160, 80, 128}}};
constexpr const char* kArchetypes[] = {"designer", "tester", "implementer",
                                       "reviewer", "artist", "lead"};
constexpr const char* kStates[] = {"idle", "work", "talk", "done", "error"};

// --- Placeholder shapes, in frame pixels round the anchor at (0, 0) ------------------

using Points = std::vector<Vector2>;

unsigned placeholder_ink(unsigned nexus_rgb, unsigned themed_rgb) {
  return active_theme() == ThemeId::nexus ? nexus_rgb : themed_rgb;
}

// The projection of art.md, section 2.
Vector2 iso(float x, float y, float z) { return {64 * (x + y), 32 * (x - y) - 78.384f * z}; }

void fill(const Points& points, Color tint) {   // convex
  for (std::size_t i = 1; i + 1 < points.size(); ++i) {
    DrawTriangle(points[0], points[i], points[i + 1], tint);
  }
}
void stroke(const Points& points, float width, Color tint, bool closed = false) {
  for (std::size_t i = 0; i + 1 < points.size(); ++i) {
    DrawLineEx(points[i], points[i + 1], width, tint);
    DrawCircleV(points[i + 1], width / 2, tint);
  }
  if (closed && !points.empty()) DrawLineEx(points.back(), points.front(), width, tint);
}
// A box standing on the grid: its top and the two faces that the camera sees.
void box(float x0, float x1, float y0, float y1, float z0, float z1, Color top, Color left,
         Color right) {
  fill({iso(x0, y0, z1), iso(x1, y0, z1), iso(x1, y1, z1), iso(x0, y1, z1)}, top);
  fill({iso(x0, y0, z0), iso(x1, y0, z0), iso(x1, y0, z1), iso(x0, y0, z1)}, left);
  fill({iso(x1, y0, z0), iso(x1, y1, z0), iso(x1, y1, z1), iso(x1, y0, z1)}, right);
}
void disc(float z, float radius, Color tint) {
  const Vector2 c = iso(0, 0, z);
  DrawEllipse(static_cast<int>(c.x), static_cast<int>(c.y), radius * 90.5f, radius * 45.25f, tint);
}
// Two facets each side of the middle line, light from the upper left.
void crystal(Vector2 c, float half_width, float up, float down, unsigned dark, unsigned mid,
             unsigned light) {
  const Vector2 top{c.x, c.y - up}, bottom{c.x, c.y + down};
  const Vector2 left{c.x - half_width, c.y}, right{c.x + half_width, c.y};
  const Vector2 inner{c.x - half_width * 0.25f, c.y + half_width * 0.2f};
  fill({top, inner, left}, colour(light));
  fill({top, right, inner}, colour(mid));
  fill({left, inner, bottom}, colour(mid));
  fill({inner, right, bottom}, colour(dark));
}

void draw_desk() {
  DrawEllipse(0, 0, 74, 34, colour(void_blue, 0.6f));
  fill({iso(-0.25f, -0.24f, 0.34f), iso(0.25f, -0.24f, 0.34f), iso(0, -0.24f, 0.06f)}, colour(cyan));
  box(-0.95f, 0.95f, -0.46f, -0.02f, 0.34f, 0.42f, colour(slate), colour(gold), colour(gold_deep));
  stroke({iso(-0.95f, -0.46f, 0.43f), iso(0.95f, -0.46f, 0.43f), iso(0.95f, -0.02f, 0.43f)}, 2.5f,
         colour(gold_light));
  box(-0.78f, -0.46f, -0.2f, -0.12f, 0.42f, 0.46f, colour(navy), colour(obsidian), colour(obsidian));
}

void draw_screen() {
  const auto at = [](float along, float height) {   // on the panel, 0 to 1 each way
    return iso(-0.91f + 0.58f * along, -0.25f + 0.2f * along, 0.61f + 0.46f * height);
  };
  fill({at(0, 0), at(1, 0), at(1, 1), at(0, 1)}, colour(placeholder_ink(0x14566F, cyan_deep)));
  stroke({at(0, 0), at(1, 0), at(1, 1), at(0, 1)}, 2, colour(cyan), true);
  constexpr float bars[] = {0.7f, 0.45f, 0.62f, 0.3f, 0.55f};
  for (int i = 0; i < 5; ++i) {
    const float y = 0.84f - 0.17f * static_cast<float>(i);
    stroke({at(0.12f, y), at(0.12f + bars[i], y)}, 2.4f, colour(i % 2 ? cyan : cyan_core));
  }
}

void draw_core() {
  disc(0, 1.45f, colour(void_blue, 0.7f));
  disc(0.05f, 1.35f, colour(navy));
  disc(0.14f, 1.33f, colour(gold_deep));
  disc(0.15f, 1.29f, colour(obsidian));
  disc(0.24f, 0.92f, colour(slate));
  disc(0.28f, 0.86f, colour(cyan_deep));
  disc(0.28f, 0.8f, colour(navy));
  const auto arm = [](float x, float y) {
    Points line;
    for (int i = 0; i <= 12; ++i) {
      const float t = static_cast<float>(i) / 12;
      const float reach = 0.8f + 0.36f * std::sin(t * 2.4f) - 0.42f * t * t;
      line.push_back(iso(x * reach, y * reach, 0.28f + 1.75f * t));
    }
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
      const float width = 15 - 1.05f * static_cast<float>(i);
      DrawLineEx(line[i], line[i + 1], width, colour(gold_deep));
      DrawCircleV(line[i + 1], width / 2, colour(gold_deep));
      DrawLineEx({line[i].x - 2, line[i].y}, {line[i + 1].x - 2, line[i + 1].y}, width * 0.55f,
                 colour(gold));
    }
  };
  arm(0, 1);
  arm(-1, 0);
  crystal(iso(0, 0, 1.05f), 30, 30, 34, cyan_deep, cyan, cyan_core);
  crystal(iso(0, 0, 1.86f), 34, 78, 22, cyan_deep, cyan, cyan_core);
  crystal(iso(0, 0, 1.5f), 11, 12, 12, violet_cloth, violet, violet_light);
  arm(1, 0);
  arm(0, -1);
}

void draw_pylon() {
  disc(0, 0.3f, colour(void_blue, 0.7f));
  disc(0.04f, 0.26f, colour(gold_deep));
  disc(0.07f, 0.23f, colour(obsidian));
  Points arc;
  for (int i = 0; i <= 14; ++i) {
    const float t = static_cast<float>(i) / 14;
    arc.push_back({-24 * std::sin(t * 2.7f) + 2, -6 - 98 * t});
  }
  stroke(arc, 5, colour(gold));
  crystal({2, -62}, 10, 46, 26, cyan_deep, cyan, cyan_core);
  crystal({15, -52}, 6, 26, 18, cyan_deep, cyan, cyan_core);
  crystal({8, -30}, 5, 14, 12, violet_cloth, violet, violet_light);
}

void draw_plant() {
  disc(0, 0.24f, colour(void_blue, 0.7f));
  for (int i = 0; i < 9; ++i) {
    const float lean = (static_cast<float>(i) - 4) / 4;
    const Vector2 root{0, -20}, tip{lean * 32, -66 + std::abs(lean) * 26};
    const Vector2 bend{lean * 16, -62};
    Points blade;
    for (int k = 0; k <= 8; ++k) {
      const float t = static_cast<float>(k) / 8, u = 1 - t;
      blade.push_back({u * u * root.x + 2 * u * t * bend.x + t * t * tip.x,
                       u * u * root.y + 2 * u * t * bend.y + t * t * tip.y});
    }
    stroke(blade, 4.5f, colour(i % 2 ? placeholder_ink(0x147560u, leaf) : leaf));
    if (i % 4 == 2) crystal({tip.x, tip.y - 6}, 3.5f, 8, 6, violet_cloth, violet, violet_light);
  }
  fill({{-19, -22}, {19, -22}, {11, -6}, {-11, -6}}, colour(obsidian));
  DrawEllipse(0, -22, 20, 7, colour(gold));
  DrawEllipse(0, -22, 16, 5, colour(placeholder_ink(0x0A2A2E, obsidian)));
}

void draw_wall() {
  const auto face = [](float x0, float x1, float z0, float z1, Color tint) {
    fill({iso(x0, 0.43f, z0), iso(x1, 0.43f, z0), iso(x1, 0.43f, z1), iso(x0, 0.43f, z1)}, tint);
  };
  face(-0.5f, 0.5f, 0.16f, 0.9f, colour(placeholder_ink(0x123048, navy)));
  face(-0.5f, 0.5f, 0.16f, 0.4f, colour(placeholder_ink(0x1A2C5C, navy)));
  for (float x : {-0.24f, 0.0f, 0.24f}) {
    stroke({iso(x, 0.43f, 0.3f), iso(x, 0.43f, 0.76f)}, 2, colour(x == 0 ? violet : cyan_deep));
  }
  box(-0.5f, 0.5f, 0.36f, 0.48f, 0, 0.18f, colour(slate), colour(navy), colour(obsidian));
  Points rail;
  for (int i = 0; i <= 10; ++i) {
    const float x = -0.5f + 0.1f * static_cast<float>(i);
    rail.push_back(iso(x, 0.43f, 0.88f + 0.44f * x * x));
  }
  stroke(rail, 3.5f, colour(gold));
  for (float x : {-0.5f, 0.5f}) {
    stroke({iso(x, 0.43f, 0.02f), iso(x, 0.43f, 1.0f)}, 7, colour(navy));
    crystal(iso(x, 0.43f, 1.02f), 6, 7, 7, gold_deep, gold, gold_light);
  }
}

void draw_headgear(std::string_view archetype) {
  if (archetype == "designer") {
    DrawEllipse(0, -104, 34, 9, colour(gold_deep));
    DrawEllipse(0, -106, 34, 8, colour(gold));
    DrawEllipse(0, -109, 15, 6, colour(slate_light));
  } else if (archetype == "tester") {
    for (float side : {-1.0f, 1.0f}) {
      stroke({{side * 8, -106}, {side * 24, -134}}, 2.5f, colour(gold));
      DrawCircleV({side * 24, -136}, 5, colour(cyan));
    }
  } else if (archetype == "implementer") {
    fill({{-23, -116}, {23, -116}, {23, -98}, {-23, -98}}, colour(gold));
    fill({{-23, -102}, {23, -102}, {23, -98}, {-23, -98}}, colour(gold_deep));
    fill({{-7, -121}, {7, -121}, {7, -98}, {-7, -98}}, colour(slate));
  } else if (archetype == "reviewer") {
    fill({{-21, -96}, {6, -146}, {21, -96}}, colour(ivory_shade));
    fill({{4, -96}, {6, -146}, {21, -96}}, colour(placeholder_ink(0x9AA8D0, ivory_shade)));
    stroke({{-21, -97}, {21, -97}}, 3, colour(gold));
  } else if (archetype == "artist") {
    DrawEllipse(-6, -108, 25, 10, colour(violet_cloth));
    DrawEllipse(-10, -111, 17, 6, colour(violet));
    stroke({{2, -112}, {14, -132}, {30, -138}}, 3, colour(violet_light));
  } else {
    for (float x : {-17.0f, 0.0f, 17.0f}) {
      const float top = x == 0 ? -146.0f : -132.0f;
      fill({{x - 7, -103}, {x * 1.25f, top}, {x + 7, -103}}, colour(gold));
      fill({{x, -103}, {x * 1.25f, top}, {x + 7, -103}}, colour(gold_deep));
    }
  }
}

void draw_agent(std::string_view archetype, std::string_view state) {
  const unsigned cloth = archetype == "designer"   ? slate_light
                         : archetype == "tester"   ? teal
                         : archetype == "reviewer" ? placeholder_ink(0xA9B6DA, ivory_shade)
                         : archetype == "artist"   ? violet_cloth
                         : archetype == "lead"     ? navy
                                                   : slate;
  const bool failed = state == "error", done = state == "done", talk = state == "talk";
  const float raise = done ? -14.0f : talk ? -8.0f : 0.0f;
  const float wide = archetype == "lead" ? 1.3f : 1.0f;

  fill({{-13, -42}, {13, -42}, {0, -8}}, colour(cloth));
  if (failed && active_theme() == ThemeId::taldarim) {
    crystal({0, -18}, 5, 8, 12, void_blue, obsidian, navy);
  } else {
    crystal({0, -18}, 5, 8, 12, cyan_deep, cyan, cyan_core);
  }
  fill({{-16, -72}, {16, -72}, {20, -40}, {-20, -40}}, colour(cloth));
  stroke({{0, -72}, {0, -44}}, 2.5f, colour(gold));
  for (float side : {-1.0f, 1.0f}) {
    fill({{side * 12, -74}, {side * 34 * wide, -68}, {side * 22, -56}}, colour(gold));
    fill({{side * 12, -74}, {side * 34 * wide, -68}, {side * 24, -71}}, colour(gold_light));
    DrawCircleV({side * 25, -46 + raise}, 7, colour(ivory_shade));
    DrawCircleV({side * 25 - 1.5f, -47.5f + raise}, 5, colour(ivory));
  }
  DrawCircleV({0, -90}, 22, colour(ivory_shade));
  DrawCircleV({-2, -92}, 19.5f, colour(ivory));
  DrawEllipse(-1, -88, 16, 12, colour(obsidian));
  for (float side : {-1.0f, 1.0f}) {
    const float x = side * 6.5f - 1;
    if (failed) {
      stroke({{x - 3, -88 - side * 2}, {x + 3, -88 + side * 2}}, 4, colour(error));
    } else if (done) {
      stroke({{x - 3, -86}, {x, -89.5f}, {x + 3, -86}}, 2.6f, colour(cyan_core));
    } else {
      DrawEllipse(static_cast<int>(x), -88, 3, state == "work" ? 3.2f : 4.8f, colour(cyan_core));
    }
  }
  draw_headgear(archetype);

  // The state glyph, where the real sprites have it.
  const Vector2 glyph{46, -136};
  if (done) {
    const Points tick{{glyph.x - 9, glyph.y}, {glyph.x - 2, glyph.y + 7}, {glyph.x + 9, glyph.y - 7}};
    stroke(tick, 7, colour(void_blue));
    stroke(tick, 4, colour(success));
  } else if (failed) {
    fill({{glyph.x, glyph.y - 12}, {glyph.x + 12, glyph.y}, {glyph.x, glyph.y + 12}, {glyph.x - 12, glyph.y}},
         colour(error));
    const Color ink = colour(active_theme() == ThemeId::taldarim ? void_blue : ivory);
    stroke({{glyph.x, glyph.y - 6}, {glyph.x, glyph.y + 1}}, 3, ink);
    DrawCircleV({glyph.x, glyph.y + 6}, 1.8f, ink);
  } else if (talk) {
    DrawRectangleRounded({glyph.x - 12, glyph.y - 9, 24, 15}, 0.5f, 8, colour(cyan));
    DrawRectangleRounded({glyph.x - 10.5f, glyph.y - 7.5f, 21, 12}, 0.5f, 8, colour(obsidian));
    for (float x : {-6.0f, 0.0f, 6.0f}) DrawCircleV({glyph.x + x, glyph.y - 1.5f}, 2, colour(cyan_core));
  }
}

// Tiles need the exact mask of art.md, section 2, or seams would show.
Image tile_image(std::string_view name) {
  Image image = GenImageColor(128, 64, BLANK);
  for (int y = 0; y < 64; ++y) {
    for (int x = 0; x < 128; ++x) {
      const float dx = static_cast<float>(x) + 0.5f - 64, dy = 2 * (static_cast<float>(y) + 0.5f - 32);
      const float edge = std::abs(dx) + std::abs(dy);
      if (edge >= 64) continue;
      const float round = std::hypot(dx, dy);
      unsigned pixel = placeholder_ink(0x101B3A, obsidian);
      if (edge > 62) {
        pixel = placeholder_ink(0x070C1C, void_blue);
      } else if (edge > 53 && edge < 55) {
        pixel = placeholder_ink(0x17254A, navy);
      }
      if (name == "tile_floor_b" && (std::abs(round - 24) < 3 && std::abs(dy) < 18)) pixel = placeholder_ink(0x1F3060, slate);
      if (name == "tile_floor_glow") {
        const bool channel = std::abs(std::abs(dx) - std::abs(dy)) < 1.6f && round > 22;
        if (std::abs(round - 21) < 1.8f || channel) pixel = placeholder_ink(0x25A6CC, cyan);
        if (std::abs(dx) + std::abs(dy) < 8) pixel = violet;
      }
      ImageDrawPixel(&image, x, y, colour(pixel));
    }
  }
  return image;
}

void sharpen_when_small(Texture2D& texture) {   // mipmaps, for zoom levels below 1
  GenTextureMipmaps(&texture);
  SetTextureFilter(texture, TEXTURE_FILTER_TRILINEAR);
  SetTextureWrap(texture, TEXTURE_WRAP_CLAMP);
}

// Drawn at four times the size and reduced, which gives smooth edges.
template <typename Draw>
Texture2D smooth_texture(int w, int h, int anchor_x, int anchor_y, Draw draw) {
  constexpr int k = 4;
  RenderTexture2D large = LoadRenderTexture(w * k, h * k);
  BeginTextureMode(large);
  ClearBackground(colour(obsidian, 0));
  rlDisableBackfaceCulling();
  begin_layer_blend();
  BeginMode2D({{static_cast<float>(anchor_x * k), static_cast<float>(anchor_y * k)}, {0, 0}, 0, k});
  draw();
  EndMode2D();
  EndBlendMode();
  rlEnableBackfaceCulling();
  EndTextureMode();
  Image image = LoadImageFromTexture(large.texture);
  UnloadRenderTexture(large);
  ImageFlipVertical(&image);
  ImageAlphaPremultiply(&image);
  // Averages of whole 4 by 4 blocks, back to straight alpha.
  Image small = GenImageColor(w, h, BLANK);
  const auto* const from = static_cast<const unsigned char*>(image.data);
  auto* const to = static_cast<unsigned char*>(small.data);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int sum[4] = {};
      for (int j = 0; j < k; ++j) {
        for (int i = 0; i < k; ++i) {
          const auto* const p = from + 4 * ((y * k + j) * w * k + x * k + i);
          for (int channel = 0; channel < 4; ++channel) sum[channel] += p[channel];
        }
      }
      unsigned char* const out = to + 4 * (y * w + x);
      for (int channel = 0; channel < 3; ++channel) {
        out[channel] = static_cast<unsigned char>(
            sum[3] ? std::min(255, sum[channel] * 255 / sum[3]) : 0);
      }
      out[3] = static_cast<unsigned char>(sum[3] / (k * k));
    }
  }
  UnloadImage(image);
  const Texture2D texture = LoadTextureFromImage(small);
  UnloadImage(small);
  return texture;
}

Strip make_placeholder(const std::string& name) {
  Shape shape{"", 128, 192, 64, 168};   // an agent
  for (const Shape& room : kRoomShapes) {
    if (name == room.name) shape = room;
  }
  Strip strip;
  strip.placeholder = true;
  strip.sprite = {"", shape.w, shape.h, 1, 1, true, static_cast<double>(shape.anchor_x),
                  static_cast<double>(shape.anchor_y)};
  if (name.starts_with("tile_")) {
    const Image image = tile_image(name);
    strip.texture = LoadTextureFromImage(image);
    UnloadImage(image);
    return strip;
  }
  strip.texture = smooth_texture(shape.w, shape.h, shape.anchor_x, shape.anchor_y, [&name] {
    if (name == "desk") return draw_desk();
    if (name == "desk_screen_on") return draw_screen();
    if (name == "nexus_core") return draw_core();
    if (name == "pylon") return draw_pylon();
    if (name == "plant") return draw_plant();
    if (name == "wall_segment") return draw_wall();
    const std::string_view rest = std::string_view(name).substr(6);   // after "agent_"
    const std::size_t split = rest.rfind('_');
    draw_agent(rest.substr(0, split), rest.substr(split + 1));
  });
  sharpen_when_small(strip.texture);
  return strip;
}

// "" and a texture, or what is wrong.
std::string load_strip(const std::filesystem::path& folder, const Sprite& sprite, Texture2D& texture) {
  if (folder.empty()) return "file not found";
  std::ifstream file(folder / path_from_utf8(sprite.file), std::ios::binary);
  if (!file) return "file not found";
  const std::vector<char> bytes{std::istreambuf_iterator<char>(file), {}};
  Image image = LoadImageFromMemory(".png", reinterpret_cast<const unsigned char*>(bytes.data()),
                                    static_cast<int>(bytes.size()));
  if (!IsImageValid(image)) return "not a readable PNG";
  if (image.width != sprite.frame_w * sprite.frames || image.height != sprite.frame_h) {
    UnloadImage(image);
    return "wrong picture size";
  }
  texture = LoadTextureFromImage(image);
  UnloadImage(image);
  return IsTextureValid(texture) ? "" : "too large for the graphics card";
}

}  // namespace

Color colour(unsigned rgb, float alpha) {
  return {static_cast<unsigned char>(rgb >> 16), static_cast<unsigned char>(rgb >> 8),
          static_cast<unsigned char>(rgb),
          static_cast<unsigned char>(std::clamp(alpha, 0.0f, 1.0f) * 255 + 0.5f)};
}

void begin_layer_blend() {
  rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ONE, RL_ONE_MINUS_SRC_ALPHA,
                            RL_FUNC_ADD, RL_FUNC_ADD);
  BeginBlendMode(BLEND_CUSTOM_SEPARATE);
}

SpriteStore::SpriteStore(const std::filesystem::path& folder) : folder_(folder) {}

bool SpriteStore::load(int budget_ms) {
  const auto start = std::chrono::steady_clock::now();
  if (!started_) {
    started_ = true;
    std::ifstream file;
    if (!folder_.empty()) file.open(folder_ / "manifest.json", std::ios::binary);
    if (file) manifest_ = parse_manifest(std::string{std::istreambuf_iterator<char>(file), {}});
    for (const std::string& warning : manifest_.warnings) {
      TraceLog(LOG_WARNING, "NEXUS: %s", warning.c_str());
    }
    for (const Shape& shape : kRoomShapes) pending_.push_back(shape.name);
    for (const char* archetype : kArchetypes) {
      for (const char* state : kStates) {
        pending_.push_back(std::string("agent_") + archetype + "_" + state);
      }
    }
    if (manifest_.sprites.contains("fx_ambient")) pending_.push_back("fx_ambient");
  }

  while (next_ < pending_.size()) {
    const std::string& name = pending_[next_++];
    Strip strip;
    std::string problem = "sprite absent from manifest";
    if (const auto it = manifest_.sprites.find(name); it != manifest_.sprites.end()) {
      strip.sprite = it->second;
      problem = load_strip(folder_, strip.sprite, strip.texture);
    }
    if (problem.empty()) {
      if (!name.starts_with("tile_")) sharpen_when_small(strip.texture);
      strips_.emplace(name, strip);
    } else {
      const bool already_warned = std::ranges::any_of(manifest_.warnings, [&](const std::string& warning) {
        return warning.starts_with(name) && warning.compare(name.size(), 2, ": ") == 0;
      });
      if (!already_warned) TraceLog(LOG_WARNING, "NEXUS: %s: %s", name.c_str(), problem.c_str());
      if (name != "fx_ambient") strips_.emplace(name, make_placeholder(name));
    }
    if (budget_ms >= 0 &&
        std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(budget_ms)) break;
  }
  return next_ == pending_.size();
}

SpriteStore::~SpriteStore() {
  for (const auto& [name, strip] : strips_) UnloadTexture(strip.texture);
}

const Strip* SpriteStore::find(const std::string& name) const {
  const auto it = strips_.find(name);
  return it != strips_.end() ? &it->second : nullptr;
}

const Strip& SpriteStore::get(const std::string& name) const {
  if (const Strip* strip = find(name)) return *strip;
  return strips_.at("agent_implementer_idle");
}

}  // namespace nexus::app
