#include <app/floor_view.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <tuple>
#include <utility>

#include <imgui.h>
#include <raymath.h>
#include <rlgl.h>

#include <app/agent_windows.h>
#include <app/theme.h>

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

}  // namespace

FloorView::FloorView(const std::filesystem::path& art_folder)
    : sprites_(art_folder), line_(soft_line_texture()), glow_(glow_texture()) {
  letters_ = LoadFontEx("C:/Windows/Fonts/segoeuib.ttf", 48, nullptr, 0);
  SetTextureFilter(letters_.texture, TEXTURE_FILTER_BILINEAR);
  ground_ = LoadRenderTexture(kGroundW, kGroundH);

  RunState full;
  full.agents.resize(17);
  slots_ = layout_desks(full);
}

FloorView::~FloorView() {
  if (scene_.id) UnloadRenderTexture(scene_);
  UnloadRenderTexture(ground_);
  if (letters_.texture.id != GetFontDefault().texture.id) UnloadFont(letters_);
  UnloadTexture(glow_);
  UnloadTexture(line_);
}

FloorAction FloorView::draw(const RunState& run, const Config& config, std::int64_t now_ms,
                            std::string& selected) {
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 size = ImGui::GetContentRegionAvail();
  const int w = std::max(static_cast<int>(size.x), 1), h = std::max(static_cast<int>(size.y), 1);
  view_ = {static_cast<float>(w), static_cast<float>(h)};
  if (fitted_) camera_ = fit_room(view_);
  desks_ = layout_desks(run);
  if (run.started_ms != run_started_ms_ || run.viewing_history != viewing_history_ ||
      (expanded_ && selected != expanded_->agent)) {
    expanded_.reset();
  }
  run_started_ms_ = run.started_ms;
  viewing_history_ = run.viewing_history;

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
    if (dragged_ && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
      camera_.target.x -= io.MouseDelta.x / camera_.zoom;
      camera_.target.y -= io.MouseDelta.y / camera_.zoom;
      // Some of the room always stays in sight.
      camera_.target.x = std::clamp(camera_.target.x, -896.0f, 1152.0f);
      camera_.target.y = std::clamp(camera_.target.y, -200.0f, 928.0f);
      fitted_ = false;
    }
  }
  if (!io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
    fitted_ = true;
    camera_ = fit_room(view_);
  }

  ImDrawList* const list = ImGui::GetWindowDrawList();
  const ImVec2 corner{origin.x + view_.x, origin.y + view_.y};
  list->PushClipRect(origin, corner, true);
  const ImVec2 clipped_min = list->GetClipRectMin(), clipped_max = list->GetClipRectMax();
  const Vec2 clip_min{clipped_min.x - origin.x, clipped_min.y - origin.y};
  const Vec2 clip_max{clipped_max.x - origin.x, clipped_max.y - origin.y};
  auto overlays = layout_overlays(run, now_ms, clip_min, clip_max);
  const auto hit = [&](bool report_marker) -> const Overlay* {
    if (!hovered) return nullptr;
    std::vector<BubbleHit> hits;
    for (const Overlay& overlay : overlays) {
      if (overlay.report_marker == report_marker) hits.push_back(overlay.hit);
    }
    const auto agent = bubble_at(hits, pointer);
    if (!agent) return nullptr;
    const auto overlay = std::ranges::find_if(overlays, [&](const Overlay& item) {
      return item.report_marker == report_marker && item.hit.agent == *agent;
    });
    return overlay == overlays.end() ? nullptr : &*overlay;
  };
  const Overlay* bubble = hit(false);
  float scroll_wheel = 0;
  if (hovered && io.MouseWheel != 0) {
    if (bubble && bubble->expanded) {
      ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
      scroll_wheel = io.MouseWheel;
    } else {
      camera_ = zoom_at(camera_, view_, pointer, std::pow(1.15f, io.MouseWheel));
      fitted_ = false;
      overlays = layout_overlays(run, now_ms, clip_min, clip_max);
      bubble = hit(false);
    }
  }

  hovered_.reset();
  if (bubble) {
    hovered_ = bubble->hit.agent;
  } else if (const Overlay* marker = hit(true)) {
    hovered_ = marker->hit.agent;
  } else if (hovered) {
    hovered_ = desk_at(desks_, screen_to_world(camera_, view_, pointer));
  }
  if (dragged_ && ImGui::IsItemActive()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
  } else if (hovered_) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }

  FloorAction action;
  if (ImGui::IsItemDeactivated() && hovered && !dragged_ &&
      ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    selected = hovered_.value_or("");
    if (bubble) {
      action = {FloorAction::Kind::bubble, selected};
      if (expanded_ && expanded_->agent == selected && expanded_->key == bubble->key) {
        expanded_.reset();
      } else {
        expanded_ = Expansion{selected, bubble->key};
      }
    } else {
      expanded_.reset();
      if (hovered_) action = {FloorAction::Kind::desk, selected};
    }
    overlays = layout_overlays(run, now_ms, clip_min, clip_max);
  }

  if (scene_.texture.width != w || scene_.texture.height != h) {
    if (scene_.id) UnloadRenderTexture(scene_);
    scene_ = LoadRenderTexture(w, h);
  }
  draw_ground(now_ms);
  draw_scene(run, config, now_ms, selected);
  list->AddImage(static_cast<ImTextureID>(scene_.texture.id), origin, corner, {0, 1}, {1, 0});
  draw_labels(run, config, now_ms, selected, origin.x, origin.y);
  draw_overlays(overlays, config, {origin.x, origin.y}, scroll_wheel);
  list->PopClipRect();
  return action;
}

