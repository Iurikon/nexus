// Done checks CH1 and CH2 of docs/design/chat-markdown-chrome.md, section 3: the tab colours'
// contrast and the cut corner size, in the window-free chrome module.
#include <doctest/doctest.h>

#include <cmath>

#include <app/chrome.h>
#include <app/palette.h>

using namespace nexus::app;

TEST_CASE("CH1 ivory and gold contrast ratios meet the table") {
  const std::uint32_t surfaces[] = {chrome::strip, chrome::tab, chrome::hover, palette::navy};
  for (const std::uint32_t surface : surfaces) {
    CAPTURE(surface);
    CHECK(chrome::contrast(palette::ivory, surface) >= 7.0);
    CHECK(chrome::contrast(palette::gold, surface) >= 4.5);
  }
  CHECK(chrome::contrast(palette::gold_deep, chrome::strip) >= 3.0);
  // The ratio is the same in both orders and 21 for black on white.
  CHECK(chrome::contrast(palette::ivory, chrome::strip) ==
        doctest::Approx(chrome::contrast(chrome::strip, palette::ivory)));
  CHECK(chrome::contrast(0x000000, 0xFFFFFF) == doctest::Approx(21.0));
}

TEST_CASE("CH2 tab_cut at 100, 150 and 200 percent, and for a very narrow tab") {
  CHECK(chrome::tab_cut(100, 29, 1.0f) == doctest::Approx(chrome::kCut));
  CHECK(chrome::tab_cut(100, 29 * 1.5f, 1.5f) == doctest::Approx(chrome::kCut * 1.5f));
  CHECK(chrome::tab_cut(100, 29 * 2.0f, 2.0f) == doctest::Approx(chrome::kCut * 2.0f));
  // A narrow tab is cut at a quarter of its width.
  CHECK(chrome::tab_cut(8, 29, 1.0f) == doctest::Approx(2.0f));
  // A short tab is cut at a third of its height.
  CHECK(chrome::tab_cut(100, 9, 1.0f) == doctest::Approx(3.0f));
  // The three limits hold at every scale.
  CHECK(chrome::tab_cut(1, 1, 2.0f) == doctest::Approx(0.25f));
}
