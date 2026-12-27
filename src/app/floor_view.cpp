#include <app/floor_view.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <functional>
#include <tuple>
#include <utility>

#include <imgui.h>
#include <raymath.h>
#include <rlgl.h>

#include <app/agent_windows.h>
#include <app/asset_lookup.h>
#include <app/prompt_notice.h>
#include <app/theme.h>
#include <app/theme_effects.h>
#include <nexus/config.h>

namespace nexus::app {
namespace {

// Pixels of the ground texture and the world point at its upper left corner.
constexpr int kGroundW = (kCols + kRows) * 64, kGroundH = (kCols + kRows) * 32;
constexpr float kGroundX = -kRows * 64.0f, kGroundY = -32.0f;

// Free tiles that are not next to a desk or the core.
constexpr std::pair<int, int> kPylons[] = {{7, 2}, {9, 2}, {7, 12}, {9, 12}};
constexpr std::pair<int, int> kPlants[] = {{0, 0}, {3, 0}, {6, 0}, {10, 0}, {13, 0}, {16, 0}};

constexpr float kBeamMs = 1200;

bool is_core(int c, int r) { return c >= 7 && c <= 9 && r >= 5 && r <= 7; }

Vector2 ray(Vec2 v) { return {v.x, v.y}; }

Vec2 sprite_seat(const Desk& desk, const DeparturePose& pose) {
  const float outward = desk.centre.x < tile_to_world(8, 6).x ? -1.5f : 1.5f;
  return {desk.centre.x + 28 + outward * pose.rise_px, desk.centre.y - 2 - pose.rise_px};
}

std::string_view utterance(const RunState& run, const TranscriptEntry& entry) {
  if (entry.kind == EntryKind::text) return entry.text;
  if (entry.kind != EntryKind::message_in && entry.kind != EntryKind::message_out) return {};
  const auto message = std::ranges::find_if(run.messages, [&](const MessageState& state) {
    return state.message.id == entry.ref && state.state == MessageState::State::delivered;
  });
  if (message == run.messages.end()) return {};
  return message->message.body;
}

std::string activity_line(const AgentState& agent) {
  if (agent.activity.empty()) return {};
  for (auto entry = agent.transcript.rbegin(); entry != agent.transcript.rend(); ++entry) {
    if (entry->kind == EntryKind::tool && entry->text == agent.activity) return "Using a tool";
    if (entry->kind == EntryKind::text && first_line(entry->text) == agent.activity) break;
  }
  return first_line(agent.activity);
}

Texture2D soft_line_texture() {
  Image image = GenImageColor(4, 32, BLANK);
  for (int y = 0; y < 32; ++y) {
    // A firm core of a third of the width with a short glow round it.
    const float d = std::abs(static_cast<float>(y) - 15.5f) / 16;
    const float alpha = std::clamp((0.34f - d) / 0.1f, 0.0f, 1.0f) + 0.28f * (1 - d) * (1 - d);
    for (int x = 0; x < 4; ++x) ImageDrawPixel(&image, x, y, Fade(WHITE, std::min(alpha, 1.0f)));
  }
  const Texture2D texture = LoadTextureFromImage(image);
  UnloadImage(image);
  SetTextureFilter(texture, TEXTURE_FILTER_BILINEAR);
  SetTextureWrap(texture, TEXTURE_WRAP_CLAMP);
  return texture;
}

Texture2D glow_texture() {
  Image image = GenImageColor(128, 128, BLANK);
  for (int y = 0; y < 128; ++y) {
    for (int x = 0; x < 128; ++x) {
      const float d = std::hypot(static_cast<float>(x) - 63.5f, static_cast<float>(y) - 63.5f) / 63;
      const float fade = std::clamp(1 - d, 0.0f, 1.0f);
      ImageDrawPixel(&image, x, y, Fade(WHITE, fade * fade));
    }
  }
  const Texture2D texture = LoadTextureFromImage(image);
  UnloadImage(image);
  SetTextureFilter(texture, TEXTURE_FILTER_BILINEAR);
  return texture;
}

float smooth(float from, float to, float value) {
  const float t = std::clamp((value - from) / (to - from), 0.0f, 1.0f);
  return t * t * (3 - 2 * t);
}

// A fixed number from 0 to 1 for a lattice point.
float hash(int x, int y) {
  std::uint32_t n = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u;
  n = (n ^ (n >> 13)) * 1274126177u;
  return static_cast<float>((n ^ (n >> 16)) & 0xFFFF) / 65535;
}

// Smoke that repeats without a seam on both axes, stretched upwards into wisps.
Texture2D smoke_texture() {
  constexpr int size = 128;
  const auto noise = [](float x, float y, int columns, int rows) {   // x and y from 0 to 1
    x = (x - std::floor(x)) * static_cast<float>(columns);
    y = (y - std::floor(y)) * static_cast<float>(rows);
    const int c = static_cast<int>(x), r = static_cast<int>(y);
    const auto at = [&](int i, int j) { return hash((c + i) % columns + columns * 17, (r + j) % rows + rows * 31); };
    const float u = smooth(0, 1, x - static_cast<float>(c)), v = smooth(0, 1, y - static_cast<float>(r));
    return std::lerp(std::lerp(at(0, 0), at(1, 0), u), std::lerp(at(0, 1), at(1, 1), u), v);
  };
  Image image = GenImageColor(size, size, BLANK);
  for (int j = 0; j < size; ++j) {
    for (int i = 0; i < size; ++i) {
      const float y = static_cast<float>(j) / size;
      const float x = static_cast<float>(i) / size + 0.16f * (noise(0.3f, y, 1, 5) - 0.5f) +
                      0.12f * (noise(static_cast<float>(i) / size, y, 4, 4) - 0.5f);
      const float value = 0.5f * noise(x, y, 6, 3) + 0.3f * noise(x, y, 12, 6) + 0.2f * noise(x, y, 26, 12);
      ImageDrawPixel(&image, i, j, Fade(WHITE, smooth(0.3f, 0.74f, value)));
    }
  }
  Texture2D texture = LoadTextureFromImage(image);
  UnloadImage(image);
  GenTextureMipmaps(&texture);
  SetTextureFilter(texture, TEXTURE_FILTER_TRILINEAR);
  SetTextureWrap(texture, TEXTURE_WRAP_REPEAT);
  return texture;
}

struct MeshCorner {
  Vec2 at, uv;
  Color tint;
};

// One quad of a mesh whose corners go round it, in either direction.
void mesh_quad(const MeshCorner& a, const MeshCorner& b, const MeshCorner& c, const MeshCorner& d) {
  const float area = (c.at.x - a.at.x) * (d.at.y - b.at.y) - (c.at.y - a.at.y) * (d.at.x - b.at.x);
  const MeshCorner* const order[] = {&a, area < 0 ? &b : &d, &c, area < 0 ? &d : &b};   // or it is culled
  for (const MeshCorner* corner : order) {
    rlColor4ub(corner->tint.r, corner->tint.g, corner->tint.b, corner->tint.a);
    rlTexCoord2f(corner->uv.x, corner->uv.y);
    rlVertex2f(corner->at.x, corner->at.y);
  }
}

// A band from one pair of edge points to the next, without the overlaps of single lines.
struct BandEdge {
  Vec2 a, b;
  Color tint;
};
template <typename Edge>                    // BandEdge(int), or no band where its tint is clear
void draw_band(const Texture2D& texture, Vec2 uv_a, Vec2 uv_b, int count, const Edge& edge) {
  rlSetTexture(texture.id);
  rlBegin(RL_QUADS);
  BandEdge last = edge(0);
  for (int i = 1; i <= count; ++i) {
    const BandEdge next = edge(i);
    if (last.tint.a || next.tint.a) {
      mesh_quad({last.a, uv_a, last.tint}, {last.b, uv_b, last.tint}, {next.b, uv_b, next.tint},
                {next.a, uv_a, next.tint});
    }
    last = next;
  }
  rlEnd();
  rlSetTexture(0);
}

// The Nerazim warp column: a round body on the floor. Heights and radii are in world pixels;
// an angle of 0 to PI is the near half.
struct VoidColumn {
  Vec2 base;
  float zoom = 1, spread = 1;
  float height = 0;                         // the view may cut it, but never sets it
  float time = 0;                           // seconds; it runs backwards on departure

