// Geometry of the floor and the choice of sprites. Spec: docs/design/nexus.md, section 6
// "floor_model", checks A5 to A10; docs/design/art.md, section 5.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <app/floor_model.h>

using namespace nexus::app;
using nexus::AgentState;
using nexus::RunState;
using nexus::TaskStatus;

namespace {

bool close_to(float value, double expected, double tolerance = 0.001) {
  return std::abs(static_cast<double>(value) - expected) <= tolerance;
}

RunState run_with(int agents) {
  RunState run;
  for (int i = 0; i < agents; ++i) {
    AgentState agent;
    agent.id = i == 0 ? "lead" : "t" + std::to_string(i);
    agent.role = i == 0 ? "lead" : "general";
    run.agents.push_back(agent);
  }
  return run;
}

// Section 6, "Desks, by index in RunState::agents".
const std::vector<std::pair<int, int>> kSlots = {
    {7, 9}, {4, 5},  {11, 5}, {4, 8},  {11, 8}, {4, 2},  {11, 2}, {4, 11}, {11, 11},
    {1, 5}, {14, 5}, {1, 8},  {14, 8}, {1, 2},  {14, 2}, {1, 11}, {14, 11}};

Desk desk(const std::string& agent, int c, int r) {
  // tile_to_world(c + 0.5, r), written out.
  return {agent, c, r, {(c + 0.5f - r) * 64.0f, (c + 0.5f + r) * 32.0f}};
}

AgentState agent_with(const std::string& role, TaskStatus status) {
  AgentState agent;
  agent.id = "t1";
  agent.role = role;
  agent.status = status;
  return agent;
}

}  // namespace

TEST_CASE("A5: tiles to world and back") {
  CHECK(close_to(tile_to_world(1, 0).x, 64));
  CHECK(close_to(tile_to_world(1, 0).y, 32));
  CHECK(close_to(tile_to_world(0, 1).x, -64));
  CHECK(close_to(tile_to_world(0, 1).y, 32));
  CHECK(close_to(tile_to_world(7.5f, 9).x, -96));
  CHECK(close_to(tile_to_world(7.5f, 9).y, 528));

  CHECK(close_to(world_to_tile({64, 32}).x, 1));
  CHECK(close_to(world_to_tile({64, 32}).y, 0));
  CHECK(close_to(world_to_tile({-64, 32}).x, 0));
  CHECK(close_to(world_to_tile({-64, 32}).y, 1));
  for (float c : {-2.25f, 0.0f, 3.5f, 16.0f}) {
    for (float r : {-1.0f, 0.75f, 12.0f}) {
      CAPTURE(c);
      CAPTURE(r);
      const Vec2 back = world_to_tile(tile_to_world(c, r));
      CHECK(close_to(back.x, c));
      CHECK(close_to(back.y, r));
    }
  }
}

TEST_CASE("A6: world to screen and back") {
  // (world - target) * zoom + view / 2
  const FloorCamera camera{{100, 50}, 2};
  const Vec2 view{1000, 700};
  const Vec2 screen = world_to_screen(camera, view, {110, 60});
  CHECK(close_to(screen.x, 520));
  CHECK(close_to(screen.y, 370));
  const Vec2 world = screen_to_world(camera, view, {520, 370});
  CHECK(close_to(world.x, 110));
  CHECK(close_to(world.y, 60));
}

TEST_CASE("A6, A7a: zooming keeps the point under the pointer") {
  const Vec2 view{1000, 700};
  const Vec2 pointer{200, 600};
  struct Case {
    float zoom, factor, expected;
  };
  const std::vector<Case> cases = {
      {1, 1.25f, 1.25f},     // in
      {1, 0.8f, 0.8f},       // out
      {1, 100, 3},           // past the upper limit
      {1, 0.0001f, 0.25f},   // past the lower limit
      {3, 1.25f, 3},         // already at the upper limit
      {0.25f, 0.8f, 0.25f},  // already at the lower limit
      // A7a: below the lower limit after a fit into a small view.
      {0.15f, 0.5f, 0.15f},
      {0.15f, 1.2f, 0.18f},
      {0.15f, 100, 3},
  };
  for (const Case& c : cases) {
    CAPTURE(c.zoom);
    CAPTURE(c.factor);
    const FloorCamera before{{100, 50}, c.zoom};
    // The world point under the pointer, worked out by hand from the formula of section 6.
    const double world_x = 100 + (200 - 500) / static_cast<double>(c.zoom);
    const double world_y = 50 + (600 - 350) / static_cast<double>(c.zoom);
    const FloorCamera after = zoom_at(before, view, pointer, c.factor);
    CHECK(close_to(after.zoom, c.expected, 0.0001));
    const double x = (world_x - after.target.x) * after.zoom + 500;
    const double y = (world_y - after.target.y) * after.zoom + 350;
    CHECK(std::abs(x - 200) < 0.1);
    CHECK(std::abs(y - 600) < 0.1);
  }
}

