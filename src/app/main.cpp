#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <imgui.h>
#include <raylib.h>
#include <rlgl.h>
#include <rlImGui.h>

#include <app/app_args.h>
#include <app/asset_lookup.h>
#include <app/floor_view.h>
#include <app/office_model.h>
#include <app/panels.h>
#include <app/theme.h>
#include <app/version.h>
#include <app/win_shell.h>
#include <nexus/session.h>
#include <platform.h>

namespace {

using namespace nexus;
using namespace nexus::app;

std::int64_t system_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

void set_icon() {
  Image icon = GenImageColor(64, 64, BLANK);
  if (active_theme() == ThemeId::nerazim) {
    ImageDrawCircle(&icon, 29, 32, 24, colour(palette::gold));
    ImageDrawCircle(&icon, 39, 27, 21, BLANK);
    ImageDrawTriangle(&icon, {49, 18}, {54, 29}, {49, 40}, colour(palette::cyan));
    ImageDrawTriangle(&icon, {49, 18}, {49, 40}, {44, 29}, colour(palette::cyan_core));
  } else if (active_theme() == ThemeId::taldarim) {
    for (int x : {15, 32, 49}) {
      const float centre = static_cast<float>(x), top = x == 32 ? 3.0f : 15.0f;
      ImageDrawTriangle(&icon, {centre, top}, {centre - 8, 48}, {centre + 8, 48}, colour(palette::gold));
      ImageDrawTriangle(&icon, {centre, top + 8}, {centre - 5, 46}, {centre + 5, 46}, colour(palette::navy));
    }
    ImageDrawLineEx(&icon, {30, 50}, {32, 59}, 2, colour(palette::cyan));
    ImageDrawLineEx(&icon, {34, 50}, {32, 59}, 2, colour(palette::cyan));
  } else {
    ImageDrawTriangle(&icon, {32, 2}, {10, 34}, {32, 34}, colour(palette::cyan_core));
    ImageDrawTriangle(&icon, {32, 2}, {32, 34}, {54, 34}, colour(palette::cyan));
    ImageDrawTriangle(&icon, {10, 34}, {32, 62}, {32, 34}, colour(palette::violet));
    ImageDrawTriangle(&icon, {32, 34}, {32, 62}, {54, 34}, colour(palette::violet_cloth));
  }
  SetWindowIcon(icon);
  UnloadImage(icon);
}

bool save_png(const RenderTexture2D& target, const std::string& path) {
  Image image = LoadImageFromTexture(target.texture);
  ImageFlipVertical(&image);
  ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
  int size = 0;
  unsigned char* const bytes = ExportImageToMemory(image, ".png", &size);
  UnloadImage(image);
  if (!bytes) return false;
  std::ofstream file(path_from_utf8(path), std::ios::binary);
  file.write(reinterpret_cast<const char*>(bytes), size);
  file.close();
  MemFree(bytes);
  return file.good();
}

// The window with ImGui in it.
struct Window {
  Window(const AppArgs& args, bool screenshot) {
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(screenshot ? FLAG_WINDOW_HIDDEN | FLAG_WINDOW_UNDECORATED
                              : FLAG_WINDOW_HIDDEN | FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT |
                                    FLAG_WINDOW_ALWAYS_RUN);
    InitWindow(args.width, args.height, "The Nexus");
    if (!IsWindowReady()) return;
    SetExitKey(KEY_NULL);
    rlImGuiSetLoadFontsCallback(load_fonts);   // instead of ImGui's own font
    rlImGuiBeginInitImGui();
    apply_theme(1);
    rlImGuiEndInitImGui();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    if (screenshot) io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
  }
  ~Window() {
    if (!IsWindowReady()) return;
    rlImGuiShutdown();
    CloseWindow();
  }
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
};

void switch_theme(FloorView& floor, ThemeId id, float scale, std::int64_t now_ms) {
  if (id == active_theme()) return;
  set_active_theme(id);
  apply_theme(scale);
  style_title_bar(GetWindowHandle());
  set_icon();
  floor.show_theme(id, now_ms);
}

int take_screenshot(const AppArgs& args, Panels& panels, FloorView& floor, std::int64_t& clock_ms) {
  const RenderTexture2D target = LoadRenderTexture(args.width, args.height);
  const auto draw_frame = [&] {
    rlImGuiBeginDelta(1.0f / 60);
    panels.draw(clock_ms);
    BeginTextureMode(target);
    ClearBackground(colour(palette::void_blue));
    rlImGuiEnd();
    EndTextureMode();
    BeginDrawing();   // keeps raylib's own frame going
    EndDrawing();
  };
  // Docked windows settle on the first two draws. Keep those outside the demo clock.
  draw_frame();
  draw_frame();
  int offices = 1;
  for (int frame = 0; frame < args.frames; ++frame) {
    clock_ms = frame * 1000LL / 60;
    if (frame == 60 && args.switch_from) {
      switch_theme(floor, args.theme.value_or(ThemeId::nexus), 1, clock_ms);
    }
    floor.load_theme_frame(clock_ms, true);
    for (; offices < args.offices && demo_open_ms(offices) <= clock_ms; ++offices) {
      panels.open_demo_office(demo_open_ms(offices));
    }
    panels.update();
    draw_frame();
  }
  const bool saved = save_png(target, args.screenshot);
  UnloadRenderTexture(target);
  if (saved) return 0;
  std::fprintf(stderr, "Could not write %s\n", args.screenshot.c_str());
  return 1;
}

void open_window(const AppArgs& args, float scale) {
  const int monitor = GetCurrentMonitor();
  const int room_w = GetMonitorWidth(monitor), room_h = GetMonitorHeight(monitor);
  const auto scaled = [scale](int length) { return static_cast<int>(static_cast<float>(length) * scale); };
  const int w = std::min(scaled(args.width), room_w * 9 / 10);
  const int h = std::min(scaled(args.height), room_h * 17 / 20);
  SetWindowSize(w, h);
  SetWindowMinSize(std::min(scaled(960), w), std::min(scaled(600), h));
  const Vector2 corner = GetMonitorPosition(monitor);
  SetWindowPosition(static_cast<int>(corner.x) + (room_w - w) / 2,
                    static_cast<int>(corner.y) + (room_h - h) / 2);
  set_icon();
  style_title_bar(GetWindowHandle());
  ClearWindowState(FLAG_WINDOW_HIDDEN);
  SetWindowFocused();
}

void run_window(const AppArgs& args, Panels& panels, FloorView& floor) {
  float scale = GetWindowScaleDPI().x;
  apply_theme(scale);
  open_window(args, scale);

  int rate = 0;
  std::int64_t last_frame_ms = system_ms();
  const auto draw_live_frame = [&](bool from_modal_loop) {
    panels.update();
    panels.call_for_attention();
    if (!from_modal_loop) {
      const bool close = WindowShouldClose();
      if (close) panels.ask_to_close();
      if (IsWindowMinimized()) {
        if (close) RestoreWindow();   // or nobody sees the question
        WaitTime(0.1);
        PollInputEvents();
        if (!close || panels.working()) return;
      }
      if (const int wanted = IsWindowFocused() ? 60 : 10; wanted != rate) SetTargetFPS(rate = wanted);
    }
    if (IsWindowMinimized() || panels.may_close()) return;
    if (const float now = GetWindowScaleDPI().x; now != scale) apply_theme(scale = now);

    const std::int64_t now_ms = system_ms();
    if (const auto theme = panels.take_theme_request()) switch_theme(floor, *theme, scale, now_ms);
    floor.load_theme_frame(now_ms);
    const float dt = std::clamp(static_cast<float>(now_ms - last_frame_ms) / 1000.0f, 1.0f / 240.0f, 0.1f);
    last_frame_ms = now_ms;

    BeginDrawing();
    ClearBackground(colour(palette::void_blue));
    if (from_modal_loop) {
      rlImGuiBeginDelta(dt);
    } else {
      rlImGuiBegin();
    }
    panels.draw(now_ms);
    rlImGuiEnd();
    if (from_modal_loop) {
      rlDrawRenderBatchActive();
      SwapScreenBuffer();
    } else {
      EndDrawing();
    }
  };

  LiveMoveLoop live_move(GetWindowHandle(), [&] { draw_live_frame(true); });
  while (!panels.may_close()) draw_live_frame(false);
  SetWindowState(FLAG_WINDOW_HIDDEN);   // terminals and git may take a moment to end
}

}  // namespace

