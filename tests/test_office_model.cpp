// Windowless parallel offices, docs/design/parallel-offices.md §5.1 and §5.7.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

#include <app/office_model.h>

using namespace nexus;
using namespace nexus::app;

namespace {
void check_world(Vec2 actual, Vec2 expected) {
  CHECK(std::abs(actual.x - expected.x) <= 0.01f);
  CHECK(std::abs(actual.y - expected.y) <= 0.01f);
}

void check_box(const std::vector<int>& slots, Vec2 min, Vec2 max) {
  const auto box = floor_box(slots);
  check_world(box.min, min);
  check_world(box.max, max);
}

void check_pose(float value, float expected) {
  CHECK(std::abs(value - expected) <= 0.001f);
}

RunState with_lead() {
  RunState run;
  run.agents.push_back(AgentState{.id = "lead"});
  return run;
}

using Warp = WarpPose (*)(std::int64_t);
using Channel = float WarpPose::*;
void check_keys(Warp warp, Channel channel,
                std::initializer_list<std::pair<std::int64_t, float>> keys) {
  for (const auto& [ms, value] : keys) {
    CAPTURE(ms);
    check_pose(warp(ms).*channel, value);
  }
}
}  // namespace

TEST_CASE("O1 room offsets stay fixed on the two-by-two grid") {
  check_world(room_offset(0), {0, 0});
  check_world(room_offset(1), {1280, 640});
  check_world(room_offset(2), {-1024, 512});
  check_world(room_offset(3), {256, 1152});
  check_world(room_offset(-1), {0, 0});
  check_world(room_offset(4), {0, 0});
}

TEST_CASE("O2 a new office takes the lowest free slot") {
  CHECK(free_slot({}) == 0);
  CHECK(free_slot({0, 2}) == 1);
  CHECK(free_slot({1}) == 0);
  CHECK_FALSE(free_slot({3, 1, 0, 2}).has_value());
}

TEST_CASE("O3 rooms sort from the back by tile depth") {
  CHECK((back_to_front({3, 1, 0, 2}) == std::vector{0, 2, 1, 3}));
}

TEST_CASE("O4 bounds wrap the occupied rooms and reserve sign space for multiple rooms") {
  check_box({}, {-896, -200}, {1152, 928});
  check_box({0}, {-896, -200}, {1152, 928});
  check_box({1}, {384, 440}, {2432, 1568});
  check_box({2}, {-1920, 312}, {128, 1440});
  check_box({3}, {-640, 952}, {1408, 2080});
  check_box({0, 1}, {-896, -360}, {2432, 1568});
  check_box({2, 0, 1}, {-1920, -360}, {2432, 1568});
  check_box({0, 1, 2, 3}, {-1920, -360}, {2432, 2080});
}

TEST_CASE("O5 fitting slot zero gives exactly the existing one-room camera") {
  for (const auto view : {Vec2{1000, 700}, Vec2{3840, 2160}, Vec2{300, 200}, Vec2{0, 0}}) {
    CAPTURE(view.x);
    CAPTURE(view.y);
    const auto box = fit_box(floor_box({0}), view);
    const auto room = fit_room(view);
    CHECK(box.target.x == room.target.x);
    CHECK(box.target.y == room.target.y);
    CHECK(box.zoom == room.zoom);
  }
}

TEST_CASE("O6 the fitted pair touches the view edges within the visibility tolerance") {
  const auto box = floor_box({0, 1});
  const Vec2 view{1664, 964};
  auto camera = fit_box(box, view);
  check_world(camera.target, {768, 604});
  check_pose(camera.zoom, 0.5f);
  CHECK(box_visible(box, camera, view));
  camera.zoom = 0.50025f;
  CHECK(box_visible(box, camera, view));
  camera.zoom = 0.5004f;
  CHECK_FALSE(box_visible(box, camera, view));
  camera.zoom = 0.51f;
  CHECK_FALSE(box_visible(box, camera, view));
}

TEST_CASE("O7 panning clamps each coordinate to the floor bounds") {
  check_world(keep_in(floor_box({0}), {-2000, 5000}), {-896, 928});
}

