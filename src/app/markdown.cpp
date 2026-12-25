#include <app/markdown.h>

#include <algorithm>
#include <array>
#include <map>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

namespace nexus::app::markdown {
namespace {

constexpr std::size_t kMaxLink = 2048, kMaxOpenMarkers = 32, kMaxHighlight = 16 * 1024;

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_word(char c) {   // every byte of a longer character counts as a letter
  return is_digit(c) || is_alpha(c) || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}
bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n'; }
bool is_punct(char c) {
  return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') ||
         (c >= '{' && c <= '~');
}
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
std::string lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = lower(c);
  return out;
}
std::string_view trim(std::string_view text) {
  while (!text.empty() && (is_space(text.front()) || text.front() == '\r')) text.remove_prefix(1);
  while (!text.empty() && (is_space(text.back()) || text.back() == '\r')) text.remove_suffix(1);
  return text;
}
bool starts_ignoring_case(std::string_view text, std::string_view lower_prefix) {
  return text.size() >= lower_prefix.size() &&
         std::equal(lower_prefix.begin(), lower_prefix.end(), text.begin(),
                    [](char a, char b) { return a == lower(b); });
}

// Length of the valid UTF-8 character at `at`, or 0.
std::size_t character(std::string_view text, std::size_t at) {
  const auto byte = [&](std::size_t i) {
    return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u;
  };
  const unsigned a = byte(at), b = byte(at + 1);
  const auto tail = [](unsigned c) { return (c & 0xC0) == 0x80; };
  if (a < 0x80) return a ? 1 : 0;
  if (a >= 0xC2 && a <= 0xDF) return tail(b) ? 2 : 0;
  if (a >= 0xE0 && a <= 0xEF) {
    if ((a == 0xE0 && b < 0xA0) || (a == 0xED && b > 0x9F)) return 0;
    return tail(b) && tail(byte(at + 2)) ? 3 : 0;
  }
  if (a >= 0xF0 && a <= 0xF4) {
    if ((a == 0xF0 && b < 0x90) || (a == 0xF4 && b > 0x8F)) return 0;
    return tail(b) && tail(byte(at + 2)) && tail(byte(at + 3)) ? 4 : 0;
  }
  return 0;
}

// Lines of valid UTF-8, without their endings.
std::vector<std::string> split_lines(std::string_view text) {
  std::vector<std::string> lines(1);
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '\r' || text[i] == '\n') {
      i += text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n' ? 2 : 1;
      lines.emplace_back();
      continue;
    }
    const std::size_t size = character(text, i);
    if (size) lines.back().append(text, i, size);
    else lines.back() += "\xEF\xBF\xBD";
    i += std::max<std::size_t>(size, 1);
  }
  if (lines.back().empty()) lines.pop_back();
  return lines;
}

// ---- Inline ----------------------------------------------------------------------------

struct Piece {
  Span span;
  char marker = 0;                         // *, _ or ~: `count` of them that are still text
  std::size_t count = 0;
  bool opens = false, closes = false;
};

class Inline {
 public:
  explicit Inline(std::string_view text) : text_(text) {
    for (std::size_t i = 0; i < text_.size();) {
      std::size_t end = i;
      while (end < text_.size() && text_[end] == '`') ++end;
      if (end > i) ticks_[end - i].push_back(i);
      i = std::max(end, i + 1);
    }
    brackets();
  }

  std::vector<Span> run() {
    std::vector<Piece> pieces = scan(0, text_.size(), {});
    std::vector<Span> out;
    for (Piece& piece : pieces) {
      if (piece.marker) piece.span.text.assign(piece.count, piece.marker);
      Span& span = piece.span;
      if (!span.line_break && span.text.empty()) continue;
      if (!out.empty() && !span.line_break && !out.back().line_break &&
          out.back().style == span.style && out.back().link == span.link) {
        out.back().text += span.text;
      } else {
        out.push_back(std::move(span));
      }
    }
    return out;
  }

 private:
  // Start of the closing run for the backticks at `at`, or npos.
  std::size_t closing_ticks(std::size_t at, std::size_t count) const {
    const auto found = ticks_.find(count);
    if (found == ticks_.end()) return std::string_view::npos;
    const auto next = std::ranges::upper_bound(found->second, at);
    return next == found->second.end() ? std::string_view::npos : *next;
  }
  std::size_t tick_count(std::size_t at) const {
    std::size_t end = at;
    while (end < text_.size() && text_[end] == '`') ++end;
    return end - at;
  }

  // Pairs [ with ], outside code and escapes.
  void brackets() {
    std::vector<std::size_t> open;
    for (std::size_t i = 0; i < text_.size(); ++i) {
      const char c = text_[i];
      if (c == '\\') {
        ++i;
      } else if (c == '`') {
        const std::size_t count = tick_count(i), end = closing_ticks(i, count);
        i = (end == std::string_view::npos ? i : end) + count - 1;
      } else if (c == '[') {
        open.push_back(i);
      } else if (c == ']' && !open.empty()) {
        pairs_[open.back()] = i;
        open.pop_back();
      }
    }
  }

