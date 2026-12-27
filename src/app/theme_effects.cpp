#include <app/theme_effects.h>

#include <algorithm>
#include <cmath>

namespace nexus::app {
namespace {

float sample(std::uint32_t key) {
  key ^= key >> 16;
  key *= 0x7feb352du;
  key ^= key >> 15;
  key *= 0x846ca68bu;
  key ^= key >> 16;
  return static_cast<float>(key & 65535u) / 65535;
}

}  // namespace

RevealCell reveal_cell(ThemeId to, int column, int row, std::int64_t elapsed_ms) {
  if (elapsed_ms <= 0) return {};
  if (elapsed_ms >= kRevealMs) return {0};
  const float x = static_cast<float>(column) / (kRevealColumns - 1);
  const float y = static_cast<float>(row) / (kRevealRows - 1);
  const float noise = sample(static_cast<unsigned>(row * kRevealColumns + column));
  float delay = 600 * x;
  if (to == ThemeId::nerazim) delay = 490 * (1 - y) + 110 * noise;
  if (to == ThemeId::taldarim) delay = 600 * std::hypot(2 * x - 1, 2 * y - 1) / std::sqrt(2.0f);
  const float t = std::clamp((static_cast<float>(elapsed_ms) - delay) / 300, 0.0f, 1.0f);
  const float alpha = 1 - t * t * (3 - 2 * t);
  if (to == ThemeId::nerazim) return {alpha, (2 * noise - 1) * 10 * t, -26 * t, 0};
  if (to == ThemeId::taldarim) return {alpha, 0, 70 * t * t, (2 * noise - 1) * 35 * t};
  return {alpha};
}

std::vector<Mote> ambient_motes(ThemeId theme, int slot, std::int64_t now_ms) {
  if (theme == ThemeId::nexus) return {};
  const bool smoke = theme == ThemeId::nerazim;
  const int life = smoke ? 9000 : 3000;
  std::vector<Mote> motes;
  motes.reserve(kMotes);
  for (int i = 0; i < kMotes; ++i) {
    const auto key = (static_cast<unsigned>(slot) * kMotes + static_cast<unsigned>(i)) * 7;
    const auto phase = static_cast<std::int64_t>(sample(key) * static_cast<float>(life));
    const auto age = (now_ms % life + phase + life) % life;
    const float t = static_cast<float>(age) / static_cast<float>(life);
    const float drift = smoke ? 3.6f : 0.9f;
    motes.push_back({drift + (16 - 2 * drift) * sample(key + 1) +
                         (2 * sample(key + 2) - 1) * drift * t,
                     12 * sample(key + 3), (smoke ? 20 : 160) * t,
                     0.6f + 0.8f * sample(key + 4), 4 * t * (1 - t), age});
  }
  return motes;
}

}  // namespace nexus::app
