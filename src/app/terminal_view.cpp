#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#include <windows.h>

#include <app/terminal_view.h>
#include <app/theme.h>
#include <app/workspace_tools.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace nexus::app {
namespace {

using Cell = std::pair<int, int>;

std::filesystem::path powershell() {
  std::wstring directory(32768, L'\0');
  auto length = GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
  if (!length || length >= directory.size()) return {};
  directory.resize(length);
  return std::filesystem::path(directory) / L"WindowsPowerShell\\v1.0\\powershell.exe";
}

std::filesystem::path shell_directory(const std::filesystem::path& workspace) {
  const auto& path = workspace.native();
  if (path.size() < MAX_PATH) {
    if (path.starts_with(L"\\\\?\\UNC\\")) return L"\\\\" + path.substr(8);
    if (path.starts_with(L"\\\\?\\")) return path.substr(4);
  }
  return workspace;
}

std::pair<Cell, Cell> ordered(Cell a, Cell b) {
  return a <= b ? std::pair{a, b} : std::pair{b, a};
}

std::string selected_text(const TerminalScreen& screen, Cell start, Cell end) {
  const auto [low, high] = ordered(start, end);
  std::string result;
  for (int row = low.first; row <= high.first; ++row) {
    const auto& cells = screen.display_row(row);
    std::string text;
    const int first = row == low.first ? low.second : 0;
    const int last = row == high.first ? high.second + 1 : static_cast<int>(cells.size());
    for (int col = first; col < last && col < static_cast<int>(cells.size()); ++col) {
      const auto& cell = cells[col];
      if (!cell.continuation) text += cell.text.empty() ? " " : cell.text;
      else if (col == first && col > 0) text += cells[col - 1].text;
    }
    const auto last_text = text.find_last_not_of(' ');
    if (last_text != text.npos) result += text.substr(0, last_text + 1);
    if (row < high.first) result += '\n';
  }
  return result;
}

std::string paste_text(bool bracketed) {
  std::string text;
  if (const char* clipboard = ImGui::GetClipboardText()) {
    if (bracketed) text = "\x1b[200~";
    for (const char* c = clipboard; *c; ++c) {
      const auto byte = static_cast<unsigned char>(*c);
      if (byte == '\r' || byte == '\n') {
        text += '\r';
        if (byte == '\r' && c[1] == '\n') ++c;
      } else if (byte == '\t' || (byte >= 32 && byte != 127)) text += *c;
    }
    if (bracketed) text += "\x1b[201~";
  }
  return text;
}

void native_key(std::string& bytes, unsigned vk, int character, unsigned modifiers,
                bool keypad_enter = false) {
  const auto scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
  if ((scan & 0xFF00) != 0 || keypad_enter) modifiers |= ENHANCED_KEY;
  const auto prefix = "\x1b[" + std::to_string(vk) + ';' + std::to_string(scan & 0xFF) + ';' +
                      std::to_string(character) + ';';
  const auto suffix = ';' + std::to_string(modifiers) + ";1_";
  bytes += prefix + '1' + suffix;
  bytes += prefix + '0' + suffix;
}

}  // namespace

