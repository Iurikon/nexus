#include <app/win_shell.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <exception>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <raylib.h>

#include <nexus/config.h>
#include <nexus/process.h>
#include <platform.h>

// Of GLFW, which is part of raylib. raylib does not install its header.
extern "C" {
struct GLFWwindow;
GLFWwindow* glfwGetCurrentContext(void);
void glfwRequestWindowAttention(GLFWwindow* window);
void glfwPollEvents(void);
}

namespace nexus::app {
namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;

constexpr std::string_view kExtension = ".code-workspace";

struct Output {
  int code = -1;               // -1: it did not run to its end
  bool too_long = false, started = false;
  std::string text, error;
};

// Runs a program of the desktop. Text of the user is only ever an argument.
Output run_tool(const fs::path& tool, std::vector<std::string> args, std::stop_token stop,
                std::size_t limit = 1024 * 1024, milliseconds time = milliseconds(0)) {
  Output out;
  std::stop_source enough;
  const std::stop_callback forward(stop, [&] { enough.request_stop(); });
  ProcessSpec spec;
  spec.exe = tool;
  spec.args = std::move(args);
  spec.env = HostEnv::system().vars;
  spec.total_timeout = time;
  spec.on_bytes = [&](std::string_view bytes) {
    if (out.too_long || bytes.size() > limit - out.text.size()) {
      out.too_long = true;
      enough.request_stop();
      return;
    }
    out.text += bytes;
  };
  const ProcessExit end = run_process(spec, enough.get_token(), {});
  out.started = end.reason != ProcessExit::Reason::start_failed;
  if (end.reason == ProcessExit::Reason::exited) out.code = end.code;
  out.error = end.stderr_tail;
  return out;
}

struct DialogResult {
  std::string chosen, error;
};

const char* dialog_title(DialogKind kind) {
  switch (kind) {
    case DialogKind::folder: return "Choose a workspace folder. Agents read and change files here: choose only folders you trust.";
    case DialogKind::add_folder: return "Add a folder to the workspace. Agents read and change files here: choose only folders you trust.";
    case DialogKind::open_workspace: return "Open a workspace file. Agents read and change files in all its folders: open only workspaces you trust.";
    case DialogKind::save_workspace: break;
  }
  return "Save the workspace as";
}

std::string start_folder(const std::string& wanted) {
  std::error_code ignored;
  const fs::path folder = path_from_utf8(wanted);
  if (folder.is_absolute() && fs::is_directory(folder, ignored)) return wanted;
  const auto home = HostEnv::system().home;
  return fs::is_directory(home, ignored) ? path_to_utf8(home) : "/";
}

#ifdef __APPLE__

constexpr const char* kOsascript = "/usr/bin/osascript";

DialogResult choose_path(const std::string& start, DialogKind kind, const std::string& file_name,
                         std::stop_token stop) {
  static constexpr const char* kScript = R"(on run argv
  set theKind to item 1 of argv
  set thePrompt to item 2 of argv
  set theFolder to POSIX file (item 3 of argv)
  activate
  if theKind is "folder" then
    set theResult to choose folder with prompt thePrompt default location theFolder
  else if theKind is "open" then
    set theResult to choose file with prompt thePrompt of type {"code-workspace"} default location theFolder
  else
    set theResult to choose file name with prompt thePrompt default name (item 4 of argv) default location theFolder
  end if
  return POSIX path of theResult
end run)";
  const char* const what = kind == DialogKind::save_workspace   ? "save"
                           : kind == DialogKind::open_workspace ? "open"
                                                                : "folder";
  const auto out = run_tool(kOsascript, {"-e", kScript, what, dialog_title(kind), start_folder(start),
                                         file_name.empty() ? "nexus.code-workspace" : file_name}, stop);
  if (out.code == 0) return {out.text, {}};
  if (out.error.find("-128") != out.error.npos) return {};   // cancelled
  return {{}, "The system could not show the dialog."};
}

#else

// Empty: not installed.
fs::path find_tool(const char* name) {
  const auto host = HostEnv::system();
  const auto found = host.vars.find("PATH");
  std::string_view path = found == host.vars.end() ? std::string_view() : std::string_view(found->second);
  while (!path.empty()) {
    const auto end = path.find(kPathListSeparator);
    const fs::path candidate = path_from_utf8(path.substr(0, end)) / name;
    if (candidate.is_absolute() && is_program(candidate)) return candidate;
    if (end == path.npos) break;
    path.remove_prefix(end + 1);
  }
  return {};
}

