#include <app/theme.h>
#include <app/agent_windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>

#include <extras/FA6FreeSolidFontData.h>
#include <extras/IconsFontAwesome6.h>
#include <imgui_internal.h>

namespace nexus::app {
namespace {

Fonts g_fonts;
float g_scale = 1;

ImFont* load_font(const char* path, float size) {
  std::error_code ignored;
  if (!std::filesystem::is_regular_file(path, ignored)) return nullptr;
  // No glyph ranges: ImGui rasterises whatever a text needs, so č and ć just work.
  return ImGui::GetIO().Fonts->AddFontFromFileTTF(path, size);
}

// Font Awesome as shipped with rlImGui, for the few icons on buttons.
void add_icons(ImFont* font) {
  ImFontConfig config;
  config.MergeMode = true;
  config.DstFont = font;
  config.GlyphOffset = {0, 0.5f};
  ImGui::GetIO().Fonts->AddFontFromMemoryCompressedTTF(fa_solid_900_compressed_data,
                                                       fa_solid_900_compressed_size, 14, &config);
}

ImVec4 mix(ImVec4 a, ImVec4 b, float t) {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
          a.w + (b.w - a.w) * t};
}

// Cuts the upper left and the lower right corner.
void cut_path(ImDrawList* list, ImVec2 min, ImVec2 max, float cut) {
  list->PathLineTo({min.x + cut, min.y});
  list->PathLineTo({max.x, min.y});
  list->PathLineTo({max.x, max.y - cut});
  list->PathLineTo({max.x - cut, max.y});
  list->PathLineTo({min.x, max.y});
  list->PathLineTo({min.x, min.y + cut});
}

}  // namespace

ImVec4 rgba(std::uint32_t rgb, float alpha) {
  return {static_cast<float>(rgb >> 16 & 255) / 255.0f, static_cast<float>(rgb >> 8 & 255) / 255.0f,
          static_cast<float>(rgb & 255) / 255.0f, alpha};
}

ImU32 packed(std::uint32_t rgb, float alpha) {
  return ImGui::ColorConvertFloat4ToU32(rgba(rgb, std::clamp(alpha, 0.0f, 1.0f)));
}

const Fonts& fonts() { return g_fonts; }
float px(float at_100_percent) { return at_100_percent * g_scale; }

void load_fonts() {
  g_fonts.text = load_font("C:/Windows/Fonts/segoeui.ttf", kTextSize);
  if (!g_fonts.text) g_fonts.text = ImGui::GetIO().Fonts->AddFontDefaultVector();
  g_fonts.strong = load_font("C:/Windows/Fonts/seguisb.ttf", kTextSize);
  if (!g_fonts.strong) g_fonts.strong = g_fonts.text;
  add_icons(g_fonts.text);
  if (g_fonts.strong != g_fonts.text) add_icons(g_fonts.strong);
  g_fonts.mono = load_font("C:/Windows/Fonts/consola.ttf", kMonoSize);
  if (!g_fonts.mono) g_fonts.mono = g_fonts.text;
  ImGui::GetIO().FontDefault = g_fonts.text;
}