  float radius(float h) const {
    const float up = std::max(h, 0.0f);
    return spread * (132 + 150 * std::exp(-up / 80) + 0.02f * up);
  }
  float slope(float h) const { return spread * (0.02f - 1.875f * std::exp(-std::max(h, 0.0f) / 80)); }
  float sway(float h) const {               // the foot stays where it is
    return 30 * spread * smooth(0, 800, h) * std::sin(h / 250 - 2.6f * time);
  }
  Vec2 at(float angle, float h, float reach) const {
    const float r = radius(h) * reach;
    return {base.x + zoom * (sway(h) + r * std::cos(angle)), base.y + zoom * (r * 0.5f * std::sin(angle) - h)};
  }
  float fade(float h) const { return 1 - smooth(0.3f * height, height, h); }
  float row(int i, int count) const {       // closer together at the foot
    return height * std::pow(static_cast<float>(i) / static_cast<float>(count), 1.6f);
  }
};

}  // namespace

FloorView::FloorView(const std::filesystem::path& assets, ThemeId theme)
    : assets_(assets),
      sprites_(std::make_unique<SpriteStore>(assets.empty() ? assets : assets / theme_folder(theme))),
      line_(soft_line_texture()), glow_(glow_texture()), smoke_(smoke_texture()) {
  sprites_->load(-1);
  letters_ = LoadFontEx(path_to_utf8(system_font(FontRole::letters)).c_str(), 48, nullptr, 0);
  SetTextureFilter(letters_.texture, TEXTURE_FILTER_BILINEAR);
  ground_ = LoadRenderTexture(kGroundW, kGroundH);

  RunState full;
  full.agents.resize(17);
  slots_ = layout_desks(full);
}

FloorView::~FloorView() {
  release_old_theme();
  if (warp_.id) UnloadRenderTexture(warp_);
  if (scene_.id) UnloadRenderTexture(scene_);
  UnloadRenderTexture(ground_);
  if (letters_.texture.id != GetFontDefault().texture.id) UnloadFont(letters_);
  UnloadTexture(smoke_);
  UnloadTexture(glow_);
  UnloadTexture(line_);
}

void FloorView::release_old_theme() {
  if (old_scene_.id) UnloadRenderTexture(std::exchange(old_scene_, {}));
  old_sprites_.reset();
}

void FloorView::show_theme(ThemeId theme, std::int64_t now_ms) {
  if (!loading_sprites_) {
    release_old_theme();
    old_scene_ = std::exchange(scene_, {});
  }
  loading_sprites_.reset();
  loading_sprites_ = std::make_unique<SpriteStore>(
      assets_.empty() ? assets_ : assets_ / theme_folder(theme));
  reveal_to_ = theme;
  load_started_ms_ = now_ms;
}

void FloorView::load_theme_frame(std::int64_t now_ms, bool immediate) {
  if (loading_sprites_) {
    const int budget = immediate || now_ms - load_started_ms_ >= 1500 ? -1 : 6;
    if (!loading_sprites_->load(budget)) return;
    old_sprites_ = std::exchange(sprites_, std::move(loading_sprites_));
    ground_frame_ = -1;
    reveal_started_ms_ = now_ms;
  }
  if (now_ms - reveal_started_ms_ >= kRevealMs || !old_scene_.id) release_old_theme();
}

void FloorView::draw_theme_reveal(ImDrawList* list, Vec2 origin, Vec2 size,
                                  std::int64_t now_ms) const {
  if (!old_scene_.id) return;
  const auto texture = static_cast<ImTextureID>(old_scene_.texture.id);
  if (loading_sprites_ || now_ms <= reveal_started_ms_) {
    list->AddImage(texture, {origin.x, origin.y}, {origin.x + size.x, origin.y + size.y}, {0, 1}, {1, 0});
    return;
  }
  for (int row = 0; row < kRevealRows; ++row) {
    const float v0 = static_cast<float>(row) / kRevealRows;
    const float v1 = static_cast<float>(row + 1) / kRevealRows;
    for (int col = 0; col < kRevealColumns;) {
      const auto cell = reveal_cell(reveal_to_, col, row, now_ms - reveal_started_ms_);
      const float u0 = static_cast<float>(col++) / kRevealColumns;
      if (cell.alpha <= 0) continue;
      if (cell.alpha == 1 && cell.dx == 0 && cell.dy == 0 && cell.turn == 0) {
        while (col < kRevealColumns) {
          const auto next = reveal_cell(reveal_to_, col, row, now_ms - reveal_started_ms_);
          if (next.alpha < 1 || next.dx != 0 || next.dy != 0 || next.turn != 0) break;
          ++col;
        }
      }
      const float u1 = static_cast<float>(col) / kRevealColumns;
      const float cx = (u0 + u1) / 2, cy = (v0 + v1) / 2;
      const float scale = px(1);
      const float angle = cell.turn * DEG2RAD;
      const float sine = std::sin(angle), cosine = std::cos(angle);
      const auto corner = [&](float u, float v) -> ImVec2 {
        const float dx = (u - cx) * size.x, dy = (v - cy) * size.y;
        return {origin.x + cx * size.x + cell.dx * scale + dx * cosine - dy * sine,
                origin.y + cy * size.y + cell.dy * scale + dx * sine + dy * cosine};
      };
      list->AddImageQuad(texture, corner(u0, v0), corner(u1, v0), corner(u1, v1), corner(u0, v1),
                         {u0, 1 - v0}, {u1, 1 - v0}, {u1, 1 - v1}, {u0, 1 - v1},
                         IM_COL32(255, 255, 255, static_cast<int>(255 * cell.alpha + 0.5f)));
    }
  }
}

Vec2 FloorView::projection_size() const {
  if (!holding_floor()) return view_;
  return {static_cast<float>(old_scene_.texture.width), static_cast<float>(old_scene_.texture.height)};
}

Vec2 FloorView::screen(Vec2 point) const {
  const Vec2 size = projection_size();
  const Vec2 pos = world_to_screen(camera_, size, {point.x + offset_.x, point.y + offset_.y});
  if (!holding_floor()) return pos;
  return {pos.x * view_.x / size.x, pos.y * view_.y / size.y};
}

Vec2 FloorView::world_at(Vec2 pointer) const {
  const Vec2 size = projection_size();
  if (holding_floor()) pointer = {pointer.x * size.x / view_.x, pointer.y * size.y / view_.y};
  return screen_to_world(camera_, size, pointer);
}

// --- Rooms and camera -----------------------------------------------------------------

void FloorView::take_rooms(const std::vector<FloorRoom>& rooms, std::int64_t now_ms) {
  std::vector<int> slots;
  for (const FloorRoom& room : rooms) slots.push_back(room.slot);
  std::vector<Room> next;
  for (const int slot : back_to_front(slots)) {
    const FloorRoom& now = *std::ranges::find(rooms, slot, &FloorRoom::slot);
    Room room;
    if (const auto old = std::ranges::find(rooms_, now.office, &Room::office); old != rooms_.end()) {
      room = std::move(*old);
    }
    const RunState& run = *now.run;
    if (run.started_ms != room.run_started_ms || run.viewing_history != room.viewing_history ||
        (room.expanded && now.selected != room.expanded->agent)) {
      room.expanded.reset();
    }
    room.office = now.office;
    room.run_started_ms = run.started_ms;
    room.viewing_history = run.viewing_history;
    room.now = &now;
    room.desks = layout_desks(run);
    room.pose = now.warp == Warp::in    ? warp_in(now.warp_ms)
                : now.warp == Warp::out ? warp_out(now.warp_ms)
                                        : WarpPose{.room = 1, .done = true};
    next.push_back(std::move(room));
  }
  rooms_ = std::move(next);

  const bool gone = std::ranges::any_of(taken_slots_, [&](int slot) {
    return std::ranges::find(slots, slot) == slots.end();
  });
  taken_slots_ = std::move(slots);
  if (!gone) return;
  if (fit_ == Fit::none) {
    camera_.target = keep_in(floor_box(taken_slots_), camera_.target);
  } else if (fit_ == Fit::all ||
             std::ranges::find(taken_slots_, fit_slot_) == taken_slots_.end()) {
    show_all(now_ms);
  }
}

void FloorView::show_all(std::int64_t start_ms) {
  fit_ = Fit::all;
  glide_ms_ = start_ms;
  glide_from_ = camera_;
}

void FloorView::reveal(int slot, std::int64_t now_ms) {
  if (!box_visible(floor_box({slot}), camera_, view_)) show_all(now_ms);
}

FloorBox FloorView::fit_area() const {
  if (fit_ != Fit::one) return floor_box(taken_slots_);
  FloorBox box = floor_box({fit_slot_});
  if (taken_slots_.size() > 1) {   // room for the sign, as floor_box leaves it for several
    box.min.y += floor_box({0, 1}).min.y - floor_box({0}).min.y;
  }
  return box;
}

void FloorView::move_camera(std::int64_t now_ms) {
  if (fit_ == Fit::none) return;
  const FloorCamera fitted = fit_box(fit_area(), view_);
  if (glide_ms_ && now_ms - *glide_ms_ >= kGlideMs) glide_ms_.reset();
  camera_ = glide_ms_ ? glide(glide_from_, fitted, now_ms - *glide_ms_) : fitted;
}

// Far away, labels would cover each other. Then only those that matter now are shown.
bool FloorView::show_agent(const Room& room, const std::string& agent, std::int64_t now_ms) const {
  if (show_labels(rooms_.size(), camera_.zoom)) return true;
  if (hovered_ == FloorHit{room.office, agent}) return true;
  if (room.now->active && room.now->selected == agent) return true;
  const RunState& run = *room.now->run;
  return run.live && !run.viewing_history && std::ranges::any_of(run.prompts, [&](const UserPrompt& prompt) {
    return prompt.agent == agent && prompt_actionable(prompt, now_ms);
  });
}

// --- Frame ----------------------------------------------------------------------------

FloorAction FloorView::draw(const std::vector<FloorRoom>& rooms, const Config& config, std::int64_t now_ms) {
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 size = ImGui::GetContentRegionAvail();
  const int w = std::max(static_cast<int>(size.x), 1), h = std::max(static_cast<int>(size.y), 1);
  view_ = {static_cast<float>(w), static_cast<float>(h)};
  take_rooms(rooms, now_ms);
  // While the last scene is held, use its camera for hits and stretch its coordinates with it.
  if (!holding_floor()) move_camera(now_ms);

  ImGui::InvisibleButton("floor", {view_.x, view_.y},
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                             ImGuiButtonFlags_MouseButtonMiddle);
  const ImGuiIO& io = ImGui::GetIO();
  const bool hovered = ImGui::IsItemHovered();
  const Vec2 pointer{io.MousePos.x - origin.x, io.MousePos.y - origin.y};

  if (ImGui::IsItemActivated()) dragged_ = false;
  if (ImGui::IsItemActive()) {
    for (const ImGuiMouseButton button :
         {ImGuiMouseButton_Left, ImGuiMouseButton_Right, ImGuiMouseButton_Middle}) {
      if (ImGui::IsMouseDragging(button)) {
        if (!dragged_) ImGui::ResetMouseDragDelta(button);   // no jump by the threshold
        dragged_ = true;
      }
    }
    if (dragged_ && !holding_floor() && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
      camera_.target.x -= io.MouseDelta.x / camera_.zoom;
      camera_.target.y -= io.MouseDelta.y / camera_.zoom;
      // Some of the rooms always stays in sight.
      camera_.target = keep_in(floor_box(taken_slots_), camera_.target);
      fit_ = Fit::none;
      glide_ms_.reset();
    }
  }
  if (!io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
    const auto active = std::ranges::find(rooms, true, &FloorRoom::active);
    fit_ = io.KeyShift && active != rooms.end() ? Fit::one : Fit::all;
    if (fit_ == Fit::one) fit_slot_ = active->slot;
    glide_ms_.reset();
    if (!holding_floor()) move_camera(now_ms);
  }

  ImDrawList* const list = ImGui::GetWindowDrawList();
  const ImVec2 corner{origin.x + view_.x, origin.y + view_.y};
  list->PushClipRect(origin, corner, true);
  const ImVec2 clipped_min = list->GetClipRectMin(), clipped_max = list->GetClipRectMax();
  const Vec2 clip_min{clipped_min.x - origin.x, clipped_min.y - origin.y};
  const Vec2 clip_max{clipped_max.x - origin.x, clipped_max.y - origin.y};
  layout_overlays(now_ms, clip_min, clip_max);

  // Labels, bubbles and signs are above all rooms, and those of the active room above the others.
  std::vector<Room*> top;
  for (Room& room : rooms_) top.push_back(&room);
  std::ranges::stable_partition(top, [](const Room* room) { return !room->now->active; });

  struct Pointed {
    Room* room = nullptr;
    const Overlay* overlay = nullptr;       // null: the sign of the room
  };
  const auto inside = [&](Vec2 min, Vec2 max) {
    return pointer.x >= min.x && pointer.x < max.x && pointer.y >= min.y && pointer.y < max.y;
  };
  const auto pointed_overlay = [&](Room& room, bool report_marker) -> const Overlay* {
    for (auto overlay = room.overlays.rbegin(); overlay != room.overlays.rend(); ++overlay) {
      if (overlay->report_marker == report_marker && inside(overlay->hit.min, overlay->hit.max)) return &*overlay;
    }
    return nullptr;
  };
  const auto find_pointed = [&]() -> Pointed {
    if (!hovered) return {};
    for (auto room = top.rbegin(); room != top.rend(); ++room) {
      if ((*room)->now->warp == Warp::out) continue;
      if ((*room)->sign && inside((*room)->sign->min, (*room)->sign->max)) return {*room, nullptr};
      if (const Overlay* const bubble = pointed_overlay(**room, false)) return {*room, bubble};
    }
    for (auto room = top.rbegin(); room != top.rend(); ++room) {
      if ((*room)->now->warp == Warp::out) continue;
      if (const Overlay* const marker = pointed_overlay(**room, true)) return {*room, marker};
    }
    return {};
  };
  Pointed pointed = find_pointed();
  float scroll_wheel = 0;
  if (hovered && io.MouseWheel != 0) {
    if (pointed.overlay && pointed.overlay->expanded) {
      ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
      scroll_wheel = io.MouseWheel;
    } else if (!holding_floor()) {
      camera_ = zoom_at(camera_, view_, pointer, std::pow(1.15f, io.MouseWheel));
      fit_ = Fit::none;
      glide_ms_.reset();
      layout_overlays(now_ms, clip_min, clip_max);
      pointed = find_pointed();
    }
  }
  const bool on_bubble = pointed.overlay && !pointed.overlay->report_marker;
  const bool on_sign = pointed.room && !pointed.overlay;

  hovered_.reset();
  std::optional<FloorHit> floor;            // the desk or room under the pointer
  if (pointed.overlay) {
    hovered_ = FloorHit{pointed.room->office, pointed.overlay->hit.agent};
  } else if (hovered && !on_sign) {
    std::vector<RoomDesks> clickable;
    for (const Room& room : rooms_) {
      if (room.now->warp != Warp::out) clickable.push_back({room.office, room.now->slot, room.desks});
    }
    floor = floor_hit(clickable, world_at(pointer));
    if (floor && !floor->agent.empty()) hovered_ = floor;
  }
  const auto active_office = [&](int office) {
    return std::ranges::any_of(rooms, [&](const FloorRoom& room) { return room.office == office && room.active; });
  };
  if (dragged_ && ImGui::IsItemActive()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
  } else if (hovered_ || (on_sign && !pointed.room->now->active) || (floor && !active_office(floor->office))) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }

