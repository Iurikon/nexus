#include <app/code_editor.h>
#include <app/office_ids.h>
#include <app/theme.h>
#include <app/worker.h>
#include <app/workspace_tools.h>

#if __has_include(<app/editor_tab.h>)
#include <app/editor_tab.h>
#endif

#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace nexus::app {
namespace {

#if __has_include(<app/editor_tab.h>)
constexpr const char* kEditorTitle = kEditorWindowName;
#else
// Must match kEditorWindowName in editor_tab.h so Panels can dock the window.
constexpr const char* kEditorTitle = "Code Editor";
#endif

enum class Syntax { plain, c_style, hash, json };

Syntax syntax_for(std::string_view path) {
  const auto dot = path.rfind('.');
  if (dot == path.npos) return Syntax::plain;
  std::string extension(path.substr(dot + 1));
  std::ranges::transform(extension, extension.begin(),
                         [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  constexpr std::string_view c_style[] = {
      "c", "cc", "cpp", "cxx", "h", "hpp", "hxx", "cs", "go", "java", "js", "jsx", "rs", "ts", "tsx"};
  constexpr std::string_view hash[] = {"cmake", "ps1", "py", "rb", "sh", "toml", "yaml", "yml"};
  if (std::ranges::find(c_style, extension) != std::end(c_style)) return Syntax::c_style;
  if (std::ranges::find(hash, extension) != std::end(hash)) return Syntax::hash;
  if (extension == "json" || extension == "jsonl") return Syntax::json;
  return Syntax::plain;
}

bool word(unsigned char ch) { return std::isalnum(ch) != 0 || ch == '_'; }

bool keyword(std::string_view token) {
  constexpr std::string_view names[] = {
      "False", "None", "True", "as", "auto", "bool", "break", "case", "catch", "char", "class",
      "const", "constexpr", "continue", "def", "do", "else", "enum", "export", "false", "float",
      "fn", "for", "from", "func", "function", "if", "impl", "import", "in", "int", "let",
      "match", "namespace", "new", "null", "nullptr", "private", "pub", "public", "return",
      "static", "struct", "switch", "template", "this", "throw", "trait", "true", "try", "type",
      "using", "var", "void", "while", "with", "yield"};
  return std::ranges::find(names, token) != std::end(names);
}

enum class Token { text, comment, string, number, keyword };

struct Span { std::size_t end; Token token; };

Span next_span(std::string_view line, std::size_t at, Syntax syntax, bool& block_comment) {
  const auto rest = line.substr(at);
  const auto first = static_cast<unsigned char>(rest.front());
  if (syntax == Syntax::plain) return {line.size(), Token::text};
  if (block_comment || (syntax == Syntax::c_style && rest.starts_with("/*"))) {
    const auto end = rest.find("*/", block_comment ? 0 : 2);
    block_comment = end == rest.npos;
    return {block_comment ? line.size() : at + end + 2, Token::comment};
  }
  if ((syntax == Syntax::c_style && rest.starts_with("//")) ||
      (syntax == Syntax::hash && first == '#')) return {line.size(), Token::comment};
  if (first == '"' || first == '\'' || (syntax == Syntax::c_style && first == 96)) {
    auto end = at + 1;
    while (end < line.size()) {
      if (line[end] == '\\' && end + 1 < line.size()) end += 2;
      else if (line[end++] == static_cast<char>(first)) break;
    }
    return {end, Token::string};
  }
  if (word(first)) {
    auto end = at + 1;
    while (end < line.size() && word(static_cast<unsigned char>(line[end]))) ++end;
    const auto token = line.substr(at, end - at);
    return {end, std::isdigit(first) ? Token::number : keyword(token) ? Token::keyword : Token::text};
  }
  // Keep the entire codepoint in a single draw span.
  auto end = at + 1;
  while (end < line.size() && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80) ++end;
  return {end, Token::text};
}

void draw_source(ImGuiWindow& child, ImGuiID input, std::string_view text,
                 Syntax syntax, float gutter, std::string_view search) {
  auto* draw = child.DrawList;
  const auto& style = ImGui::GetStyle();
  const float height = ImGui::GetTextLineHeight();
  const auto* state = ImGui::GetInputTextState(input);
  const float x = child.Pos.x + style.FramePadding.x;
  const float top = child.Pos.y + style.FramePadding.y - child.Scroll.y;
  const float left = x - (state && ImGui::GetActiveID() == input ? state->Scroll.x : 0);
  const auto clip = child.ClipRect;
  if (clip.Max.x <= x || clip.Max.y <= clip.Min.y) return;
  draw->PushClipRect({x, clip.Min.y}, clip.Max, false);
  bool comment = false;
  std::size_t start = 0;
  const std::array<std::uint32_t, 5> colors{
      palette::ivory, palette::syntax_type, palette::success, palette::gold_light, palette::violet_light};
  for (int index = 0; start <= text.size(); ++index) {
    const float y = top + index * height;
    if (y >= clip.Max.y) break;
    const auto newline = text.find('\n', start);
    const auto end = newline == text.npos ? text.size() : newline;
    const auto line = text.substr(start, end - start);
    const bool visible = y + height > clip.Min.y;
    if (visible && !search.empty()) {
      const auto* from = line.data();
      for (auto match = line.find(search); match != line.npos; match = line.find(search, match + search.size())) {
        const float x1 = left + ImGui::CalcTextSize(from, from + match).x;
        const float x2 = x1 + ImGui::CalcTextSize(from + match, from + match + search.size()).x;
        draw->AddRectFilled({x1, y + height - px(2)}, {x2, y + height}, packed(palette::gold));
      }
    }
    float position = left;
    for (std::size_t at = 0; at < line.size();) {
      const auto span = next_span(line, at, syntax, comment);
      if (visible && position < clip.Max.x) {
        const auto* first = line.data() + at;
        const auto* last = line.data() + span.end;
        // Bound each draw reservation even when the file contains one huge line.
        while (position < clip.Max.x && first < last) {
          const auto* limit = first + std::min<std::ptrdiff_t>(last - first, 2048);
          while (limit < last && (static_cast<unsigned char>(*limit) & 0xC0) == 0x80) ++limit;
          draw->AddText({position, y}, packed(colors[static_cast<std::size_t>(span.token)]), first, limit);
          position += ImGui::CalcTextSize(first, limit).x;
          first = limit;
        }
      }
      at = span.end;
    }
    start = end + 1;
  }
  draw->PopClipRect();

  draw->PushClipRect(clip.Min, {x, clip.Max.y}, false);
  const int first = std::max(0, static_cast<int>((clip.Min.y - top) / height));
  const int last = static_cast<int>((clip.Max.y - top) / height);
  const int count = 1 + static_cast<int>(std::ranges::count(text, '\n'));
  for (int line = first; line <= last && line < count; ++line) {
    const auto number = std::to_string(line + 1);
    const auto width = ImGui::CalcTextSize(number.c_str()).x;
    draw->AddText({child.Pos.x + gutter - width, top + line * height},
                  packed(palette::ivory_shade, 0.72f), number.c_str());
  }
  draw->PopClipRect();
}

void file_tree(CodeEditor& editor, FolderFiles& files, const std::string& path) {
  auto [it, fresh] = editor.folders.try_emplace(path);
  if (fresh) it->second.loading = check_on_worker(files.lister(path));
  if (check_ready(it->second.loading)) it->second.listing = it->second.loading.get();
  if (it->second.loading.valid()) {
    ImGui::TextDisabled("Loading...");
    return;
  }
  const auto& folder = it->second.listing;
  if (!folder.error.empty()) ImGui::TextWrapped("%s", folder.error.c_str());
  else if (folder.entries.empty()) ImGui::TextDisabled("No files");
  for (const auto& entry : folder.entries) {
    ImGui::PushID(entry.path.c_str());
    if (entry.directory) {
      const auto label = display_label(entry.name);
      if (ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth)) {
        file_tree(editor, files, entry.path);
        ImGui::TreePop();
      }
    } else {
      const auto label = display_label(entry.name);
      if (ImGui::Selectable(label.c_str(), editor.selected == entry.path) &&
          files.open_file(entry.path, editor.error) == ToolResult::ok) {
        editor.select_next = files.opened_path();
      }
    }
    ImGui::PopID();
  }
}

// With several folders each is a node of its own.
void workspace_tree(CodeEditor& editor, FolderFiles& files) {
  if (!files.several()) file_tree(editor, files, "");
  for (const WorkspaceFolder& folder : files.folders()) {
    ImGui::PushID(folder.name.c_str());
    const auto label = display_label(folder.name);
    if (folder.missing) {
      const float beside_the_arrow = files.several() ? ImGui::GetTreeNodeToLabelSpacing() : 0;
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + beside_the_arrow);
      ImGui::TextDisabled("%s (not found)", label.c_str());
      ImGui::SetItemTooltip("%s", folder.path.c_str());
    } else if (files.several()) {
      const bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth |
                                                             ImGuiTreeNodeFlags_DefaultOpen);
      ImGui::SetItemTooltip("%s", folder.path.c_str());
      if (open) {
        file_tree(editor, files, folder.name);
        ImGui::TreePop();
      }
    }
    ImGui::PopID();
  }
}