  // Reads "(destination "title")" at `at`. Gives the index after it, or 0.
  std::size_t destination(std::size_t at, std::size_t end, std::string& link) const {
    if (at >= end || text_[at] != '(') return 0;
    const std::size_t limit = std::min(end, at + kMaxLink + 512);
    std::size_t i = at + 1;
    while (i < limit && is_space(text_[i])) ++i;
    const bool angle = i < limit && text_[i] == '<';
    if (angle) ++i;
    int depth = 0;
    for (; i < limit; ++i) {
      const char c = text_[i];
      if (c == '\n' || (angle ? c == '>' : is_space(c))) break;
      if (!angle && c == '(') ++depth;
      if (!angle && c == ')' && depth-- == 0) break;
      if (c == '\\' && i + 1 < limit && is_punct(text_[i + 1])) ++i;
      link += text_[i];
    }
    if (angle) {
      if (i >= limit || text_[i] != '>') return 0;
      ++i;
    }
    while (i < limit && is_space(text_[i])) ++i;
    if (i < limit && (text_[i] == '"' || text_[i] == '\'')) {
      const char quote = text_[i++];
      while (i < limit && text_[i] != quote) ++i;
      if (i < limit) ++i;
      while (i < limit && is_space(text_[i])) ++i;
    }
    return i < limit && text_[i] == ')' && !link.empty() ? i + 1 : 0;
  }

  // End of a bare link at `at`, or `at`.
  std::size_t bare_link(std::size_t at, std::size_t end) const {
    if (text_[at] != 'h' && text_[at] != 'H') return at;
    if (at > 0 && is_word(text_[at - 1])) return at;
    const std::string_view rest = text_.substr(at, end - at);
    const std::size_t scheme = starts_ignoring_case(rest, "https://")  ? 8
                               : starts_ignoring_case(rest, "http://") ? 7 : 0;
    if (!scheme) return at;
    std::size_t stop = at + scheme;
    int open = 0;
    while (stop < end && !is_space(text_[stop]) &&
           std::string_view("<>\"`|\\").find(text_[stop]) == std::string_view::npos) {
      open += text_[stop] == '(' ? 1 : text_[stop] == ')' ? -1 : 0;
      ++stop;
    }
    while (stop > at + scheme) {
      const char last = text_[stop - 1];
      if (last == ')' && open >= 0) break;
      if (std::string_view(".,;:!?)*~'").find(last) == std::string_view::npos) break;
      if (last == ')') ++open;
      --stop;
    }
    return stop > at + scheme ? stop : at;
  }