  FloorAction action;
  if (ImGui::IsItemDeactivated() && hovered && !dragged_ &&
      ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    if (on_bubble) {
      auto& expanded = pointed.room->expanded;
      const std::string agent = pointed.overlay->hit.agent;
      const UtteranceKey key = pointed.overlay->key;
      action = {FloorAction::Kind::bubble, pointed.room->office, agent};
      if (expanded && expanded->agent == agent && expanded->key == key) {
        expanded.reset();
      } else {
        expanded = Expansion{agent, key};
      }
    } else if (on_sign) {
      if (!pointed.room->now->active) action = {FloorAction::Kind::room, pointed.room->office, {}};
    } else {
      if (hovered_) {
        if (const auto room = std::ranges::find(rooms_, hovered_->office, &Room::office); room != rooms_.end()) {
          room->expanded.reset();
        }
        action = {FloorAction::Kind::desk, hovered_->office, hovered_->agent};
      } else if (floor) {
        if (const auto room = std::ranges::find(rooms_, floor->office, &Room::office);
            room != rooms_.end() && room->now->active) {
          room->expanded.reset();
        }
        action = {FloorAction::Kind::room, floor->office, {}};
      } else {
        if (const auto room = std::ranges::find_if(rooms_, [](const Room& r) { return r.now->active; });
            room != rooms_.end()) {
          room->expanded.reset();
        }
        action.kind = FloorAction::Kind::nothing;
      }
    }
    layout_overlays(now_ms, clip_min, clip_max);
  }

  if (!loading_sprites_ || !old_scene_.id) {
    if (scene_.texture.width != w || scene_.texture.height != h) {
      if (scene_.id) UnloadRenderTexture(scene_);
      scene_ = LoadRenderTexture(w, h);
    }
    draw_ground(now_ms);
    draw_scene(config, now_ms);
    list->AddImage(static_cast<ImTextureID>(scene_.texture.id), origin, corner, {0, 1}, {1, 0});
  }
  draw_theme_reveal(list, {origin.x, origin.y}, {corner.x - origin.x, corner.y - origin.y}, now_ms);
  Tips tips;
  for (Room* const room : top) {
    at(*room);
    draw_labels(*room, config, now_ms, {origin.x, origin.y}, tips);
    draw_overlays(*room, config, {origin.x, origin.y}, room == pointed.room ? scroll_wheel : 0);
    draw_sign(*room, now_ms, {origin.x, origin.y});
  }
  show_tips(tips);
  if (on_sign && pointed.room->sign->name != pointed.room->now->name) {
    ImGui::SetItemTooltip("%s", pointed.room->now->name.c_str());
  }
  list->PopClipRect();
  for (Room& room : rooms_) {   // nothing of the caller's outlives the frame
    room.now = nullptr;
    room.overlays.clear();
  }
  return action;
}

void FloorView::draw_ground(std::int64_t now_ms) {
  const Strip& plain = sprites_->get("tile_floor_a");
  const Strip& inlay = sprites_->get("tile_floor_b");
  const Strip& glow = sprites_->get("tile_floor_glow");
  const int frame = frame_at(glow.sprite, now_ms);
  if (frame == ground_frame_) return;
  ground_frame_ = frame;

  BeginTextureMode(ground_);
  ClearBackground(colour(palette::void_blue, 0));
  begin_layer_blend();
  for (int r = 0; r < kRows; ++r) {
    for (int c = 0; c < kCols; ++c) {
      const bool path = (c == 8 || r == 6) && !is_core(c, r);
      const Strip& tile = path ? glow : (c * 7 + r * 5) % 6 == 0 ? inlay : plain;
      const Vec2 at = tile_to_world(static_cast<float>(c), static_cast<float>(r));
      const float source_x = static_cast<float>(&tile == &glow ? frame * tile.sprite.frame_w : 0);
      DrawTextureRec(tile.texture,
                     {source_x, 0, static_cast<float>(tile.sprite.frame_w),
                      static_cast<float>(tile.sprite.frame_h)},
                     {at.x - kGroundX - static_cast<float>(tile.sprite.anchor_x),
                      at.y - kGroundY - static_cast<float>(tile.sprite.anchor_y)},
                     WHITE);
    }
  }
  EndBlendMode();
  EndTextureMode();
  GenTextureMipmaps(&ground_.texture);
  SetTextureFilter(ground_.texture, TEXTURE_FILTER_TRILINEAR);
}

void FloorView::draw_strip(const Strip& strip, int frame, Vec2 world, Color tint, bool mirrored) const {
  const Sprite& sprite = strip.sprite;
  const float s = camera_.zoom;
  const float w = static_cast<float>(sprite.frame_w), h = static_cast<float>(sprite.frame_h);
  const Vec2 at = screen(world);
  const float anchor_x = static_cast<float>(mirrored ? sprite.frame_w - sprite.anchor_x : sprite.anchor_x);
  DrawTexturePro(strip.texture, {static_cast<float>(frame) * w, 0, mirrored ? -w : w, h},
                 {at.x - anchor_x * s, at.y - static_cast<float>(sprite.anchor_y) * s, w * s, h * s},
                 {0, 0}, 0, tint);
}

void FloorView::soft_line(Vec2 a, Vec2 b, float width, Color tint) const {
  const float dx = b.x - a.x, dy = b.y - a.y;
  const float full = width * 3;   // the firm part of the texture is a third
  DrawTexturePro(line_, {0, 0, 4, 32}, {a.x, a.y, std::hypot(dx, dy), full}, {0, full / 2},
                 std::atan2(dy, dx) * RAD2DEG, tint);
}

void FloorView::effect_outline(const Vec2 (&points)[4], float width, Color tint,
                               std::int64_t now_ms) const {
  const ThemeId theme = active_theme();
  const float phase = static_cast<float>(now_ms % 2800) / 2800;
  const Vec2 centre{(points[0].x + points[2].x) / 2, (points[0].y + points[2].y) / 2};
  for (int i = 0; i < 4; ++i) {
    const Vec2 a = points[i], b = points[(i + 1) % 4];
    if (theme == ThemeId::nerazim) {
      const float t = 0.42f + 0.19f * std::sin(2 * PI * phase + static_cast<float>(i));
      const auto at = [&](float f) -> Vec2 { return {std::lerp(a.x, b.x, f), std::lerp(a.y, b.y, f)}; };
      soft_line(a, at(t - 0.07f), width, tint);
      soft_line(at(t + 0.07f), b, width, tint);
    } else {
      soft_line(a, b, width, tint);
      if (theme != ThemeId::taldarim) continue;
      const float reach = px(8);
      const float length = std::hypot(a.x - centre.x, a.y - centre.y);
      if (length <= 0) continue;
      const Vec2 d{(a.x - centre.x) / length, (a.y - centre.y) / length};
      const Vec2 tip{a.x + d.x * reach, a.y + d.y * reach};
      DrawTriangle(ray(tip), {a.x + d.y * reach / 3, a.y - d.x * reach / 3},
                   {a.x - d.y * reach / 3, a.y + d.x * reach / 3}, tint);
    }
  }
}

// The outline of a 2x1 footprint, `grow` tiles larger on each side.
void FloorView::footprint(Vec2 centre, float grow, float width, Color tint,
                          std::optional<std::int64_t> effect_ms) const {
  const float x = 1 + grow, y = 0.5f + grow;
  const auto corner = [&](float a, float b) {
    return screen({centre.x + 64 * (a + b), centre.y + 32 * (a - b)});
  };
  const Vec2 points[] = {corner(-x, -y), corner(x, -y), corner(x, y), corner(-x, y)};
  if (effect_ms) {
    effect_outline(points, width, tint, *effect_ms);
  } else {
    for (int i = 0; i < 4; ++i) soft_line(points[i], points[(i + 1) % 4], width, tint);
  }
}

void FloorView::draw_desk(const Room& room, const Desk& desk, const AgentState* agent,
                          const Config& config, std::int64_t now_ms) {
  const float line = std::max(1.8f, 3.4f * camera_.zoom);
  std::string name;
  if (agent) {
    const bool dim = agent->status == TaskStatus::skipped || agent->status == TaskStatus::cancelled;
    const Color mark = colour(provider_colour(config, agent->provider), dim ? 0.45f : 0.95f);
    if (active_theme() != ThemeId::nexus) {
      footprint(desk.centre, 0, line + px(3), colour(palette::void_blue));
    }
    footprint(desk.centre, 0, line, mark);
    if (agent->turn_active) {   // the floor under a busy desk is lit
      const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(sprite_elapsed(*agent, now_ms) % 2400) /
                                                 2400 * 2 * PI);
      const Vec2 at = screen(desk.centre);
      const float s = camera_.zoom;
      BeginBlendMode(BLEND_ADDITIVE);
      DrawTexturePro(glow_, {0, 0, 128, 128}, {at.x - 130 * s, at.y - 65 * s, 260 * s, 130 * s}, {0, 0},
                     0, colour(palette::cyan_deep, 0.22f + 0.14f * pulse));
      begin_layer_blend();
    }
    if (desk.agent == room.now->selected) {
      footprint(desk.centre, 0.13f, line, colour(palette::ivory), now_ms);
    } else if (hovered_ == FloorHit{room.office, desk.agent}) {
      footprint(desk.centre, 0.13f, line, colour(palette::ivory, 0.4f), now_ms);
    }

    const DeparturePose pose = departure_pose(*agent, room.viewing_history, now_ms);
    if (pose.visible) {
      name = agent_sprite(*agent, now_ms);
      const Strip& body = sprites_->get(name);
      const Color tint = Fade(dim ? Color{128, 128, 128, 255} : WHITE, pose.opacity);
      const Vec2 seat = sprite_seat(desk, pose);
      if (active_theme() == ThemeId::taldarim) {
        // A low fill light lifts the dark helms without adding red to error states.
        const float s = camera_.zoom;
        const Vec2 behind = screen({seat.x, seat.y - 85});
        DrawTexturePro(glow_, {0, 0, 128, 128},
                       {behind.x - 62 * s, behind.y - 90 * s, 124 * s, 180 * s}, {0, 0}, 0,
                       colour(palette::gold_deep, 0.26f * pose.opacity));
      }
      draw_strip(body, frame_at(body.sprite, sprite_elapsed(*agent, now_ms)), seat, tint);
      if (body.placeholder && !agent->role.empty()) {
        const char letter[2] = {static_cast<char>(std::toupper(static_cast<unsigned char>(agent->role[0]))), 0};
        const float size = 22 * camera_.zoom;
        const Vector2 extent = MeasureTextEx(letters_, letter, size, 0);
        const Vec2 chest = screen({seat.x, seat.y - 58});
        DrawTextEx(letters_, letter, {chest.x - extent.x / 2, chest.y - extent.y / 2}, size, 0,
                   colour(palette::gold_light, pose.opacity * (dim ? 0.5f : 1)));
      }
    }
  }
  draw_strip(sprites_->get("desk"), 0, desk.centre);
  if (name.ends_with("_work") || name.ends_with("_talk")) {
    const Strip& lit = sprites_->get("desk_screen_on");
    draw_strip(lit, frame_at(lit.sprite, sprite_elapsed(*agent, now_ms)), desk.centre);
  }
}

