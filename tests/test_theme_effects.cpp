// The switch between two themes and the floating particles, without a window.
// Spec: docs/design/themes.md, section 7.5, check C11.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <app/theme_effects.h>
#include <app/theme_model.h>

using namespace nexus::app;

namespace {

struct Cell {
  int column, row;
};

std::vector<Cell> all_cells() {
  std::vector<Cell> cells;
  for (int row = 0; row < kRevealRows; ++row) {
    for (int column = 0; column < kRevealColumns; ++column) cells.push_back({column, row});
  }
  return cells;
}

// When a cell begins to fade: the last millisecond at which it is still whole.
int fade_start(ThemeId to, Cell cell) {
  int start = 0;
  for (int ms = 0; ms <= kRevealMs; ++ms) {
    if (reveal_cell(to, cell.column, cell.row, ms).alpha >= 1) start = ms;
  }
  return start;
}

// The first millisecond at which nothing is left of it.
int fade_end(ThemeId to, Cell cell) {
  int ms = 0;
  while (ms < kRevealMs && reveal_cell(to, cell.column, cell.row, ms).alpha > 0) ++ms;
  return ms;
}

bool same(const RevealCell& a, const RevealCell& b) {
  return a.alpha == b.alpha && a.dx == b.dx && a.dy == b.dy && a.turn == b.turn;
}

bool same(const Mote& a, const Mote& b) {
  return a.column == b.column && a.row == b.row && a.height == b.height && a.scale == b.scale &&
         a.alpha == b.alpha && a.age_ms == b.age_ms;
}

constexpr std::int64_t kLongAgo = 0, kToday = 1'800'000'000'125;  // real Unix times arrive here

std::int64_t life(ThemeId theme) { return theme == ThemeId::nerazim ? 9000 : 3000; }

}  // namespace

TEST_CASE("C11 the numbers of the design") {
  CHECK(kRevealMs == 900);
  CHECK(kRevealColumns == 24);
  CHECK(kRevealRows == 14);
  CHECK(kMotes == 24);
}

// ---- The switch ---------------------------------------------------------------------------

TEST_CASE("C11 a cell of the old picture is whole at first and gone at the end") {
  for (const ThemeId to : kThemes) {
    const std::string name(theme_key(to));
    CAPTURE(name);
    for (const Cell cell : all_cells()) {
      CAPTURE(cell.column);
      CAPTURE(cell.row);
      for (const std::int64_t ms : {-100000, -1, 0}) {
        CHECK(same(reveal_cell(to, cell.column, cell.row, ms), RevealCell{1, 0, 0, 0}));
      }
      for (const std::int64_t ms : {900, 901, 100000}) {
        const RevealCell gone = reveal_cell(to, cell.column, cell.row, ms);
        CHECK(gone.alpha == 0);
        CHECK(std::isfinite(gone.dx));
        CHECK(std::isfinite(gone.dy));
        CHECK(std::isfinite(gone.turn));
      }
    }
  }
}

TEST_CASE("C11 the old picture only ever fades, and is half gone in the middle") {
  for (const ThemeId to : kThemes) {
    const std::string name(theme_key(to));
    CAPTURE(name);
    int whole = 0, gone = 0;
    bool in_range = true, never_rises = true, repeatable = true;
    for (const Cell cell : all_cells()) {
      float before = 1;
      for (int ms = 0; ms <= kRevealMs; ms += 5) {
        const RevealCell now = reveal_cell(to, cell.column, cell.row, ms);
        in_range = in_range && now.alpha >= 0 && now.alpha <= 1;
        never_rises = never_rises && now.alpha <= before;
        before = now.alpha;
      }
      const RevealCell middle = reveal_cell(to, cell.column, cell.row, 450);
      repeatable = repeatable && same(middle, reveal_cell(to, cell.column, cell.row, 450));
      if (middle.alpha == 1) ++whole;
      if (middle.alpha == 0) ++gone;
    }
    CHECK(in_range);
    CHECK(never_rises);
    CHECK(repeatable);
    // Cells have delays of their own, so at 450 ms some have not begun and some have ended.
    CHECK(whole > 0);
    CHECK(gone > 0);
  }
}

TEST_CASE("C11 each cell fades over 300 ms, after a delay of at most 600 ms") {
  for (const ThemeId to : kThemes) {
    const std::string name(theme_key(to));
    CAPTURE(name);
    for (const Cell cell : all_cells()) {
      CAPTURE(cell.column);
      CAPTURE(cell.row);
      const int start = fade_start(to, cell), end = fade_end(to, cell);
      CHECK(start <= 601);
      // An eased fade is still 1 or already 0 for some milliseconds after rounding.
      CHECK(end - start >= 280);
      CHECK(end - start <= 302);
    }
  }
}