  std::vector<Piece> scan(std::size_t begin, std::size_t end, const std::string& link) {
    std::vector<Piece> out;
    std::string text;
    const auto add = [&](std::string value, std::uint8_t style, const std::string& to) {
      Piece piece;
      piece.span = {std::move(value), style, to, false};
      out.push_back(std::move(piece));
    };
    const auto flush = [&] {
      if (!text.empty()) add(std::exchange(text, {}), plain, link);
    };
    const auto hard_break = [&] {
      flush();
      Piece piece;
      piece.span.line_break = true;
      out.push_back(std::move(piece));
    };

    for (std::size_t i = begin; i < end;) {
      const char c = text_[i];
      if (c == '\n') {
        const std::size_t kept = text.find_last_not_of(' ') + 1;   // npos + 1 is 0
        const bool hard = text.size() - kept >= 2;
        text.resize(kept);
        if (hard) hard_break();
        else text += ' ';
        ++i;
      } else if (c == '\\' && i + 1 < end && text_[i + 1] == '\n') {
        hard_break();
        i += 2;
      } else if (c == '\\' && i + 1 < end && is_punct(text_[i + 1])) {
        text += text_[i + 1];
        i += 2;
      } else if (c == '`') {
        const std::size_t count = tick_count(i), close = closing_ticks(i, count);
        if (close == std::string_view::npos || close + count > end) {
          text.append(count, '`');
          i += count;
          continue;
        }
        std::string value(text_.substr(i + count, close - i - count));
        std::ranges::replace(value, '\n', ' ');
        if (value.size() > 2 && value.front() == ' ' && value.back() == ' ' &&
            value.find_first_not_of(' ') != std::string::npos) {
          value = value.substr(1, value.size() - 2);
        }
        flush();
        add(std::move(value), code, link);
        i = close + count;
      } else if (c == '&') {
        static constexpr std::array<std::pair<std::string_view, char>, 5> entities{{
            {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#39;", '\''}}};
        const auto known = std::ranges::find_if(entities, [&](const auto& entity) {
          return text_.substr(i, end - i).starts_with(entity.first);
        });
        text += known == entities.end() ? '&' : known->second;
        i += known == entities.end() ? 1 : known->first.size();
      } else if (c == '<' && link.empty()) {
        const std::string_view inside = text_.substr(i + 1, std::min(end - i - 1, kMaxLink));
        const std::size_t close = inside.find_first_of("> \n");
        if ((starts_ignoring_case(inside, "http://") || starts_ignoring_case(inside, "https://")) &&
            close != std::string_view::npos && inside[close] == '>') {
          flush();
          const std::string target(inside.substr(0, close));
          add(target, plain, target);
          i += close + 2;
        } else {
          text += c;
          ++i;
        }
      } else if (c == '[' || (c == '!' && i + 1 < end && text_[i + 1] == '[')) {
        const bool image = c == '!';
        const auto pair = pairs_.find(i + (image ? 1 : 0));
        std::string target;
        const std::size_t after = pair == pairs_.end() || (!image && !link.empty())
                                      ? 0 : destination(pair->second + 1, end, target);
        if (!after) {
          text += c;
          ++i;
          continue;
        }
        flush();
        const std::size_t first = pair->first + 1;
        if (image) {
          std::string alt(text_.substr(first, pair->second - first));
          std::ranges::replace(alt, '\n', ' ');
          add("[Image: " + alt + "]", plain, target);
        } else {
          for (Piece& piece : scan(first, pair->second, target)) out.push_back(std::move(piece));
        }
        i = after;
      } else if (c == '*' || c == '_' || c == '~') {
        std::size_t stop = i;
        while (stop < end && text_[stop] == c) ++stop;
        if (c == '~' && stop - i != 2) {
          text.append(stop - i, c);
          i = stop;
          continue;
        }
        const char before = i > begin ? text_[i - 1] : ' ', next = stop < end ? text_[stop] : ' ';
        const bool left = !is_space(next) && (!is_punct(next) || is_space(before) || is_punct(before));
        const bool right = !is_space(before) && (!is_punct(before) || is_space(next) || is_punct(next));
        flush();
        Piece piece;
        piece.span.link = link;
        piece.marker = c;
        piece.count = stop - i;
        piece.opens = c == '_' ? left && (!right || is_punct(before)) : left;
        piece.closes = c == '_' ? right && (!left || is_punct(next)) : right;
        out.push_back(std::move(piece));
        i = stop;
      } else if (const std::size_t stop = link.empty() ? bare_link(i, end) : i; stop > i) {
        flush();
        const std::string target(text_.substr(i, stop - i));
        add(target, plain, target);
        i = stop;
      } else {
        text += c;
        ++i;
      }
    }
    flush();
    emphasise(out);
    return out;
  }

  static void emphasise(std::vector<Piece>& pieces) {
    std::vector<std::size_t> open;         // indexes of markers that can still be closed
    for (std::size_t i = 0; i < pieces.size(); ++i) {
      Piece& closer = pieces[i];
      if (!closer.marker) continue;
      while (closer.closes && closer.count) {
        std::size_t at = open.size();
        while (at > 0) {
          const Piece& opener = pieces[open[at - 1]];
          const bool odd = (opener.closes || closer.opens) &&
                           (opener.count + closer.count) % 3 == 0 &&
                           (opener.count % 3 != 0 || closer.count % 3 != 0);
          if (opener.marker == closer.marker && !(odd && closer.marker != '~')) break;
          --at;
        }
        if (at == 0) break;
        Piece& opener = pieces[open[at - 1]];
        const std::size_t used = opener.count >= 2 && closer.count >= 2 ? 2 : 1;
        const std::uint8_t style = closer.marker == '~' ? strike : used == 2 ? bold : italic;
        for (std::size_t k = open[at - 1] + 1; k < i; ++k) pieces[k].span.style |= style;
        opener.count -= used;
        closer.count -= used;
        open.resize(opener.count ? at : at - 1);
      }
      if (closer.opens && closer.count && open.size() < kMaxOpenMarkers) open.push_back(i);
    }
  }

  std::string_view text_;
  std::map<std::size_t, std::vector<std::size_t>> ticks_;   // run length to positions
  std::unordered_map<std::size_t, std::size_t> pairs_;
};

std::vector<Span> inline_spans(std::string_view text) { return Inline(text).run(); }

// ---- Blocks ----------------------------------------------------------------------------

using Lines = std::vector<std::string>;

struct Indent {
  std::size_t columns = 0, bytes = 0;
};
Indent indent_of(std::string_view line) {
  Indent out;
  for (; out.bytes < line.size(); ++out.bytes) {
    if (line[out.bytes] == ' ') ++out.columns;
    else if (line[out.bytes] == '\t') out.columns += 4 - out.columns % 4;
    else break;
  }
  return out;
}
bool blank(std::string_view line) { return indent_of(line).bytes == line.size(); }

// The line without its first `columns` columns of white space.
std::string without_indent(std::string_view line, std::size_t columns) {
  std::size_t at = 0, bytes = 0;
  while (at < columns && bytes < line.size()) {
    if (line[bytes] == ' ') ++at;
    else if (line[bytes] == '\t') at += 4 - at % 4;
    else break;
    ++bytes;
  }
  return std::string(at > columns ? at - columns : 0, ' ') + std::string(line.substr(bytes));
}

struct Fence {
  char mark = 0;
  std::size_t count = 0, indent = 0;
  std::string language;
};
std::optional<Fence> fence_of(std::string_view line) {
  const Indent indent = indent_of(line);
  if (indent.columns > 3) return std::nullopt;
  line.remove_prefix(indent.bytes);
  if (line.empty() || (line[0] != '`' && line[0] != '~')) return std::nullopt;
  Fence fence{line[0], 0, indent.columns, {}};
  while (fence.count < line.size() && line[fence.count] == fence.mark) ++fence.count;
  const std::string_view info = trim(line.substr(fence.count));
  if (fence.count < 3 || (fence.mark == '`' && info.find('`') != info.npos)) return std::nullopt;
  fence.language = lower(info.substr(0, info.find_first_of(" \t{,")));
  return fence;
}
bool closes(const Fence& fence, std::string_view line) {
  const auto other = fence_of(line);
  return other && other->mark == fence.mark && other->count >= fence.count &&
         trim(line).find_first_not_of(fence.mark) == std::string_view::npos;
}

int heading_level(std::string_view line) {
  const Indent indent = indent_of(line);
  if (indent.columns > 3) return 0;
  line.remove_prefix(indent.bytes);
  std::size_t level = 0;
  while (level < line.size() && line[level] == '#') ++level;
  return level >= 1 && level <= 6 && (level == line.size() || is_space(line[level]))
             ? static_cast<int>(level) : 0;
}

bool is_rule(std::string_view line) {
  if (indent_of(line).columns > 3) return false;
  char mark = 0;
  std::size_t count = 0;
  for (const char c : line) {
    if (c == ' ' || c == '\t') continue;
    if ((c != '-' && c != '*' && c != '_') || (mark && c != mark)) return false;
    mark = c;
    ++count;
  }
  return count >= 3;
}

bool is_quote(std::string_view line) {
  const Indent indent = indent_of(line);
  return indent.columns <= 3 && indent.bytes < line.size() && line[indent.bytes] == '>';
}

struct Marker {
  char type = 0;                           // - * + . )
  int number = 0;
  std::size_t content = 0;                 // columns up to the text of the item
  std::string first;                       // the text on the line of the marker
};
std::optional<Marker> marker_of(std::string_view line) {
  const Indent indent = indent_of(line);
  if (indent.columns > 3 || is_rule(line)) return std::nullopt;
  line.remove_prefix(indent.bytes);
  Marker marker;
  std::size_t size = 0;
  if (line.empty()) return std::nullopt;
  if (line[0] == '-' || line[0] == '*' || line[0] == '+') {
    marker.type = line[0];
    size = 1;
  } else {
    while (size < line.size() && size < 9 && is_digit(line[size])) {
      marker.number = marker.number * 10 + (line[size++] - '0');
    }
    if (!size || size >= line.size() || (line[size] != '.' && line[size] != ')')) return std::nullopt;
    marker.type = line[size++];
  }
  line.remove_prefix(size);
  if (!line.empty() && line[0] != ' ' && line[0] != '\t') return std::nullopt;
  const Indent gap = indent_of(line);
  const std::size_t used = gap.bytes == line.size() || gap.columns > 4 ? 1 : gap.columns;
  marker.content = indent.columns + size + used;
  marker.first = without_indent(line, used);
  return marker;
}

std::vector<std::string> table_cells(std::string_view line) {
  line = trim(line);
  if (line.starts_with('|')) line.remove_prefix(1);
  std::vector<std::string> cells(1);
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\\' && i + 1 < line.size()) {
      if (line[i + 1] != '|') cells.back() += '\\';
      cells.back() += line[++i];
    } else if (line[i] == '|') {
      if (i + 1 < line.size()) cells.emplace_back();
    } else {
      cells.back() += line[i];
    }
  }
  return cells;
}

// The columns of a table that begins with these two lines, or none.
std::vector<Align> table_columns(std::string_view header, std::string_view delimiter) {
  if (header.find('|') == header.npos || indent_of(header).columns > 3) return {};
  if (delimiter.find('-') == delimiter.npos ||
      delimiter.find_first_not_of(" \t|:-") != delimiter.npos ||
      delimiter.find_first_of("|:") == delimiter.npos) {
    return {};
  }
  std::vector<Align> columns;
  for (const std::string& cell : table_cells(delimiter)) {
    std::string_view part = trim(cell);
    const bool left = part.starts_with(':'), right = part.size() > 1 && part.ends_with(':');
    if (left) part.remove_prefix(1);
    if (right) part.remove_suffix(1);
    if (part.empty() || part.find_first_not_of('-') != part.npos) return {};
    if (columns.size() == kMaxColumns) return {};
    columns.push_back(left && right ? Align::centre : left ? Align::left : right ? Align::right
                                                                                 : Align::none);
  }
  return table_cells(header).size() == columns.size() ? columns : std::vector<Align>{};
}

class Parser {
 public:
  bool truncated = false;

