#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include <imgui.h>
#include <nexus/config.h>
#include <nexus/events.h>

// Colours, fonts and the few widgets that give the app its look.
namespace nexus::app {

// Palette of docs/design/art.md, section 1, as 0xRRGGBB.
namespace palette {
inline constexpr std::uint32_t void_blue = 0x070B18, obsidian = 0x0E1730, navy = 0x1B2A52,
                               slate = 0x34509A, slate_light = 0x4A6BC4, gold_deep = 0x8A5A1E,
                               gold = 0xE9B44C, gold_light = 0xFFE2A0, ivory = 0xE6ECF8,
                               ivory_shade = 0xC9D4EE, teal = 0x2F8F95, leaf = 0x1FA58A,
                               violet = 0x8B5CFF, violet_cloth = 0x7A5BD6, violet_light = 0xC9A8FF,
                               cyan_deep = 0x1B8FC9, cyan = 0x35D6FF, cyan_core = 0xC8F6FF,
                               success = 0x6BFFB0, error = 0xFF4D5E;
}

ImVec4 rgba(std::uint32_t rgb, float alpha = 1);
ImU32 packed(std::uint32_t rgb, float alpha = 1);

struct Fonts {
  ImFont* text = nullptr;
  ImFont* strong = nullptr;    // titles
  ImFont* mono = nullptr;      // transcripts
};
const Fonts& fonts();
void load_fonts();                                // once, after the ImGui context exists
void apply_theme(float scale);                    // again whenever the display scale changes
float px(float at_100_percent);                   // a length at the current scale

inline constexpr float kTextSize = 17, kSmallSize = 14.5f, kTitleSize = 20, kMonoSize = 15;

std::uint32_t provider_colour(const Config&, std::string_view id);
std::string provider_label(const Config&, std::string_view id);
std::uint32_t status_colour(TaskStatus);
std::uint32_t status_colour(RunStatus);
std::uint32_t message_colour(MessageKind);
TaskStatus as_task_status(RunStatus);             // for the icon of a whole run

std::string first_line(std::string_view text);
std::string fit_text(std::string_view text, float width);   // cut with "..." in the current font
std::string count_text(std::int64_t);                       // 950, 12.3k, 1.2M
std::string time_text(std::int64_t ms);                     // 3:07 or 1:02:03

// Drawing. A status is a shape as well as a colour.
void draw_status(ImDrawList*, ImVec2 centre, float radius, TaskStatus, std::int64_t now_ms);
void draw_gem(ImDrawList*, ImVec2 centre, float radius, ImU32 colour);
void draw_cut_rect(ImDrawList*, ImVec2 min, ImVec2 max, float cut, ImU32 fill, ImU32 line,
                   float thickness = 1);

// Widgets
enum class ButtonKind { main, normal, danger };
bool cut_button(const char* label, ButtonKind, ImVec2 size = {0, 0});
void section(const char* title);                  // gold heading with a thin line
void small_text(std::uint32_t colour, std::string_view text, bool wrap = false);
void decorate_panel();                            // cut corners and gold line round the window
}