TEST_CASE("A7, A7a: the whole room fits and is centred") {
  for (const Vec2 view : {Vec2{1000, 700}, Vec2{3840, 2160}, Vec2{300, 200}}) {
    CAPTURE(view.x);
    const FloorCamera camera = fit_room(view);
    CHECK(camera.zoom >= 0.01);
    CHECK(camera.zoom <= 1);
    if (view.x == 300) CHECK(camera.zoom < 0.25);
    // World x -896 to 1152 and y -200 to 928, so its centre is (128, 364).
    const double left = (-896.0 - camera.target.x) * camera.zoom + view.x / 2;
    const double right = (1152.0 - camera.target.x) * camera.zoom + view.x / 2;
    const double top = (-200.0 - camera.target.y) * camera.zoom + view.y / 2;
    const double bottom = (928.0 - camera.target.y) * camera.zoom + view.y / 2;
    CHECK(left >= -0.1);
    CHECK(right <= view.x + 0.1);
    CHECK(top >= -0.1);
    CHECK(bottom <= view.y + 0.1);
    CHECK(close_to(camera.target.x, 128, 0.5));
    CHECK(close_to(camera.target.y, 364, 0.5));
  }
}

TEST_CASE("A7a: a view of almost nothing still has a zoom of 0.01") {
  CHECK(close_to(fit_room({4, 3}).zoom, 0.01, 0.0001));
  CHECK(close_to(fit_room({0, 0}).zoom, 0.01, 0.0001));
}

TEST_CASE("A8: desks stand in the slots of the table") {
  for (int agents : {1, 9, 20}) {
    CAPTURE(agents);
    const RunState run = run_with(agents);
    const std::vector<Desk> desks = layout_desks(run);
    REQUIRE(desks.size() == static_cast<std::size_t>(std::min(agents, 17)));
    for (std::size_t i = 0; i < desks.size(); ++i) {
      CAPTURE(i);
      CHECK(desks[i].agent == run.agents[i].id);
      CHECK(desks[i].c == kSlots[i].first);
      CHECK(desks[i].r == kSlots[i].second);
      const Desk expected = desk("", kSlots[i].first, kSlots[i].second);
      CHECK(close_to(desks[i].centre.x, expected.centre.x));
      CHECK(close_to(desks[i].centre.y, expected.centre.y));
    }
  }
}

TEST_CASE("A8: adding an agent moves nobody") {
  for (int agents = 1; agents < 20; ++agents) {
    CAPTURE(agents);
    const std::vector<Desk> before = layout_desks(run_with(agents));
    const std::vector<Desk> after = layout_desks(run_with(agents + 1));
    REQUIRE(before.size() == static_cast<std::size_t>(std::min(agents, 17)));
    REQUIRE(after.size() >= before.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
      CHECK(after[i].agent == before[i].agent);
      CHECK(after[i].c == before[i].c);
      CHECK(after[i].r == before[i].r);
    }
  }
}