void FloorView::draw_ground(std::int64_t now_ms) {
  const Strip& plain = sprites_.get("tile_floor_a");
  const Strip& inlay = sprites_.get("tile_floor_b");
  const Strip& glow = sprites_.get("tile_floor_glow");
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

// The outline of a 2x1 footprint, `grow` tiles larger on each side.
void FloorView::footprint(Vec2 centre, float grow, float width, Color tint) const {
  const float x = 1 + grow, y = 0.5f + grow;
  const auto corner = [&](float a, float b) {
    return screen({centre.x + 64 * (a + b), centre.y + 32 * (a - b)});
  };
  const Vec2 points[] = {corner(-x, -y), corner(x, -y), corner(x, y), corner(-x, y)};
  for (int i = 0; i < 4; ++i) soft_line(points[i], points[(i + 1) % 4], width, tint);
}

void FloorView::draw_desk(const Desk& desk, const AgentState* agent, const Config& config,
                          std::int64_t now_ms, bool viewing_history, bool is_selected) {
  const float line = std::max(1.8f, 3.4f * camera_.zoom);
  std::string name;
  if (agent) {
    const bool dim = agent->status == TaskStatus::skipped || agent->status == TaskStatus::cancelled;
    const Color mark = colour(provider_colour(config, agent->provider), dim ? 0.45f : 0.95f);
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
    if (is_selected) {
      footprint(desk.centre, 0.13f, line, colour(palette::ivory));
    } else if (hovered_ == desk.agent) {
      footprint(desk.centre, 0.13f, line, colour(palette::ivory, 0.4f));
    }

    const DeparturePose pose = departure_pose(*agent, viewing_history, now_ms);
    if (pose.visible) {
      name = agent_sprite(*agent, now_ms);
      const Strip& body = sprites_.get(name);
      const Color tint = Fade(dim ? Color{128, 128, 128, 255} : WHITE, pose.opacity);
      const Vec2 seat = sprite_seat(desk, pose);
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
  draw_strip(sprites_.get("desk"), 0, desk.centre);
  if (name.ends_with("_work") || name.ends_with("_talk")) {
    const Strip& lit = sprites_.get("desk_screen_on");
    draw_strip(lit, frame_at(lit.sprite, sprite_elapsed(*agent, now_ms)), desk.centre);
  }
}

void FloorView::draw_scene(const RunState& run, const Config& config, std::int64_t now_ms,
                           const std::string& selected) {
  const float s = camera_.zoom;
  BeginTextureMode(scene_);
  ClearBackground(colour(palette::void_blue));

  // A faint light in the void, so that the room does not float in plain black.
  const Vec2 middle = screen(tile_to_world(8, 6));
  BeginBlendMode(BLEND_ADDITIVE);
  DrawTexturePro(glow_, {0, 0, 128, 128}, {middle.x - 1500 * s, middle.y - 860 * s, 3000 * s, 1720 * s},
                 {0, 0}, 0, colour(palette::navy, 0.55f));
  begin_layer_blend();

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

  const Strip& wall = sprites_.get("wall_segment");
  for (int c = 0; c < kCols; ++c) draw_strip(wall, 0, tile_to_world(static_cast<float>(c), 0));
  for (int r = 0; r < kRows; ++r) draw_strip(wall, 0, tile_to_world(0, static_cast<float>(r)), WHITE, true);

  struct Item {
    float c, r;
    std::function<void()> draw;
  };
  std::vector<Item> items;
  const auto prop = [&](const char* name, int c, int r, int phase) {
    const Strip& strip = sprites_.get(name);
    const float x = static_cast<float>(c), y = static_cast<float>(r);
    const int frame = frame_at(strip.sprite, now_ms + phase * 370);
    items.push_back({x, y, [this, &strip, x, y, frame] { draw_strip(strip, frame, tile_to_world(x, y)); }});
  };
  prop("nexus_core", 8, 6, 0);
  int phase = 1;
  for (const auto& [c, r] : kPylons) prop("pylon", c, r, phase++);
  for (const auto& [c, r] : kPlants) prop("plant", c, r, phase++);
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    const Desk& desk = i < desks_.size() ? desks_[i] : slots_[i];
    const AgentState* const agent = i < desks_.size() ? &run.agents[i] : nullptr;
    items.push_back({static_cast<float>(desk.c) + 0.5f, static_cast<float>(desk.r), [&, agent] {
                       draw_desk(desk, agent, config, now_ms, run.viewing_history,
                                 agent && desk.agent == selected);
                     }});
  }
  std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
    return std::pair(a.c + a.r, a.c) < std::pair(b.c + b.r, b.c);
  });
  for (const Item& item : items) item.draw();

  draw_beams(run, now_ms);
  EndBlendMode();
  EndTextureMode();
}