TEST_CASE("O8 camera glide eases position and zoom and clamps time at both ends") {
  const FloorCamera from{{0, 0}, 1}, to{{100, 40}, 0.5f};
  const auto before = glide(from, to, -5);
  CHECK(before.target.x == from.target.x);
  CHECK(before.target.y == from.target.y);
  CHECK(before.zoom == from.zoom);
  auto next = glide(from, to, 175);
  check_world(next.target, {15.625f, 6.25f});
  check_pose(next.zoom, 0.921875f);
  next = glide(from, to, 350);
  check_world(next.target, {50, 20});
  check_pose(next.zoom, 0.75f);
  for (const auto ms : {700, 9999}) {
    const auto end = glide(from, to, ms);
    CHECK(end.target.x == to.target.x);
    CHECK(end.target.y == to.target.y);
    CHECK(end.zoom == to.zoom);
  }
}

TEST_CASE("G1 repeated lead IDs are qualified by the hit office in either input order") {
  const auto desks = layout_desks(with_lead());
  REQUIRE(desks.size() == 1);
  std::vector<RoomDesks> rooms{{7, 0, desks}, {9, 1, desks}};
  for (int pass = 0; pass < 2; ++pass) {
    const auto center = desks.front().centre;
    CHECK((floor_hit(rooms, center) == FloorHit{7, "lead"}));
    CHECK((floor_hit(rooms, {center.x + 1280, center.y + 640}) == FloorHit{9, "lead"}));
    std::ranges::reverse(rooms);
  }
}

TEST_CASE("G2 empty tile hits select an office while points outside the rooms miss") {
  const auto desks = layout_desks(with_lead());
  const std::vector<RoomDesks> rooms{{7, 0, desks}, {9, 1, desks}};
  CHECK((floor_hit(rooms, tile_to_world(20, 0)) == FloorHit{9, ""}));
  CHECK_FALSE(floor_hit(rooms, tile_to_world(17, 5)).has_value());
  CHECK_FALSE(floor_hit(rooms, tile_to_world(-3, -3)).has_value());
}

TEST_CASE("G3 the next room's wall makes the same gap point selectable") {
  const auto desks = layout_desks(with_lead());
  std::vector<RoomDesks> rooms{{7, 0, desks}};
  const auto point = tile_to_world(18, 5);
  CHECK_FALSE(floor_hit(rooms, point).has_value());
  rooms.push_back({9, 1, desks});
  CHECK((floor_hit(rooms, point) == FloorHit{9, ""}));
}

TEST_CASE("G4 one office preserves desk hits over the whole floor") {
  auto run = with_lead();
  run.agents.push_back(AgentState{.id = "worker"});
  const auto desks = layout_desks(run);
  REQUIRE(desks.size() == 2);
  const std::vector<RoomDesks> rooms{{7, 0, desks}};
  for (int y = -200; y <= 928; y += 32) {
    for (int x = -896; x <= 1152; x += 32) {
      CAPTURE(x);
      CAPTURE(y);
      const Vec2 point{static_cast<float>(x), static_cast<float>(y)};
      const auto hit = floor_hit(rooms, point);
      const auto actual = hit && !hit->agent.empty() ? std::optional(hit->agent) : std::nullopt;
      CHECK(actual == desk_at(desks, point));
    }
  }
}

TEST_CASE("G5 multiple rooms hide desk labels below zoom 0.45") {
  CHECK(show_labels(1, 0.1f));
  CHECK_FALSE(show_labels(2, 0.44f));
  CHECK(show_labels(2, 0.45f));
}

TEST_CASE("O9 warp-in starts dark with full cyan tint and clamps negative time") {
  for (const auto ms : {-50, 0}) {
    CAPTURE(ms);
    const auto pose = warp_in(ms);
    check_pose(pose.field, 0);
    check_pose(pose.column, 0);
    check_pose(pose.room, 0);
    check_pose(pose.tint, 1);
    check_pose(pose.flash, 0);
    CHECK_FALSE(pose.done);
  }
}

TEST_CASE("O10 warp-in follows each channel's keyframes and finishes at 2600 ms") {
  CHECK(kWarpInMs == 2600);
  check_keys(warp_in, &WarpPose::field, {{200, .5f}, {400, 1}, {2200, 1}, {2400, .5f}, {2600, 0}});
  check_keys(warp_in, &WarpPose::column,
             {{400, 0}, {600, .5f}, {800, 1}, {1800, 1}, {1950, .75f}, {2400, 0}, {2600, 0}});
  check_keys(warp_in, &WarpPose::room, {{800, 0}, {1400, .5f}, {2000, 1}, {2600, 1}, {2700, 1}});
  check_keys(warp_in, &WarpPose::tint, {{1400, 1}, {1600, 1}, {1950, .5f}, {2300, 0}, {2600, 0}});
  check_keys(warp_in, &WarpPose::flash, {{2100, 0}, {2175, .5f}, {2250, 1}, {2600, 0}});
  CHECK_FALSE(warp_in(2599).done);
  CHECK(warp_in(2600).done);
  CHECK(warp_in(2700).done);
}