DialogResult choose_path(const std::string& start, DialogKind kind, const std::string& file_name,
                         std::stop_token stop) {
  const bool save = kind == DialogKind::save_workspace;
  const bool file = save || kind == DialogKind::open_workspace;
  std::string at = start_folder(start);
  if (!at.ends_with('/')) at += '/';
  if (save) at += file_name.empty() ? "nexus.code-workspace" : file_name;

  std::vector<std::string> args;
  fs::path tool = find_tool("zenity");
  if (!tool.empty()) {
    args = {"--file-selection", std::string("--title=") + dialog_title(kind), "--filename=" + at};
    if (!file) args.push_back("--directory");
    if (save) args.insert(args.end(), {"--save", "--confirm-overwrite"});
    if (file) args.push_back("--file-filter=Code workspace | *.code-workspace");
  } else {
    tool = find_tool("kdialog");
    if (tool.empty()) return {{}, "Install zenity or kdialog to choose folders."};
    args = {"--title", dialog_title(kind)};
    args.push_back(save ? "--getsavefilename" : file ? "--getopenfilename" : "--getexistingdirectory");
    args.push_back(at);
    if (file) args.push_back("*.code-workspace|Code workspace");
  }
  const auto out = run_tool(tool, std::move(args), stop);
  if (out.code == 0) return {out.text, {}};
  if (out.code == 1 || stop.stop_requested()) return {};   // cancelled
  return {{}, path_to_utf8(tool.filename()) + " could not show the dialog."};
}

#endif

DialogResult finished_path(DialogResult result, DialogKind kind) {
  std::string& path = result.chosen;
  if (path.ends_with('\n')) path.pop_back();
  while (path.size() > 1 && path.ends_with('/')) path.pop_back();
  if (path.empty() || path.front() != '/') {
    path.clear();
    return result;
  }
  if (kind == DialogKind::save_workspace && !path.ends_with(kExtension)) {
    // The dialog has asked only about the name without the extension.
    path += kExtension;
    std::error_code ignored;
    if (fs::exists(fs::symlink_status(path_from_utf8(path), ignored)))
      return {{}, "This file exists already: " + path};
  }
  return result;
}

// --- Clipboard image capture ---------------------------------------------------

ClipboardReadResult error_result(std::string_view message) {
  ClipboardReadResult result;
  result.status = ClipboardReadStatus::error;
  result.error = message;
  return result;
}

constexpr milliseconds kClipboardTime{2000};

// The PNG file that the clipboard has.
struct ClipboardPng {
  ClipboardReadStatus status = ClipboardReadStatus::none;
  std::string bytes;
  std::string_view error;
};

ClipboardPng png_of(Output out) {
  if (out.too_long) return {ClipboardReadStatus::error, {}, kErrorTooLargeBytes};
  if (out.code != 0 || out.text.empty()) return {ClipboardReadStatus::error, {}, kErrorClipboard};
  return {ClipboardReadStatus::image, std::move(out.text), {}};
}

#ifdef __APPLE__

ClipboardPng read_png() {
  const auto until = std::chrono::steady_clock::now() + kClipboardTime;
  const auto left = [&] {
    return std::max(milliseconds(1), std::chrono::duration_cast<milliseconds>(
                                         until - std::chrono::steady_clock::now()));
  };
  const auto types = run_tool(kOsascript, {"-e", "clipboard info"}, {}, 64 * 1024, left());
  if (types.code != 0 || types.text.find("PNGf") == types.text.npos) return {};
  // Prints «data PNGf8950...»: two digits for each byte.
  auto out = png_of(run_tool(kOsascript, {"-e", "the clipboard as «class PNGf»"}, {},
                             kMaxImageBytes * 2 + 64, left()));
  if (out.status != ClipboardReadStatus::image) return out;
  const auto begin = out.bytes.find("PNGf");
  if (begin == out.bytes.npos) return {ClipboardReadStatus::error, {}, kErrorClipboard};
  const std::string_view hex = std::string_view(out.bytes).substr(begin + 4);
  const auto digit = [](char ch) {
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
         : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
  };
  std::string bytes;
  bytes.reserve(hex.size() / 2);
  for (std::size_t i = 0; i + 1 < hex.size() && digit(hex[i]) >= 0 && digit(hex[i + 1]) >= 0; i += 2)
    bytes += static_cast<char>(digit(hex[i]) * 16 + digit(hex[i + 1]));
  out.bytes = std::move(bytes);
  return out;
}

#else

ClipboardPng read_png_with_tool() {
  const auto until = std::chrono::steady_clock::now() + kClipboardTime;
  const auto left = [&] {
    return std::max(milliseconds(1), std::chrono::duration_cast<milliseconds>(
                                         until - std::chrono::steady_clock::now()));
  };
  const auto vars = HostEnv::system().vars;
  const auto is_set = [&](const char* name) {
    const auto found = vars.find(name);
    return found != vars.end() && !found->second.empty();
  };
  fs::path tool = is_set("WAYLAND_DISPLAY") ? find_tool("wl-paste") : fs::path();
  std::vector<std::string> ask_types{"--list-types"}, ask_png{"--type", "image/png"};
  if (tool.empty() && is_set("DISPLAY")) {
    tool = find_tool("xclip");
    ask_types = {"-selection", "clipboard", "-o", "-t", "TARGETS"};
    ask_png = {"-selection", "clipboard", "-o", "-t", "image/png"};
  }
  if (tool.empty()) return {};
  // Fails too if the clipboard is empty.
  const auto types = run_tool(tool, ask_types, {}, 64 * 1024, left());
  if (types.code != 0) return {};
  const std::string lines = '\n' + types.text + '\n';
  if (lines.find("\nimage/png\n") == lines.npos) {
    if (lines.find("\nimage/") == lines.npos) return {};
    return {ClipboardReadStatus::error, {}, kErrorUnsupportedImage};
  }
  return png_of(run_tool(tool, ask_png, {}, kMaxImageBytes, left()));
}

