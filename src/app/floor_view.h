#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <raylib.h>

#include <app/floor_model.h>
#include <app/office_model.h>
#include <app/sprite_store.h>
#include <app/theme_model.h>
#include <nexus/config.h>

struct ImDrawList;

namespace nexus::app {

// What the user clicked. The view changes no selection; Panels does.
struct FloorAction {
  enum class Kind {
    none,
    desk,                                   // also the report marker of a desk
    bubble,
    room,                                   // the floor of an office, or the sign of an inactive one
    nothing,                                // the void between and round the rooms
  } kind = Kind::none;
  int office = 0;                           // of a desk, bubble or room
  std::string agent;                        // of a desk or bubble
};

enum class Warp { none, in, out };

// One office as the floor shows it, for one frame.
struct FloorRoom {
  int office = 0, slot = 0;
  const RunState* run = nullptr;            // never null in draw()
  std::string selected;                     // agent
  std::string name;
  OfficeSign sign;
  bool active = false;
  Warp warp = Warp::none;                   // out: it takes no clicks
  std::int64_t warp_ms = 0;                 // since the warp began; not used for none
};

// The floor with the rooms of all offices. draw() fills the current ImGui window.
class FloorView {
 public:
  FloorView(const std::filesystem::path& assets, ThemeId);
  void show_theme(ThemeId, std::int64_t now_ms);
  void load_theme_frame(std::int64_t now_ms, bool immediate = false);
  ~FloorView();
  FloorView(const FloorView&) = delete;
  FloorView& operator=(const FloorView&) = delete;

  FloorAction draw(const std::vector<FloorRoom>&, const Config&, std::int64_t now_ms);

  // The camera. now_ms and start_ms are on the clock of draw().
  void show_all(std::int64_t start_ms);     // glides to a fit of all rooms from this time on
  void reveal(int slot, std::int64_t now_ms);   // the same, unless this room is completely in sight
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

  struct SignBox {
    Vec2 min, max;                          // on the view
    std::string name, status;               // cut to fit
  };
  // What the view keeps of a room between frames, and what it works out for this one.
  struct Room {
    int office = 0;
    std::optional<Expansion> expanded;      // these three belong to one run
    std::int64_t run_started_ms = 0;
    bool viewing_history = false;

    const FloorRoom* now = nullptr;         // only during draw()
    std::vector<Desk> desks;                // without the room's offset
    WarpPose pose;                          // room 1 and the rest 0 without a warp
    std::vector<Overlay> overlays;
    std::optional<SignBox> sign;            // only with two or more rooms
  };
  struct Tips {                             // the tooltip of all labels together
    std::optional<FloorHit> label;
    std::string label_text, desk_text;
  };
  enum class Fit { none, all, one };        // what the camera follows until it is moved

  void take_rooms(const std::vector<FloorRoom>&, std::int64_t now_ms);
  void move_camera(std::int64_t now_ms);
  FloorBox fit_area() const;
  bool show_agent(const Room&, const std::string& agent, std::int64_t now_ms) const;
  void layout_overlays(std::int64_t now_ms, Vec2 clip_min, Vec2 clip_max);
  void layout_overlays(Room&, std::int64_t now_ms, Vec2 clip_min, Vec2 clip_max);
  std::optional<SignBox> layout_sign(const Room&) const;
  void draw_overlays(Room&, const Config&, Vec2 origin, float scroll_wheel);
  void draw_sign(const Room&, std::int64_t now_ms, Vec2 origin) const;
  void draw_ground(std::int64_t now_ms);
  void draw_scene(const Config&, std::int64_t now_ms);
  void draw_room(const Room&, const Config&, std::int64_t now_ms);
  void draw_warping_room(const Room&, const Config&, std::int64_t now_ms);
  void draw_warp_field(const Room&);
  void draw_void_arcs(const Room&, Vec2 centre) const;
  void draw_warp_column(const Room&, std::int64_t now_ms);
  void draw_void_column(const Room&, std::int64_t now_ms);
  void draw_warp_flash(const Room&);
  void draw_outline(const Room&, std::int64_t now_ms);
  void draw_motes(const Room&, std::int64_t now_ms);
  void draw_desk(const Room&, const Desk&, const AgentState*, const Config&, std::int64_t now_ms);
  void draw_beams(const Room&, std::int64_t now_ms);
  void draw_labels(const Room&, const Config&, std::int64_t now_ms, Vec2 origin, Tips&);
  void show_tips(const Tips&);
  void draw_strip(const Strip&, int frame, Vec2 world, Color tint = WHITE, bool mirrored = false) const;
  void soft_line(Vec2 a, Vec2 b, float width, Color) const;    // screen points
  void effect_outline(const Vec2 (&points)[4], float width, Color, std::int64_t now_ms) const;
  void footprint(Vec2 centre, float grow, float width, Color,
                 std::optional<std::int64_t> effect_ms = std::nullopt) const;
  // Points of a room are given without its offset. at() chooses the room.
  void at(const Room& room) { offset_ = room_offset(room.now->slot); }
  Vec2 screen(Vec2 point) const;
  Vec2 world_at(Vec2 pointer) const;
  bool holding_floor() const { return loading_sprites_ && old_scene_.id; }
  Vec2 projection_size() const;

  void release_old_theme();
  void draw_theme_reveal(ImDrawList*, Vec2 origin, Vec2 size, std::int64_t now_ms) const;

  std::filesystem::path assets_;
  std::unique_ptr<SpriteStore> sprites_, loading_sprites_, old_sprites_;
  RenderTexture2D old_scene_{};
  std::int64_t load_started_ms_ = 0, reveal_started_ms_ = 0;
  ThemeId reveal_to_ = ThemeId::nexus;
  Texture2D line_{}, glow_{}, smoke_{};
  Font letters_{};
  RenderTexture2D ground_{}, scene_{}, warp_{};
  int ground_frame_ = -1;
  Vec2 view_{};
  FloorCamera camera_{};
  Fit fit_ = Fit::all;
  int fit_slot_ = 0;                        // of Fit::one
  std::optional<std::int64_t> glide_ms_;    // when the glide to the fit began
  FloorCamera glide_from_{};
  std::vector<int> taken_slots_;            // of the rooms of the last frame
  bool dragged_ = false;
  std::vector<Desk> slots_;                 // all 17 desks of a room
  std::vector<Room> rooms_;                 // back to front, the order of drawing
  Vec2 offset_{};                           // of the room that is worked on
  std::optional<FloorHit> hovered_;         // a desk
  std::optional<FloorHit> tooltip_label_;
  double tooltip_label_since_ = 0;
};
}
