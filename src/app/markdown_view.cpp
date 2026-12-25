#include <app/markdown_view.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <app/markdown.h>
#include <app/theme.h>
#include <app/win_shell.h>

namespace nexus::app {
namespace {

using namespace palette;
namespace md = markdown;

// What is worth keeping of a code text between frames.
struct CodeText {
  std::vector<std::size_t> lines;           // where each line begins
  std::vector<md::Token> tokens;
  float width = 0;                          // of the longest line, in real pixels
  int last_frame = 0;
};

md::Cache g_documents;
std::unordered_map<std::uint64_t, CodeText> g_code;
std::unordered_map<std::uint64_t, bool> g_json;
ImGuiID g_pressed_link = 0;

std::uint64_t text_hash(std::string_view text, std::string_view language = {}) {
  return std::hash<std::string_view>{}(text) * 31 + std::hash<std::string_view>{}(language) +
         text.size();
}

std::string_view line_of(const CodeText& code, std::string_view text, std::size_t line) {
  const std::size_t begin = code.lines[line];
  const std::size_t end = line + 1 < code.lines.size() ? code.lines[line + 1] - 1 : text.size();
  return text.substr(begin, end - begin);
}

float text_width(std::string_view text) {
  return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
}

// The font of the caller decides the width, so it has to be the code font.
const CodeText& code_text(std::string_view text, std::string_view language) {
  const int frame = ImGui::GetFrameCount();
  const std::uint64_t key = text_hash(text, language);
  if (const auto known = g_code.find(key); known != g_code.end()) {
    known->second.last_frame = frame;
    return known->second;
  }
  if (g_code.size() >= 256) {
    std::erase_if(g_code, [frame](const auto& entry) { return entry.second.last_frame + 60 < frame; });
  }
  CodeText& code = g_code[key];
  code.last_frame = frame;
  code.lines.push_back(0);
  for (std::size_t at = text.find('\n'); at != std::string_view::npos; at = text.find('\n', at + 1)) {
    code.lines.push_back(at + 1);
  }
  for (std::size_t i = 0; i < code.lines.size(); ++i) {
    code.width = std::max(code.width, text_width(line_of(code, text, i)));
  }
  if (!language.empty()) code.tokens = md::highlight(language, text);
  return code;
}

ImU32 token_colour(md::TokenKind kind) {
  switch (kind) {
    case md::TokenKind::keyword: return packed(violet_light);
    case md::TokenKind::string:
    case md::TokenKind::added: return packed(success);
    case md::TokenKind::number: return packed(gold);
    case md::TokenKind::comment: return packed(ivory_shade, 0.75f);
    case md::TokenKind::removed: return packed(palette::error);
    case md::TokenKind::hunk: return packed(cyan);
    case md::TokenKind::plain: break;
  }
  return packed(ivory);
}

void draw_code_lines(const CodeText& code, std::string_view text, ImVec2 at, float line_h) {
  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float top = list->GetClipRectMin().y, bottom = list->GetClipRectMax().y;
  const auto count = static_cast<std::ptrdiff_t>(code.lines.size());
  const auto row_at = [&](float y) {
    return std::clamp(static_cast<std::ptrdiff_t>(std::floor((y - at.y) / line_h)), std::ptrdiff_t{0}, count);
  };
  const std::ptrdiff_t last = row_at(bottom + line_h);
  for (std::ptrdiff_t i = row_at(top); i < last; ++i) {
    const auto row = static_cast<std::size_t>(i);
    const std::string_view line = line_of(code, text, row);
    if (line.empty()) continue;
    const std::size_t begin = code.lines[row], end = begin + line.size();
    ImVec2 pen{at.x, at.y + static_cast<float>(i) * line_h};
    const auto put = [&](std::size_t from, std::size_t to, ImU32 colour) {
      if (from >= to) return;
      const std::string_view part = text.substr(from, to - from);
      list->AddText(pen, colour, part.data(), part.data() + part.size());
      if (to < end) pen.x += text_width(part);
    };
    auto token = std::ranges::partition_point(
        code.tokens, [begin](const md::Token& item) { return item.end <= begin; });
    std::size_t done = begin;
    for (; token != code.tokens.end() && token->begin < end; ++token) {
      const std::size_t from = std::max(token->begin, done), to = std::min(token->end, end);
      put(done, from, packed(ivory));
      put(from, to, token_colour(token->kind));
      done = std::max(done, to);
    }
    put(done, end, packed(ivory));
  }
}

void code_box(std::string_view text, std::string_view language, bool header, float width,
              float max_height) {
  const float pad = std::round(px(10));
  const ImVec2 at = ImGui::GetCursorScreenPos();
  width = std::max(width, px(60));
  ImGui::PushFont(nullptr, kSmallSize);
  const float header_h = header ? std::ceil(ImGui::GetTextLineHeight() + px(8)) : 0;
  ImGui::PopFont();

  ImGui::PushFont(fonts().mono, kMonoSize);
  const CodeText& code = code_text(text, language);
  const float line_h = std::ceil(ImGui::GetTextLineHeight() * 1.12f);
  const float inner_w = std::ceil(code.width + 2 * pad);
  const float inner_h = std::ceil(line_h * static_cast<float>(code.lines.size()) + 2 * pad);
  float body_h = inner_h;
  if (inner_w > width) body_h += ImGui::GetStyle().ScrollbarSize;
  if (max_height > 0) body_h = std::min(body_h, std::ceil(max_height));

  ImDrawList* const list = ImGui::GetWindowDrawList();
  const ImVec2 max{at.x + width, at.y + header_h + body_h};
  list->AddRectFilled(at, max, packed(void_blue));
  ImGui::BeginGroup();
  if (header) {
    list->AddRectFilled(at, {max.x, at.y + header_h}, packed(navy, 0.45f));
    ImGui::PushFont(fonts().text, kSmallSize);
    const float text_y = at.y + (header_h - ImGui::GetTextLineHeight()) / 2;
    const char* const copy = "Copy";
    const float copy_w = ImGui::CalcTextSize(copy).x + 2 * pad;
    list->AddText({at.x + pad, text_y}, packed(ivory_shade, 0.8f),
                  fit_text(language.empty() ? "text" : language, width - copy_w - 2 * pad).c_str());
    ImGui::SetCursorScreenPos({max.x - copy_w, at.y});
    if (ImGui::InvisibleButton("copy", {copy_w, header_h}, ImGuiButtonFlags_EnableNav)) {
      ImGui::SetClipboardText(std::string(text).c_str());
    }
    const bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
    ImGui::SetItemTooltip("Copy this block");
    list->AddText({max.x - copy_w + pad, text_y}, packed(hot ? gold : gold_light, hot ? 1.0f : 0.8f), copy);
    ImGui::PopFont();
    ImGui::SetCursorScreenPos({at.x, at.y + header_h});
  }
  // Without lines out of sight the child has nothing to scroll, so the wheel moves its parent.
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  if (ImGui::BeginChild("lines", {width, body_h}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoSavedSettings |
                            ImGuiWindowFlags_NoBackground)) {
    const ImVec2 start = ImGui::GetCursorScreenPos();
    draw_code_lines(code, text, {start.x + pad, start.y + pad}, line_h);
    ImGui::Dummy({inner_w, inner_h});
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::EndGroup();
  ImGui::PopFont();
  list->AddRect(at, max, packed(navy));
}

// --- Text ---

struct TextLook {
  ImFont* font = nullptr;
  float size = kTextSize;
  std::uint32_t colour = ivory;
};

// A run of characters that is not split further, unless it is wider than the line.
struct Piece {
  std::string_view text;
  const md::Span* span = nullptr;
  ImFont* font = nullptr;
  float size = 0;                           // real pixels
  float x = 0, y = 0, width = 0, inset = 0; // inset: room before the characters
  bool space = false;
};

struct Layout {
  std::vector<Piece> pieces;
  float width = 0, height = 0, line = 0;
};

float measure(const Piece& piece, std::string_view text) {
  return piece.font->CalcTextSizeA(piece.size, FLT_MAX, 0, text.data(), text.data() + text.size()).x;
}

std::size_t next_character(std::string_view text, std::size_t at) {
  ++at;
  while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) ++at;
  return at;
}

Layout lay_out(const std::vector<md::Span>& spans, const TextLook& look, float wrap) {
  Layout layout;
  layout.line = std::ceil(px(look.size) * 1.22f);
  float x = 0, y = 0;
  std::vector<Piece> spaces, word;
  float spaces_w = 0, word_w = 0;

  const auto new_line = [&] {
    x = 0;
    y += layout.line;
  };
  const auto place = [&](Piece piece) {
    piece.x = x;
    piece.y = y;
    x += piece.width;
    layout.width = std::max(layout.width, x);
    layout.pieces.push_back(piece);
  };
  const auto end_word = [&] {
    if (word.empty()) return;
    if (x > 0 && x + spaces_w + word_w > wrap) {
      new_line();                           // the spaces at a line end are dropped
    } else {
      for (const Piece& piece : spaces) place(piece);
    }
    spaces.clear();
    spaces_w = 0;
    for (const Piece& piece : word) {
      if (x + piece.width <= wrap || word_w <= wrap) {
        place(piece);
        continue;
      }
      // Too long for any line: as many characters as fit, at least one.
      std::string_view rest = piece.text;
      while (!rest.empty()) {
        std::size_t count = 0;
        float used = piece.inset;
        while (count < rest.size()) {
          const std::size_t next = next_character(rest, count);
          const float more = measure(piece, rest.substr(count, next - count));
          if (x + used + more > wrap && (count > 0 || x > 0)) break;
          used += more;
          count = next;
        }
        if (count > 0) {
          Piece part = piece;
          part.text = rest.substr(0, count);
          part.width = used;
          place(part);
          rest.remove_prefix(count);
        }
        if (!rest.empty()) new_line();
      }
    }
    word.clear();
    word_w = 0;
  };

  for (const md::Span& span : spans) {
    if (span.line_break) {
      end_word();
      spaces.clear();
      spaces_w = 0;
      new_line();
      continue;
    }
    const bool code = (span.style & md::code) != 0;
    Piece piece;
    piece.span = &span;
    piece.font = code ? fonts().mono : span.style & md::bold ? fonts().strong : look.font;
    piece.size = std::round(px(code ? look.size * 14 / kTextSize : look.size));   // sharper glyphs
    for (std::size_t at = 0; at < span.text.size();) {
      piece.space = span.text[at] == ' ' || span.text[at] == '\t';
      std::size_t end = at;
      while (end < span.text.size() && (span.text[end] == ' ' || span.text[end] == '\t') == piece.space) ++end;
      piece.text = std::string_view(span.text).substr(at, end - at);
      piece.inset = code && at == 0 ? px(3) : 0;
      piece.width = piece.inset + measure(piece, piece.text) +
                    (code && end == span.text.size() ? px(3) : 0);
      if (piece.space) {
        end_word();
        spaces.push_back(piece);
        spaces_w += piece.width;
      } else {
        word.push_back(piece);
        word_w += piece.width;
      }
      at = end;
    }
  }
  end_word();
  layout.height = y + layout.line;
  return layout;
}

void draw_layout(const Layout& layout, const TextLook& look) {
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::Dummy({layout.width, layout.height});
  if (!ImGui::IsItemVisible()) return;

  const std::string* hovered = nullptr;
  if (ImGui::IsItemHovered()) {
    const ImVec2 mouse = ImGui::GetMousePos();
    for (const Piece& piece : layout.pieces) {
      if (!piece.span->link.empty() && mouse.x >= at.x + piece.x && mouse.x < at.x + piece.x + piece.width &&
          mouse.y >= at.y + piece.y && mouse.y < at.y + piece.y + layout.line) {
        hovered = &piece.span->link;
      }
    }
  }
  if (hovered) {
    const ImGuiID id = ImGui::GetID(hovered->c_str());
    const bool opens = md::openable_link(*hovered);
    ImGui::SetTooltip("%s%s", hovered->c_str(), opens ? "" : "\nThis link cannot be opened from here");
    if (opens) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) g_pressed_link = id;
      if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && g_pressed_link == id) open_link(*hovered);
    }
  }

  ImDrawList* const list = ImGui::GetWindowDrawList();
  const float clip_top = list->GetClipRectMin().y, clip_bottom = list->GetClipRectMax().y;
  for (const Piece& piece : layout.pieces) {
    const float top = at.y + piece.y, bottom = top + layout.line, left = at.x + piece.x;
    if (bottom < clip_top || top > clip_bottom) continue;
    const md::Span& span = *piece.span;
    const bool linked = !span.link.empty();
    if (span.style & md::code) {
      list->AddRectFilled({left, top + px(1)}, {left + piece.width, bottom - px(1)}, packed(void_blue));
    }
    const ImU32 colour = packed(linked                    ? cyan
                                : span.style & md::italic ? violet_light
                                : span.style & md::code   ? gold_light
                                                          : look.colour);
    const float text_y = std::round(top + (layout.line - piece.size * 1.2f) / 2);
    list->AddText(piece.font, piece.size, {left + piece.inset, text_y}, colour, piece.text.data(),
                  piece.text.data() + piece.text.size());
    if (span.style & md::strike) {
      const float y = std::round((top + bottom) / 2) + 0.5f;
      list->AddLine({left, y}, {left + piece.width, y}, colour, std::max(1.0f, px(1)));
    }
    if (linked && hovered && span.link == *hovered) {
      const float y = std::round(bottom - px(2)) + 0.5f;
      list->AddLine({left, y}, {left + piece.width, y}, colour, std::max(1.0f, px(1)));
    }
  }
}

