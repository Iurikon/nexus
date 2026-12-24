#include <app/floor_model.h>

#include <algorithm>
#include <array>
#include <utility>

namespace nexus::app {
namespace {

// By index in RunState::agents. Between any two desks, and between desks and the
// core on (7..9, 5..7), there is a free tile.
constexpr std::array<std::pair<int, int>, 17> kSlots = {{{7, 9},   {4, 5},  {11, 5}, {4, 8},
                                                         {11, 8},  {4, 2},  {11, 2}, {4, 11},
                                                         {11, 11}, {1, 5},  {14, 5}, {1, 8},
                                                         {14, 8},  {1, 2},  {14, 2}, {1, 11},
                                                         {14, 11}}};

constexpr float kMinZoom = 0.25f, kMaxZoom = 3.0f;
constexpr std::int64_t kTalkMs = 2500;
constexpr std::int64_t kDoneStripMs = 800, kDepartureMs = 700;

bool talking(const AgentState& agent, std::int64_t now_ms) {
  return agent.last_talk_ms != 0 && now_ms - agent.last_talk_ms < kTalkMs;
}

std::int64_t done_elapsed(const AgentState& agent, std::int64_t now_ms) {
  const std::int64_t talk_end = agent.last_talk_ms == 0 ? 0 : agent.last_talk_ms + kTalkMs;
  return now_ms - std::max(agent.status_since_ms, talk_end);
}

}  // namespace

Vec2 tile_to_world(float c, float r) { return {(c - r) * 64, (c + r) * 32}; }

Vec2 world_to_tile(Vec2 world) {
  const float difference = world.x / 64, sum = world.y / 32;
  return {(sum + difference) / 2, (sum - difference) / 2};
}

Vec2 world_to_screen(const FloorCamera& camera, Vec2 view, Vec2 world) {
  return {(world.x - camera.target.x) * camera.zoom + view.x / 2,
          (world.y - camera.target.y) * camera.zoom + view.y / 2};
}

Vec2 screen_to_world(const FloorCamera& camera, Vec2 view, Vec2 screen) {
  return {(screen.x - view.x / 2) / camera.zoom + camera.target.x,
          (screen.y - view.y / 2) / camera.zoom + camera.target.y};
}

FloorCamera zoom_at(FloorCamera camera, Vec2 view, Vec2 screen, float factor) {
  const Vec2 fixed = screen_to_world(camera, view, screen);
  // After fit_room in a small view the zoom may be below the usual limit.
  const float lowest = std::min(kMinZoom, camera.zoom);
  camera.zoom = std::clamp(camera.zoom * factor, lowest, kMaxZoom);
  camera.target = {fixed.x - (screen.x - view.x / 2) / camera.zoom,
                   fixed.y - (screen.y - view.y / 2) / camera.zoom};
  return camera;
}

FloorCamera fit_room(Vec2 view) {
  constexpr float left = -896, right = 1152, top = -200, bottom = 928;
  const float zoom = std::min({1.0f, view.x / (right - left), view.y / (bottom - top)});
  return {{(left + right) / 2, (top + bottom) / 2}, std::max(zoom, 0.01f)};
}

std::vector<Desk> layout_desks(const RunState& run) {
  std::vector<Desk> desks;
  for (std::size_t i = 0; i < std::min(run.agents.size(), kSlots.size()); ++i) {
    const auto [c, r] = kSlots[i];
    desks.push_back({run.agents[i].id, c, r,
                     tile_to_world(static_cast<float>(c) + 0.5f, static_cast<float>(r))});
  }
  return desks;
}

std::optional<std::string> desk_at(const std::vector<Desk>& desks, Vec2 world) {
  const Desk* front = nullptr;
  for (const Desk& desk : desks) {
    const float x = world.x - desk.centre.x, y = world.y - desk.centre.y;
    if (x < -112 || x > 112 || y < -166 || y > 40) continue;
    if (!front ||
        std::pair(desk.c + desk.r, desk.c) > std::pair(front->c + front->r, front->c)) {
      front = &desk;
    }
  }
  if (!front) return std::nullopt;
  return front->agent;
}

std::string agent_sprite(const AgentState& agent, std::int64_t now_ms) {
  const char* state = "idle";
  if (agent.status == TaskStatus::failed) {
    state = "error";
  } else if (talking(agent, now_ms)) {
    state = "talk";
  } else if (agent.turn_active) {
    state = "work";
  } else if (agent.status == TaskStatus::done) {
    state = "done";
  }
  std::string name = "agent_";
  name += to_string(archetype_for(agent.role));
  name += '_';
  name += state;
  return name;
}

std::int64_t sprite_elapsed(const AgentState& agent, std::int64_t now_ms) {
  if (agent.status == TaskStatus::done && !agent.turn_active && !talking(agent, now_ms)) {
    return done_elapsed(agent, now_ms);
  }
  std::uint32_t hash = 2166136261u;  // FNV-1a
  for (const char letter : agent.id) {
    hash = (hash ^ static_cast<unsigned char>(letter)) * 16777619u;
  }
  return now_ms + hash % 1600;
}

DeparturePose departure_pose(const AgentState& agent, bool viewing_history, std::int64_t now_ms) {
  if (agent.id == "lead" || agent.role == "lead" || agent.status != TaskStatus::done ||
      agent.turn_active) {
    return {true, 0, 1};
  }
  if (viewing_history) return {false, 48, 0};

  const auto elapsed = done_elapsed(agent, now_ms);
  const float progress = std::clamp(static_cast<float>(elapsed - kDoneStripMs) / kDepartureMs,
                                    0.0f, 1.0f);
  return {progress < 1, 48 * progress, 1 - progress};
}

std::optional<std::string> bubble_at(const std::vector<BubbleHit>& back_to_front, Vec2 pointer) {
  for (auto hit = back_to_front.rbegin(); hit != back_to_front.rend(); ++hit) {
    if (pointer.x >= hit->min.x && pointer.x < hit->max.x &&
        pointer.y >= hit->min.y && pointer.y < hit->max.y) {
      return hit->agent;
    }
  }
  return std::nullopt;
}

}  // namespace nexus::app