struct EditCallback {
  std::size_t last_size;
  int* selection;
  std::string_view query;
};

int edit_callback(ImGuiInputTextCallbackData* data) {
  const auto& callback = *static_cast<EditCallback*>(data->UserData);
  if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) {
    if (callback.last_size >= WorkspaceFiles::max_file_size &&
        data->SelectionStart == data->SelectionEnd) return 1;
    return 0;
  }
  if (*callback.selection >= 0) {
    const int first = std::clamp(*callback.selection, 0, data->BufTextLen);
    const int end = std::min(data->BufTextLen, first + static_cast<int>(callback.query.size()));
    data->SelectionStart = first;
    data->SelectionEnd = data->CursorPos = end;
    *callback.selection = -1;
  }
  return 0;
}

void find_match(CodeEditor& editor, const EditorDocument& doc, bool backwards) {
  if (editor.search.empty()) return;
  const auto pos = editor.search_offset;
  auto match = std::string::npos;
  if (backwards) {
    if (pos != 0) match = doc.text.rfind(editor.search, pos < 0 ? doc.text.npos : pos - 1);
    if (match == doc.text.npos) match = doc.text.rfind(editor.search);
  } else {
    match = doc.text.find(editor.search, static_cast<std::size_t>(pos + 1));
    if (match == doc.text.npos) match = doc.text.find(editor.search);
  }
  editor.search_offset = match == doc.text.npos ? -1 : static_cast<int>(match);
  editor.select_at = editor.search_offset;
}