  std::vector<Block> blocks(const Lines& lines, int depth) {
    std::vector<Block> out;
    for (std::size_t i = 0; i < lines.size();) {
      if (blank(lines[i])) {
        ++i;
        continue;
      }
      if (left_ == 0) {
        rest(lines, i, out);
        break;
      }
      --left_;
      Block block;
      if (indent_of(lines[i]).columns >= 4) {
        indented_code(lines, i, block);
      } else if (const auto fence = fence_of(lines[i])) {
        fenced_code(lines, i, *fence, block);
      } else if (const int level = heading_level(lines[i])) {
        heading(lines[i++], level, block);
      } else if (is_rule(lines[i])) {
        block.kind = BlockKind::rule;
        ++i;
      } else if (depth < kMaxDepth && is_quote(lines[i])) {
        quote(lines, i, depth, block);
      } else if (depth < kMaxDepth && marker_of(lines[i])) {
        list(lines, i, depth, block);
      } else if (i + 1 < lines.size() && !table_columns(lines[i], lines[i + 1]).empty()) {
        table(lines, i, depth, block);
      } else {
        paragraph(lines, i, depth, block);
      }
      out.push_back(std::move(block));
    }
    return out;
  }

 private:
  // Whether the line ends a paragraph before it.
  static bool interrupts(std::string_view line, int depth) {
    if (fence_of(line) || heading_level(line) || is_rule(line)) return true;
    if (depth >= kMaxDepth) return false;
    if (is_quote(line)) return true;
    const auto marker = marker_of(line);
    // "2026. was a good year" and a lone "-" are text.
    return marker && !blank(marker->first) &&
           (marker->type == '-' || marker->type == '*' || marker->type == '+' || marker->number == 1);
  }

