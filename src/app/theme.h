#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <app/office_model.h>
#include <app/palette.h>
#include <imgui.h>
#include <nexus/config.h>
#include <nexus/events.h>

// Colours, fonts and the few widgets that give the app its look.
namespace nexus::app {

ImVec4 rgba(std::uint32_t rgb, float alpha = 1);
ImU32 packed(std::uint32_t rgb, float alpha = 1);

struct Fonts {
  ImFont* text = nullptr;
  ImFont* strong = nullptr;    // titles
  ImFont* mono = nullptr;      // transcripts
  ImFont* marks = nullptr;     // standalone provider logo font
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
std::uint32_t sign_colour(SignTone);              // of an office
TaskStatus sign_mark(SignTone);                   // the shape for draw_status

std::string first_line(std::string_view text);
std::string fit_text(std::string_view text, float width);   // cut with "..." in the current font
std::string count_text(std::int64_t);                       // 950, 12.3k, 1.2M
std::string time_text(std::int64_t ms);                     // 3:07 or 1:02:03

// Drawing. A status is a shape as well as a colour.
void draw_status(ImDrawList*, ImVec2 centre, float radius, TaskStatus, std::int64_t now_ms,
                 float alpha = 1);
void draw_gem(ImDrawList*, ImVec2 centre, float radius, ImU32 colour);
struct ProviderIdentity;
// Size is the side of the square in real pixels. Pass px(14), for example.
void draw_provider_mark(ImDrawList*, ImVec2 centre, float size, const ProviderIdentity&,
                        float alpha = 1);
void draw_cut_rect(ImDrawList*, ImVec2 min, ImVec2 max, float cut, ImU32 fill, ImU32 line,
                   float thickness = 1);

// Widgets
enum class ButtonKind { main, normal, danger };
bool cut_button(const char* label, ButtonKind, ImVec2 size = {0, 0});
bool begin_question(const char* title, ImVec2 size = {0, 0});  // EndPopup if true
// Folder tabs with cut upper corners. end_tabs only if begin_tabs returned true.
bool begin_tabs(const char* id, ImGuiTabBarFlags flags = 0);
void end_tabs();
void decorate_dock_tabs();                        // once per frame, right after DockSpace()
void section(const char* title);                  // gold heading with a thin line
std::string display_label(std::string name);      // a name from the disk; "##" in it would start an id
// The list "Folder" above a tool of a workspace with several folders. True: another one was chosen.
// It is disabled while a popup is open, which belongs to the folder that shows.
bool folder_list(const std::vector<std::string>& names, int& chosen);
void small_text(std::uint32_t colour, std::string_view text, bool wrap = false);
void provider_tag(const Config&, std::string_view id, float line_height = 0);
void decorate_panel();                            // cut corners and gold line round the window
}