void draw_buffer(CodeEditor& editor, FolderFiles& files, const EditorDocument& document) {
  bool next = false, previous = false;
  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S)) files.save_file(document.path, editor.error);
  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_F)) {
    editor.search_open = true;
    editor.search_focus = true;
  }
  next = ImGui::Shortcut(ImGuiKey_F3);
  previous = ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_F3);
  if (editor.search_open) {
    if (editor.search_focus) {
      ImGui::SetKeyboardFocusHere();
      editor.search_focus = false;
    }
    ImGui::SetNextItemWidth(std::max(px(64), ImGui::GetContentRegionAvail().x - px(262)));
    const bool entered = ImGui::InputTextWithHint("##find", "Find in file", &editor.search,
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited()) editor.search_offset = -1;
    ImGui::SameLine();
    previous |= cut_button("Previous", ButtonKind::normal);
    ImGui::SameLine();
    next |= cut_button("Next", ButtonKind::normal) || entered;
    ImGui::SameLine();
    if (cut_button("Close##find", ButtonKind::normal)) {
      editor.search_open = false;
      editor.search.clear();
      editor.search_offset = -1;
    }
  }
  if (previous || next) find_match(editor, document, previous);
  if (editor.search_open && !editor.search.empty() && document.text.find(editor.search) == document.text.npos)
    ImGui::TextDisabled("No matches");

  ImGui::PushFont(fonts().mono, px(kMonoSize));
  const float gutter = ImGui::CalcTextSize("9999999").x;
  auto padding = ImGui::GetStyle().FramePadding;
  padding.x += gutter;
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, padding);
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{0, 0, 0, 0});

  // Let ImGui own editing, undo, IME and selection. Its child owns the scroll
  // offset that the gutter and syntax layer use for the same visible rows.
  auto* parent = ImGui::GetCurrentWindow();
  const int children = parent->DC.ChildWindows.Size;
  const auto input = ImGui::GetID("##source");
  const bool select = editor.select_at >= 0;
  if (select) ImGui::SetKeyboardFocusHere();
  auto text = document.text;
  EditCallback callback{text.size(), &editor.select_at, editor.search};
  if (ImGui::InputTextMultiline("##source", &text, {-1, -1},
                                ImGuiInputTextFlags_AllowTabInput |
                                ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_CallbackAlways,
                                edit_callback, &callback)) {
    if (!files.edit_file(document.path, text)) {
      editor.error = "File exceeds 2 MiB";
      ImGui::ClearActiveID();
    }
  }
  ImGui::PopStyleColor();
  if (auto* state = ImGui::GetInputTextState(input); select && editor.select_at < 0 && state) {
    state->CursorFollow = true;
    state->CursorCenterY = true;
  }
  if (parent->DC.ChildWindows.Size > children) {
    auto* child = parent->DC.ChildWindows.back();
    draw_source(*child, input, document.text, syntax_for(document.path), gutter, editor.search);
  }
  ImGui::PopStyleVar();
  ImGui::PopFont();
}

