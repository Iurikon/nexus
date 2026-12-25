#pragma once
#include <app/screenshot_paste.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

// What the app needs from Windows itself. Only win_shell.cpp includes windows.h.
namespace nexus::app {

std::filesystem::path program_folder();
void style_title_bar(void* window);                 // dark, in the colours of the theme

void open_link(const std::string& url);              // in the user's browser; check it first
void ask_attention(void* window);                   // flashes the taskbar button unless in front

// The system's folder dialog on its own thread, so that the app goes on drawing and
// Session::update keeps running while it is open.
class FolderDialog {
 public:
  void open(void* owner, const std::string& start_folder);   // nothing if already open
  bool active() const;
  std::optional<std::string> take();                // once, after a folder was chosen
 private:
  struct State;
  std::shared_ptr<State> state_;
};

// Image capture from the Windows clipboard. Reads only; never modifies the clipboard.
enum class ClipboardReadStatus { none, image, error };

struct ClipboardReadResult {
  ClipboardReadStatus status = ClipboardReadStatus::none;
  ClipboardImage image;                 // status == image
  std::string error;                    // status == error; an exact constant above
};

ClipboardReadResult read_clipboard_image();
}
