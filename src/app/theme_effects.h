#pragma once
#include <cstdint>
#include <vector>

#include <app/theme_model.h>

namespace nexus::app {

inline constexpr std::int64_t kRevealMs = 900;
inline constexpr int kRevealColumns = 24, kRevealRows = 14, kMotes = 24;
struct RevealCell { float alpha = 1, dx = 0, dy = 0, turn = 0; };
RevealCell reveal_cell(ThemeId to, int column, int row, std::int64_t elapsed_ms);

struct Mote {
  float column = 0, row = 0, height = 0, scale = 1, alpha = 0;
  std::int64_t age_ms = 0;
};
std::vector<Mote> ambient_motes(ThemeId, int slot, std::int64_t now_ms);

}  // namespace nexus::app
