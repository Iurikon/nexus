#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <app/floor_model.h>
#include <nexus/events.h>

namespace nexus::app {

inline constexpr int kMaxOffices = 4;

// ---- Rooms. A slot is the place of a room, 0 to 3. ----

Vec2 room_offset(int slot);                // world, from room 0; {0, 0} for other slots
std::optional<int> free_slot(const std::vector<int>& taken);   // the lowest, if any
std::vector<int> back_to_front(std::vector<int> slots);

struct FloorBox { Vec2 min, max; };
FloorBox floor_box(const std::vector<int>& slots);   // what a fit shows; empty: room 0
FloorCamera fit_box(const FloorBox&, Vec2 view);
Vec2 keep_in(const FloorBox&, Vec2 target);          // limit of panning
bool box_visible(const FloorBox&, const FloorCamera&, Vec2 view);   // completely

inline constexpr std::int64_t kGlideMs = 700;
FloorCamera glide(const FloorCamera& from, const FloorCamera& to, std::int64_t elapsed_ms);

// ---- Hits ----

struct RoomDesks {
  int office = 0;
  int slot = 0;
  std::vector<Desk> desks;                 // from layout_desks, without the room's offset
};
struct FloorHit {
  int office = 0;
  std::string agent;                       // empty: the room, but no desk
  bool operator==(const FloorHit&) const = default;
};
std::optional<FloorHit> floor_hit(const std::vector<RoomDesks>&, Vec2 world);

bool show_labels(std::size_t rooms, float zoom);

// ---- Warp ----

inline constexpr std::int64_t kWarpInMs = 2600, kWarpOutMs = 900;
struct WarpPose {
  float field = 0;                         // energy field and outline on the ground
  float column = 0;                        // column of light
  float room = 0;                          // opacity of the room
  float tint = 0;                          // 1: all cyan, 0: its own colours
  float flash = 0;
  bool done = false;
};
WarpPose warp_in(std::int64_t elapsed_ms);
WarpPose warp_out(std::int64_t elapsed_ms);

// ---- Words ----

std::vector<std::string> office_names(const std::vector<std::string>& folders);

enum class SignTone { quiet, working, waiting, done, failed };
struct OfficeSign {
  std::string status;
  SignTone tone = SignTone::quiet;
  int requests = 0;                        // that wait for the user
};
OfficeSign office_sign(const RunState&, bool busy, std::int64_t now_ms);

// ---- Demo ----

std::string demo_folder(const std::vector<std::string>& used);
std::int64_t demo_open_ms(int index);      // of --offices; index 0 is the first office

}  // namespace nexus::app