void apply_theme(float scale) {
  g_scale = scale;
  ImGuiStyle style;
  style.WindowPadding = {14, 12};
  style.FramePadding = {10, 6};
  style.ItemSpacing = {9, 7};
  style.ItemInnerSpacing = {7, 5};
  style.CellPadding = {6, 4};
  style.IndentSpacing = 16;
  style.ScrollbarSize = 11;
  style.GrabMinSize = 11;
  style.WindowRounding = style.ChildRounding = style.PopupRounding = 0;
  style.FrameRounding = 2;
  style.ScrollbarRounding = 6;
  style.GrabRounding = 2;
  style.TabRounding = 0;
  style.WindowBorderSize = 0;
  style.ChildBorderSize = 0;
  style.PopupBorderSize = 1;
  style.FrameBorderSize = 1;
  style.TabBarBorderSize = 1;
  style.TabBarOverlineSize = 2;
  style.DockingSeparatorSize = 8;
  style.WindowMenuButtonPosition = ImGuiDir_None;
  style.SeparatorTextBorderSize = 1;
  style.DisabledAlpha = 0.45f;

  ImGui::StyleColorsDark(&style);
  using namespace palette;
  const auto set = [&style](ImGuiCol slot, std::uint32_t rgb, float alpha = 1) {
    style.Colors[slot] = rgba(rgb, alpha);
  };
  set(ImGuiCol_Text, ivory);
  set(ImGuiCol_TextDisabled, ivory_shade, 0.62f);
  set(ImGuiCol_WindowBg, obsidian);
  set(ImGuiCol_ChildBg, obsidian, 0);
  set(ImGuiCol_PopupBg, obsidian);
  set(ImGuiCol_Border, gold_deep, 0.55f);
  set(ImGuiCol_BorderShadow, void_blue, 0);
  set(ImGuiCol_FrameBg, navy, 0.75f);
  set(ImGuiCol_FrameBgHovered, navy);
  set(ImGuiCol_FrameBgActive, slate, 0.7f);
  set(ImGuiCol_TitleBg, void_blue);
  set(ImGuiCol_TitleBgActive, navy);
  set(ImGuiCol_TitleBgCollapsed, void_blue);
  set(ImGuiCol_MenuBarBg, obsidian);
  set(ImGuiCol_ScrollbarBg, void_blue, 0.35f);
  set(ImGuiCol_ScrollbarGrab, slate, 0.7f);
  set(ImGuiCol_ScrollbarGrabHovered, slate_light);
  set(ImGuiCol_ScrollbarGrabActive, cyan);
  set(ImGuiCol_CheckMark, cyan);
  set(ImGuiCol_SliderGrab, slate_light);
  set(ImGuiCol_SliderGrabActive, cyan);
  set(ImGuiCol_Button, slate, 0.75f);
  set(ImGuiCol_ButtonHovered, slate);
  set(ImGuiCol_ButtonActive, slate_light);
  set(ImGuiCol_Header, slate, 0.45f);
  set(ImGuiCol_HeaderHovered, navy);
  set(ImGuiCol_HeaderActive, slate);
  set(ImGuiCol_Separator, void_blue);
  set(ImGuiCol_SeparatorHovered, gold, 0.8f);
  set(ImGuiCol_SeparatorActive, gold);
  set(ImGuiCol_ResizeGrip, gold_deep, 0.3f);
  set(ImGuiCol_ResizeGripHovered, gold, 0.7f);
  set(ImGuiCol_ResizeGripActive, gold);
  set(ImGuiCol_InputTextCursor, cyan);
  set(ImGuiCol_Tab, navy, 0.6f);
  set(ImGuiCol_TabHovered, slate_light);
  set(ImGuiCol_TabSelected, slate);
  set(ImGuiCol_TabSelectedOverline, gold);
  set(ImGuiCol_TabDimmed, navy, 0.6f);
  set(ImGuiCol_TabDimmedSelected, slate, 0.8f);
  set(ImGuiCol_TabDimmedSelectedOverline, gold_deep);
  set(ImGuiCol_DockingPreview, cyan, 0.4f);
  set(ImGuiCol_DockingEmptyBg, void_blue);
  set(ImGuiCol_TextLink, cyan);
  set(ImGuiCol_TextSelectedBg, violet, 0.55f);
  set(ImGuiCol_DragDropTarget, gold);
  set(ImGuiCol_NavCursor, cyan);
  set(ImGuiCol_ModalWindowDimBg, void_blue, 0.72f);

  style.ScaleAllSizes(scale);
  style.FontSizeBase = kTextSize;
  style.FontScaleDpi = scale;
  ImGui::GetStyle() = style;
}

std::uint32_t provider_colour(const Config& config, std::string_view id) {
  return provider_identity(config, id).colour;
}

std::string provider_label(const Config& config, std::string_view id) {
  for (const ProviderConfig& provider : config.providers) {
    if (provider.id == id && !provider.label.empty()) return provider.label;
  }
  return std::string(id);
}

std::uint32_t status_colour(TaskStatus status) {
  switch (status) {
    case TaskStatus::running: return palette::cyan;
    case TaskStatus::waiting: return palette::gold;
    case TaskStatus::done: return palette::success;
    case TaskStatus::failed: return palette::error;
    default: return palette::ivory_shade;
  }
}

TaskStatus as_task_status(RunStatus status) {
  switch (status) {
    case RunStatus::planning:
    case RunStatus::running:
    case RunStatus::summarizing: return TaskStatus::running;
    case RunStatus::done: return TaskStatus::done;
    case RunStatus::failed: return TaskStatus::failed;
    case RunStatus::cancelled: return TaskStatus::cancelled;
    default: return TaskStatus::pending;
  }
}

std::uint32_t status_colour(RunStatus status) { return status_colour(as_task_status(status)); }

std::uint32_t message_colour(MessageKind kind) {
  switch (kind) {
    case MessageKind::question: return palette::gold;
    case MessageKind::answer: return palette::violet;
    case MessageKind::findings: return palette::error;
    default: return palette::cyan;
  }
}

std::string first_line(std::string_view text) {
  const std::size_t start = text.find_first_not_of(" \t\r\n");
  if (start == std::string_view::npos) return "";
  text.remove_prefix(start);
  return std::string(text.substr(0, text.find_first_of("\r\n")));
}