TEST_CASE("A8: no desk touches another or the core, corners included") {
  // A block of tiles: first and last column, first and last row.
  struct Block {
    int c0, c1, r0, r1;
  };
  std::vector<Block> blocks = {{7, 9, 5, 7}};  // the core
  const std::vector<Desk> desks = layout_desks(run_with(20));
  REQUIRE(desks.size() == 17);
  for (const Desk& d : desks) {
    blocks.push_back({d.c, d.c + 1, d.r, d.r});
    CHECK(d.c >= 0);
    CHECK(d.c + 1 < kCols);
    CHECK(d.r >= 0);
    CHECK(d.r < kRows);
  }
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    for (std::size_t j = i + 1; j < blocks.size(); ++j) {
      CAPTURE(i);
      CAPTURE(j);
      const Block& a = blocks[i];
      const Block& b = blocks[j];
      const bool touch = a.c0 <= b.c1 + 1 && b.c0 <= a.c1 + 1 && a.r0 <= b.r1 + 1 &&
                         b.r0 <= a.r1 + 1;
      CHECK_FALSE(touch);
    }
  }
}

TEST_CASE("A9: the desk under a point") {
  const std::vector<Desk> desks = {desk("t1", 4, 5), desk("t2", 11, 5), desk("t3", 4, 8)};

  SUBCASE("on a centre") {
    CHECK(desk_at(desks, desks[0].centre) == std::optional<std::string>("t1"));
    CHECK(desk_at(desks, desks[1].centre) == std::optional<std::string>("t2"));
    CHECK(desk_at(desks, desks[2].centre) == std::optional<std::string>("t3"));
  }
  SUBCASE("the box reaches from (-112, -166) to (112, 40) round the centre") {
    const std::vector<Desk> one = {desk("t2", 11, 5)};
    const Vec2 d = one[0].centre;
    const std::optional<std::string> hit = "t2";
    CHECK(desk_at(one, {d.x - 111, d.y - 165}) == hit);
    CHECK(desk_at(one, {d.x + 111, d.y + 39}) == hit);
    CHECK_FALSE(desk_at(one, {d.x - 113, d.y}).has_value());
    CHECK_FALSE(desk_at(one, {d.x + 113, d.y}).has_value());
    CHECK_FALSE(desk_at(one, {d.x, d.y - 167}).has_value());
    CHECK_FALSE(desk_at(one, {d.x, d.y + 41}).has_value());
  }
  SUBCASE("on an overlap the front desk wins, whatever the order of the list") {
    // t1 has its centre at (-32, 304), t3 at (-224, 400); both boxes hold (-130, 300).
    const Vec2 both{-130, 300};
    CHECK(desk_at(desks, both) == std::optional<std::string>("t3"));
    CHECK(desk_at({desks[2], desks[1], desks[0]}, both) == std::optional<std::string>("t3"));
  }
  SUBCASE("with equal c + r the greatest c wins") {
    // Centres (-32, 304) and (96, 304); both boxes hold (30, 300).
    const Desk left = desk("left", 4, 5);
    const Desk right = desk("right", 5, 4);
    CHECK(desk_at({left, right}, {30, 300}) == std::optional<std::string>("right"));
    CHECK(desk_at({right, left}, {30, 300}) == std::optional<std::string>("right"));
  }
  SUBCASE("on an empty tile there is none") {
    REQUIRE(desk_at(desks, desks[0].centre).has_value());
    CHECK_FALSE(desk_at(desks, {0, 0}).has_value());
    CHECK_FALSE(desk_at({}, {-32, 304}).has_value());
  }
}