// --- Blocks ---

void draw_blocks(const std::vector<md::Block>& blocks, std::uint32_t colour, float width);

void draw_list(const md::Block& block, std::uint32_t colour, float width) {
  int number = block.level;
  float indent = px(18);
  if (block.ordered) {
    const std::string last = std::to_string(number + static_cast<int>(block.children.size()) - 1) + ".";
    indent = std::max(indent, ImGui::CalcTextSize(last.c_str()).x + px(7));
  }
  const float line = std::ceil(px(kTextSize) * 1.22f);
  int id = 0;
  for (const md::Block& item : block.children) {
    ImGui::PushID(id++);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* const list = ImGui::GetWindowDrawList();
    const ImVec2 centre{std::round(at.x + px(7)), std::round(at.y + line / 2)};
    if (item.checked) {                     // drawn, because nobody can tick it here
      const float r = px(5.5f);
      list->AddRect({centre.x - r, centre.y - r}, {centre.x + r, centre.y + r}, packed(gold_deep), 0, 0,
                    std::max(1.0f, px(1.3f)));
      if (*item.checked) {
        list->PathLineTo({centre.x - r * 0.55f, centre.y});
        list->PathLineTo({centre.x - r * 0.1f, centre.y + r * 0.45f});
        list->PathLineTo({centre.x + r * 0.6f, centre.y - r * 0.5f});
        list->PathStroke(packed(success), 0, px(1.8f));
      }
    } else if (block.ordered) {
      const std::string text = std::to_string(number) + ".";
      list->AddText({at.x + indent - px(6) - ImGui::CalcTextSize(text.c_str()).x,
                     std::round(at.y + (line - px(kTextSize) * 1.2f) / 2)},
                    packed(gold), text.c_str());
    } else {
      draw_gem(list, centre, px(4), packed(gold_deep));
    }
    ++number;
    ImGui::Indent(indent);
    if (item.children.empty()) {
      ImGui::Dummy({0, line});
    } else {
      draw_blocks(item.children, colour, width - indent);
    }
    ImGui::Unindent(indent);
    ImGui::PopID();
  }
}