TEST_CASE("C11 to nexus: from left to right, without movement") {
  bool still = true;
  for (const Cell cell : all_cells()) {
    for (int ms = 0; ms <= kRevealMs; ms += 10) {
      const RevealCell now = reveal_cell(ThemeId::nexus, cell.column, cell.row, ms);
      still = still && now.dx == 0 && now.dy == 0 && now.turn == 0;
    }
  }
  CHECK(still);
  for (int row = 0; row < kRevealRows; ++row) {
    CAPTURE(row);
    for (int column = 1; column < kRevealColumns; ++column) {
      CAPTURE(column);
      CHECK(fade_start(ThemeId::nexus, {column, row}) >
            fade_start(ThemeId::nexus, {column - 1, row}));
    }
  }
}

TEST_CASE("C11 to nerazim: up in smoke, the bottom first") {
  bool in_range = true, rises = true;
  for (const Cell cell : all_cells()) {
    for (int ms = 0; ms <= kRevealMs; ms += 10) {
      const RevealCell now = reveal_cell(ThemeId::nerazim, cell.column, cell.row, ms);
      in_range = in_range && now.dy <= 0 && now.dy >= -26.001f && std::abs(now.dx) <= 10.001f;
    }
    const RevealCell late =
        reveal_cell(ThemeId::nerazim, cell.column, cell.row, fade_end(ThemeId::nerazim, cell) - 1);
    rises = rises && late.dy < 0;
  }
  CHECK(in_range);
  CHECK(rises);

  // The hash moves single cells, so whole rows are compared.
  const auto row_start = [](int row) {
    int sum = 0;
    for (int column = 0; column < kRevealColumns; ++column) {
      sum += fade_start(ThemeId::nerazim, {column, row});
    }
    return sum / kRevealColumns;
  };
  CHECK(row_start(kRevealRows - 1) < row_start(kRevealRows / 2));
  CHECK(row_start(kRevealRows / 2) < row_start(0));
}

TEST_CASE("C11 to taldarim: shards that fall faster and faster, from the centre outwards") {
  bool in_range = true, falls = true, faster = true, turns = false;
  for (const Cell cell : all_cells()) {
    const auto at = [cell](int ms) {
      return reveal_cell(ThemeId::taldarim, cell.column, cell.row, ms);
    };
    for (int ms = 0; ms <= kRevealMs; ms += 10) {
      const RevealCell now = at(ms);
      in_range = in_range && now.dy >= 0 && now.dy <= 70.001f && std::abs(now.turn) <= 35.001f;
    }
    const int end = fade_end(ThemeId::taldarim, cell) - 1, start = end - 290;
    const float first = at(start + 145).dy - at(start).dy, second = at(end).dy - at(start + 145).dy;
    falls = falls && at(end).dy > 0;
    faster = faster && second > first;
    turns = turns || at(end).turn != 0;
  }
  CHECK(in_range);
  CHECK(falls);
  CHECK(faster);
  CHECK(turns);

  // The centre lies between columns 11 and 12 and rows 6 and 7.
  const auto start = [](int column, int row) {
    return fade_start(ThemeId::taldarim, {column, row});
  };
  for (int column = 13; column < kRevealColumns; ++column) {
    CAPTURE(column);
    CHECK(start(column, 7) >= start(column - 1, 7));
    CHECK(start(kRevealColumns - 1 - column, 7) >= start(kRevealColumns - column, 7));
  }
  for (const Cell corner : {Cell{0, 0}, Cell{23, 0}, Cell{0, 13}, Cell{23, 13}}) {
    CAPTURE(corner.column);
    CAPTURE(corner.row);
    CHECK(start(corner.column, corner.row) > start(12, 7));
  }
}

// ---- Particles ----------------------------------------------------------------------------

TEST_CASE("C11 the default theme has no particles") {
  for (int slot = 0; slot < 4; ++slot) {
    CHECK(ambient_motes(ThemeId::nexus, slot, 0).empty());
    CHECK(ambient_motes(ThemeId::nexus, slot, kToday).empty());
  }
}