  // Follows the lines inside a container, to tell whether a line without its prefix
  // goes on with a paragraph in it.
  struct Follow {
    std::optional<Fence> fence;
    bool paragraph = false;
    void line(std::string_view text) {
      for (int level = 0; level <= kMaxDepth && !fence; ++level) {   // look inside the containers
        if (is_quote(text)) {
          text.remove_prefix(indent_of(text).bytes + 1);
          if (text.starts_with(' ')) text.remove_prefix(1);
        } else if (const auto marker = marker_of(text)) {
          text = text.substr(text.size() - std::min(text.size(), marker->first.size()));
        } else {
          break;
        }
      }
      if (fence) {
        if (closes(*fence, text)) fence.reset();
        paragraph = false;
      } else if ((fence = fence_of(text))) {
        paragraph = false;
      } else {
        paragraph = !blank(text) && !heading_level(text) && !is_rule(text) &&
                    (paragraph || indent_of(text).columns < 4);
      }
    }
  };

  void rest(const Lines& lines, std::size_t i, std::vector<Block>& out) {
    truncated = true;
    std::string text;
    for (; i < lines.size(); ++i) {
      const std::string_view line = trim(lines[i]);
      if (line.empty()) continue;
      if (!text.empty()) text += ' ';
      text += line;
    }
    Block block;
    block.spans.push_back({std::move(text), plain, {}, false});
    out.push_back(std::move(block));
  }

  static void add_code_line(Block& block, bool first, std::string_view line) {
    if (!first) block.text += '\n';
    block.text += line;
  }

  static void indented_code(const Lines& lines, std::size_t& i, Block& block) {
    block.kind = BlockKind::code;
    std::size_t end = i;
    for (std::size_t k = i; k < lines.size(); ++k) {
      if (blank(lines[k])) continue;
      if (indent_of(lines[k]).columns < 4) break;
      end = k + 1;
    }
    for (const std::size_t first = i; i < end; ++i) {
      add_code_line(block, i == first, without_indent(lines[i], 4));
    }
  }

  static void fenced_code(const Lines& lines, std::size_t& i, const Fence& fence, Block& block) {
    block.kind = BlockKind::code;
    block.language = fence.language;
    block.closed = false;
    for (const std::size_t first = ++i; i < lines.size(); ++i) {
      if (closes(fence, lines[i])) {
        block.closed = true;
        ++i;
        return;
      }
      add_code_line(block, i == first,
                    fence.indent ? without_indent(lines[i], fence.indent) : lines[i]);
    }
  }

  static void heading(std::string_view line, int level, Block& block) {
    block.kind = BlockKind::heading;
    block.level = level;
    line = trim(line);
    line = trim(line.substr(static_cast<std::size_t>(level)));
    const std::size_t end = line.find_last_not_of('#') + 1;   // npos + 1 is 0
    if (end == 0) line = {};
    else if (end < line.size() && is_space(line[end - 1])) line = trim(line.substr(0, end));
    block.spans = inline_spans(line);
  }

  void quote(const Lines& lines, std::size_t& i, int depth, Block& block) {
    block.kind = BlockKind::quote;
    Lines inside;
    Follow follow;
    for (; i < lines.size(); ++i) {
      std::string_view line = lines[i];
      if (is_quote(line)) {
        line.remove_prefix(indent_of(line).bytes + 1);
        if (line.starts_with(' ')) line.remove_prefix(1);
      } else if (blank(line) || !follow.paragraph || interrupts(line, depth)) {
        break;
      }
      follow.line(line);
      inside.emplace_back(line);
    }
    block.children = blocks(inside, depth + 1);
  }