void draw_table(const md::Block& block, std::uint32_t colour, float width) {
  if (block.rows.empty() || block.rows.front().empty()) return;
  const std::size_t columns = block.rows.front().size();
  const ImVec2 cell = ImGui::GetStyle().CellPadding;
  const float widest = std::max(px(120), std::min(width * 0.6f, px(360)));
  std::vector<std::vector<Layout>> rows;
  std::vector<float> widths(columns, px(20));
  float height = px(2);
  for (std::size_t r = 0; r < block.rows.size(); ++r) {
    const TextLook look{r == 0 ? fonts().strong : fonts().text, kTextSize, r == 0 ? gold_light : colour};
    std::vector<Layout>& row = rows.emplace_back();
    float row_h = 0;
    for (std::size_t c = 0; c < columns && c < block.rows[r].size(); ++c) {
      row.push_back(lay_out(block.rows[r][c], look, widest));
      widths[c] = std::max(widths[c], std::ceil(row.back().width));
      row_h = std::max(row_h, row.back().height);
    }
    height += row_h + 2 * cell.y;
  }
  float total = 1;
  for (const float column : widths) total += column + 2 * cell.x + 1;
  ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit |
                          ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_NoKeepColumnsVisible;
  ImVec2 size{total, 0};
  if (total > width) {
    flags |= ImGuiTableFlags_ScrollX;
    size = {width, std::ceil(height + ImGui::GetStyle().ScrollbarSize + px(2))};
  }
  ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, rgba(gold_deep, 0.55f));
  ImGui::PushStyleColor(ImGuiCol_TableBorderLight, rgba(gold_deep, 0.35f));
  if (ImGui::BeginTable("table", static_cast<int>(columns), flags, size)) {
    for (std::size_t c = 0; c < columns; ++c) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, widths[c]);
    }
    for (std::size_t r = 0; r < rows.size(); ++r) {
      ImGui::TableNextRow();
      if (r == 0) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, packed(navy, 0.6f));
      const TextLook look{fonts().text, kTextSize, r == 0 ? gold_light : colour};
      for (std::size_t c = 0; c < rows[r].size(); ++c) {
        if (!ImGui::TableNextColumn()) continue;
        const float spare = widths[c] - rows[r][c].width;
        const md::Align align = c < block.align.size() ? block.align[c] : md::Align::none;
        if (spare > 0 && align == md::Align::right) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + spare);
        if (spare > 0 && align == md::Align::centre) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::floor(spare / 2));
        ImGui::PushID(static_cast<int>(r * columns + c));
        draw_layout(rows[r][c], look);
        ImGui::PopID();
      }
    }
    ImGui::EndTable();
  }
  ImGui::PopStyleColor(2);
}