TEST_CASE("C11 the new themes have 24 per office, the same for the same input") {
  for (const ThemeId theme : {ThemeId::nerazim, ThemeId::taldarim}) {
    const std::string name(theme_key(theme));
    CAPTURE(name);
    for (int slot = 0; slot < 4; ++slot) {
      CAPTURE(slot);
      for (const std::int64_t now : {kLongAgo, std::int64_t{4321}, kToday}) {
        CAPTURE(now);
        const std::vector<Mote> one = ambient_motes(theme, slot, now);
        const std::vector<Mote> other = ambient_motes(theme, slot + 1, now + 777);
        const std::vector<Mote> two = ambient_motes(theme, slot, now);
        REQUIRE(one.size() == 24);
        CHECK(other.size() == 24);
        REQUIRE(two.size() == 24);
        for (std::size_t i = 0; i < one.size(); ++i) {
          CAPTURE(i);
          CHECK(same(one[i], two[i]));
        }
      }
    }
  }
}

TEST_CASE("C11 particles stay in the room and in their limits") {
  for (const ThemeId theme : {ThemeId::nerazim, ThemeId::taldarim}) {
    const std::string name(theme_key(theme));
    CAPTURE(name);
    const float highest = theme == ThemeId::nerazim ? 20.001f : 160.001f;
    for (const std::int64_t start : {kLongAgo, kToday}) {
      CAPTURE(start);
      bool place = true, height = true, scale = true, alpha = true, age = true;
      float brightest = 0;
      for (int slot = 0; slot < 4; ++slot) {
        for (std::int64_t now = start; now < start + 2 * life(theme); now += 37) {
          for (const Mote& mote : ambient_motes(theme, slot, now)) {
            place = place && mote.column >= 0 && mote.column <= 16 && mote.row >= 0 &&
                    mote.row <= 12;
            height = height && mote.height >= 0 && mote.height <= highest;
            scale = scale && mote.scale >= 0.599f && mote.scale <= 1.401f;
            alpha = alpha && mote.alpha >= 0 && mote.alpha <= 1;
            age = age && mote.age_ms >= 0 && mote.age_ms <= life(theme);
            brightest = std::max(brightest, mote.alpha);
          }
        }
      }
      CHECK(place);
      CHECK(height);
      CHECK(scale);
      CHECK(alpha);
      CHECK(age);
      CHECK(brightest > 0.1f);  // they can be seen at all
    }
  }
}

TEST_CASE("C11 a particle is invisible at its birth and at its death") {
  for (const ThemeId theme : {ThemeId::nerazim, ThemeId::taldarim}) {
    const std::string name(theme_key(theme));
    CAPTURE(name);
    int births = 0, deaths = 0;
    float at_birth = 0, at_death = 0;
    for (std::int64_t now = kToday; now < kToday + life(theme); ++now) {
      for (const Mote& mote : ambient_motes(theme, 0, now)) {
        if (mote.age_ms <= 1) {
          ++births;
          at_birth = std::max(at_birth, mote.alpha);
        }
        if (mote.age_ms >= life(theme) - 1) {
          ++deaths;
          at_death = std::max(at_death, mote.alpha);
        }
      }
    }
    // Each of the 24 is born once and dies once within any stretch of one life.
    CHECK(births >= 24);
    CHECK(deaths >= 24);
    CHECK(at_birth <= 0.05f);
    CHECK(at_death <= 0.05f);
  }
}

TEST_CASE("C11 smoke drifts slowly, embers rise") {
  constexpr std::int64_t kStep = 100;
  for (const ThemeId theme : {ThemeId::nerazim, ThemeId::taldarim}) {
    const std::string name(theme_key(theme));
    CAPTURE(name);
    int pairs = 0, lifted = 0;
    float farthest = 0;
    bool sinks = false;
    for (std::int64_t now = kToday; now < kToday + life(theme); now += kStep) {
      const std::vector<Mote> one = ambient_motes(theme, 0, now);
      const std::vector<Mote> two = ambient_motes(theme, 0, now + kStep);
      REQUIRE(one.size() == two.size());
      for (std::size_t i = 0; i < one.size(); ++i) {
        if (two[i].age_ms != one[i].age_ms + kStep) continue;  // another life has begun
        ++pairs;
        farthest = std::max(farthest,
                            std::hypot(two[i].column - one[i].column, two[i].row - one[i].row));
        if (two[i].height > one[i].height) ++lifted;
        sinks = sinks || two[i].height < one[i].height;
      }
    }
    REQUIRE(pairs > 100);
    if (theme == ThemeId::nerazim) {
      CHECK(farthest <= 0.0401f);  // 0.4 tiles per second
    } else {
      CHECK_FALSE(sinks);
      CHECK(lifted == pairs);
    }
  }
}
