#pragma once
#include <app/screenshot_paste.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

// What the app needs from the desktop: win_shell.cpp on Windows, win_shell_posix.cpp elsewhere.
namespace nexus::app {

std::filesystem::path program_folder();
void style_title_bar(void* window);                 // dark, in the colours of the theme

void open_link(const std::string& url);              // in the user's browser; check it first
void ask_attention(void* window);                   // flashes the taskbar button unless in front

// Keeps the app updating and drawing while Windows runs its modal move/resize loop. Other systems
// have no such loop.
class LiveMoveLoop {
 public:
  LiveMoveLoop(void* window, std::function<void()> tick);
  ~LiveMoveLoop();
  LiveMoveLoop(const LiveMoveLoop&) = delete;
  LiveMoveLoop& operator=(const LiveMoveLoop&) = delete;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

enum class DialogKind { folder, add_folder, open_workspace, save_workspace };

// The system's dialog for a folder or a workspace file on its own thread, so that the app goes on drawing and
// Session::update keeps running while it is open.
class FolderDialog {
 public:
  // Nothing if already open. file_name: what save_workspace suggests.
  void open(void* owner, const std::string& start, DialogKind = DialogKind::folder,
            const std::string& file_name = {});
  bool active() const;
  DialogKind kind() const { return kind_; }         // of the last one that was opened
  std::optional<std::string> take();                // once, after something was chosen
  std::string take_error();                         // once, if no dialog could be shown
 private:
  struct State;
  std::shared_ptr<State> state_;
  DialogKind kind_ = DialogKind::folder;
};

// Image capture from the clipboard. Reads only; never modifies the clipboard.
enum class ClipboardReadStatus { none, image, error };

struct ClipboardReadResult {
  ClipboardReadStatus status = ClipboardReadStatus::none;
  ClipboardImage image;                 // status == image
  std::string error;                    // status == error; an exact constant above
};

ClipboardReadResult read_clipboard_image();
}