void draw_block(const md::Block& block, std::uint32_t colour, float width) {
  switch (block.kind) {
    case md::BlockKind::paragraph: {
      const TextLook look{fonts().text, kTextSize, colour};
      draw_layout(lay_out(block.spans, look, width), look);
      break;
    }
    case md::BlockKind::heading: {
      constexpr float sizes[] = {20, 18.5f, 17};
      const bool large = block.level <= 3;
      const TextLook look{fonts().strong, large ? sizes[std::clamp(block.level, 1, 3) - 1] : kTextSize,
                          large ? gold : ivory_shade};
      draw_layout(lay_out(block.spans, look, width), look);
      break;
    }
    case md::BlockKind::code: code_box(block.text, block.language, true, width, 0); break;
    case md::BlockKind::quote: {
      const ImVec2 at = ImGui::GetCursorScreenPos();
      ImGui::Indent(px(12));
      ImGui::BeginGroup();
      draw_blocks(block.children, ivory_shade, width - px(12));
      ImGui::EndGroup();
      const float bottom = ImGui::GetItemRectMax().y;
      ImGui::Unindent(px(12));
      ImGui::GetWindowDrawList()->AddRectFilled({at.x + px(2), at.y}, {at.x + px(4), bottom}, packed(gold_deep));
      break;
    }
    case md::BlockKind::list:
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, px(3)));
      draw_list(block, colour, width);
      ImGui::PopStyleVar();
      break;
    case md::BlockKind::item: draw_blocks(block.children, colour, width); break;
    case md::BlockKind::rule: {
      const ImVec2 at = ImGui::GetCursorScreenPos();
      ImGui::Dummy({width, px(5)});
      const float y = std::round(at.y + px(2));
      ImGui::GetWindowDrawList()->AddRectFilled({at.x, y}, {at.x + width, y + std::max(1.0f, std::round(px(1)))},
                                                packed(gold_deep, 0.55f));
      break;
    }
    case md::BlockKind::table: draw_table(block, colour, width); break;
  }
}