  void list(const Lines& lines, std::size_t& i, int depth, Block& block) {
    block.kind = BlockKind::list;
    auto marker = marker_of(lines[i]);
    const char type = marker->type;
    block.ordered = type == '.' || type == ')';
    block.level = marker->number;
    while (marker && marker->type == type && left_ > 0) {
      --left_;
      Block item;
      item.kind = BlockKind::item;
      std::string first = marker->first;
      if (first.size() >= 3 && first[0] == '[' && first[2] == ']' &&
          (first.size() == 3 || first[3] == ' ') &&
          (first[1] == ' ' || first[1] == 'x' || first[1] == 'X')) {
        item.checked = first[1] != ' ';
        first.erase(0, std::min<std::size_t>(first.size(), 4));
      }
      Follow follow;
      follow.line(first);
      Lines inside{std::move(first)};
      std::size_t end = ++i;               // after the last line that is not blank
      for (std::size_t k = i; k < lines.size(); ++k) {
        if (blank(lines[k])) {
          // A marker alone and then a blank line is an empty item.
          if (inside.size() == 1 && blank(inside[0])) break;
          follow.line({});
          inside.emplace_back();
          continue;
        }
        const bool child = indent_of(lines[k]).columns >= marker->content;
        if (!child && (!follow.paragraph || interrupts(lines[k], depth) || marker_of(lines[k]))) break;
        inside.push_back(child ? without_indent(lines[k], marker->content) : lines[k]);
        follow.line(inside.back());
        end = k + 1;
      }
      inside.resize(1 + end - i);
      i = end;
      item.children = blocks(inside, depth + 1);
      block.children.push_back(std::move(item));

      std::size_t next = i;
      while (next < lines.size() && blank(lines[next])) ++next;
      marker = next < lines.size() ? marker_of(lines[next]) : std::nullopt;
      if (marker && marker->type == type) i = next;
    }
  }

  void table(const Lines& lines, std::size_t& i, int depth, Block& block) {
    block.kind = BlockKind::table;
    block.align = table_columns(lines[i], lines[i + 1]);
    const auto add = [&](std::string_view line) {
      std::vector<std::string> cells = table_cells(line);
      cells.resize(block.align.size());
      auto& row = block.rows.emplace_back();
      for (const std::string& cell : cells) row.push_back(inline_spans(trim(cell)));
    };
    add(lines[i]);
    for (i += 2; i < lines.size() && left_ > 0; ++i) {
      if (lines[i].find('|') == std::string::npos || interrupts(lines[i], depth)) break;
      --left_;                             // a row costs as much as a block
      add(lines[i]);
    }
  }

  static void paragraph(const Lines& lines, std::size_t& i, int depth, Block& block) {
    std::string text;
    const std::size_t first = i;
    for (; i < lines.size() && !blank(lines[i]); ++i) {
      if (i > first && (interrupts(lines[i], depth) ||
                        (i + 1 < lines.size() && !table_columns(lines[i], lines[i + 1]).empty()))) {
        break;
      }
      if (i > first) text += '\n';
      text.append(lines[i], indent_of(lines[i]).bytes);
    }
    block.spans = inline_spans(trim(text));
  }

