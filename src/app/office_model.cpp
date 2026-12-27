#include <app/office_model.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <map>
#include <string_view>
#include <utility>

#include <app/prompt_notice.h>

namespace nexus::app {
namespace {

constexpr std::array<std::pair<int, int>, kMaxOffices> kSlotTiles = {{
    {0, 0},
    {20, 0},
    {0, 16},
    {20, 16},
}};

constexpr FloorBox kRoom0Box{{-896.0f, -200.0f}, {1152.0f, 928.0f}};
constexpr float kMultiRoomSignMargin = 160.0f;
constexpr float kBoxVisibleTolerancePx = 0.5f;
constexpr float kMultiRoomLabelMinZoom = 0.45f;

std::pair<int, int> slot_tile(int slot) {
  if (slot < 0 || slot >= kMaxOffices) return {0, 0};
  return kSlotTiles[static_cast<std::size_t>(slot)];
}

std::pair<int, int> slot_depth(int slot) {
  const auto [c, r] = slot_tile(slot);
  return {c + r, c};
}

bool room_contains(Vec2 local_world) {
  const Vec2 tile = world_to_tile(local_world);
  const float lo = std::max({0.0f, -0.5f - tile.x, -0.5f - tile.y});
  const float hi_open = std::min(16.5f - tile.x, 12.5f - tile.y);
  return lo <= 2.0f && lo < hi_open;
}

struct Key {
  std::int64_t ms;
  float value;
};

float piecewise_linear(std::int64_t ms, std::initializer_list<Key> keys) {
  const auto* it = keys.begin();
  if (ms <= it->ms) return it->value;
  for (const auto* next = it + 1; next != keys.end(); it = next, ++next) {
    if (ms <= next->ms) {
      const float t = static_cast<float>(ms - it->ms) /
                      static_cast<float>(next->ms - it->ms);
      return it->value + (next->value - it->value) * t;
    }
  }
  return it->value;
}

char ascii_lower_char(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

std::string ascii_lower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) out.push_back(ascii_lower_char(ch));
  return out;
}

bool is_sep(char ch) { return ch == '/' || ch == '\\'; }

std::string_view trim_trailing_seps(std::string_view text) {
  while (!text.empty() && is_sep(text.back())) text.remove_suffix(1);
  return text;
}

std::string normalize_folder(std::string_view folder) {
  const std::string_view trimmed = trim_trailing_seps(folder);
  std::string out;
  out.reserve(trimmed.size());
  for (const char ch : trimmed) {
    out.push_back(is_sep(ch) ? '/' : ascii_lower_char(ch));
  }
  return out;
}

std::pair<std::string, std::string> split_base_parent(std::string_view folder) {
  const std::string_view trimmed = trim_trailing_seps(folder);
  if (trimmed.empty()) return {"No project", ""};
  const std::size_t sep = trimmed.find_last_of("/\\");
  if (sep == std::string_view::npos) return {std::string(trimmed), ""};
  std::string base(trimmed.substr(sep + 1));
  const std::string_view prefix = trim_trailing_seps(trimmed.substr(0, sep));
  if (prefix.empty()) return {std::move(base), ""};
  const std::size_t parent_sep = prefix.find_last_of("/\\");
  std::string parent(parent_sep == std::string_view::npos ? prefix
                                                          : prefix.substr(parent_sep + 1));
  return {std::move(base), std::move(parent)};
}

}  // namespace

Vec2 room_offset(int slot) {
  if (slot < 0 || slot >= kMaxOffices) return {0, 0};
  const auto [c, r] = kSlotTiles[static_cast<std::size_t>(slot)];
  return tile_to_world(static_cast<float>(c), static_cast<float>(r));
}

std::optional<int> free_slot(const std::vector<int>& taken) {
  for (int slot = 0; slot < kMaxOffices; ++slot) {
    if (std::ranges::find(taken, slot) == taken.end()) return slot;
  }
  return std::nullopt;
}

std::vector<int> back_to_front(std::vector<int> slots) {
  std::ranges::stable_sort(slots, [](int a, int b) { return slot_depth(a) < slot_depth(b); });
  return slots;
}