void draw_blocks(const std::vector<md::Block>& blocks, std::uint32_t colour, float width) {
  width = std::max(width, px(40));
  int id = 0;
  for (const md::Block& block : blocks) {
    ImGui::PushID(id);
    if (id++ > 0 && block.kind == md::BlockKind::heading) ImGui::Dummy({0, px(2)});
    draw_block(block, colour, width);
    ImGui::PopID();
  }
}

bool is_json(std::string_view text) {
  const std::size_t start = text.find_first_not_of(" \t\r\n");
  if (start == std::string_view::npos || (text[start] != '{' && text[start] != '[')) return false;
  if (g_json.size() >= 512) g_json.clear();
  const auto [known, added] = g_json.try_emplace(text_hash(text));
  if (added) known->second = md::whole_json(text);
  return known->second;
}

}  // namespace

void draw_markdown(std::string_view key, std::string_view text, const MarkdownLook& look) {
  if (text.empty()) return;
  if (g_pressed_link && !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
      !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    g_pressed_link = 0;
  }
  const float width = look.wrap_width > 0 ? look.wrap_width : ImGui::GetContentRegionAvail().x;
  ImGui::PushID(key.data(), key.data() + key.size());
  ImGui::PushFont(fonts().text, kTextSize);
  ImGui::BeginGroup();
  if (is_json(text)) {
    code_box(text, "json", true, std::max(width, px(40)), 0);
  } else {
    // The caller may draw the same key in two windows, so the id is what names the document.
    const ImGuiID id = ImGui::GetID("document");
    const auto document = g_documents.get({reinterpret_cast<const char*>(&id), sizeof id}, text);
    draw_blocks(document->blocks, look.colour, width);
    if (document->truncated) small_text(gold_light, "This text is too long to show in full. Copy text has all of it.", true);
  }
  ImGui::EndGroup();
  if (ImGui::BeginPopupContextItem("copy text")) {
    if (ImGui::MenuItem("Copy text")) ImGui::SetClipboardText(std::string(text).c_str());
    ImGui::EndPopup();
  }
  ImGui::PopFont();
  ImGui::PopID();
}

void draw_code(std::string_view key, std::string_view text, std::string_view language, float max_height) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
  if (text.empty()) return;
  ImGui::PushID(key.data(), key.data() + key.size());
  code_box(text, language, !language.empty(), ImGui::GetContentRegionAvail().x, max_height);
  ImGui::PopID();
}

void clear_markdown_cache() {
  g_documents.clear();
  g_code.clear();
  g_json.clear();
}

}  // namespace nexus::app
