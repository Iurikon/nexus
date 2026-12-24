#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <nexus/events.h>

namespace nexus::app {

struct Vec2 { float x = 0, y = 0; };
Vec2 tile_to_world(float c, float r);      // ((c - r) * 64, (c + r) * 32)
Vec2 world_to_tile(Vec2 world);            // the inverse

struct FloorCamera { Vec2 target; float zoom = 1; };          // target: world point at the centre
Vec2 world_to_screen(const FloorCamera&, Vec2 view, Vec2 world);
Vec2 screen_to_world(const FloorCamera&, Vec2 view, Vec2 screen);
FloorCamera zoom_at(FloorCamera, Vec2 view, Vec2 screen, float factor);  // 0.25 to 3
FloorCamera fit_room(Vec2 view);

inline constexpr int kCols = 17, kRows = 13;
struct Desk { std::string agent; int c = 0, r = 0; Vec2 centre; };   // on (c,r) and (c+1,r)
std::vector<Desk> layout_desks(const RunState&);
std::optional<std::string> desk_at(const std::vector<Desk>&, Vec2 world);
std::string agent_sprite(const AgentState&, std::int64_t now_ms);
std::int64_t sprite_elapsed(const AgentState&, std::int64_t now_ms);

struct DeparturePose { bool visible; float rise_px, opacity; };
DeparturePose departure_pose(const AgentState&, bool viewing_history, std::int64_t now_ms);

struct BubbleHit { std::string agent; Vec2 min, max; };
std::optional<std::string> bubble_at(const std::vector<BubbleHit>& back_to_front, Vec2 pointer);
}