void TerminalView::draw(const std::filesystem::path& workspace) {
  const int frame = ImGui::GetFrameCount();
  if (last_drawn != frame - 1) {
    focus = true;
    sent_focus = false;
  }
  last_drawn = frame;
  const auto status = terminal.poll();
  if (!status.output.empty()) {
    const auto history = screen.history_size();
    screen.feed(status.output);
    if (screen.history_size() < history || history == 5000) {
      selection_start.reset();
      selection_end.reset();
    }
  }

  bool restart = false;
  if (started && status.phase == TerminalPhase::failed) {
    ImGui::TextColored(rgba(palette::error), "%s", status.error.c_str());
    restart = cut_button("Restart terminal", ButtonKind::normal);
  } else if (started && status.phase == TerminalPhase::exited) {
    ImGui::Text("Terminal exited (code %d)", status.exit_code.value_or(1));
    restart = cut_button("Restart terminal", ButtonKind::normal);
  } else if (!input_error.empty()) {
    ImGui::TextColored(rgba(palette::error), "%s", input_error.c_str());
  }

  ImGui::PushFont(fonts().mono, px(kMonoSize));
  const auto available = ImGui::GetContentRegionAvail();
  const float cell_width = ImGui::CalcTextSize("M").x;
  const float cell_height = ImGui::GetTextLineHeight();
  const auto& style = ImGui::GetStyle();
  const auto size = TerminalScreen::bounded_size({
      static_cast<int>((available.x - 2 * style.WindowPadding.x - style.ScrollbarSize) / cell_width),
      static_cast<int>((available.y - 2 * style.WindowPadding.y) / cell_height)});
  if (!started || restart) {
    screen = TerminalScreen(size);
    terminal.start({shell_directory(workspace), powershell(), {"-NoLogo", "-NoProfile"}}, size);
    started = true;
    focus = true;
    sent_focus = false;
    selection_start.reset();
    selection_end.reset();
    input_error.clear();
  } else if (size.rows != screen.size().rows || size.cols != screen.size().cols) {
    screen.resize(size);
    terminal.resize(size);
    selection_start.reset();
    selection_end.reset();
  }

  if (focus) ImGui::SetNextWindowFocus();
  if (ImGui::BeginChild("Terminal screen", {0, 0}, ImGuiChildFlags_Borders,
                       ImGuiWindowFlags_AlwaysVerticalScrollbar | ImGuiWindowFlags_NoNavInputs)) {
    focus = false;
    const auto origin = ImGui::GetCursorScreenPos();
    const int history = screen.history_size();
    const int total = history + size.rows;
    const bool following = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - cell_height;
    const auto mouse = ImGui::GetMousePos();
    const Cell pointing{
        std::clamp(static_cast<int>((mouse.y - origin.y) / cell_height), 0, total - 1),
        std::clamp(static_cast<int>((mouse.x - origin.x) / cell_width), 0, size.cols - 1)};
    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      ImGui::SetWindowFocus();
      selection_start = pointing;
      selection_end.reset();
    }
    if (selection_start && ImGui::IsMouseDragging(ImGuiMouseButton_Left) && ImGui::IsWindowFocused())
      selection_end = pointing;
    const bool selected = selection_start && selection_end;
    const auto selection = selected ? ordered(*selection_start, *selection_end) : std::pair<Cell, Cell>{};
    auto* drawing = ImGui::GetWindowDrawList();
    const auto foreground = ImGui::GetColorU32(ImGuiCol_Text);
    const auto background = ImGui::GetColorU32(ImGuiCol_ChildBg);
    const bool focused = ImGui::IsWindowFocused();
    const bool notify_focus = screen.report_focus() && focused && status.phase == TerminalPhase::running;
    if (screen.report_focus() && sent_focus != notify_focus) {
      terminal.write(notify_focus ? "\x1b[I" : "\x1b[O");
    }
    sent_focus = notify_focus;
    ImGuiListClipper clipper;
    clipper.Begin(total, cell_height);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto& cells = screen.display_row(row);
        const float y = origin.y + row * cell_height;
        for (int col = 0; col < size.cols; ++col) {
          const ImVec2 pos{origin.x + col * cell_width, y};
          const ImVec2 end{pos.x + cell_width, y + cell_height};
          const auto* cell = col < static_cast<int>(cells.size()) ? &cells[col] : nullptr;
          ImU32 fg = cell && cell->foreground ? packed(*cell->foreground) : foreground;
          ImU32 bg = cell && cell->background ? packed(*cell->background) : background;
          if (cell && cell->inverse) {
            std::swap(fg, bg);
            if ((fg & IM_COL32_A_MASK) == 0) fg = packed(palette::void_blue);
          }
          if (bg != background) drawing->AddRectFilled(pos, end, bg);
          if (selected && Cell{row, col} >= selection.first && Cell{row, col} <= selection.second)
            drawing->AddRectFilled(pos, end, ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
          if (cell && !cell->text.empty()) {
            drawing->AddText(pos, fg, cell->text.c_str());
            if (cell->bold) drawing->AddText({pos.x + 0.6f, pos.y}, fg, cell->text.c_str());
          }
          if (status.phase == TerminalPhase::running && screen.cursor_visible() &&
              row == history + screen.cursor_row() && col == screen.cursor_col()) {
            if (focused) drawing->AddRectFilled({pos.x, end.y - px(2)}, end, foreground);
            else drawing->AddRect(pos, end, foreground);
          }
        }
        ImGui::Dummy({size.cols * cell_width, cell_height - style.ItemSpacing.y});
      }
    }
    if ((following && !status.output.empty()) || restart) ImGui::SetScrollY(total * cell_height);

    if (focused) {
      const auto& io = ImGui::GetIO();
      const bool ctrl = io.KeyCtrl && !io.KeyAlt;
      if (ctrl && ImGui::IsKeyPressed(ImGuiKey_C, false) && selected)
        ImGui::SetClipboardText(selected_text(screen, selection.first, selection.second).c_str());
      if (status.phase == TerminalPhase::running) {
        // rlImGui gates character events on WantCaptureKeyboard, which a
        // focused NoNavInputs child does not set on its own.
        ImGui::SetNextFrameWantCaptureKeyboard(true);
        std::string bytes;
        if (ctrl && (ImGui::IsKeyPressed(ImGuiKey_V, false) || ImGui::IsKeyPressed(ImGuiKey_Insert, false))) {
          if (ImGui::IsKeyPressed(ImGuiKey_V, false)) bytes = paste_text(screen.bracketed_paste());
          else if (selected) ImGui::SetClipboardText(
              selected_text(screen, selection.first, selection.second).c_str());
        }
        if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Insert, false))
          bytes = paste_text(screen.bracketed_paste());
        if (ctrl && !io.KeyShift) {
          for (int i = 0; i < 26; ++i) {
            const auto key = static_cast<ImGuiKey>(ImGuiKey_A + i);
            if (key != ImGuiKey_V && (key != ImGuiKey_C || !selected) && ImGui::IsKeyPressed(key, false)) {
              if (screen.native_keys()) native_key(bytes, 'A' + i, i + 1, LEFT_CTRL_PRESSED);
              else bytes += static_cast<char>(i + 1);
            }
          }
        }
        if (!ctrl || io.KeyAlt) {
          for (const ImWchar c : io.InputQueueCharacters) {
            if (c < 32 || c == 127) continue;
            char utf8[5]{};
            ImTextCharToUtf8(utf8, c);
            bytes += utf8;
          }
        }
        const unsigned modifiers = (io.KeyShift ? SHIFT_PRESSED : 0) |
                                   (io.KeyAlt ? LEFT_ALT_PRESSED : 0) |
                                   (io.KeyCtrl ? LEFT_CTRL_PRESSED : 0);
        const auto send_key = [&](ImGuiKey k, unsigned vk, std::string_view sequence, int ch = 0) {
          if (ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, ImGui::GetCurrentWindow()->ID)) {
            if (screen.native_keys()) native_key(bytes, vk, ch, modifiers, k == ImGuiKey_KeypadEnter);
            else bytes += sequence;
          }
          ImGui::SetKeyOwner(k, ImGui::GetCurrentWindow()->ID);
        };
        send_key(ImGuiKey_Tab, VK_TAB, io.KeyShift ? "\x1b[Z" : "\t", '\t');
        send_key(ImGuiKey_Enter, VK_RETURN, "\r", '\r');
        send_key(ImGuiKey_KeypadEnter, VK_RETURN, "\r", '\r');
        send_key(ImGuiKey_Backspace, VK_BACK, "\x7f", '\b');
        send_key(ImGuiKey_Escape, VK_ESCAPE, "\x1b", 27);
        send_key(ImGuiKey_Delete, VK_DELETE, "\x1b[3~");
        send_key(ImGuiKey_Home, VK_HOME, "\x1b[H");
        send_key(ImGuiKey_End, VK_END, "\x1b[F");
        const auto arrow = [&](ImGuiKey k, unsigned vk, char letter) {
          std::string sequence = screen.application_cursor() ? "\x1bO" : "\x1b[";
          if (ctrl || io.KeyAlt || io.KeyShift) {
            sequence = "\x1b[1;";
            sequence += static_cast<char>('1' + io.KeyShift + 2 * io.KeyAlt + 4 * ctrl);
          }
          sequence += letter;
          send_key(k, vk, sequence);
        };
        arrow(ImGuiKey_UpArrow, VK_UP, 'A'); arrow(ImGuiKey_DownArrow, VK_DOWN, 'B');
        arrow(ImGuiKey_RightArrow, VK_RIGHT, 'C'); arrow(ImGuiKey_LeftArrow, VK_LEFT, 'D');
        if (io.KeyShift) {
          if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) ImGui::SetScrollY(ImGui::GetScrollY() - available.y);
          if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) ImGui::SetScrollY(ImGui::GetScrollY() + available.y);
        } else {
          send_key(ImGuiKey_PageUp, VK_PRIOR, "\x1b[5~");
          send_key(ImGuiKey_PageDown, VK_NEXT, "\x1b[6~");
        }
        if (!bytes.empty()) {
          input_error = terminal.write(bytes) ? "" : "Could not send terminal input";
          selection_start.reset();
          selection_end.reset();
          ImGui::SetScrollY(total * cell_height);
        }
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopFont();
}

void WorkspaceTools::draw_terminal() {
  if (files_.workspace().empty()) {
    ImGui::TextDisabled("Choose a workspace folder");
  } else if (!enabled_) {
    ImGui::TextDisabled("Terminal is unavailable in demo");
  } else {
    if (!terminal_) terminal_ = std::make_unique<TerminalView>();
    terminal_->draw(files_.workspace());
  }
}

}  // namespace nexus::app
