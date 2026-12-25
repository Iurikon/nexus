#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <raylib.h>

#include <app/floor_model.h>
#include <app/sprite_store.h>
#include <nexus/config.h>

struct ImDrawList;

namespace nexus::app {

struct FloorAction {
  enum class Kind { none, desk, bubble } kind = Kind::none;
  std::string agent;
};

// The office. draw() fills the current ImGui window.
class FloorView {
 public:
  explicit FloorView(const std::filesystem::path& art_folder);
  ~FloorView();
  FloorView(const FloorView&) = delete;
  FloorView& operator=(const FloorView&) = delete;

  FloorAction draw(const RunState&, const Config&, std::int64_t now_ms, std::string& selected);
 private:
  struct UtteranceKey {
    std::int64_t seq = 0;
    std::size_t fallback_index = 0;
    bool operator==(const UtteranceKey&) const = default;
  };
  struct Expansion {
    std::string agent;
    UtteranceKey key;
    float scroll = 0;
  };
  struct Overlay {
    const Desk* desk;
    const AgentState* agent;
    BubbleHit hit;
    Vec2 min, max;
    std::string_view text;
    UtteranceKey key;
    bool report_marker;
    bool expanded;
  };

  std::vector<Overlay> layout_overlays(const RunState&, std::int64_t now_ms,
                                       Vec2 clip_min, Vec2 clip_max);
  void draw_overlays(const std::vector<Overlay>&, const Config&, Vec2 origin, float scroll_wheel);
  void draw_ground(std::int64_t now_ms);
  void draw_scene(const RunState&, const Config&, std::int64_t now_ms, const std::string& selected);
  void draw_desk(const Desk&, const AgentState*, const Config&, std::int64_t now_ms,
                 bool viewing_history, bool selected);
  void draw_beams(const RunState&, std::int64_t now_ms);
  void draw_labels(const RunState&, const Config&, std::int64_t now_ms, const std::string& selected,
                   float left, float top);
  void draw_strip(const Strip&, int frame, Vec2 world, Color tint = WHITE, bool mirrored = false) const;
  void soft_line(Vec2 a, Vec2 b, float width, Color) const;    // screen points
  void footprint(Vec2 centre, float grow, float width, Color) const;
  Vec2 screen(Vec2 world) const { return world_to_screen(camera_, view_, world); }

  SpriteStore sprites_;
  Texture2D line_{}, glow_{};
  Font letters_{};
  RenderTexture2D ground_{}, scene_{};
  int ground_frame_ = -1;
  Vec2 view_{};
  FloorCamera camera_{};
  bool fitted_ = true;                      // follows the size of the view until moved
  bool dragged_ = false;
  std::vector<Desk> slots_, desks_;         // all 17, and those in use
  std::optional<std::string> hovered_;
  std::string tooltip_label_;
  double tooltip_label_since_ = 0;
  std::optional<Expansion> expanded_;
  std::int64_t run_started_ms_ = 0;
  bool viewing_history_ = false;
};
}