void FloorView::draw_scene(const Config& config, std::int64_t now_ms) {
  const bool any_warp = std::ranges::any_of(rooms_, [](const Room& room) { return !room.pose.done; });
  if (!any_warp && warp_.id) {
    UnloadRenderTexture(warp_);
    warp_ = {};
  }

  const float s = camera_.zoom;
  BeginTextureMode(scene_);
  ClearBackground(colour(palette::void_blue));

  // A faint light in the void, so that the rooms do not float in plain black.
  BeginBlendMode(BLEND_ADDITIVE);
  for (const Room& room : rooms_) {
    if (room.pose.room <= 0) continue;
    at(room);
    const Vec2 middle = screen(tile_to_world(8, 6));
    DrawTexturePro(glow_, {0, 0, 128, 128},
                   {middle.x - 1500 * s, middle.y - 860 * s, 3000 * s, 1720 * s}, {0, 0}, 0,
                   colour(palette::navy, 0.55f * room.pose.room));
  }
  begin_layer_blend();

  for (const Room& room : rooms_) {
    at(room);
    if (room.pose.done) {
      draw_room(room, config, now_ms);
    } else {
      draw_warping_room(room, config, now_ms);
    }
  }
  if (rooms_.size() > 1) {
    for (const Room& room : rooms_) {
      if (room.now->active && room.pose.room > 0) {
        at(room);
        draw_outline(room, now_ms);
      }
    }
  }
  EndBlendMode();
  EndTextureMode();
}

void FloorView::draw_warping_room(const Room& room, const Config& config, std::int64_t now_ms) {
  const WarpPose& pose = room.pose;
  if (pose.field > 0) draw_warp_field(room);

  if (pose.room > 0) {
    // Texture modes do not nest in raylib: finish the scene pass, render into the
    // premultiplied offscreen buffer, and resume the scene without clearing.
    EndBlendMode();
    EndTextureMode();

    const int w = scene_.texture.width, h = scene_.texture.height;
    if (warp_.texture.width != w || warp_.texture.height != h) {
      if (warp_.id) UnloadRenderTexture(warp_);
      warp_ = LoadRenderTexture(w, h);
    }

    BeginTextureMode(warp_);
    ClearBackground(BLANK);
    begin_layer_blend();
    draw_room(room, config, now_ms);
    EndBlendMode();
    EndTextureMode();

    BeginTextureMode(scene_);
    const float a = std::clamp(pose.room, 0.0f, 1.0f);
    const float t = std::clamp(pose.tint, 0.0f, 1.0f);
    const bool sinking = active_theme() == ThemeId::nerazim && room.now->warp == Warp::out;
    const Color c = colour(sinking ? palette::violet : palette::cyan);
    const auto channel = [a, t](unsigned char target) {
      const float mixed = 255.0f + (static_cast<float>(target) - 255.0f) * t;
      return static_cast<unsigned char>(std::clamp(mixed * a + 0.5f, 0.0f, 255.0f));
    };
    const Color tint{channel(c.r), channel(c.g), channel(c.b),
                     static_cast<unsigned char>(std::clamp(a * 255.0f + 0.5f, 0.0f, 255.0f))};
    BeginBlendMode(BLEND_ALPHA_PREMULTIPLY);
    const float sink = sinking ? 35 * camera_.zoom * (1 - a) : 0;
    DrawTexturePro(warp_.texture, {0, 0, static_cast<float>(w), -static_cast<float>(h)},
                   {0, sink, static_cast<float>(w), static_cast<float>(h)}, {0, 0}, 0, tint);
    begin_layer_blend();
  }

  if (pose.column > 0) draw_warp_column(room, now_ms);
  if (pose.flash > 0) draw_warp_flash(room);
}

void FloorView::draw_warp_field(const Room& room) {
  const float f = std::clamp(room.pose.field, 0.0f, 1.0f);
  const float s = camera_.zoom;
  const Vec2 centre = screen(tile_to_world(8, 6));
  if (active_theme() == ThemeId::nerazim) {
    draw_void_arcs(room, centre);
    return;
  }
  if (active_theme() != ThemeId::nexus) {
    const bool leaving = room.now->warp == Warp::out;
    BeginBlendMode(BLEND_ADDITIVE);
    for (int i = 0; i < 3; ++i) {
      const float radius = (210 + 100 * static_cast<float>(i)) * s;
      const float progress = leaving ? 1 - f : f;
      const float turn = std::floor(progress * 4) * PI / 4;
      const auto corner = [&](int j) -> Vec2 {
        const float angle = turn + static_cast<float>(j) * PI / 2;
        const float reach = radius * (leaving ? 1 - 0.4f * progress : 1);
        return {centre.x + reach * std::cos(angle), centre.y + reach * 0.5f * std::sin(angle)};
      };
      for (int j = 0; j < 4; ++j) {
        soft_line(corner(j), corner(j + 1), std::max(2.0f, 5 * s),
                  colour(i == 1 ? palette::cyan_core : palette::cyan, f * 0.8f));
      }
    }
    begin_layer_blend();
    return;
  }
  const Vec2 back = screen(tile_to_world(-0.5f, -0.5f));
  const Vec2 right = screen(tile_to_world(kCols - 0.5f, -0.5f));
  const Vec2 front = screen(tile_to_world(kCols - 0.5f, kRows - 0.5f));
  const Vec2 left = screen(tile_to_world(-0.5f, kRows - 0.5f));

  BeginBlendMode(BLEND_ADDITIVE);
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {centre.x - 1100 * s, centre.y - 550 * s, 2200 * s, 1100 * s}, {0, 0}, 0,
                 colour(palette::cyan_deep, 0.38f * f));
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {centre.x - 700 * s, centre.y - 350 * s, 1400 * s, 700 * s}, {0, 0}, 0,
                 colour(palette::cyan, 0.30f * f));
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {centre.x - 260 * s, centre.y - 130 * s, 520 * s, 260 * s}, {0, 0}, 0,
                 colour(palette::cyan_core, 0.25f * f));

  // Energy grid across the floor.
  const float grid_w = std::max(1.0f, 1.8f * s);
  const Color grid_col = colour(palette::cyan, 0.42f * f);
  for (int c = 1; c < kCols; c += 2) {
    const float fc = static_cast<float>(c) + 0.5f;
    soft_line(screen(tile_to_world(fc, -0.5f)), screen(tile_to_world(fc, kRows - 0.5f)), grid_w,
              grid_col);
  }
  for (int r = 1; r < kRows; r += 2) {
    const float fr = static_cast<float>(r) + 0.5f;
    soft_line(screen(tile_to_world(-0.5f, fr)), screen(tile_to_world(kCols - 0.5f, fr)), grid_w,
              grid_col);
  }

  // Floor outline tracing from the back corner around both sides as field rises.
  const auto lerp_vec = [](Vec2 a, Vec2 b, float t) -> Vec2 {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
  };
  const float total = static_cast<float>(kCols + kRows);
  const float dist = f * total;
  const auto trace_side = [&](Vec2 a, Vec2 b, Vec2 c, float len1, float len2) {
    const float glow_w = std::max(2.0f, 7.0f * s);
    const float core_w = std::max(1.2f, 2.5f * s);
    const Color outer = colour(palette::cyan, 0.55f * f);
    const Color inner = colour(palette::cyan_core, 0.90f * f);
    const Vec2 end1 = lerp_vec(a, b, std::min(dist / len1, 1.0f));
    soft_line(a, end1, glow_w, outer);
    soft_line(a, end1, core_w, inner);
    if (dist > len1) {
      const Vec2 end2 = lerp_vec(b, c, std::min((dist - len1) / len2, 1.0f));
      soft_line(b, end2, glow_w, outer);
      soft_line(b, end2, core_w, inner);
    }
  };
  trace_side(back, right, front, static_cast<float>(kCols), static_cast<float>(kRows));
  trace_side(back, left, front, static_cast<float>(kRows), static_cast<float>(kCols));

  begin_layer_blend();
}

// Three open arcs round the core. They close on arrival and break up on departure.
void FloorView::draw_void_arcs(const Room& room, Vec2 centre) const {
  const float strength = std::clamp(room.pose.field, 0.0f, 1.0f);
  const float s = camera_.zoom;
  const bool leaving = room.now->warp == Warp::out;
  const float ms = static_cast<float>(room.now->warp_ms);
  const float open = leaving ? smooth(0, 750, ms) : 1 - smooth(0, 1000, ms);
  BeginBlendMode(BLEND_ADDITIVE);
  for (int ring = 0; ring < 3; ++ring) {
    const float i = static_cast<float>(ring);
    const float radius = (250 + 95 * i) * s * (leaving ? 1 - 0.35f * open : 1 + 0.12f * open);
    const float span = 2 * PI * (leaving ? 1 : 1 - 0.68f * open);
    const float start = i * 2.1f + (ring == 1 ? -1.0f : 1.0f) * ms / 1900;
    const float width = std::max(5.0f, (ring == 1 ? 17 : 24) * s);
    constexpr int count = 40;
    draw_band(glow_, {0, 0.5f}, {1, 0.5f}, count, [&](int j) -> BandEdge {
      const float t = static_cast<float>(j) / count, angle = start + t * span;
      // An open arc thins out at its ends; on departure each falls into three pieces.
      const float ends = std::lerp(1.0f, smooth(0, 0.3f, t) * smooth(0, 0.3f, 1 - t), leaving ? 0 : open);
      const float piece = leaving ? smooth(1.5f * open - 0.5f, 1.5f * open, 0.5f + 0.5f * std::cos(3 * angle + i)) : 1;
      const float power = ends * piece;
      const float half = width / 2 * (0.35f + 0.65f * power);
      const float x = std::cos(angle), y = 0.5f * std::sin(angle);
      return {{centre.x + (radius - half) * x, centre.y + (radius - half) * y},
              {centre.x + (radius + half) * x, centre.y + (radius + half) * y},
              colour(ring == 1 ? palette::cyan : palette::violet, 0.85f * strength * power)};
    });
  }
  begin_layer_blend();
}