  std::size_t left_ = kMaxBlocks;
};

// ---- Highlighting ----------------------------------------------------------------------

struct Language {
  std::unordered_set<std::string_view> words;
  std::string_view line_comment, open_comment, close_comment, quotes = "\"'";
  bool ignore_case = false;
  bool spaced_comment = false;             // the comment needs white space before it
  bool triple_quotes = false;
  bool lifetimes = false;                  // ' is not always a quote
};

const Language* language_of(std::string_view name) {
  static const std::unordered_set<std::string_view> c_words{
      "alignas", "auto", "bool", "break", "case", "catch", "char", "class", "concept", "const",
      "constexpr", "continue", "co_await", "co_return", "default", "delete", "do", "double", "else",
      "enum", "explicit", "extern", "false", "float", "for", "friend", "goto", "if", "inline", "int",
      "long", "mutable", "namespace", "new", "noexcept", "nullptr", "operator", "override", "private",
      "protected", "public", "requires", "return", "short", "signed", "sizeof", "static", "struct",
      "switch", "template", "this", "throw", "true", "try", "typedef", "typename", "union", "unsigned",
      "using", "virtual", "void", "volatile", "while", "include", "define", "pragma", "ifdef",
      "ifndef", "endif"};
  static const std::unordered_set<std::string_view> js_words{
      "abstract", "any", "as", "async", "await", "boolean", "break", "case", "catch", "class", "const",
      "continue", "declare", "default", "delete", "do", "else", "enum", "export", "extends", "false",
      "finally", "for", "from", "function", "if", "implements", "import", "in", "instanceof",
      "interface", "let", "new", "null", "number", "of", "private", "protected", "public", "readonly",
      "return", "static", "string", "super", "switch", "this", "throw", "true", "try", "type", "typeof",
      "undefined", "var", "void", "while", "yield"};
  static const std::unordered_set<std::string_view> py_words{
      "False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue",
      "def", "del", "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in",
      "is", "lambda", "match", "nonlocal", "not", "or", "pass", "raise", "return", "self", "try",
      "while", "with", "yield"};
  static const std::unordered_set<std::string_view> sh_words{
      "case", "cd", "do", "done", "echo", "elif", "else", "esac", "exit", "export", "fi", "for",
      "function", "if", "in", "local", "return", "set", "shift", "source", "then", "until", "while"};
  static const std::unordered_set<std::string_view> ps_words{
      "begin", "break", "catch", "class", "continue", "do", "else", "elseif", "end", "exit", "filter",
      "finally", "for", "foreach", "function", "if", "in", "param", "process", "return", "switch",
      "throw", "trap", "try", "until", "using", "while"};
  static const std::unordered_set<std::string_view> cmake_words{
      "add_executable", "add_library", "add_test", "break", "else", "elseif", "endforeach",
      "endfunction", "endif", "endmacro", "file", "foreach", "function", "if", "include", "list",
      "macro", "message", "option", "private", "project", "public", "return", "set",
      "target_include_directories", "target_link_libraries", "target_sources"};
  static const std::unordered_set<std::string_view> rust_words{
      "as", "async", "await", "break", "const", "continue", "crate", "dyn", "else", "enum", "extern",
      "false", "fn", "for", "if", "impl", "in", "let", "loop", "match", "mod", "move", "mut", "pub",
      "ref", "return", "self", "Self", "static", "struct", "super", "trait", "true", "type", "unsafe",
      "use", "where", "while"};
  static const std::unordered_set<std::string_view> go_words{
      "break", "case", "chan", "const", "continue", "default", "defer", "else", "fallthrough", "false",
      "for", "func", "go", "if", "import", "interface", "map", "nil", "package", "range", "return",
      "select", "struct", "switch", "true", "type", "var"};
  static const std::unordered_set<std::string_view> managed_words{
      "abstract", "async", "await", "base", "bool", "boolean", "break", "byte", "case", "catch", "char",
      "class", "const", "continue", "default", "do", "double", "else", "enum", "extends", "false",
      "final", "finally", "float", "for", "foreach", "get", "if", "implements", "import", "in", "int",
      "interface", "internal", "is", "long", "namespace", "new", "null", "out", "override", "package",
      "private", "protected", "public", "readonly", "record", "ref", "return", "sealed", "set", "short",
      "static", "string", "struct", "super", "switch", "this", "throw", "throws", "true", "try",
      "using", "var", "virtual", "void", "while"};
  static const std::unordered_set<std::string_view> sql_words{
      "add", "all", "alter", "and", "as", "asc", "between", "by", "case", "constraint", "create",
      "default", "delete", "desc", "distinct", "drop", "else", "end", "exists", "foreign", "from",
      "full", "group", "having", "if", "in", "index", "inner", "insert", "into", "is", "join", "key",
      "left", "like", "limit", "not", "null", "offset", "on", "or", "order", "outer", "primary",
      "references", "right", "select", "set", "table", "then", "union", "unique", "update", "values",
      "view", "when", "where", "with"};
  static const Language c{c_words, "//", "/*", "*/"}, js{js_words, "//", "/*", "*/", "\"'`"},
      json{{"true", "false", "null"}, "//", "/*", "*/", "\""},
      python{py_words, "#", {}, {}, "\"'", false, false, true},
      shell{sh_words, "#", {}, {}, "\"'", false, true},
      powershell{ps_words, "#", "<#", "#>", "\"'", true, true},
      cmake{cmake_words, "#", "#[[", "]]", "\"", true},
      rust{rust_words, "//", "/*", "*/", "\"'", false, false, false, true},
      go{go_words, "//", "/*", "*/", "\"'`"}, managed{managed_words, "//", "/*", "*/"},
      sql{sql_words, "--", "/*", "*/", "\"'", true},
      yaml{{"true", "false", "null", "yes", "no"}, "#", {}, {}, "\"'", false, true},
      toml{{"true", "false"}, "#", {}, {}, "\"'"};
  static const std::unordered_map<std::string_view, const Language*> names{
      {"cpp", &c}, {"c", &c}, {"h", &c}, {"js", &js}, {"ts", &js}, {"json", &json}, {"py", &python},
      {"python", &python}, {"sh", &shell}, {"bash", &shell}, {"powershell", &powershell},
      {"ps1", &powershell}, {"cmake", &cmake}, {"rust", &rust}, {"go", &go}, {"java", &managed},
      {"cs", &managed}, {"sql", &sql}, {"yaml", &yaml}, {"toml", &toml},
      // Names that models also use for the same languages.
      {"c++", &c}, {"hpp", &c}, {"javascript", &js}, {"typescript", &js}, {"jsx", &js}, {"tsx", &js},
      {"shell", &shell}, {"rs", &rust}, {"csharp", &managed}, {"yml", &yaml}};
  const auto found = names.find(name);
  return found == names.end() ? nullptr : found->second;
}

std::vector<Token> highlight_diff(std::string_view code) {
  std::vector<Token> out;
  for (std::size_t begin = 0; begin < code.size();) {
    const std::size_t end = std::min(code.find('\n', begin), code.size());
    const std::string_view line = code.substr(begin, end - begin);
    if (line.starts_with("@@")) out.push_back({begin, end, TokenKind::hunk});
    else if (line.starts_with('+') && !line.starts_with("+++")) out.push_back({begin, end, TokenKind::added});
    else if (line.starts_with('-') && !line.starts_with("---")) out.push_back({begin, end, TokenKind::removed});
    begin = end + 1;
  }
  return out;
}

}  // namespace