std::string fit_text(std::string_view text, float width) {
  const auto measure = [](std::string_view part) {
    return ImGui::CalcTextSize(part.data(), part.data() + part.size()).x;
  };
  if (measure(text) <= width) return std::string(text);
  const float room = width - measure("...");
  // Longest prefix that fits, never ending inside a UTF-8 character.
  std::size_t low = 0, high = text.size();
  while (low < high) {
    std::size_t middle = (low + high + 1) / 2;
    if (measure(text.substr(0, middle)) <= room) {
      low = middle;
    } else {
      high = middle - 1;
    }
  }
  while (low > 0 && low < text.size() && (static_cast<unsigned char>(text[low]) & 0xC0) == 0x80) {
    --low;
  }
  while (low > 0 && text[low - 1] == ' ') --low;
  return std::string(text.substr(0, low)) + "...";
}

std::string count_text(std::int64_t count) {
  char text[32];
  const double value = static_cast<double>(count);
  if (count < 1000) {
    std::snprintf(text, sizeof text, "%d", static_cast<int>(count));
  } else if (count < 999950) {
    std::snprintf(text, sizeof text, "%.1fk", value / 1e3);
  } else {
    std::snprintf(text, sizeof text, "%.1fM", value / 1e6);
  }
  return text;
}

std::string time_text(std::int64_t ms) {
  const int seconds = static_cast<int>(std::max<std::int64_t>(ms, 0) / 1000);
  char text[32];
  if (seconds < 3600) {
    std::snprintf(text, sizeof text, "%d:%02d", seconds / 60, seconds % 60);
  } else {
    std::snprintf(text, sizeof text, "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60,
                  seconds % 60);
  }
  return text;
}

void draw_gem(ImDrawList* list, ImVec2 c, float r, ImU32 colour) {
  const float w = r * 0.78f;
  list->AddQuadFilled({c.x, c.y - r}, {c.x + w, c.y}, {c.x, c.y + r}, {c.x - w, c.y}, colour);
  list->AddTriangleFilled({c.x, c.y - r}, {c.x, c.y}, {c.x - w, c.y}, IM_COL32(255, 255, 255, 70));
  list->AddTriangleFilled({c.x + w, c.y}, {c.x, c.y + r}, {c.x, c.y}, IM_COL32(0, 0, 20, 70));
}

void draw_status(ImDrawList* list, ImVec2 c, float r, TaskStatus status, std::int64_t now_ms) {
  const ImU32 colour = packed(status_colour(status));
  const float line = std::max(1.5f, r * 0.24f);
  const float w = r * 0.8f;
  switch (status) {
    case TaskStatus::pending:
      list->AddQuad({c.x, c.y - r}, {c.x + w, c.y}, {c.x, c.y + r}, {c.x - w, c.y},
                    packed(palette::ivory_shade, 0.6f), line * 0.8f);
      break;
    case TaskStatus::running: {
      const float turn = static_cast<float>(now_ms % 1400) / 1400.0f * 2 * IM_PI;
      list->AddCircle(c, r * 0.92f, packed(palette::cyan, 0.25f), 0, line);
      list->PathArcTo(c, r * 0.92f, turn, turn + 1.9f);
      list->PathStroke(colour, 0, line);
      draw_gem(list, c, r * 0.5f, colour);
      break;
    }
    case TaskStatus::waiting:   // an hourglass
      list->AddTriangleFilled({c.x - w, c.y - r}, {c.x + w, c.y - r}, c, colour);
      list->AddTriangleFilled(c, {c.x + w, c.y + r}, {c.x - w, c.y + r}, packed(palette::gold, 0.55f));
      break;
    case TaskStatus::done:
      list->PathLineTo({c.x - r * 0.8f, c.y + r * 0.05f});
      list->PathLineTo({c.x - r * 0.2f, c.y + r * 0.65f});
      list->PathLineTo({c.x + r * 0.85f, c.y - r * 0.65f});
      list->PathStroke(colour, 0, line * 1.3f);
      break;
    case TaskStatus::failed:
      list->AddQuadFilled({c.x, c.y - r * 1.1f}, {c.x + r * 1.1f, c.y}, {c.x, c.y + r * 1.1f},
                          {c.x - r * 1.1f, c.y}, colour);
      list->AddLine({c.x, c.y - r * 0.5f}, {c.x, c.y + r * 0.12f}, packed(palette::void_blue), line);
      list->AddCircleFilled({c.x, c.y + r * 0.45f}, line * 0.6f, packed(palette::void_blue));
      break;
    case TaskStatus::cancelled:
      list->AddLine({c.x - w * 0.8f, c.y - w * 0.8f}, {c.x + w * 0.8f, c.y + w * 0.8f}, colour, line);
      list->AddLine({c.x - w * 0.8f, c.y + w * 0.8f}, {c.x + w * 0.8f, c.y - w * 0.8f}, colour, line);
      break;
    case TaskStatus::skipped:
      list->AddLine({c.x - w, c.y}, {c.x + w, c.y}, colour, line);
      break;
  }
}