ClipboardPng read_png() {
  // If Nexus itself owns the clipboard, the tool asks this very thread for it. So go on answering.
  ClipboardPng png;
  std::atomic<bool> finished = false;
  std::thread reader([&] {
    try {
      png = read_png_with_tool();
    } catch (const std::exception&) {
      png = {ClipboardReadStatus::error, {}, kErrorClipboard};
    }
    finished = true;
  });
  while (!finished) {
    if (glfwGetCurrentContext()) glfwPollEvents();
    std::this_thread::sleep_for(milliseconds(2));
  }
  reader.join();
  return png;
}

#endif

ClipboardReadResult read_clipboard_image_impl() {
  const auto png = read_png();
  if (png.status == ClipboardReadStatus::none) return {};
  if (png.status == ClipboardReadStatus::error) return error_result(png.error);
  std::string error;
  ClipboardReadResult result;
  std::uint32_t width = 0, height = 0;
  const auto* const bytes = reinterpret_cast<const unsigned char*>(png.bytes.data());
  if (!png_dimensions({bytes, png.bytes.size()}, width, height, error)) return error_result(error);

  // Written anew, as on Windows: so it is a whole image, without what others put into the file.
  Image image = LoadImageFromMemory(".png", bytes, static_cast<int>(png.bytes.size()));
  if (!image.data || image.width != static_cast<int>(width) || image.height != static_cast<int>(height)) {
    UnloadImage(image);
    return error_result(kErrorUnsupportedImage);
  }
  ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
  int size = 0;
  unsigned char* const encoded = ExportImageToMemory(image, ".png", &size);
  UnloadImage(image);
  if (!encoded || size <= 0) return error_result(kErrorClipboard);
  result.image.width = width;
  result.image.height = height;
  result.image.png.assign(encoded, encoded + size);
  MemFree(encoded);
  if (!validate_image(result.image, error)) return error_result(error.empty() ? kErrorClipboard : error);
  result.status = ClipboardReadStatus::image;
  return result;
}

}  // namespace

struct FolderDialog::State {
  DialogResult result;                 // written before `finished`
  std::atomic<bool> finished = false;
  std::jthread thread;                 // last, so that it ends first; that closes the dialog
};

void FolderDialog::open(void*, const std::string& start, DialogKind kind, const std::string& file_name) {
  if (active()) return;
  kind_ = kind;
  state_ = std::make_shared<State>();
  state_->thread = std::jthread([state = state_.get(), start, kind, file_name](std::stop_token stop) {
    try {
      state->result = finished_path(choose_path(start, kind, file_name, stop), kind);
    } catch (const std::exception&) {
      state->result = {{}, "The dialog could not be shown."};
    }
    state->finished = true;
  });
}

bool FolderDialog::active() const { return state_ && !state_->finished; }

std::optional<std::string> FolderDialog::take() {
  if (!state_ || !state_->finished) return std::nullopt;
  if (!state_->result.error.empty()) return std::nullopt;   // take_error has it
  std::string chosen = std::move(state_->result.chosen);
  state_.reset();
  if (chosen.empty()) return std::nullopt;
  return chosen;
}

std::string FolderDialog::take_error() {
  if (!state_ || !state_->finished || state_->result.error.empty()) return {};
  std::string error = std::move(state_->result.error);
  state_.reset();
  return error;
}

std::filesystem::path program_folder() {
  std::error_code error;
#ifdef __APPLE__
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
  const auto program = fs::canonical(path.c_str(), error);
#else
  const auto program = fs::read_symlink("/proc/self/exe", error);
#endif
  return error ? fs::path() : program.parent_path();
}

void open_link(const std::string& url) {
  std::string start = url.substr(0, 8);
  std::ranges::transform(start, start.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  if (!start.starts_with("http://") && !start.starts_with("https://")) return;
#ifdef __APPLE__
  start_detached("/usr/bin/open", {url});
#else
  if (const auto tool = find_tool("xdg-open"); !tool.empty()) start_detached(tool, {url});
#endif
}

void ask_attention(void*) {
  if (IsWindowFocused()) return;
  if (GLFWwindow* const window = glfwGetCurrentContext()) glfwRequestWindowAttention(window);
}

void style_title_bar(void*) {}   // the desktop decides

struct LiveMoveLoop::Impl {};
LiveMoveLoop::LiveMoveLoop(void*, std::function<void()>) {}
LiveMoveLoop::~LiveMoveLoop() = default;

ClipboardReadResult read_clipboard_image() {
  try {
    return read_clipboard_image_impl();
  } catch (const std::exception&) {
    return error_result(kErrorClipboard);
  }
}

}  // namespace nexus::app