Document parse(std::string_view text) {
  Document document;
  if (text.size() > kMaxBytes) {
    std::size_t end = kMaxBytes;
    for (int back = 0; back < 3 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80; ++back) --end;
    text = text.substr(0, end);
    document.truncated = true;
  }
  Parser parser;
  document.blocks = parser.blocks(split_lines(text), 0);
  document.truncated = document.truncated || parser.truncated;
  return document;
}

bool openable_link(std::string_view url) {
  if (url.size() > 2048) return false;
  const std::size_t scheme = starts_ignoring_case(url, "https://")  ? 8
                             : starts_ignoring_case(url, "http://") ? 7 : 0;
  if (!scheme) return false;
  for (const char c : url) {
    if (static_cast<unsigned char>(c) <= 0x20 || c == 0x7F || c == '\\') return false;
  }
  const std::string_view rest = url.substr(scheme);
  const std::string_view host = rest.substr(0, rest.find_first_of("/?#"));
  return !host.empty() && host.front() != ':' && host.find('@') == host.npos;
}

bool whole_json(std::string_view text) {
  text = trim(text);
  if (text.size() < 2 || !((text.front() == '{' && text.back() == '}') ||
                           (text.front() == '[' && text.back() == ']'))) {
    return false;
  }
  return nlohmann::json::accept(text);
}

std::vector<Token> highlight(std::string_view name, std::string_view code) {
  if (code.size() > kMaxHighlight) return {};
  if (name == "diff" || name == "patch") return highlight_diff(code);
  const Language* const language = language_of(name);
  if (!language) return {};
  std::vector<Token> out;
  const auto at = [&](std::size_t i, std::string_view part) {
    return !part.empty() && code.substr(i).starts_with(part);
  };
  for (std::size_t i = 0; i < code.size();) {
    const std::size_t begin = i;
    const char c = code[i];
    if (at(i, language->open_comment)) {
      const std::size_t end = code.find(language->close_comment, i + language->open_comment.size());
      i = end == code.npos ? code.size() : end + language->close_comment.size();
      out.push_back({begin, i, TokenKind::comment});
    } else if (at(i, language->line_comment) &&
               (!language->spaced_comment || i == 0 || is_space(code[i - 1]))) {
      i = std::min(code.find('\n', i), code.size());
      out.push_back({begin, i, TokenKind::comment});
    } else if (language->quotes.find(c) != std::string_view::npos) {
      if (language->lifetimes && c == '\'' &&
          !(i + 2 < code.size() && (code[i + 1] == '\\' || code[i + 2] == '\''))) {
        ++i;
        continue;
      }
      const std::string triple(3, c);
      if (language->triple_quotes && at(i, triple)) {
        const std::size_t end = code.find(triple, i + 3);
        i = end == code.npos ? code.size() : end + 3;
      } else {
        for (++i; i < code.size() && code[i] != c && (code[i] != '\n' || c == '`'); ++i) {
          if (code[i] == '\\' && i + 1 < code.size() && code[i + 1] != '\n') ++i;
        }
        if (i < code.size() && code[i] == c) ++i;
      }
      out.push_back({begin, i, TokenKind::string});
    } else if (is_digit(c)) {
      while (i < code.size() && (is_word(code[i]) || (code[i] == '.' && i + 1 < code.size() &&
                                                       is_digit(code[i + 1])))) {
        ++i;
      }
      out.push_back({begin, i, TokenKind::number});
    } else if (is_word(c)) {
      while (i < code.size() && is_word(code[i])) ++i;
      const std::string_view word = code.substr(begin, i - begin);
      if (language->ignore_case ? language->words.contains(lower(word))
                                : language->words.contains(word)) {
        out.push_back({begin, i, TokenKind::keyword});
      }
    } else {
      ++i;
    }
  }
  return out;
}

std::shared_ptr<const Document> Cache::get(std::string_view key, std::string_view text) {
  if (const auto found = index_.find(key); found != index_.end()) {
    entries_.splice(entries_.begin(), entries_, found->second);
    Entry& entry = entries_.front();
    if (entry.text != text) {
      entry.text = text;
      entry.document = std::make_shared<const Document>(parse(text));
      ++parses_;
    }
    return entry.document;
  }
  if (entries_.size() == 256) {
    index_.erase(entries_.back().key);
    entries_.pop_back();
  }
  entries_.push_front({std::string(key), std::string(text),
                       std::make_shared<const Document>(parse(text))});
  index_.emplace(entries_.front().key, entries_.begin());
  ++parses_;
  return entries_.front().document;
}

void Cache::clear() {
  index_.clear();
  entries_.clear();
}

}  // namespace nexus::app::markdown