FloorBox floor_box(const std::vector<int>& slots) {
  if (slots.empty()) return kRoom0Box;
  const Vec2 first_offset = room_offset(slots.front());
  FloorBox box{{kRoom0Box.min.x + first_offset.x, kRoom0Box.min.y + first_offset.y},
               {kRoom0Box.max.x + first_offset.x, kRoom0Box.max.y + first_offset.y}};
  for (std::size_t i = 1; i < slots.size(); ++i) {
    const Vec2 offset = room_offset(slots[i]);
    box.min.x = std::min(box.min.x, kRoom0Box.min.x + offset.x);
    box.min.y = std::min(box.min.y, kRoom0Box.min.y + offset.y);
    box.max.x = std::max(box.max.x, kRoom0Box.max.x + offset.x);
    box.max.y = std::max(box.max.y, kRoom0Box.max.y + offset.y);
  }
  if (slots.size() >= 2) box.min.y -= kMultiRoomSignMargin;
  return box;
}

FloorCamera fit_box(const FloorBox& box, Vec2 view) {
  const float width = box.max.x - box.min.x;
  const float height = box.max.y - box.min.y;
  float zoom = 1.0f;
  if (width > 0) zoom = std::min(zoom, view.x / width);
  if (height > 0) zoom = std::min(zoom, view.y / height);
  return {{(box.min.x + box.max.x) / 2, (box.min.y + box.max.y) / 2}, std::max(zoom, 0.01f)};
}

Vec2 keep_in(const FloorBox& box, Vec2 target) {
  return {std::clamp(target.x, box.min.x, box.max.x),
          std::clamp(target.y, box.min.y, box.max.y)};
}

bool box_visible(const FloorBox& box, const FloorCamera& camera, Vec2 view) {
  const Vec2 top_left = world_to_screen(camera, view, box.min);
  const Vec2 bottom_right = world_to_screen(camera, view, box.max);
  return top_left.x >= -kBoxVisibleTolerancePx && top_left.y >= -kBoxVisibleTolerancePx &&
         bottom_right.x <= view.x + kBoxVisibleTolerancePx &&
         bottom_right.y <= view.y + kBoxVisibleTolerancePx;
}

FloorCamera glide(const FloorCamera& from, const FloorCamera& to, std::int64_t elapsed_ms) {
  if (elapsed_ms <= 0) return from;
  if (elapsed_ms >= kGlideMs) return to;
  const float t = static_cast<float>(elapsed_ms) / static_cast<float>(kGlideMs);
  const float s = t * t * (3.0f - 2.0f * t);
  return {{from.target.x + (to.target.x - from.target.x) * s,
           from.target.y + (to.target.y - from.target.y) * s},
          from.zoom + (to.zoom - from.zoom) * s};
}

std::optional<FloorHit> floor_hit(const std::vector<RoomDesks>& rooms, Vec2 world) {
  std::vector<const RoomDesks*> ordered;
  ordered.reserve(rooms.size());
  for (const RoomDesks& room : rooms) ordered.push_back(&room);
  std::ranges::stable_sort(ordered, [](const RoomDesks* a, const RoomDesks* b) {
    return slot_depth(a->slot) > slot_depth(b->slot);
  });

  for (const RoomDesks* room : ordered) {
    const Vec2 offset = room_offset(room->slot);
    const Vec2 local{world.x - offset.x, world.y - offset.y};
    if (auto agent = desk_at(room->desks, local)) return FloorHit{room->office, std::move(*agent)};
  }
  for (const RoomDesks* room : ordered) {
    const Vec2 offset = room_offset(room->slot);
    const Vec2 local{world.x - offset.x, world.y - offset.y};
    if (room_contains(local)) return FloorHit{room->office, {}};
  }
  return std::nullopt;
}

bool show_labels(std::size_t rooms, float zoom) {
  return rooms < 2 || zoom >= kMultiRoomLabelMinZoom;
}

WarpPose warp_in(std::int64_t elapsed_ms) {
  const std::int64_t ms = std::max<std::int64_t>(0, elapsed_ms);
  return {
      .field = piecewise_linear(ms, {{0, 0.0f}, {400, 1.0f}, {2200, 1.0f}, {2600, 0.0f}}),
      .column = piecewise_linear(ms, {{400, 0.0f}, {800, 1.0f}, {1800, 1.0f}, {2400, 0.0f}}),
      .room = piecewise_linear(ms, {{800, 0.0f}, {2000, 1.0f}}),
      .tint = piecewise_linear(ms, {{1600, 1.0f}, {2300, 0.0f}}),
      .flash = piecewise_linear(ms, {{2100, 0.0f}, {2250, 1.0f}, {2600, 0.0f}}),
      .done = ms >= kWarpInMs,
  };
}

