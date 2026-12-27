#include <app/terminal_view.h>
#include <app/native_key.h>
#include <app/office_ids.h>
#include <app/theme.h>
#include <app/workspace_model.h>
#include <app/workspace_tools.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace nexus::app {

TerminalView::TerminalView() : folder_id(next_folder_tool_id()) {}
namespace {

using Cell = std::pair<int, int>;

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

}  // namespace

void TerminalView::draw(const std::filesystem::path& workspace, bool take_focus) {
  const int frame = ImGui::GetFrameCount();
  if (last_drawn != frame - 1) {
    focus = take_focus;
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
    terminal.start(user_shell(workspace), size);
    started = true;
    if (restart) focus = true;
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
    // Another id when the workspace gets a second folder: a new window, scrolled to the top.
    const unsigned id = ImGui::GetCurrentWindow()->ID;
    const bool moved = window != 0 && window != id;
    window = id;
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
    if ((following && !status.output.empty()) || restart || moved) ImGui::SetScrollY(total * cell_height);

    if (focused) {
      const auto& io = ImGui::GetIO();
      const bool ctrl = io.KeyCtrl && !io.KeyAlt;
#ifdef __APPLE__
      // ImGui swaps the two keys here: `ctrl` is Command, for copy and paste.
      constexpr bool shared_keys = false;
      const bool control = io.KeySuper && !io.KeyAlt;
#else
      constexpr bool shared_keys = true;   // Ctrl+C and Ctrl+V are for Nexus and for the shell
      const bool control = ctrl;
#endif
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
#ifdef _WIN32
        const bool native = screen.native_keys();
#else
        constexpr bool native = false;
#endif
        if (control && !io.KeyShift) {
          for (int i = 0; i < 26; ++i) {
            const auto key = static_cast<ImGuiKey>(ImGuiKey_A + i);
            if ((!shared_keys || (key != ImGuiKey_V && (key != ImGuiKey_C || !selected))) && ImGui::IsKeyPressed(key, false)) {
              if (native) add_native_key(bytes, key, i + 1, io);
              else bytes += static_cast<char>(i + 1);
            }
          }
        }
        if ((!ctrl && !control) || io.KeyAlt) {
          for (const ImWchar c : io.InputQueueCharacters) {
            if (c < 32 || c == 127) continue;
            char utf8[5]{};
            ImTextCharToUtf8(utf8, c);
            bytes += utf8;
          }
        }
        const auto send_key = [&](ImGuiKey k, std::string_view sequence, int ch = 0) {
          if (ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, ImGui::GetCurrentWindow()->ID)) {
            if (native) add_native_key(bytes, k, ch, io);
            else bytes += sequence;
          }
          ImGui::SetKeyOwner(k, ImGui::GetCurrentWindow()->ID);
        };
        send_key(ImGuiKey_Tab, io.KeyShift ? "\x1b[Z" : "\t", '\t');
        send_key(ImGuiKey_Enter, "\r", '\r');
        send_key(ImGuiKey_KeypadEnter, "\r", '\r');
        send_key(ImGuiKey_Backspace, "\x7f", '\b');
        send_key(ImGuiKey_Escape, "\x1b", 27);
        send_key(ImGuiKey_Delete, "\x1b[3~");
        send_key(ImGuiKey_Home, "\x1b[H");
        send_key(ImGuiKey_End, "\x1b[F");
        const auto arrow = [&](ImGuiKey k, char letter) {
          std::string sequence = screen.application_cursor() ? "\x1bO" : "\x1b[";
          if (control || io.KeyAlt || io.KeyShift) {
            sequence = "\x1b[1;";
            sequence += static_cast<char>('1' + io.KeyShift + 2 * io.KeyAlt + 4 * control);
          }
          sequence += letter;
          send_key(k, sequence);
        };
        arrow(ImGuiKey_UpArrow, 'A'); arrow(ImGuiKey_DownArrow, 'B');
        arrow(ImGuiKey_RightArrow, 'C'); arrow(ImGuiKey_LeftArrow, 'D');
        if (io.KeyShift) {
          if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) ImGui::SetScrollY(ImGui::GetScrollY() - available.y);
          if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) ImGui::SetScrollY(ImGui::GetScrollY() + available.y);
        } else {
          send_key(ImGuiKey_PageUp, "\x1b[5~");
          send_key(ImGuiKey_PageDown, "\x1b[6~");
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

void WorkspaceTools::draw_terminal(bool take_focus) {
  const std::vector<WorkspaceFolder> folders = existing_folders(files_.folders());
  int chosen = 0;
  for (std::size_t i = 0; i < folders.size(); ++i) {
    if (folders[i].path == terminal_folder_) chosen = static_cast<int>(i);
  }
  const bool several = folders.size() > 1;
  if (several) {
    std::vector<std::string> names;
    for (const WorkspaceFolder& folder : folders) names.push_back(folder.name);
    folder_list(names, chosen);
  }
  const std::string folder = folders.empty() ? "" : folders[static_cast<std::size_t>(chosen)].path;
  terminal_folder_ = folder;
  const std::filesystem::path directory = files_.directory(folder);
  if (directory.empty() && (enabled_ || !several)) {
    ImGui::TextDisabled("Choose a workspace folder");
  } else if (!enabled_) {
    ImGui::TextDisabled("Terminal is unavailable in demo");
  } else {
    std::shared_ptr<TerminalView>& terminal = terminals_[folder];
    if (!terminal) terminal = std::make_shared<TerminalView>();
    if (several) ImGui::PushID(terminal->folder_id);
    terminal->draw(directory, take_focus);
    if (several) ImGui::PopID();
  }
}

}  // namespace nexus::app