// A round column of smoke with strands that wind round it: the floor light and the far half,
// the core of the room once more, and then the body, its inner light and the near half.
void FloorView::draw_void_column(const Room& room, std::int64_t now_ms) {
  const float strength = std::clamp(room.pose.column, 0.0f, 1.0f);
  const float s = camera_.zoom;
  const bool leaving = room.now->warp == Warp::out;
  const float ms = static_cast<float>(room.now->warp_ms);
  const float drawn_in = leaving ? smooth(150, 900, ms) : 0;
  const float grown = leaving ? 1 : smooth(400, 1000, ms);

  VoidColumn column{.base = screen(tile_to_world(8, 6)), .zoom = s};
  column.height = 1550 * (0.3f + 0.7f * grown) * (1 - 0.6f * drawn_in);
  column.spread = (0.6f + 0.4f * grown) * (1 - 0.6f * drawn_in) * (leaving ? 1 : 1 + 0.2f * smooth(1800, 2400, ms));
  column.time = leaving ? -2.2f * ms / 1000 : ms / 1000;
  const float time = column.time;

  const auto ellipse = [&](float radius, std::uint32_t rgb, float alpha) {
    const float r = radius * s * column.spread;
    DrawTexturePro(glow_, {0, 0, 128, 128}, {column.base.x - r, column.base.y - r / 2, 2 * r, r}, {0, 0}, 0,
                   colour(rgb, alpha * strength));
  };
  // Smoke on one half of a round shell. The texture goes round with it, so it turns in depth.
  const auto shell = [&](bool near, int columns, int rows, float reach, float turn, float climb,
                         std::uint32_t rgb, float alpha) {
    const auto corner = [&](int i, int j) -> MeshCorner {
      const float t = static_cast<float>(i) / static_cast<float>(columns);
      const float angle = (near ? PI : -PI) * t, h = column.row(j, rows);
      // Seen from 30 degrees above, the flared foot of the far half turns away before its sides.
      const float edge = near ? std::sin(PI * t) : std::max(0.0f, std::sin(PI * t) + 0.58f * column.slope(h));
      const float light = 0.8f - 0.2f * std::cos(PI * t);
      return {column.at(angle, h, reach),
              {angle / PI + turn * time + h / 1500, h / 620 - climb * time},
              colour(rgb, alpha * strength * edge * light * smooth(-20, 110, h) * column.fade(h))};
    };
    rlSetTexture(smoke_.id);
    rlBegin(RL_QUADS);
    for (int j = 0; j < rows; ++j) {
      for (int i = 0; i < columns; ++i) {
        mesh_quad(corner(i, j), corner(i, j + 1), corner(i + 1, j + 1), corner(i + 1, j));
      }
    }
    rlEnd();
    rlSetTexture(0);
  };
  // The half of every strand that is behind or in front of the axis.
  const auto strands = [&](bool near) {
    struct Strand {
      float start, pitch, reach, width, from, to;
      bool ribbon;                          // a flat violet one, else a thin cyan one
    };
    constexpr Strand all[] = {{0.4f, 900, 1.08f, 150, 0.0f, 0.9f, true},
                              {2.5f, 900, 0.98f, 105, 0.03f, 0.8f, true},
                              {4.6f, 900, 1.04f, 130, 0.0f, 0.95f, true},
                              {1.7f, 760, 1.2f, 7, 0.0f, 0.78f, false},
                              {4.9f, 1050, 1.28f, 5, 0.04f, 0.95f, false}};
    for (const Strand& strand : all) {
      constexpr int count = 40;
      const auto point = [&](float t, float& depth) -> Vec2 {
        const float h = column.height * (strand.from + (strand.to - strand.from) * t);
        const float angle = strand.start + 2 * PI * h / strand.pitch - 3.4f * time;
        depth = std::sin(angle);
        return column.at(angle, h, strand.reach);
      };
      // Every point with the steps to its neighbours. Across the middle of a turn, and no wider than
      // the steps allow, the edges of a cyan strand never cross: a crossed quad loses a triangle.
      struct Joint {
        Vec2 at, side;
        float depth = 0, step = 0, open = 1;  // open: the cosine of half the turn
        float widest = 0;                     // to each side
      };
      std::array<Joint, count + 3> joints;    // one more before and after
      for (int j = 0; j < count + 3; ++j) {
        joints[j].at = point(static_cast<float>(j - 1) / count, joints[j].depth);
      }
      for (int j = 1; j < count + 2; ++j) {
        const Vec2 a = joints[j - 1].at, b = joints[j].at, c = joints[j + 1].at;
        const float in = std::max(std::hypot(b.x - a.x, b.y - a.y), 0.001f);
        const float out = std::max(std::hypot(c.x - b.x, c.y - b.y), 0.001f);
        const Vec2 along{(b.x - a.x) / in + (c.x - b.x) / out, (b.y - a.y) / in + (c.y - b.y) / out};
        const float length = std::max(std::hypot(along.x, along.y), 0.001f);
        joints[j].side = {-along.y / length, along.x / length};
        joints[j].step = std::min(in, out);
        joints[j].open = length / 2;
      }
      for (int j = 1; j < count + 2; ++j) {
        joints[j].widest = 0.9f * joints[j].step * std::min({joints[j - 1].open, joints[j].open, joints[j + 1].open});
      }
      const auto ease = [&](int from, int to) {   // the band narrows gently towards a turn
        const float gap = std::hypot(joints[to].at.x - joints[from].at.x, joints[to].at.y - joints[from].at.y);
        joints[to].widest = std::min(joints[to].widest, joints[from].widest + 0.15f * gap);
      };
      for (int j = 2; j < count + 2; ++j) ease(j - 1, j);
      for (int j = count; j > 0; --j) ease(j + 1, j);
      const auto edge = [&](int j) -> BandEdge {
        const float t = static_cast<float>(j) / count;
        const Joint& joint = joints[j + 1];
        const Vec2 at = joint.at;
        const float depth = joint.depth;
        const float near_by = 0.5f + 0.5f * depth;
        const float taper = smooth(0, 0.16f, t) * smooth(0, 0.5f, 1 - t);
        // The halves meet at the sides.
        const float half = strand.ribbon ? smooth(0, 0.75f, near ? depth : -depth)
                                         : smooth(-0.12f, 0.12f, near ? depth : -depth);
        const float power = strength * half * taper * (0.3f + 0.7f * near_by);
        if (strand.ribbon) {
          const float up = strand.width / 2 * s * column.spread * (0.35f + 0.65f * taper) * (0.6f + 0.4f * near_by);
          const float flat = smooth(0.1f, 0.6f, std::abs(joint.side.y));   // edge on, it is gone
          return {{at.x, at.y - up}, {at.x, at.y + up}, colour(palette::violet, 0.85f * power * flat)};
        }
        float reach = std::max(2.8f, 1.9f * strand.width * s) * (0.3f + 0.7f * taper) * (0.45f + 0.75f * near_by);
        reach = std::min(reach, joint.widest);
        const Vec2 side{joint.side.x * reach, joint.side.y * reach};
        return {{at.x + side.x, at.y + side.y}, {at.x - side.x, at.y - side.y}, colour(palette::cyan, 0.95f * power)};
      };
      draw_band(glow_, {0, 0.5f}, {1, 0.5f}, count, edge);
    }
  };
  // A soft band along the axis. `half` and `alpha` are functions of the height.
  const auto shaft = [&](int rows, std::uint32_t rgb, const auto& half, const auto& alpha, float wander) {
    draw_band(glow_, {0, 0.5f}, {1, 0.5f}, rows, [&](int j) -> BandEdge {
      const float h = j == 0 ? -60 * column.spread : column.row(j - 1, rows - 1);
      const float x = column.base.x + s * (column.sway(h) + wander * smooth(0, 200, h) * std::sin(h / 95 - 4 * time));
      const float y = column.base.y - s * h, w = s * half(h);
      return {{x - w, y}, {x + w, y}, colour(rgb, j == 0 ? 0 : strength * alpha(h) * column.fade(h))};
    });
  };

  // The floor: a shadow, the light in it, and wisps that wind out of the foot.
  ellipse(560, palette::void_blue, 0.75f);
  BeginBlendMode(BLEND_ADDITIVE);
  ellipse(640, palette::violet_cloth, 0.75f);
  ellipse(330, palette::violet, 0.6f);
  for (int i = 0; i < 6; ++i) {
    const float start = static_cast<float>(i) * PI / 3 + 0.5f * hash(i, 3) - 1.5f * time;
    const float length = 0.75f + 0.5f * hash(i, 7);
    constexpr int count = 12;
    draw_band(glow_, {0, 0.5f}, {1, 0.5f}, count, [&](int j) -> BandEdge {
      const float t = static_cast<float>(j) / count;
      const float angle = start + 1.9f * t * length, r = s * column.spread * (150 + 330 * t * length);
      const float half = s * column.spread * 34 * (1 - t) + 1;
      const float x = std::cos(angle), y = 0.5f * std::sin(angle);
      const Vec2 at{column.base.x, column.base.y};
      return {{at.x + (r - half) * x, at.y + (r - half) * y}, {at.x + (r + half) * x, at.y + (r + half) * y},
              colour(i % 3 == 1 ? palette::cyan : palette::violet,
                     (i % 3 == 1 ? 0.4f : 0.65f) * strength * smooth(0, 0.25f, t) * smooth(0, 0.8f, 1 - t))};
    });
  }

  strands(false);
  begin_layer_blend();
  shell(false, 8, 12, 1.0f, -0.32f, 0.5f, palette::violet_cloth, 0.8f);

  // The floor would hide a far half that is drawn before the room, so the core comes again.
  if (room.pose.room > 0) {
    const Strip& core = sprites_->get("nexus_core");
    const float t = std::clamp(room.pose.tint, 0.0f, 1.0f), a = std::clamp(room.pose.room, 0.0f, 1.0f);
    const Color tint = ColorLerp(WHITE, colour(leaving ? palette::violet : palette::cyan), t);
    Vec2 at = tile_to_world(8, 6);
    if (leaving) at.y += 35 * (1 - a);      // it sinks with its room
    draw_strip(core, frame_at(core.sprite, now_ms), at, Fade(tint, a * strength));
  }

  shaft(14, palette::void_blue, [&](float h) { return 1.25f * column.radius(h); },
        [](float h) { return 0.85f * smooth(-60, 120, h); }, 0);
  shaft(14, palette::navy, [&](float h) { return 1.3f * column.radius(h); },
        [](float h) { return 0.75f * smooth(-60, 200, h); }, 0);
  BeginBlendMode(BLEND_ADDITIVE);
  const auto uneven = [&](float h) {
    return 0.62f + 0.24f * std::sin(h / 61 - 7 * time) + 0.14f * std::sin(h / 23 - 11 * time + 1);
  };
  shaft(14, palette::violet, [&](float h) { return 0.95f * column.radius(h); }, [](float) { return 0.3f; }, 0);
  shaft(28, palette::cyan_deep, [&](float h) { return column.spread * (55 + 50 * uneven(h)); },
        [&](float h) { return 0.5f + 0.4f * uneven(h); }, 9);
  shaft(28, palette::cyan, [&](float h) { return column.spread * (16 + 34 * uneven(h)); },
        [&](float h) { return 0.35f + 0.4f * uneven(h); }, 9);
  begin_layer_blend();
  shell(true, 10, 12, 0.82f, 0.45f, 0.9f, palette::void_blue, 0.85f);
  shell(true, 10, 12, 1.0f, 0.3f, 0.6f, palette::violet_cloth, 0.95f);

  BeginBlendMode(BLEND_ADDITIVE);
  shaft(40, palette::cyan_core, [&](float h) { return std::max(1.5f / s, column.spread * (6 + 20 * uneven(h))); },
        [&](float h) { return 0.1f + 0.6f * uneven(h); }, 9);
  ellipse(120, palette::cyan, 0.75f);
  strands(true);
  for (int i = 0; i < 14; ++i) {            // small lights that rise; each is out when it starts again
    const float whole = hash(i, 11) + time * (0.35f + 0.3f * hash(i, 12)) + 8;
    const float life = whole - std::floor(whole);
    const float angle = 2 * PI * hash(i, 13) - 2.2f * time;
    const Vec2 at = column.at(angle, life * 0.6f * column.height, 1.3f + 0.7f * hash(i, 14));
    const float r = std::max(2.0f, (10 + 8 * hash(i, 15)) * s) * (0.75f + 0.25f * std::sin(angle));
    DrawTexturePro(glow_, {0, 0, 128, 128}, {at.x - r, at.y - r, 2 * r, 2 * r}, {0, 0}, 0,
                   colour(i % 3 ? palette::cyan : palette::violet_light, strength * std::sin(PI * life)));
  }
  begin_layer_blend();
}