TEST_CASE("A10: the sprite of an agent, first rule that fits") {
  const std::int64_t now = 1'000'000;

  SUBCASE("failed wins over a recent talk and an active turn") {
    AgentState agent = agent_with("general", TaskStatus::failed);
    CHECK(agent_sprite(agent, now) == "agent_implementer_error");
    agent.last_talk_ms = now - 100;
    agent.turn_active = true;
    CHECK(agent_sprite(agent, now) == "agent_implementer_error");
  }
  SUBCASE("a talk less than 2,500 ms ago wins over work and done") {
    AgentState agent = agent_with("designer", TaskStatus::running);
    agent.turn_active = true;
    agent.last_talk_ms = now - 2499;
    CHECK(agent_sprite(agent, now) == "agent_designer_talk");
    agent.last_talk_ms = now - 2500;
    CHECK(agent_sprite(agent, now) == "agent_designer_work");
    AgentState done = agent_with("designer", TaskStatus::done);
    done.last_talk_ms = now;
    CHECK(agent_sprite(done, now) == "agent_designer_talk");
  }
  SUBCASE("last_talk_ms 0 means never, also when the clock starts at 0") {
    const AgentState agent = agent_with("general", TaskStatus::pending);
    CHECK(agent_sprite(agent, 100) == "agent_implementer_idle");
  }
  SUBCASE("an active turn wins over done: a finished agent that answers a question") {
    AgentState agent = agent_with("reviewer", TaskStatus::done);
    agent.turn_active = true;
    CHECK(agent_sprite(agent, now) == "agent_reviewer_work");
  }
  SUBCASE("done, and idle for the rest") {
    CHECK(agent_sprite(agent_with("test-writer", TaskStatus::done), now) == "agent_tester_done");
    for (TaskStatus status : {TaskStatus::pending, TaskStatus::running, TaskStatus::waiting,
                              TaskStatus::cancelled, TaskStatus::skipped}) {
      CAPTURE(static_cast<int>(status));
      CHECK(agent_sprite(agent_with("test-writer", status), now) == "agent_tester_idle");
    }
  }
  SUBCASE("the remaining archetypes") {
    CHECK(agent_sprite(agent_with("lead", TaskStatus::pending), now) == "agent_lead_idle");
    CHECK(agent_sprite(agent_with("blender-designer", TaskStatus::pending), now) ==
          "agent_artist_idle");
    CHECK(agent_sprite(agent_with("backend-implementer", TaskStatus::pending), now) ==
          "agent_implementer_idle");
  }
}