WarpPose warp_out(std::int64_t elapsed_ms) {
  const std::int64_t ms = std::max<std::int64_t>(0, elapsed_ms);
  return {
      .field = piecewise_linear(ms, {{0, 0.0f}, {150, 1.0f}, {600, 1.0f}, {900, 0.0f}}),
      .column = piecewise_linear(ms, {{0, 0.0f}, {250, 1.0f}, {500, 1.0f}, {900, 0.0f}}),
      .room = piecewise_linear(ms, {{150, 1.0f}, {700, 0.0f}}),
      .tint = piecewise_linear(ms, {{0, 0.0f}, {300, 1.0f}}),
      .flash = piecewise_linear(ms, {{0, 0.0f}, {100, 1.0f}, {300, 0.0f}}),
      .done = ms >= kWarpOutMs,
  };
}

std::vector<std::string> office_names(const std::vector<std::string>& folders) {
  struct Parts {
    std::string norm;
    std::string base;
    std::string base_lower;
    std::string parent;
  };
  std::vector<Parts> parts;
  parts.reserve(folders.size());
  for (const std::string& folder : folders) {
    auto [base, parent] = split_base_parent(folder);
    std::string lower = ascii_lower(base);
    parts.push_back({normalize_folder(folder), std::move(base), std::move(lower),
                     std::move(parent)});
  }

  std::vector<std::string> names;
  names.reserve(folders.size());
  for (std::size_t i = 0; i < parts.size(); ++i) {
    bool distinct_collision = false;
    for (std::size_t j = 0; j < parts.size(); ++j) {
      if (i != j && parts[i].base_lower == parts[j].base_lower &&
          parts[i].norm != parts[j].norm) {
        distinct_collision = true;
        break;
      }
    }
    if (distinct_collision && !parts[i].parent.empty()) {
      names.push_back(parts[i].base + " (" + parts[i].parent + ")");
    } else {
      names.push_back(parts[i].base);
    }
  }

  std::map<std::string, int> counts;
  for (std::string& name : names) {
    const int count = ++counts[ascii_lower(name)];
    if (count > 1) name += " " + std::to_string(count);
  }
  return names;
}

OfficeSign office_sign(const RunState& run, bool busy, std::int64_t now_ms) {
  if (busy) {
    int requests = 0;
    for (const UserPrompt& prompt : run.prompts) {
      if (prompt_actionable(prompt, now_ms)) ++requests;
    }
    if (requests == 1) return {"Waiting for you", SignTone::waiting, 1};
    if (requests > 1) {
      return {std::to_string(requests) + " requests wait for you", SignTone::waiting, requests};
    }
    if (run.status == RunStatus::planning || run.status == RunStatus::idle) {
      return {"Planning", SignTone::working, 0};
    }
    if (run.status == RunStatus::summarizing) {
      return {"Summarizing", SignTone::working, 0};
    }
    if (run.agents.size() > 1) {
      const std::size_t total = run.agents.size() - 1;
      std::size_t done = 0;
      for (std::size_t i = 1; i < run.agents.size(); ++i) {
        if (run.agents[i].status == TaskStatus::done) ++done;
      }
      return {"Running, " + std::to_string(done) + " of " + std::to_string(total) + " done",
              SignTone::working, 0};
    }
    return {"Running", SignTone::working, 0};
  }
  switch (run.status) {
    case RunStatus::done:
      return {"Done", SignTone::done, 0};
    case RunStatus::failed:
      return {"Failed", SignTone::failed, 0};
    case RunStatus::cancelled:
      return {"Cancelled", SignTone::quiet, 0};
    case RunStatus::idle:
    case RunStatus::planning:
    case RunStatus::running:
    case RunStatus::summarizing:
      return {"Ready", SignTone::quiet, 0};
  }
  return {"Ready", SignTone::quiet, 0};
}

std::string demo_folder(const std::vector<std::string>& used) {
  static constexpr std::array<std::string_view, 4> kFolders = {
      "C:/Demo/aurora",
      "C:/Demo/harbor",
      "C:/Demo/meadow",
      "C:/Demo/orchard",
  };
  for (const std::string_view candidate : kFolders) {
    const std::string norm_candidate = normalize_folder(candidate);
    const bool taken = std::ranges::any_of(used, [&](const std::string& folder) {
      return normalize_folder(folder) == norm_candidate;
    });
    if (!taken) return std::string(candidate);
  }
  return std::string(kFolders.back());
}

std::int64_t demo_open_ms(int index) {
  if (index <= 0) return 0;
  return 1000 + static_cast<std::int64_t>(index - 1) * 3000;
}

}  // namespace nexus::app