int main(int argc, char** argv) {
  const AppArgs args = parse_args({argv + 1, argv + argc});
  if (!args.error.empty()) {
    std::fprintf(stderr, "%s\n", args.error.c_str());
    return 2;
  }
  if (args.version) {
    std::printf("nexus %s\n", app_version());
    return 0;
  }
#ifndef _WIN32
  std::signal(SIGPIPE, SIG_IGN);   // a program that ends while we write to it must not end us
  std::signal(SIGCHLD, SIG_DFL);   // else the exit codes of programs would be lost
#endif
  const bool screenshot = !args.screenshot.empty();

  SessionOptions options;
  options.demo = args.demo;
  if (args.multi_root) {
    options.demo_folders = {{"aurora", "C:/Demo/aurora"},
                            {"aurora-assets", "C:/Demo/aurora-assets"},
                            {"forecast-service", "C:/Demo/forecast-service"}};
  }
  if (!args.demo) options.host = HostEnv::system();
  std::string config_error;
  const auto initial_theme = args.switch_from.value_or(args.theme.value_or(
      args.demo ? ThemeId::nexus : theme_or_default(load_config(options.host, config_error).theme)));
  set_active_theme(initial_theme);
  std::string layout_file;     // ImGui keeps a pointer to it until the window is gone
  const Window window(args, screenshot);
  if (!IsWindowReady()) {
    std::fprintf(stderr, "The Nexus needs a graphics card with OpenGL 3.3\n");
    return 1;
  }

  std::int64_t clock_ms = 0;   // in screenshot mode
  options.now_ms = [&clock_ms, screenshot] { return screenshot ? clock_ms : system_ms(); };

  ImGui::GetIO().IniFilename = nullptr;
  if (!args.demo && !screenshot) {
    const std::filesystem::path folder = data_dir(options.host);
    make_private_folder(folder);   // without it the layout is just not kept
    layout_file = path_to_utf8(folder / "layout.ini");
    ImGui::GetIO().IniFilename = layout_file.c_str();
  }

  FloorView floor(find_assets(program_folder()), initial_theme);
  Panels panels(options, floor, GetWindowHandle(), args.select, args.demo);
  if (screenshot) return take_screenshot(args, panels, floor, clock_ms);
  run_window(args, panels, floor);
  return 0;
}