TEST_CASE("O11 warp-out follows each channel's keyframes and finishes at 900 ms") {
  CHECK(kWarpOutMs == 900);
  check_keys(warp_out, &WarpPose::field, {{-1, 0}, {0, 0}, {75, .5f}, {150, 1}, {600, 1}, {900, 0}});
  check_keys(warp_out, &WarpPose::column, {{0, 0}, {250, 1}, {500, 1}, {900, 0}});
  check_keys(warp_out, &WarpPose::room, {{0, 1}, {150, 1}, {425, .5f}, {700, 0}, {900, 0}});
  check_keys(warp_out, &WarpPose::tint, {{0, 0}, {300, 1}, {425, 1}, {900, 1}});
  check_keys(warp_out, &WarpPose::flash, {{0, 0}, {100, 1}, {300, 0}, {900, 0}});
  CHECK_FALSE(warp_out(0).done);
  CHECK_FALSE(warp_out(899).done);
  CHECK(warp_out(900).done);
  CHECK(warp_out(901).done);
}

TEST_CASE("O12 same basenames in distinct folders get parent names") {
  CHECK((office_names({"C:/p/app", "D:\\q\\App\\", "C:/p/web"}) ==
         std::vector<std::string>{"app (p)", "App (q)", "web"}));
}

TEST_CASE("O13 equivalent folders and empty names get numeric suffixes") {
  CHECK((office_names({"C:/p/app", "c:\\P\\app"}) == std::vector<std::string>{"app", "app 2"}));
  CHECK((office_names({"C:/", "", ""}) == std::vector<std::string>{"C:", "No project", "No project 2"}));
}

TEST_CASE("O14 office signs show the highest-priority live state and actionable request count") {
  auto run = with_lead();
  constexpr std::int64_t now = 1000;
  auto check = [&](bool busy, const char* text, SignTone tone, int requests = 0) {
    CAPTURE(text);
    const auto sign = office_sign(run, busy, now);
    CHECK(sign.status == text);
    CHECK(sign.tone == tone);
    CHECK(sign.requests == requests);
  };

  run.live = true;
  run.status = RunStatus::planning;
  run.prompts = {{.id = "expired", .deadline_ms = now}};
  check(true, "Planning", SignTone::working);
  run.prompts.push_back(UserPrompt{.id = "first", .deadline_ms = now + 1});
  check(true, "Waiting for you", SignTone::waiting, 1);
  run.prompts.push_back(UserPrompt{.id = "second"});
  check(true, "2 requests wait for you", SignTone::waiting, 2);
  check(false, "Ready", SignTone::quiet);

  run.prompts.clear();
  run.status = RunStatus::idle;
  check(true, "Planning", SignTone::working);
  run.status = RunStatus::summarizing;
  check(true, "Summarizing", SignTone::working);
  run.status = RunStatus::running;
  check(true, "Running", SignTone::working);
  run.agents.push_back(AgentState{.id = "ready", .status = TaskStatus::done});
  run.agents.push_back(AgentState{.id = "busy", .status = TaskStatus::running});
  check(true, "Running, 1 of 2 done", SignTone::working);
  run.status = RunStatus::done;
  check(false, "Done", SignTone::done);
  run.status = RunStatus::failed;
  check(false, "Failed", SignTone::failed);
  run.status = RunStatus::cancelled;
  check(false, "Cancelled", SignTone::quiet);
}

TEST_CASE("O15 demo folders fill in order and have fixed opening times") {
  CHECK(demo_folder({}) == "C:/Demo/aurora");
  CHECK(demo_folder({"C:/Demo/aurora", "C:/Demo/meadow"}) == "C:/Demo/harbor");
  CHECK(demo_folder({"C:/Demo/aurora", "C:/Demo/harbor", "C:/Demo/meadow", "C:/Demo/orchard"}) ==
        "C:/Demo/orchard");
  CHECK(demo_open_ms(-1) == 0);
  CHECK(demo_open_ms(0) == 0);
  CHECK(demo_open_ms(1) == 1000);
  CHECK(demo_open_ms(2) == 4000);
  CHECK(demo_open_ms(3) == 7000);
}