void FloorView::draw_beams(const RunState& run, std::int64_t now_ms) {
  const float s = camera_.zoom;
  const auto seat = [this](const std::string& id) -> const Desk* {
    for (const Desk& desk : desks_) {
      if (desk.agent == id) return &desk;
    }
    return nullptr;
  };
  const auto dot = [&](Vec2 at, float radius, Color tint) {
    DrawTexturePro(glow_, {0, 0, 128, 128}, {at.x - radius, at.y - radius, 2 * radius, 2 * radius}, {0, 0},
                   0, tint);
  };
  BeginBlendMode(BLEND_ADDITIVE);
  for (const MessageState& state : run.messages) {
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
      return screen({u * u * a.x + 2 * u * t * top.x + t * t * b.x,
                     u * u * a.y + 2 * u * t * top.y + t * t * b.y});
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
      soft_line(point(t0), point(std::min(t1, head)), (3 + 7 * near_head) * std::max(s, 0.5f),
                colour(tint, fade * (0.45f + 0.55f * near_head)));
    }
    const Vec2 tip = point(head);
    dot(tip, 64 * std::max(s, 0.5f), colour(tint, fade * 0.9f));
    dot(tip, 20 * std::max(s, 0.5f), colour(palette::ivory, fade));
    dot(point(0), 60 * s, colour(tint, fade * 0.5f * (1 - progress)));
  }
  begin_layer_blend();
}