void draw_cut_rect(ImDrawList* list, ImVec2 min, ImVec2 max, float cut, ImU32 fill, ImU32 line,
                   float thickness) {
  if (fill >> IM_COL32_A_SHIFT) {
    cut_path(list, min, max, cut);
    list->PathFillConvex(fill);
  }
  if (line >> IM_COL32_A_SHIFT) {
    cut_path(list, {min.x + 0.5f, min.y + 0.5f}, {max.x - 0.5f, max.y - 0.5f}, cut);
    list->PathStroke(line, ImDrawFlags_Closed, thickness);
  }
}

bool cut_button(const char* label, ButtonKind kind, ImVec2 size) {
  const ImGuiStyle& style = ImGui::GetStyle();
  if (kind == ButtonKind::main) ImGui::PushFont(g_fonts.strong, 0);
  const char* const end = ImGui::FindRenderedTextEnd(label);
  const ImVec2 text = ImGui::CalcTextSize(label, end);
  if (size.x <= 0) size.x = text.x + style.FramePadding.x * 2.4f;
  if (size.y <= 0) size.y = ImGui::GetFrameHeight();
  const bool pressed = ImGui::InvisibleButton(label, size, ImGuiButtonFlags_EnableNav);
  const bool hot = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
  const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();

  std::uint32_t face = palette::slate, edge = palette::slate_light, ink = palette::ivory;
  if (kind == ButtonKind::main) {
    face = palette::gold, edge = palette::gold_light, ink = palette::void_blue;
  } else if (kind == ButtonKind::danger) {
    face = 0x5A1F33, edge = palette::error;
  }
  ImVec4 fill = rgba(face, kind == ButtonKind::normal ? 0.75f : 1.0f);
  if (hot) fill = mix(fill, rgba(edge), 0.45f);
  if (held) fill = mix(fill, rgba(palette::void_blue), 0.25f);
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float cut = std::min(px(8), size.y * 0.3f);
  draw_cut_rect(list, min, max, cut, ImGui::GetColorU32(fill), ImGui::GetColorU32(rgba(edge, 0.8f)));
  list->AddText({min.x + (size.x - text.x) / 2, min.y + (size.y - text.y) / 2},
                ImGui::GetColorU32(rgba(ink)), label, end);
  if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
    draw_cut_rect(list, {min.x - 3, min.y - 3}, {max.x + 3, max.y + 3}, cut, 0,
                  packed(palette::cyan), 2);
  }
  if (kind == ButtonKind::main) ImGui::PopFont();
  return pressed;
}

void section(const char* title) {
  ImGui::Dummy({0, px(2)});
  ImGui::PushFont(g_fonts.strong, kSmallSize);
  ImGui::TextColored(rgba(palette::gold), "%s", title);
  ImGui::PopFont();
  const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
  const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float y = std::round((min.y + max.y) / 2) + 1;
  if (right > max.x + px(12)) {
    ImGui::GetWindowDrawList()->AddRectFilledMultiColor(
        {max.x + px(10), y}, {right, y + 1}, packed(palette::gold_deep, 0.9f),
        packed(palette::gold_deep, 0), packed(palette::gold_deep, 0),
        packed(palette::gold_deep, 0.9f));
  }
}

void small_text(std::uint32_t colour, std::string_view text, bool wrap) {
  ImGui::PushFont(nullptr, kSmallSize);
  ImGui::PushStyleColor(ImGuiCol_Text, rgba(colour));
  if (wrap) ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text.data(), text.data() + text.size());
  if (wrap) ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

void decorate_panel() {
  const ImGuiWindow* const window = ImGui::GetCurrentWindow();
  ImVec2 min = window->Pos, max = {window->Pos.x + window->Size.x, window->Pos.y + window->Size.y};
  if (window->DockNode) {   // include the tab bar above the window
    min = window->DockNode->Pos;
    max = {min.x + window->DockNode->Size.x, min.y + window->DockNode->Size.y};
  }
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float cut = px(12);
  const ImU32 outside = packed(palette::void_blue);
  list->PushClipRect(min, max, false);
  list->AddTriangleFilled(min, {min.x + cut, min.y}, {min.x, min.y + cut}, outside);
  list->AddTriangleFilled(max, {max.x - cut, max.y}, {max.x, max.y - cut}, outside);
  draw_cut_rect(list, min, max, cut, 0, packed(palette::gold_deep, 0.8f));
  // A brighter accent on the two cut corners.
  list->AddLine({min.x, min.y + cut}, {min.x + cut, min.y}, packed(palette::gold), px(1.5f));
  list->AddLine({max.x - cut, max.y}, {max.x, max.y - cut}, packed(palette::gold), px(1.5f));
  list->PopClipRect();
}

}  // namespace nexus::app
