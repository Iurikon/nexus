#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <imgui.h>
#include <raylib.h>
#include <rlImGui.h>

#include <app/app_args.h>
#include <app/floor_view.h>
#include <app/panels.h>
#include <app/theme.h>
#include <app/win_shell.h>
#include <nexus/session.h>

namespace {

using namespace nexus;
using namespace nexus::app;

std::int64_t system_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// The nearest assets/floor from the folder of the program upwards.
std::filesystem::path find_art() {
  std::filesystem::path folder = program_folder();
  for (int level = 0; level <= 5; ++level) {
    std::error_code ignored;
    if (std::filesystem::is_directory(folder / "assets", ignored)) return folder / "assets" / "floor";
    folder = folder.parent_path();
  }
  return {};
}

void set_icon() {
  Image icon = GenImageColor(64, 64, BLANK);
  ImageDrawTriangle(&icon, {32, 2}, {10, 34}, {32, 34}, colour(palette::cyan_core));
  ImageDrawTriangle(&icon, {32, 2}, {32, 34}, {54, 34}, colour(palette::cyan));
  ImageDrawTriangle(&icon, {10, 34}, {32, 62}, {32, 34}, colour(palette::violet));
  ImageDrawTriangle(&icon, {32, 34}, {32, 62}, {54, 34}, colour(palette::violet_cloth));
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
                              : FLAG_WINDOW_HIDDEN | FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT);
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

int take_screenshot(const AppArgs& args, Session& session, Panels& panels, std::int64_t& clock_ms) {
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
  for (int frame = 0; frame < args.frames; ++frame) {
    clock_ms = frame * 1000LL / 60;
    session.update();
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

void run_window(const AppArgs& args, Session& session, Panels& panels) {
  float scale = GetWindowScaleDPI().x;
  apply_theme(scale);
  open_window(args, scale);

  int rate = 0;
  while (!panels.may_close()) {
    session.update();
    panels.call_for_attention();
    const bool close = WindowShouldClose();
    if (close) panels.ask_to_close();
    if (IsWindowMinimized()) {
      if (close) RestoreWindow();   // or nobody sees the question
      WaitTime(0.1);
      PollInputEvents();
      if (!close || session.busy()) continue;
    }
    if (const int wanted = IsWindowFocused() ? 60 : 10; wanted != rate) SetTargetFPS(rate = wanted);
    if (const float now = GetWindowScaleDPI().x; now != scale) apply_theme(scale = now);

    BeginDrawing();
    ClearBackground(colour(palette::void_blue));
    rlImGuiBegin();
    panels.draw(system_ms());
    rlImGuiEnd();
    EndDrawing();
  }
}

}  // namespace

int main(int argc, char** argv) {
  const AppArgs args = parse_args({argv + 1, argv + argc});
  if (!args.error.empty()) {
    std::fprintf(stderr, "%s\n", args.error.c_str());
    return 2;
  }
  const bool screenshot = !args.screenshot.empty();

  std::string layout_file;     // ImGui keeps a pointer to it until the window is gone
  const Window window(args, screenshot);
  if (!IsWindowReady()) {
    std::fprintf(stderr, "The Nexus needs a graphics card with OpenGL 3.3\n");
    return 1;
  }

  std::int64_t clock_ms = 0;   // in screenshot mode
  SessionOptions options;
  options.demo = args.demo;
  if (!args.demo) options.host = HostEnv::system();
  options.now_ms = [&clock_ms, screenshot] { return screenshot ? clock_ms : system_ms(); };

  ImGui::GetIO().IniFilename = nullptr;
  if (!args.demo && !screenshot) {
    const std::filesystem::path folder = data_dir(options.host);
    std::error_code ignored;   // without the folder the layout is just not kept
    std::filesystem::create_directories(folder, ignored);
    layout_file = path_to_utf8(folder / "layout.ini");
    ImGui::GetIO().IniFilename = layout_file.c_str();
  }

  Session session(options);
  FloorView floor(find_art());
  Panels panels(session, floor, GetWindowHandle(), args.select, args.demo);
  if (screenshot) return take_screenshot(args, session, panels, clock_ms);
  run_window(args, session, panels);
  return 0;
}