std::vector<FloorView::Overlay> FloorView::layout_overlays(
    const RunState& run, std::int64_t now_ms, Vec2 clip_min, Vec2 clip_max) {
  std::vector<Overlay> overlays;
  const float line = px(kSmallSize + 10);
  const float viewport_width = clip_max.x - clip_min.x;
  const float viewport_height = clip_max.y - clip_min.y;
  bool expansion_valid = false;
  for (std::size_t i = 0; i < desks_.size(); ++i) {
    const Desk& desk = desks_[i];
    const AgentState& agent = run.agents[i];
    const auto pose = departure_pose(agent, run.viewing_history, now_ms);
    Overlay overlay{&desk, &agent, {agent.id, {}, {}}, {}, {}, {}, {}, !pose.visible, false};

    if (overlay.report_marker) {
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
      const bool wants_expanded = expanded_ && expanded_->agent == agent.id && expanded_->key == overlay.key;
      expansion_valid |= wants_expanded;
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
  if (!expansion_valid) expanded_.reset();
  std::sort(overlays.begin(), overlays.end(), [](const Overlay& a, const Overlay& b) {
    return std::tuple(!a.report_marker, a.expanded, a.desk->c + a.desk->r, a.desk->c) <
           std::tuple(!b.report_marker, b.expanded, b.desk->c + b.desk->r, b.desk->c);
  });
  return overlays;
}

void FloorView::draw_overlays(const std::vector<Overlay>& overlays, const Config& config,
                              Vec2 origin, float scroll_wheel) {
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float pad = px(8), line = px(kSmallSize + 10);
  ImGui::PushFont(fonts().text, kSmallSize);
  for (const Overlay& overlay : overlays) {
    const ImVec2 min{origin.x + overlay.min.x, origin.y + overlay.min.y};
    const ImVec2 max{origin.x + overlay.max.x, origin.y + overlay.max.y};
    const float width = max.x - min.x;
    const std::uint32_t accent = overlay.report_marker ? palette::gold_light
        : provider_colour(config, overlay.agent->provider);
    const auto edge = packed(accent, hovered_ == overlay.hit.agent ? 1.0f : 0.65f);
    list->PushClipRect(min, max, true);
    draw_cut_rect(list, min, max, px(5), packed(palette::obsidian), edge);
    std::string title = first_line(overlay.text);
    if (!overlay.report_marker && overlay.text.find_first_of("\r\n") != std::string_view::npos) {
      title += "...";
    }
    if (overlay.expanded) {
      title = activity_line(*overlay.agent);
      if (title.empty()) title = std::string(to_string(overlay.agent->status));
    }
    title = fit_text(title, width - 3 * pad);
    list->AddText({min.x + pad, min.y + px(5)}, packed(palette::ivory), title.c_str());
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
      expanded_->scroll = std::clamp(expanded_->scroll - scroll_wheel * px(42), 0.0f, limit);
      list->AddLine({min.x + pad, body_top - px(2)}, {max.x - pad, body_top - px(2)}, edge);
      list->PushClipRect({min.x + pad, body_top}, {max.x - pad, body_bottom}, true);
      list->AddText(fonts().text, ImGui::GetFontSize(), {min.x + pad, body_top - expanded_->scroll},
                    packed(palette::ivory_shade), text, end, wrap);
      if (limit > 0) {
        const float thumb = std::clamp(visible * visible / total, px(8), visible);
        const float thumb_top = body_top + (visible - thumb) * expanded_->scroll / limit;
        list->AddLine({x - px(1), thumb_top}, {x - px(1), thumb_top + thumb}, edge, px(2));
      }
      list->PopClipRect();
    }
    list->PopClipRect();
  }
  ImGui::PopFont();
}

void FloorView::draw_labels(const RunState& run, const Config& config, std::int64_t now_ms,
                            const std::string& selected, float left, float top) {
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float s = camera_.zoom;
  const float usual = std::clamp(300 * s, px(118), px(250));
  const bool with_activity = s >= 0.6f;
  const float pad = px(7), icon = px(5), mark_size = px(13);
  const float mark_x = pad + icon * 2 + px(4);
  const float marked_text_x = mark_x + mark_size + px(5);
  const float label_height = px(kSmallSize + 6 + (with_activity ? kSmallSize : 0));
  const bool floor_hovered = ImGui::IsItemHovered();
  const AgentState* hovered_label = nullptr;
  std::string label_tooltip, desk_tooltip;
  for (std::size_t i = 0; i < desks_.size(); ++i) {
    const AgentState& agent = run.agents[i];
    const bool is_selected = agent.id == selected;
    const bool is_hovered = hovered_ == agent.id;
    float widest = is_hovered ? px(320) : usual;
    for (const Desk& other : desks_) {
      const float vertical_gap = std::abs(desks_[i].centre.y - other.centre.y) * s;
      if (other.agent == agent.id || vertical_gap >= label_height) continue;
      // Share the screen space with labels whose rows overlap at this zoom.
      widest = std::min(widest, std::abs(desks_[i].centre.x - other.centre.x) * s - px(3));
    }
    const bool dim = agent.status == TaskStatus::skipped || agent.status == TaskStatus::cancelled;
    const Vec2 at = screen({desks_[i].centre.x + 28, desks_[i].centre.y - 166});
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
    const ImVec2 min{std::round(left + at.x - w / 2), std::round(top + at.y - h + title_size.y / 2)};
    const ImVec2 max{min.x + w, min.y + h};
    const float alpha = dim ? 0.65f : 1.0f;
    draw_cut_rect(list, min, max, px(5), packed(palette::obsidian, 0.88f * alpha),
                  is_selected ? packed(palette::ivory)
                              : packed(provider.colour, 0.6f * alpha));
    const float line_centre = min.y + px(2.5f) + title_size.y / 2;
    draw_status(list, {min.x + pad + icon, line_centre}, icon, agent.status, now_ms);
    if (with_mark) {
      draw_provider_mark(list, {min.x + mark_x + mark_size / 2, line_centre}, mark_size, provider,
                         dim ? 0.45f : 1.0f);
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
        hovered_label = &agent;
        label_tooltip.clear();
      }
      if ((over_label && !agent.provider.empty()) || ((over_label || is_hovered) && truncated)) {
        std::string& tooltip = over_label ? label_tooltip : desk_tooltip;
        tooltip = full_title;
        if (!full_activity.empty()) tooltip += "\n" + full_activity;
        if (!agent.provider.empty()) tooltip += "\n" + provider.accessible_name;
        const ModelText model = model_text(current_model(agent));
        tooltip += "\nModel: " + model.model + "\nReasoning: " + model.effort;
      }
    }
  }
  if (hovered_label) {
    const double now = ImGui::GetTime();
    if (tooltip_label_ != hovered_label->id) {
      tooltip_label_ = hovered_label->id;
      tooltip_label_since_ = now;
    }
    if (!label_tooltip.empty() && now - tooltip_label_since_ >= ImGui::GetStyle().HoverDelayNormal) {
      ImGui::SetTooltip("%s", label_tooltip.c_str());
    }
  } else {
    tooltip_label_.clear();
    if (!desk_tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("%s", desk_tooltip.c_str());
    }
  }
}

}  // namespace nexus::app