void FloorView::draw_warp_column(const Room& room, std::int64_t now_ms) {
  if (active_theme() == ThemeId::nerazim) {
    draw_void_column(room, now_ms);
    return;
  }
  const float col = std::clamp(room.pose.column, 0.0f, 1.0f);
  const float s = camera_.zoom;
  const Vec2 base = screen(tile_to_world(8, 6));

  BeginBlendMode(BLEND_ADDITIVE);
  if (active_theme() == ThemeId::taldarim) {
    const bool leaving = room.now->warp == Warp::out;
    const float closing = leaving ? std::clamp((static_cast<float>(room.now->warp_ms) - 500) / 400,
                                               0.0f, 1.0f) : 0;
    for (float side : {-1.0f, 0.0f, 1.0f}) {
      const float shut = side == 0 ? std::max(0.0f, 2 * closing - 1) : std::min(1.0f, 2 * closing);
      const float x = base.x + side * 115 * s * (1 - shut);
      const float width = (side == 0 ? 46 : 24) * s * col * (1 - shut);
      DrawRectangleRec({x - width / 2, 0, width, std::max(0.0f, base.y)}, colour(palette::cyan, 0.55f * col));
      DrawRectangleRec({x - width / 9, 0, width * 2 / 9, std::max(0.0f, base.y)},
                       colour(palette::cyan_core, 0.62f * col));
    }
    begin_layer_blend();
    return;
  }
  // Glowing pool on the floor under the column.
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {base.x - 360 * s, base.y - 180 * s, 720 * s, 360 * s}, {0, 0}, 0,
                 colour(palette::cyan_deep, 0.48f * col));
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {base.x - 200 * s, base.y - 100 * s, 400 * s, 200 * s}, {0, 0}, 0,
                 colour(palette::cyan, 0.55f * col));
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {base.x - 95 * s, base.y - 47.5f * s, 190 * s, 95 * s}, {0, 0}, 0,
                 colour(palette::cyan_core, 0.60f * col));

  // Tapered upright column from the core to the top of the view, widest at the bottom.
  const auto beam_quad = [&](const Texture2D& tex, float u0, float v0, float u1, float v1,
                             float y_top, float half_top, Color c_top,
                             float y_bot, float half_bot, Color c_bot) {
    rlSetTexture(tex.id);
    rlBegin(RL_QUADS);
    rlNormal3f(0.0f, 0.0f, 1.0f);
    rlColor4ub(c_top.r, c_top.g, c_top.b, c_top.a);
    rlTexCoord2f(u0, v0);
    rlVertex2f(base.x - half_top, y_top);
    rlColor4ub(c_bot.r, c_bot.g, c_bot.b, c_bot.a);
    rlTexCoord2f(u0, v1);
    rlVertex2f(base.x - half_bot, y_bot);
    rlColor4ub(c_bot.r, c_bot.g, c_bot.b, c_bot.a);
    rlTexCoord2f(u1, v1);
    rlVertex2f(base.x + half_bot, y_bot);
    rlColor4ub(c_top.r, c_top.g, c_top.b, c_top.a);
    rlTexCoord2f(u1, v0);
    rlVertex2f(base.x + half_top, y_top);
    rlEnd();
    rlSetTexture(0);
  };

  const float top_y = -4.0f;
  const float mid_y = base.y - 18.0f * s;
  const float skirt_y = base.y + 36.0f * s;
  const auto shaft = [&](const Texture2D& tex, float half_bot, float half_top, unsigned rgb,
                         float a_bot, float a_top) {
    const Color c_top = colour(rgb, a_top * col);
    const Color c_mid = colour(rgb, a_bot * col);
    const Color c_zero = colour(rgb, 0);
    // Horizontal cross-section across the middle of glow_ (v=0.5) has smooth quadratic falloff.
    if (mid_y > top_y) {
      beam_quad(tex, 0.0f, 0.5f, 1.0f, 0.5f, top_y, half_top, c_top, mid_y, half_bot, c_mid);
    }
    beam_quad(tex, 0.0f, 0.5f, 1.0f, 0.5f, mid_y, half_bot, c_mid, skirt_y, half_bot * 0.85f, c_zero);
  };

  shaft(glow_, 340 * s, 165 * s, palette::cyan_deep, 0.42f, 0.16f);
  shaft(glow_, 195 * s, 95 * s, palette::cyan, 0.54f, 0.24f);
  shaft(glow_, 78 * s, 36 * s, palette::cyan_core, 0.62f, 0.28f);

  // Thin vertical energy filaments rising inside the column.
  if (base.y > 0) {
    const float fil_w = std::max(1.0f, 2.2f * s);
    for (const float frac : {-0.45f, 0.0f, 0.45f}) {
      const Vec2 bot{base.x + frac * 140 * s, base.y};
      const Vec2 top{base.x + frac * 68 * s, top_y};
      soft_line(bot, top, fil_w, colour(palette::cyan_core, (frac == 0 ? 0.55f : 0.32f) * col));
    }
  }
  begin_layer_blend();
}

void FloorView::draw_warp_flash(const Room& room) {
  const bool smoke = active_theme() == ThemeId::nerazim;
  const float f = std::clamp(room.pose.flash, 0.0f, 1.0f) * (smoke ? 0.6f : 1);
  const float s = camera_.zoom;
  const Vec2 centre = screen(tile_to_world(8, 6));
  const Vec2 corners[] = {screen(tile_to_world(-0.5f, -0.5f)),
                          screen(tile_to_world(kCols - 0.5f, -0.5f)),
                          screen(tile_to_world(kCols - 0.5f, kRows - 0.5f)),
                          screen(tile_to_world(-0.5f, kRows - 0.5f))};

  BeginBlendMode(BLEND_ADDITIVE);
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {centre.x - 1250 * s, centre.y - 625 * s, 2500 * s, 1250 * s}, {0, 0}, 0,
                 colour(palette::cyan, 0.62f * f));
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {centre.x - 780 * s, centre.y - 390 * s, 1560 * s, 780 * s}, {0, 0}, 0,
                 colour(palette::cyan_core, 0.72f * f));
  DrawTexturePro(glow_, {0, 0, 128, 128},
                 {centre.x - 360 * s, centre.y - 180 * s, 720 * s, 360 * s}, {0, 0}, 0,
                 Fade(WHITE, 0.48f * f));
  const float edge_w = std::max(2.0f, 8.0f * s);
  if (!smoke) {
    for (int i = 0; i < 4; ++i) {
      soft_line(corners[i], corners[(i + 1) % 4], edge_w, colour(palette::cyan_core, 0.75f * f));
    }
  }
  if (active_theme() == ThemeId::taldarim) {
    for (int i = 0; i < 16; ++i) {
      const float angle = static_cast<float>(i) * PI / 8;
      const float reach = (90 + (1 - f) * 380) * s;
      const Vector2 at{centre.x + reach * std::cos(angle), centre.y + reach / 2 * std::sin(angle)};
      DrawCircleV(at, std::max(1.0f, 4 * s), colour(palette::cyan_core, f));
    }
  }
  begin_layer_blend();
}

// A line round the floor of the active room.
void FloorView::draw_outline(const Room& room, std::int64_t now_ms) {
  const float alpha = std::clamp(room.pose.room, 0.0f, 1.0f);
  const Vec2 corners[] = {screen(tile_to_world(-0.5f, -0.5f)), screen(tile_to_world(kCols - 0.5f, -0.5f)),
                          screen(tile_to_world(kCols - 0.5f, kRows - 0.5f)),
                          screen(tile_to_world(-0.5f, kRows - 0.5f))};
  const float width = std::max(1.0f, 2 * camera_.zoom);
  effect_outline(corners, width, colour(palette::gold, alpha), now_ms);
}

// One complete room with the layer blend of draw_scene, which it leaves on.
void FloorView::draw_room(const Room& room, const Config& config, std::int64_t now_ms) {
  const RunState& run = *room.now->run;
  const float s = camera_.zoom;
  // The front edges of the floor, lit from below.
  const Vec2 left = screen({kGroundX, (kRows - 1) * 32.0f}), right = screen({kCols * 64.0f, (kCols - 1) * 32.0f});
  const Vec2 front = screen({(kCols - kRows) * 64.0f, (kCols + kRows - 1) * 32.0f});
  for (const Vec2& side : {left, right}) {
    soft_line(side, front, 9 * s, colour(palette::cyan_deep, 0.35f));
    soft_line(side, front, std::max(1.0f, 2.5f * s), colour(palette::gold_deep));
  }

  const Vec2 ground = screen({kGroundX, kGroundY});
  DrawTexturePro(ground_.texture, {0, 0, kGroundW, -kGroundH},
                 {ground.x, ground.y, kGroundW * s, kGroundH * s}, {0, 0}, 0, WHITE);

  if (active_theme() == ThemeId::nerazim) draw_motes(room, now_ms);

  const Strip& wall = sprites_->get("wall_segment");
  for (int c = 0; c < kCols; ++c) draw_strip(wall, 0, tile_to_world(static_cast<float>(c), 0));
  for (int r = 0; r < kRows; ++r) draw_strip(wall, 0, tile_to_world(0, static_cast<float>(r)), WHITE, true);

  struct Item {
    float c, r;
    std::function<void()> draw;
  };
  std::vector<Item> items;
  const auto prop = [&](const char* name, int c, int r, int phase) {
    const Strip& strip = sprites_->get(name);
    const float x = static_cast<float>(c), y = static_cast<float>(r);
    const int frame = frame_at(strip.sprite, now_ms + phase * 370);
    items.push_back({x, y, [this, &strip, x, y, frame] { draw_strip(strip, frame, tile_to_world(x, y)); }});
  };
  prop("nexus_core", 8, 6, 0);
  int phase = 1;
  for (const auto& [c, r] : kPylons) prop("pylon", c, r, phase++);
  for (const auto& [c, r] : kPlants) prop("plant", c, r, phase++);
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    const Desk& desk = i < room.desks.size() ? room.desks[i] : slots_[i];
    const AgentState* const agent = i < room.desks.size() ? &run.agents[i] : nullptr;
    items.push_back({static_cast<float>(desk.c) + 0.5f, static_cast<float>(desk.r), [&, agent] {
                       draw_desk(room, desk, agent, config, now_ms);
                     }});
  }
  std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
    return std::pair(a.c + a.r, a.c) < std::pair(b.c + b.r, b.c);
  });
  for (const Item& item : items) item.draw();

  if (active_theme() == ThemeId::taldarim) draw_motes(room, now_ms);
  draw_beams(room, now_ms);
}