void close_buffers(FolderFiles& files) {
  while (!files.documents().empty()) {
    std::string ignored;
    const auto path = files.documents().back().path;
    files.close_file(path, DirtyChoice::discard, ignored);
  }
}

}  // namespace

void CodeEditor::draw(FolderFiles& files, bool& open, bool enabled, int slot) {
  if (!open) return;
  // A dirty editor is a docked tab whose close prompt is still open: asking
  // ImGui to keep the tab alive lets the prompt settle before the tab leaves.
  ImGuiWindowFlags window_flags = ImGuiWindowFlags_None;
  if (files.has_dirty()) window_flags |= ImGuiWindowFlags_UnsavedDocument;
  bool requested_open = true;
  const bool visible = ImGui::Begin(kEditorTitle, &requested_open, window_flags);
  std::optional<OfficeIds> ids(std::in_place, slot);
  if (!requested_open) {
    if (files.has_dirty()) close_window = true;
    else {
      close_buffers(files);
      open = false;
    }
  }

  if (visible && open) {
    if (!enabled) ImGui::TextDisabled("Code Editor is unavailable in demo");
    else if (!files.usable()) ImGui::TextDisabled("Choose a workspace folder");
    else {
      const float width = ImGui::GetContentRegionAvail().x;
      const float tree_width = std::clamp(width * 0.28f, px(66), px(255));
      if (ImGui::BeginChild("Workspace files", {tree_width, 0}, ImGuiChildFlags_Borders |
                                                               ImGuiChildFlags_ResizeX)) {
        if (cut_button("Refresh files", ButtonKind::normal)) folders.clear();
        workspace_tree(*this, files);
      }
      ImGui::EndChild();
      ImGui::SameLine();
      if (ImGui::BeginChild("Edit buffers", {0, 0})) {
        const auto current = files.find_document(selected);
        ImGui::BeginDisabled(!current || !files.documents()[*current].dirty);
        if (cut_button("Save", ButtonKind::normal)) files.save_file(selected, error);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!current);
        if (cut_button("Reload", ButtonKind::normal)) {
          if (current && files.documents()[*current].dirty) {
            reload_tab = selected;
            ImGui::OpenPopup("Reload file?");
          } else {
            files.reload_file(selected, error);
          }
        }
        ImGui::EndDisabled();
        if (!error.empty()) ImGui::TextColored(rgba(palette::error), "%s", error.c_str());
        if (files.documents().empty()) {
          selected.clear();
          ImGui::TextDisabled("Open a workspace file");
        }
        std::string closed;
        if (begin_tabs("Documents", ImGuiTabBarFlags_FittingPolicyScroll)) {
          for (const auto& doc : files.documents()) {
            bool tab_open = true;
            ImGuiTabItemFlags flags = doc.dirty ? ImGuiTabItemFlags_NoAssumedClosure : ImGuiTabItemFlags_None;
            if (doc.path == select_next) flags |= ImGuiTabItemFlags_SetSelected;
            // Windows filenames may contain ImGui's separator. Keep the
            // displayed path distinct from the stable ID (ImHashData ignores "###").
            const auto label = display_label(doc.path) + (doc.dirty ? " *" : "") +
                               "###" + std::to_string(ImHashData(doc.path.data(), doc.path.size()));
            if (ImGui::BeginTabItem(label.c_str(), &tab_open, flags)) {
              if (selected != doc.path) {
                selected = doc.path;
                search_offset = select_at = -1;
              }
              draw_buffer(*this, files, doc);
              ImGui::EndTabItem();
            }
            if (!tab_open) closed = doc.path;
          }
          end_tabs();
        }
        select_next.clear();
        if (!closed.empty() && files.close_file(closed, std::nullopt, error) == ToolResult::needs_decision) {
          close_tab = closed;
          ImGui::OpenPopup("Save unsaved file?");
        }
        if (ImGui::BeginPopupModal("Save unsaved file?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
          ImGui::TextWrapped("Save changes to %s?", close_tab.c_str());
          if (!error.empty()) ImGui::TextColored(rgba(palette::error), "%s", error.c_str());
          if (cut_button("Save", ButtonKind::normal) && files.close_file(close_tab, DirtyChoice::save_all, error) == ToolResult::ok)
            ImGui::CloseCurrentPopup();
          ImGui::SameLine();
          if (cut_button("Discard", ButtonKind::normal)) {
            files.close_file(close_tab, DirtyChoice::discard, error);
            ImGui::CloseCurrentPopup();
          }
          ImGui::SameLine();
          if (cut_button("Cancel", ButtonKind::normal) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            select_next = close_tab;
            ImGui::CloseCurrentPopup();
          }
          ImGui::EndPopup();
        }
        if (ImGui::BeginPopupModal("Reload file?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
          ImGui::TextWrapped("Discard unsaved changes and reload %s?", reload_tab.c_str());
          if (!error.empty()) ImGui::TextColored(rgba(palette::error), "%s", error.c_str());
          if (cut_button("Discard and reload", ButtonKind::normal) && files.reload_file(reload_tab, error) == ToolResult::ok)
            ImGui::CloseCurrentPopup();
          ImGui::SameLine();
          if (cut_button("Cancel", ButtonKind::normal) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
          ImGui::EndPopup();
        }
      }
      ImGui::EndChild();
    }
  }

  if (close_window && !ImGui::IsPopupOpen("Close Code Editor?")) ImGui::OpenPopup("Close Code Editor?");
  if (ImGui::BeginPopupModal("Close Code Editor?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("Save changes before closing the editor?");
    if (!error.empty()) ImGui::TextColored(rgba(palette::error), "%s", error.c_str());
    std::optional<DirtyChoice> choice;
    if (cut_button("Save All", ButtonKind::normal)) choice = DirtyChoice::save_all;
    ImGui::SameLine();
    if (cut_button("Discard", ButtonKind::normal)) choice = DirtyChoice::discard;
    ImGui::SameLine();
    if (cut_button("Cancel", ButtonKind::normal) || ImGui::IsKeyPressed(ImGuiKey_Escape)) choice = DirtyChoice::cancel;
    if (choice && files.resolve_dirty(*choice, error) != ToolResult::error) {
      if (*choice != DirtyChoice::cancel) {
        close_buffers(files);
        open = false;
      }
      close_window = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ids.reset();
  ImGui::End();
}

void WorkspaceTools::draw_editor(bool& open, int slot) {
  if (!open) return;
  if (!editor_) editor_ = std::make_unique<CodeEditor>();
  editor_->draw(files_, open, enabled_, slot);
}

}  // namespace nexus::app