TEST_CASE("A10a: the animation of a finished agent starts when it stops talking") {
  AgentState agent = agent_with("general", TaskStatus::done);
  agent.id = "t1";
  agent.status_since_ms = 40'000;

  SUBCASE("the talk ends after the change of status") {
    agent.last_talk_ms = 40'000;
    CHECK(sprite_elapsed(agent, 42'500) == 0);
    CHECK(sprite_elapsed(agent, 43'250) == 750);
  }
  SUBCASE("the talk ended before it") {
    agent.last_talk_ms = 30'000;
    CHECK(sprite_elapsed(agent, 40'750) == 750);
  }
  SUBCASE("while it talks, the time is that of every other state") {
    AgentState running = agent;
    running.status = TaskStatus::running;
    const std::int64_t offset = sprite_elapsed(running, 41'000) - 41'000;
    agent.last_talk_ms = 40'000;
    CHECK(sprite_elapsed(agent, 41'000) == 41'000 + offset);
  }
}

TEST_CASE("A10: the animation time of an agent") {
  SUBCASE("done counts from the change of status, without an offset") {
    for (const char* id : {"lead", "t1", "t2", "review"}) {
      CAPTURE(id);
      AgentState agent = agent_with("general", TaskStatus::done);
      agent.id = id;
      agent.status_since_ms = 40'000;
      CHECK(sprite_elapsed(agent, 40'000) == 0);
      CHECK(sprite_elapsed(agent, 40'750) == 750);
    }
  }
  SUBCASE("other states count from 0 with an offset per agent") {
    std::set<std::int64_t> offsets;
    for (int i = 1; i <= 8; ++i) {
      AgentState agent = agent_with("general", TaskStatus::running);
      agent.id = "t" + std::to_string(i);
      agent.status_since_ms = 40'000;
      const std::int64_t offset = sprite_elapsed(agent, 50'000) - 50'000;
      offsets.insert(offset);
      CHECK(sprite_elapsed(agent, 50'750) == 50'750 + offset);
      agent.status_since_ms = 45'000;
      CHECK(sprite_elapsed(agent, 50'000) == 50'000 + offset);
    }
    CHECK(offsets.size() > 1);
  }
}

// ---- departure pose and bubble hit testing (docs/design/nexus-live-workspace.md, floor) ----

TEST_CASE("Floor done departure: 800 ms strip, linear rise/fade, hidden at 1500 ms") {
  AgentState agent = agent_with("general", TaskStatus::done);
  agent.id = "t1";
  agent.status_since_ms = 10'000;
  agent.last_talk_ms = 0;
  agent.turn_active = false;

  const DeparturePose start = departure_pose(agent, false, 10'800);
  CHECK(start.visible);
  CHECK(close_to(start.rise_px, 0));
  CHECK(close_to(start.opacity, 1));

  const DeparturePose middle = departure_pose(agent, false, 11'150);
  CHECK(middle.visible);
  CHECK(close_to(middle.rise_px, 24));
  CHECK(close_to(middle.opacity, 0.5));

  CHECK_FALSE(departure_pose(agent, false, 11'500).visible);
  CHECK_FALSE(departure_pose(agent, true, 10'000).visible);
  CHECK_FALSE(departure_pose(agent, true, 10'800).visible);

  AgentState running = agent;
  running.status = TaskStatus::running;
  running.status_since_ms = 11'500;
  const DeparturePose back = departure_pose(running, false, 11'501);
  CHECK(back.visible);
  CHECK(close_to(back.rise_px, 0));
  CHECK(close_to(back.opacity, 1));

  AgentState again = running;
  again.status = TaskStatus::done;
  again.status_since_ms = 12'000;
  const DeparturePose fresh = departure_pose(again, false, 12'800);
  CHECK(fresh.visible);
  CHECK(close_to(fresh.rise_px, 0));
  CHECK(close_to(fresh.opacity, 1));
  const DeparturePose fresh_middle = departure_pose(again, false, 13'150);
  CHECK(fresh_middle.visible);
  CHECK(close_to(fresh_middle.rise_px, 24));
  CHECK(close_to(fresh_middle.opacity, 0.5));
  CHECK_FALSE(departure_pose(again, false, 13'500).visible);
}

TEST_CASE("Floor departure: lead and failed/skipped/cancelled agents keep their baseline pose") {
  AgentState lead = agent_with("lead", TaskStatus::done);
  lead.id = "lead";
  lead.status_since_ms = 10'000;
  const DeparturePose lead_pose = departure_pose(lead, false, 20'000);
  CHECK(lead_pose.visible);
  CHECK(close_to(lead_pose.rise_px, 0));
  CHECK(close_to(lead_pose.opacity, 1));

  for (const TaskStatus status :
       {TaskStatus::failed, TaskStatus::skipped, TaskStatus::cancelled}) {
    CAPTURE(static_cast<int>(status));
    AgentState agent = agent_with("general", status);
    agent.status_since_ms = 10'000;
    const DeparturePose pose = departure_pose(agent, false, 20'000);
    CHECK(pose.visible);
    CHECK(close_to(pose.rise_px, 0));
    CHECK(close_to(pose.opacity, 1));
  }
}

TEST_CASE("Bubble hit testing: back to front, inclusive minima, exclusive maxima") {
  const std::vector<BubbleHit> hits = {
      {"A", {0, 0}, {20, 20}},
      {"B", {10, 10}, {30, 30}},
  };
  CHECK(bubble_at(hits, {12, 12}) == std::optional<std::string>("B"));
  CHECK(bubble_at(hits, {5, 5}) == std::optional<std::string>("A"));
  CHECK(bubble_at(hits, {15, 15}) == std::optional<std::string>("B"));
  CHECK(bubble_at(hits, {0, 0}) == std::optional<std::string>("A"));
  CHECK(bubble_at(hits, {10, 10}) == std::optional<std::string>("B"));
  CHECK(bubble_at(hits, {20, 20}) == std::optional<std::string>("B"));
  CHECK(bubble_at(hits, {29.9f, 29.9f}) == std::optional<std::string>("B"));
  CHECK_FALSE(bubble_at(hits, {30, 30}).has_value());
  CHECK_FALSE(bubble_at(hits, {20, 0}).has_value());
  CHECK_FALSE(bubble_at(hits, {-0.1f, 0}).has_value());
  CHECK_FALSE(bubble_at(hits, {30.1f, 15}).has_value());
  CHECK_FALSE(bubble_at({}, {5, 5}).has_value());

  const std::vector<BubbleHit> single = {{"A", {0, 0}, {20, 20}}};
  CHECK_FALSE(bubble_at(single, {20, 20}).has_value());
  CHECK_FALSE(bubble_at(single, {20, 5}).has_value());
  CHECK(bubble_at(single, {19.99f, 19.99f}) == std::optional<std::string>("A"));
}