void FloorView::draw_motes(const Room& room, std::int64_t now_ms) {
  const float zoom = camera_.zoom;
  if (zoom < 0.35f) return;
  const Strip* const strip = sprites_->find("fx_ambient");
  if (!strip) return;
  const ThemeId theme = active_theme();
  const bool embers = theme == ThemeId::taldarim;
  if (embers) BeginBlendMode(BLEND_ADDITIVE);
  for (const Mote& mote : ambient_motes(theme, room.now->slot, now_ms)) {
    const Vec2 ground = tile_to_world(mote.column, mote.row);
    const Vec2 at = screen({ground.x, ground.y - mote.height});
    const float width = static_cast<float>(strip->sprite.frame_w);
    const float height = static_cast<float>(strip->sprite.frame_h);
    const float scale = zoom * mote.scale;
    if (embers && std::ranges::any_of(room.desks, [&](const Desk& desk) {
          // Keep the entire ember clear of the body glyph and the floating label.
          const Vec2 seat = screen({desk.centre.x + 28, desk.centre.y});
          const float radius = width * scale / 2;
          const float half_label = px(desk.agent == room.now->selected ||
                                      hovered_ == FloorHit{room.office, desk.agent} ? 160.0f : 125.0f);
          const bool label = std::abs(at.x - seat.x) < half_label + radius &&
                             std::abs(at.y - (seat.y - 185 * zoom)) < px(34) + radius;
          const bool glyph = std::abs(at.x - seat.x - 42 * zoom) < 30 * zoom + radius &&
                             at.y > seat.y - 205 * zoom - radius && at.y < seat.y - 90 * zoom + radius;
          return label || glyph;
        })) continue;
    const float frame = static_cast<float>(frame_at(strip->sprite, mote.age_ms));
    DrawTexturePro(strip->texture, {frame * width, 0, width, height},
                   {at.x, at.y, width * scale, height * scale},
                   {static_cast<float>(strip->sprite.anchor_x) * scale,
                    static_cast<float>(strip->sprite.anchor_y) * scale},
                   0, Fade(WHITE, mote.alpha * (embers ? 0.6f : 0.25f)));
  }
  if (embers) begin_layer_blend();
}

void FloorView::draw_beams(const Room& room, std::int64_t now_ms) {
  const float s = camera_.zoom;
  const auto seat = [&room](const std::string& id) -> const Desk* {
    for (const Desk& desk : room.desks) {
      if (desk.agent == id) return &desk;
    }
    return nullptr;
  };
  const auto dot = [&](Vec2 at, float radius, Color tint) {
    DrawTexturePro(glow_, {0, 0, 128, 128}, {at.x - radius, at.y - radius, 2 * radius, 2 * radius}, {0, 0},
                   0, tint);
  };
  BeginBlendMode(BLEND_ADDITIVE);
  for (const MessageState& state : room.now->run->messages) {
    const float age = static_cast<float>(now_ms - state.sent_ms);
    if (age < 0 || age >= kBeamMs) continue;
    const Desk* const from = seat(state.message.from);
    const Desk* const to = seat(state.message.to);
    if (!from || !to || from == to) continue;

    // From chest to chest, through a point high above the middle.
    const Vec2 a{from->centre.x + 28, from->centre.y - 90}, b{to->centre.x + 28, to->centre.y - 90};
    const float lift = 120 + 0.32f * std::hypot(b.x - a.x, b.y - a.y);
    const Vec2 top{(a.x + b.x) / 2, (a.y + b.y) / 2 - lift};
    const auto point = [&](float t) {
      const float u = 1 - t;
      Vec2 p = screen({u * u * a.x + 2 * u * t * top.x + t * t * b.x,
                       u * u * a.y + 2 * u * t * top.y + t * t * b.y});
      if (active_theme() == ThemeId::nerazim) {
        p.y += px(4) * std::sin(6 * PI * t + age * 0.015f) * std::sin(PI * t);
      }
      return p;
    };
    const std::uint32_t tint = message_colour(state.message.kind);
    const float progress = age / kBeamMs;
    const float head = std::min(1.0f, progress / 0.85f);
    const float fade = progress > 0.85f ? (1 - progress) / 0.15f : 1.0f;
    constexpr int steps = 48;
    for (int i = 0; i < steps; ++i) {
      const float t0 = static_cast<float>(i) / steps, t1 = static_cast<float>(i + 1) / steps;
      if (t0 >= head) break;
      const float near_head = std::clamp(1 - (head - t0) / 0.5f, 0.0f, 1.0f);
      if (active_theme() == ThemeId::taldarim && i % 3 == 2) continue;
      const bool smoke = active_theme() == ThemeId::nerazim;
      soft_line(point(t0), point(std::min(t1, head)),
                (smoke ? 1 + 6 * near_head : 3 + 7 * near_head) * std::max(s, 0.5f),
                colour(tint, fade * (smoke ? near_head : 0.45f + 0.55f * near_head)));
    }
    const Vec2 tip = point(head);
    if (active_theme() == ThemeId::nexus) {
      dot(tip, 64 * std::max(s, 0.5f), colour(tint, fade * 0.9f));
      dot(tip, 20 * std::max(s, 0.5f), colour(palette::ivory, fade));
      dot(point(0), 60 * s, colour(tint, fade * 0.5f * (1 - progress)));
    } else {
      const Vec2 prior = point(head - 0.01f);
      const float angle = std::atan2(tip.y - prior.y, tip.x - prior.x);
      const float reach = px(8);
      const auto edge = [&](float turn, float radius) -> Vec2 {
        return {tip.x + radius * std::cos(angle + turn), tip.y + radius * std::sin(angle + turn)};
      };
      if (active_theme() == ThemeId::nerazim) {
        for (int i = 0; i < 9; ++i) {
          const float arc_start = -1.5f + static_cast<float>(i) / 3;
          soft_line(edge(arc_start, reach), edge(arc_start + 1.0f / 3, reach),
                    px(3), colour(tint, fade));
        }
      } else {
        DrawTriangle(ray(edge(0, reach)), ray(edge(-2.5f, reach)), ray(edge(2.5f, reach)),
                     colour(tint, fade));
        if (head == 1) dot(tip, px(26), colour(palette::cyan_core, fade));
      }
    }
  }
  begin_layer_blend();
}

void FloorView::layout_overlays(std::int64_t now_ms, Vec2 clip_min, Vec2 clip_max) {
  for (Room& room : rooms_) {
    at(room);
    layout_overlays(room, now_ms, clip_min, clip_max);
    room.sign = rooms_.size() > 1 ? layout_sign(room) : std::nullopt;
  }
}

void FloorView::layout_overlays(Room& room, std::int64_t now_ms, Vec2 clip_min, Vec2 clip_max) {
  const RunState& run = *room.now->run;
  const bool all_bubbles = show_labels(rooms_.size(), camera_.zoom);
  std::vector<Overlay>& overlays = room.overlays;
  overlays.clear();
  const float line = px(kSmallSize + 10);
  const float viewport_width = clip_max.x - clip_min.x;
  const float viewport_height = clip_max.y - clip_min.y;
  bool expansion_valid = false;
  for (std::size_t i = 0; i < room.desks.size(); ++i) {
    const Desk& desk = room.desks[i];
    const AgentState& agent = run.agents[i];
    const auto pose = departure_pose(agent, run.viewing_history, now_ms);
    Overlay overlay{&desk, &agent, {agent.id, {}, {}}, {}, {}, {}, {}, !pose.visible, false};

    if (overlay.report_marker) {
      if (!show_agent(room, agent.id, now_ms)) continue;
      overlay.text = agent.reports.empty() ? "Completed" : "Report";
      const Vec2 at = screen({desk.centre.x + 28, desk.centre.y - 49});
      overlay.min = {at.x - px(46), at.y - line / 2};
      overlay.max = {at.x + px(46), at.y + line / 2};
    } else {
      if (agent.id == "lead" || agent.role == "lead") continue;
      for (std::size_t end = agent.transcript.size(); end > 0; --end) {
        const auto& entry = agent.transcript[end - 1];
        const std::string_view body = utterance(run, entry);
        const auto first = body.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos) continue;
        overlay.text = body.substr(first);
        overlay.key = {entry.seq, entry.seq == 0 ? end : 0};
        break;
      }
      if (overlay.text.empty()) continue;
      const bool wants_expanded =
          room.expanded && room.expanded->agent == agent.id && room.expanded->key == overlay.key;
      expansion_valid |= wants_expanded;
      if (!wants_expanded && !all_bubbles) continue;
      const Vec2 seat = sprite_seat(desk, pose);
      const Vec2 at = screen({seat.x, seat.y - 164});
      const float label_room = px(camera_.zoom >= 0.6f ? kSmallSize * 2 + 9 : kSmallSize + 9);
      const float width = std::min(viewport_width, std::clamp(360 * camera_.zoom, px(128), px(240)));
      const float top = at.y - label_room - line;
      overlay.min = {at.x - width / 2, top};
      overlay.max = {at.x + width / 2, top + line};
      // Keep the bubble tied to its sprite. Fit the open body into the same clipped viewport.
      if (width < px(32) || overlay.max.x <= clip_min.x || overlay.min.x >= clip_max.x ||
          overlay.max.y <= clip_min.y || overlay.min.y >= clip_max.y) continue;
      if (wants_expanded && viewport_height >= 3 * line) {
        const float expanded_width = std::min(viewport_width, px(360));
        const float height = std::min(viewport_height, px(220));
        overlay.min.x = std::clamp(overlay.min.x, clip_min.x, clip_max.x - expanded_width);
        // Grow above the preview when space permits so the sprite and desk remain visible.
        overlay.min.y = std::clamp(overlay.max.y - height, clip_min.y, clip_max.y - height);
        overlay.max = {overlay.min.x + expanded_width, overlay.min.y + height};
        overlay.expanded = true;
      }
    }

    overlay.hit.min = {std::max(overlay.min.x, clip_min.x), std::max(overlay.min.y, clip_min.y)};
    overlay.hit.max = {std::min(overlay.max.x, clip_max.x), std::min(overlay.max.y, clip_max.y)};
    if (overlay.hit.min.x < overlay.hit.max.x && overlay.hit.min.y < overlay.hit.max.y) {
      overlays.push_back(overlay);
    }
  }
  if (!expansion_valid) room.expanded.reset();
  std::sort(overlays.begin(), overlays.end(), [](const Overlay& a, const Overlay& b) {
    return std::tuple(!a.report_marker, a.expanded, a.desk->c + a.desk->r, a.desk->c) <
           std::tuple(!b.report_marker, b.expanded, b.desk->c + b.desk->r, b.desk->c);
  });
}

// --- Signs ----------------------------------------------------------------------------

std::optional<FloorView::SignBox> FloorView::layout_sign(const Room& room) const {
  const float pad = px(10), mark = px(16), most = px(220) - 2 * pad;
  SignBox sign;
  ImGui::PushFont(fonts().strong, kTextSize);
  sign.name = fit_text(room.now->name, most);
  const ImVec2 name = ImGui::CalcTextSize(sign.name.c_str());
  ImGui::PopFont();
  ImGui::PushFont(fonts().text, kSmallSize);
  sign.status = fit_text(room.now->sign.status, most - mark);
  const ImVec2 status = ImGui::CalcTextSize(sign.status.c_str());
  ImGui::PopFont();
  const float w = std::round(std::max(name.x, status.x + mark) + 2 * pad);
  const float h = std::round(name.y + status.y + px(8));
  const Vec2 foot = screen({0, -200});      // over the back corner
  sign.min = {std::round(foot.x - w / 2), std::round(foot.y - h)};
  sign.max = {sign.min.x + w, sign.min.y + h};
  return sign;
}

