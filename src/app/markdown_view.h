#pragma once
#include <cstdint>
#include <string_view>

#include <app/palette.h>

// Draws the documents of markdown.h. A key names a text among its siblings.
namespace nexus::app {

struct MarkdownLook {
  std::uint32_t colour = palette::ivory;
  float wrap_width = 0;                     // 0: the available width
};
void draw_markdown(std::string_view key, std::string_view text, const MarkdownLook& = {});
// Literal text on a code background. max_height: 0 shows all lines; otherwise it scrolls.
void draw_code(std::string_view key, std::string_view text, std::string_view language = {},
               float max_height = 0);
void clear_markdown_cache();                // when the display scale or the shown chat changes

}  // namespace nexus::app
