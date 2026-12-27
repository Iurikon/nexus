#include <app/native_key.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nexus::app {
namespace {

unsigned virtual_key(ImGuiKey key) {
  if (key >= ImGuiKey_A && key <= ImGuiKey_Z) return static_cast<unsigned>('A' + (key - ImGuiKey_A));
  switch (key) {
    case ImGuiKey_Tab: return VK_TAB;
    case ImGuiKey_Enter:
    case ImGuiKey_KeypadEnter: return VK_RETURN;
    case ImGuiKey_Backspace: return VK_BACK;
    case ImGuiKey_Escape: return VK_ESCAPE;
    case ImGuiKey_Delete: return VK_DELETE;
    case ImGuiKey_Home: return VK_HOME;
    case ImGuiKey_End: return VK_END;
    case ImGuiKey_UpArrow: return VK_UP;
    case ImGuiKey_DownArrow: return VK_DOWN;
    case ImGuiKey_RightArrow: return VK_RIGHT;
    case ImGuiKey_LeftArrow: return VK_LEFT;
    case ImGuiKey_PageUp: return VK_PRIOR;
    case ImGuiKey_PageDown: return VK_NEXT;
    default: return 0;
  }
}

}  // namespace

void add_native_key(std::string& bytes, ImGuiKey key, int character, const ImGuiIO& io) {
  const unsigned vk = virtual_key(key);
  unsigned modifiers = (io.KeyShift ? SHIFT_PRESSED : 0) | (io.KeyAlt ? LEFT_ALT_PRESSED : 0) |
                       (io.KeyCtrl ? LEFT_CTRL_PRESSED : 0);
  const auto scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
  if ((scan & 0xFF00) != 0 || key == ImGuiKey_KeypadEnter) modifiers |= ENHANCED_KEY;
  const auto prefix = "\x1b[" + std::to_string(vk) + ';' + std::to_string(scan & 0xFF) + ';' +
                      std::to_string(character) + ';';
  const auto suffix = ';' + std::to_string(modifiers) + ";1_";
  bytes += prefix + '1' + suffix;
  bytes += prefix + '0' + suffix;
}

}  // namespace nexus::app