void FloorView::draw_sign(const Room& room, std::int64_t now_ms, Vec2 origin) const {
  const float fade = std::clamp(room.pose.room, 0.0f, 1.0f);
  if (!room.sign || fade <= 0.001f) return;
  const SignBox& sign = *room.sign;
  const SignTone tone = room.now->sign.tone;
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const ImVec2 min{origin.x + sign.min.x, origin.y + sign.min.y};
  const ImVec2 max{origin.x + sign.max.x, origin.y + sign.max.y};
  ImU32 border = packed(room.now->active ? palette::gold : palette::gold_deep, fade);
  float line = px(room.now->active ? 1.6f : 1.0f);
  if (tone == SignTone::waiting) {
    const float turn = static_cast<float>(now_ms % 1000) / 1000 * 2 * PI;
    border = packed(palette::gold, (0.65f + 0.35f * std::cos(turn)) * fade);
    line = px(2);
  }
  draw_cut_rect(list, min, max, px(7), packed(palette::obsidian, 0.94f * fade), border, line);
  const float centre = (min.x + max.x) / 2;
  ImGui::PushFont(fonts().strong, kTextSize);
  const ImVec2 name = ImGui::CalcTextSize(sign.name.c_str());
  list->AddText({std::round(centre - name.x / 2), min.y + px(3)}, packed(palette::ivory, fade),
                sign.name.c_str());
  ImGui::PopFont();
  ImGui::PushFont(fonts().text, kSmallSize);
  const ImVec2 status = ImGui::CalcTextSize(sign.status.c_str());
  const float mark = px(16), left = std::round(centre - (status.x + mark) / 2), y = min.y + px(3) + name.y;
  draw_status(list, {left + px(5), y + status.y / 2}, px(5), sign_mark(tone), now_ms, fade);
  list->AddText({left + mark, y}, packed(sign_colour(tone), fade), sign.status.c_str());
  ImGui::PopFont();
}

void FloorView::draw_overlays(Room& room, const Config& config, Vec2 origin, float scroll_wheel) {
  const float fade = std::clamp(room.pose.room, 0.0f, 1.0f);
  if (fade <= 0.001f) return;
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float pad = px(8), line = px(kSmallSize + 10);
  ImGui::PushFont(fonts().text, kSmallSize);
  for (const Overlay& overlay : room.overlays) {
    const ImVec2 min{origin.x + overlay.min.x, origin.y + overlay.min.y};
    const ImVec2 max{origin.x + overlay.max.x, origin.y + overlay.max.y};
    const float width = max.x - min.x;
    const std::uint32_t accent = overlay.report_marker ? palette::gold_light
        : provider_colour(config, overlay.agent->provider);
    const auto edge =
        packed(accent, (hovered_ == FloorHit{room.office, overlay.hit.agent} ? 1.0f : 0.65f) * fade);
    list->PushClipRect(min, max, true);
    draw_cut_rect(list, min, max, px(5), packed(palette::obsidian, fade), edge);
    std::string title = first_line(overlay.text);
    if (!overlay.report_marker && overlay.text.find_first_of("\r\n") != std::string_view::npos) {
      title += "...";
    }
    if (overlay.expanded) {
      const float avail = std::max(0.0f, width - 3 * pad);
      const std::string sep = " · ";
      const float sep_w = ImGui::CalcTextSize(sep.c_str()).x;
      std::string agent_name = first_line(overlay.agent->title);
      if (agent_name.empty()) agent_name = overlay.agent->id;
      const std::string state = activity_line(*overlay.agent);
      const std::string status = state.empty() ? std::string(to_string(overlay.agent->status)) : state;
      if (room.now->name.empty()) {
        title = fit_text(agent_name + sep + status, avail);
      } else {
        const float pair_avail = std::max(0.0f, avail - sep_w);
        const float office_full = ImGui::CalcTextSize(room.now->name.c_str()).x;
        const float agent_full = ImGui::CalcTextSize(agent_name.c_str()).x;
        const float office_cap = std::min(office_full, pair_avail * 0.45f);
        const float agent_cap = std::min(agent_full, std::max(0.0f, pair_avail - office_cap));
        title = fit_text(room.now->name, office_cap) + sep + fit_text(agent_name, agent_cap);
        const float remaining = avail - ImGui::CalcTextSize(title.c_str()).x - sep_w;
        if (remaining >= ImGui::CalcTextSize("...").x + px(12)) {
          title += sep + fit_text(status, remaining);
        }
        title = fit_text(title, avail);
      }
    } else {
      title = fit_text(title, width - 3 * pad);
    }
    list->AddText({min.x + pad, min.y + px(5)}, packed(palette::ivory, fade), title.c_str());
    const float x = max.x - pad, y = min.y + line / 2, tick = px(3);
    if (overlay.report_marker) {
      list->AddLine({x - tick, y - tick}, {x, y}, edge);
      list->AddLine({x, y}, {x - tick, y + tick}, edge);
    } else {
      list->AddLine({x - tick, y}, {x + tick, y}, edge);
      if (!overlay.expanded) list->AddLine({x, y - tick}, {x, y + tick}, edge);
    }

    if (overlay.expanded) {
      const float body_top = min.y + line;
      const float body_bottom = max.y - pad;
      const float wrap = width - 3 * pad;
      const char* const text = overlay.text.data();
      const char* const end = text + overlay.text.size();
      const float visible = body_bottom - body_top;
      const float total = ImGui::CalcTextSize(text, end, false, wrap).y;
      const float limit = std::max(0.0f, total - visible);
      float& scroll = room.expanded->scroll;
      scroll = std::clamp(scroll - scroll_wheel * px(42), 0.0f, limit);
      list->AddLine({min.x + pad, body_top - px(2)}, {max.x - pad, body_top - px(2)}, edge);
      list->PushClipRect({min.x + pad, body_top}, {max.x - pad, body_bottom}, true);
      list->AddText(fonts().text, ImGui::GetFontSize(), {min.x + pad, body_top - scroll},
                    packed(palette::ivory_shade, fade), text, end, wrap);
      if (limit > 0) {
        const float thumb = std::clamp(visible * visible / total, px(8), visible);
        const float thumb_top = body_top + (visible - thumb) * scroll / limit;
        list->AddLine({x - px(1), thumb_top}, {x - px(1), thumb_top + thumb}, edge, px(2));
      }
      list->PopClipRect();
    }
    list->PopClipRect();
  }
  ImGui::PopFont();
}

void FloorView::draw_labels(const Room& room, const Config& config, std::int64_t now_ms, Vec2 origin,
                            Tips& tips) {
  const float fade = std::clamp(room.pose.room, 0.0f, 1.0f);
  if (fade <= 0.001f) return;
  const RunState& run = *room.now->run;
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float s = camera_.zoom;
  const float usual = std::clamp(300 * s, px(118), px(250));
  const bool with_activity = s >= 0.6f;
  const float pad = px(7), icon = px(5), mark_size = px(13);
  const float mark_x = pad + icon * 2 + px(4);
  const float marked_text_x = mark_x + mark_size + px(5);
  const float label_height = px(kSmallSize + 6 + (with_activity ? kSmallSize : 0));
  const bool floor_hovered = ImGui::IsItemHovered();
  std::vector<const Desk*> shown;           // the desks with a label
  for (const Desk& desk : room.desks) {
    if (show_agent(room, desk.agent, now_ms)) shown.push_back(&desk);
  }
  for (const Desk* const desk : shown) {
    const AgentState& agent = run.agents[static_cast<std::size_t>(desk - room.desks.data())];
    const FloorHit self{room.office, agent.id};
    const bool is_selected = agent.id == room.now->selected;
    const bool is_hovered = hovered_ == self;
    float widest = is_hovered ? px(320) : usual;
    for (const Desk* const other : shown) {
      const float vertical_gap = std::abs(desk->centre.y - other->centre.y) * s;
      if (other == desk || vertical_gap >= label_height) continue;
      // Share the screen space with labels whose rows overlap at this zoom.
      widest = std::min(widest, std::abs(desk->centre.x - other->centre.x) * s - px(3));
    }
    const bool dim = agent.status == TaskStatus::skipped || agent.status == TaskStatus::cancelled;
    const Vec2 at = screen({desk->centre.x + 28, desk->centre.y - 166});
    const ProviderIdentity provider = provider_identity(config, agent.provider);
    const bool with_mark = !agent.provider.empty() && widest >= marked_text_x + pad;
    const float text_x = with_mark ? marked_text_x : pad * 2 + icon * 2;

    std::string full_title = first_line(agent.title);
    if (full_title.empty()) full_title = agent.id;
    const std::string full_activity = with_activity ? activity_line(agent) : std::string{};
    const float text_width = widest - text_x - pad;
    ImGui::PushFont(fonts().strong, kSmallSize);
    const std::string title = text_width >= ImGui::CalcTextSize("...").x
                                  ? fit_text(full_title, text_width) : std::string{};
    const ImVec2 title_size = ImGui::CalcTextSize(title.c_str());
    ImGui::PopFont();
    std::string activity;
    ImVec2 activity_size{0, 0};
    if (!title.empty() && !full_activity.empty()) {
      ImGui::PushFont(nullptr, kSmallSize - 1);
      activity = fit_text(full_activity, text_width);
      activity_size = ImGui::CalcTextSize(activity.c_str());
      ImGui::PopFont();
    }
    const float content_width = title.empty() ? (with_mark ? marked_text_x + pad : text_x)
                                              : text_x + std::max(title_size.x, activity_size.x) + pad;
    const float w = std::round(content_width);
    const float h = std::round(title_size.y + activity_size.y + px(5));
    const ImVec2 min{std::round(origin.x + at.x - w / 2), std::round(origin.y + at.y - h + title_size.y / 2)};
    const ImVec2 max{min.x + w, min.y + h};
    const float alpha = (dim ? 0.65f : 1.0f) * fade;
    draw_cut_rect(list, min, max, px(5), packed(palette::obsidian, 0.88f * alpha),
                  is_selected ? packed(palette::ivory, fade)
                              : packed(provider.colour, 0.6f * alpha));
    const float line_centre = min.y + px(2.5f) + title_size.y / 2;
    draw_status(list, {min.x + pad + icon, line_centre}, icon, agent.status, now_ms, alpha);
    if (with_mark) {
      draw_provider_mark(list, {min.x + mark_x + mark_size / 2, line_centre}, mark_size, provider,
                         (dim ? 0.45f : 1.0f) * fade);
    }
    list->AddText(fonts().strong, px(kSmallSize), {min.x + text_x, min.y + px(2)},
                  packed(palette::ivory, alpha), title.c_str());
    if (!activity.empty()) {
      list->AddText(fonts().text, px(kSmallSize - 1), {min.x + text_x, min.y + px(2) + title_size.y},
                    packed(palette::ivory_shade, 0.9f * alpha), activity.c_str());
    }
    if (floor_hovered) {
      const bool over_label = ImGui::IsMouseHoveringRect(min, max);
      const bool truncated = title != full_title || activity != full_activity;
      if (over_label) {
        tips.label = self;
        tips.label_text.clear();
      }
      if (over_label || is_hovered) {
        const bool show_tip = rooms_.size() > 1 || (over_label && !agent.provider.empty()) || truncated;
        if (show_tip) {
          std::string& tooltip = over_label ? tips.label_text : tips.desk_text;
          const std::string agent_identity =
              agent.title.empty() || full_title == agent.id ? full_title : full_title + " (" + agent.id + ")";
          tooltip = room.now->name.empty() ? agent_identity : room.now->name + " · " + agent_identity;
          if (!full_activity.empty()) tooltip += "\n" + full_activity;
          if (!agent.provider.empty()) tooltip += "\n" + provider.accessible_name;
          const ModelText model = model_text(current_model(agent));
          tooltip += "\nModel: " + model.model + "\nReasoning: " + model.effort;
        }
      }
    }
  }
}

void FloorView::show_tips(const Tips& tips) {
  if (tips.label) {
    const double now = ImGui::GetTime();
    if (tooltip_label_ != tips.label) {
      tooltip_label_ = tips.label;
      tooltip_label_since_ = now;
    }
    if (!tips.label_text.empty() && now - tooltip_label_since_ >= ImGui::GetStyle().HoverDelayNormal) {
      ImGui::SetTooltip("%s", tips.label_text.c_str());
    }
  } else {
    tooltip_label_.reset();
    if (!tips.desk_text.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("%s", tips.desk_text.c_str());
    }
  }
}

}  // namespace nexus::app
