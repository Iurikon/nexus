// Done checks MD1 to MD15 of docs/design/chat-markdown-chrome.md, section 2.1: the markdown
// parser, the link check, the JSON check, highlighting and the cache. No window is opened.
#include <doctest/doctest.h>

#include <ostream>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <app/markdown.h>

using namespace nexus::app::markdown;

namespace {

std::string plain_text(const std::vector<Span>& spans) {
  std::string out;
  for (const Span& span : spans) {
    if (span.line_break) out += '\n';
    else out += span.text;
  }
  return out;
}

// The style of the character at index `at` in plain_text(spans).
std::uint8_t style_at(const std::vector<Span>& spans, std::size_t at) {
  std::size_t pos = 0;
  for (const Span& span : spans) {
    if (span.line_break) {
      if (pos == at) return span.style;
      ++pos;
      continue;
    }
    if (at < pos + span.text.size()) return span.style;
    pos += span.text.size();
  }
  return 0;
}

bool has_break(const std::vector<Span>& spans) {
  for (const Span& span : spans)
    if (span.line_break) return true;
  return false;
}

// A stable rendering of a document, so two parses can be compared.
void dump_block(const Block& block, std::string& out) {
  out += "B(" + std::to_string(static_cast<int>(block.kind)) + "," + std::to_string(block.level) +
         "," + (block.ordered ? "o" : "u") + ",";
  if (block.checked) out += (*block.checked ? "checked" : "unchecked");
  out += ")";
  for (const Span& span : block.spans) {
    out += "[" + span.text + "|" + std::to_string(span.style) + "|" + span.link +
           (span.line_break ? "|br" : "") + "]";
  }
  out += "{" + block.text + "|" + block.language + "|" + (block.closed ? "c" : "o") + "}";
  for (const Align& align : block.align) out += "a" + std::to_string(static_cast<int>(align));
  for (const auto& row : block.rows) {
    out += "R(";
    for (const auto& cell : row) out += "(" + plain_text(cell) + ")";
    out += ")";
  }
  for (const Block& child : block.children) dump_block(child, out);
  out += ";";
}

std::string dump(const Document& document) {
  std::string out = document.truncated ? "T" : "N";
  for (const Block& block : document.blocks) dump_block(block, out);
  return out;
}

std::vector<BlockKind> kinds(const Block& block, std::vector<BlockKind> into = {}) {
  into.push_back(block.kind);
  for (const Block& child : block.children) into = kinds(child, std::move(into));
  return into;
}

std::string all_text(const Block& block, std::string into = {}) {
  into += plain_text(block.spans);
  into += block.text;
  for (const auto& row : block.rows)
    for (const auto& cell : row) into += plain_text(cell);
  for (const Block& child : block.children) into = all_text(child, std::move(into));
  return into;
}

// Nesting of the containers whose depth the parser bounds (quotes and lists); an item is a
// wrapper of its parent list, not a level of its own.
std::size_t depth_of(const Block& block) {
  std::size_t deepest = 0;
  for (const Block& child : block.children) deepest = std::max(deepest, depth_of(child));
  const bool container = block.kind == BlockKind::quote || block.kind == BlockKind::list;
  return deepest + (container ? 1 : 0);
}

std::size_t document_depth(const Document& document) {
  std::size_t deepest = 0;
  for (const Block& block : document.blocks) deepest = std::max(deepest, depth_of(block));
  return deepest;
}

bool valid_utf8(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    std::size_t need = 0;
    if (c < 0x80) need = 0;
    else if ((c & 0xE0) == 0xC0) need = 1;
    else if ((c & 0xF0) == 0xE0) need = 2;
    else if ((c & 0xF8) == 0xF0) need = 3;
    else return false;
    if (i + need >= text.size() && need > 0) return false;
    for (std::size_t k = 1; k <= need; ++k)
      if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
    i += need + 1;
  }
  return true;
}

std::string cell_text(const Block& table, std::size_t row, std::size_t column) {
  return plain_text(table.rows.at(row).at(column));
}

}  // namespace

// ---- Block rules ------------------------------------------------------------------------

TEST_CASE("MD1 headings, paragraphs, soft and hard breaks, rules") {
  const Document document = parse("# One\n## Two ##\n###### Six\n####### Seven\n");
  REQUIRE(document.blocks.size() == 4);
  CHECK(document.blocks[0].kind == BlockKind::heading);
  CHECK(document.blocks[0].level == 1);
  CHECK(plain_text(document.blocks[0].spans) == "One");
  CHECK(document.blocks[1].kind == BlockKind::heading);
  CHECK(document.blocks[1].level == 2);
  CHECK(plain_text(document.blocks[1].spans) == "Two");
  CHECK(document.blocks[2].kind == BlockKind::heading);
  CHECK(document.blocks[2].level == 6);
  CHECK(plain_text(document.blocks[2].spans) == "Six");
  CHECK(document.blocks[3].kind == BlockKind::paragraph);
  CHECK(plain_text(document.blocks[3].spans) == "####### Seven");

  // Six hashes without a space are a paragraph; a bare hash is an empty heading.
  const Document no_space = parse("#No\n#\n");
  REQUIRE(no_space.blocks.size() == 2);
  CHECK(no_space.blocks[0].kind == BlockKind::paragraph);
  CHECK(no_space.blocks[1].kind == BlockKind::heading);
  CHECK(no_space.blocks[1].level == 1);

  // Soft breaks are one space.
  const Document soft = parse("first line\nsecond line");
  REQUIRE(soft.blocks.size() == 1);
  CHECK(soft.blocks[0].kind == BlockKind::paragraph);
  CHECK(plain_text(soft.blocks[0].spans) == "first line second line");
  CHECK_FALSE(has_break(soft.blocks[0].spans));

  // Two trailing spaces or a backslash make a hard break.
  for (const std::string text : {std::string("line one  \nline two"),
                                 std::string("line one\\\nline two")}) {
    CAPTURE(text);
    const Document hard = parse(text);
    REQUIRE(hard.blocks.size() == 1);
    CHECK(has_break(hard.blocks[0].spans));
    for (const Span& span : hard.blocks[0].spans)
      if (span.line_break) CHECK(span.text.empty());
    CHECK(plain_text(hard.blocks[0].spans) == "line one\nline two");
  }

  // Rules.
  for (const std::string rule : {"---", "* * *", "_ _ _", "- - - -"}) {
    CAPTURE(rule);
    const Document document_rule = parse(rule);
    REQUIRE(document_rule.blocks.size() == 1);
    CHECK(document_rule.blocks[0].kind == BlockKind::rule);
  }
  const Document after_paragraph = parse("Title\n---\n");
  REQUIRE(after_paragraph.blocks.size() == 2);
  CHECK(after_paragraph.blocks[0].kind == BlockKind::paragraph);
  CHECK(plain_text(after_paragraph.blocks[0].spans) == "Title");
  CHECK(after_paragraph.blocks[1].kind == BlockKind::rule);
}

TEST_CASE("MD2 bold, italic, both, strike, code, escapes and literal markers") {
  {
    const Document d = parse("**bold**");
    REQUIRE(d.blocks.size() == 1);
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "bold");
    CHECK(style_at(spans, 0) == bold);
    CHECK(style_at(spans, 3) == bold);
  }
  {
    const Document d = parse("__bold__");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "bold");
    CHECK(style_at(spans, 0) == bold);
  }
  for (const std::string text : {"*it*", "_it_"}) {
    CAPTURE(text);
    const Document d = parse(text);
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "it");
    CHECK(style_at(spans, 0) == italic);
  }
  {
    const Document d = parse("***both***");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "both");
    CHECK(style_at(spans, 0) == (bold | italic));
  }
  {
    const Document d = parse("~~strike~~");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "strike");
    CHECK(style_at(spans, 0) == strike);
  }
  {
    const Document d = parse("**bold *and it***");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "bold and it");
    CHECK(style_at(spans, 0) == bold);
    CHECK(style_at(spans, 3) == bold);
    CHECK(style_at(spans, 5) == (bold | italic));
    CHECK(style_at(spans, 10) == (bold | italic));
  }
  // An underscore inside a word is literal; spaced stars too.
  for (const std::string text : {"file_name_x", "2 * 3 * 4"}) {
    CAPTURE(text);
    const Document d = parse(text);
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == text);
    for (std::size_t i = 0; i < plain_text(spans).size(); ++i) CHECK(style_at(spans, i) == 0);
  }
  // Backslash escapes ASCII punctuation.
  {
    const Document d = parse("\\*not italic\\* and \\#");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "*not italic* and #");
    for (std::size_t i = 0; i < plain_text(spans).size(); ++i) CHECK(style_at(spans, i) == 0);
  }
  // Backtick runs give code with nothing parsed inside.
  {
    const Document d = parse("`a *b* ~~c~~`");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "a *b* ~~c~~");
    for (std::size_t i = 0; i < plain_text(spans).size(); ++i) CHECK(style_at(spans, i) == code);
  }
  {
    const Document d = parse("``a ` b``");
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == "a ` b");
    for (std::size_t i = 0; i < plain_text(spans).size(); ++i) CHECK(style_at(spans, i) == code);
  }
  // Unclosed markers are literal.
  for (const std::string text : {"**oops", "*x", "~~x", "__x", "`x"}) {
    CAPTURE(text);
    const Document d = parse(text);
    const auto& spans = d.blocks[0].spans;
    CHECK(plain_text(spans) == text);
    for (std::size_t i = 0; i < plain_text(spans).size(); ++i) CHECK(style_at(spans, i) == 0);
  }
}

TEST_CASE("MD3 fences: both characters, longer closing fence, language, spaces, open fence") {
  {
    const Document d = parse("```\ncode\n```\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "code");
    CHECK(d.blocks[0].language == "");
    CHECK(d.blocks[0].closed);
  }
  {
    const Document d = parse("~~~\ncode\n~~~\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "code");
    CHECK(d.blocks[0].closed);
  }
  {
    const Document d = parse("````\ncode\n```\n````\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "code\n```");
    CHECK(d.blocks[0].closed);
  }
  {
    const Document d = parse("```Python extra words\nx = 1\n```\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].language == "python");
    CHECK(d.blocks[0].text == "x = 1");
  }
  {
    const Document d = parse("```\n  a\tb\n\tc\n```\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].text == "  a\tb\n\tc");
  }
  {
    const Document d = parse("```cpp\nint x;");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].closed == false);
    CHECK(d.blocks[0].language == "cpp");
    CHECK(d.blocks[0].text == "int x;");
  }
  // Indented up to 3 spaces is still a fence; 4 is indented code.
  {
    const Document d = parse("   ```\ncode\n   ```\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
  }
  {
    const Document d = parse("    ```\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "```");
  }
}

TEST_CASE("MD4 indented code, but not inside a paragraph or list text") {
  {
    const Document d = parse("    code line\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "code line");
  }
  {
    const Document d = parse("    a\n    b\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "a\nb");
  }
  {
    // A tab in indentation goes to the next multiple of 4.
    const Document d = parse("\tcode\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::code);
    CHECK(d.blocks[0].text == "code");
  }
  {
    const Document d = parse("para\n    continued\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::paragraph);
    CHECK(plain_text(d.blocks[0].spans) == "para continued");
  }
  {
    const Document d = parse("- item\n    more\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::list);
    CHECK(all_text(d.blocks[0]).find("item more") != std::string::npos);
    for (const BlockKind kind : kinds(d.blocks[0])) CHECK(kind != BlockKind::code);
  }
}

TEST_CASE("MD5 nested lists of both types, start number, task items and several blocks in an item") {
  {
    const Document d = parse("- a\n  - b\n- c\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& list = d.blocks[0];
    CHECK(list.kind == BlockKind::list);
    CHECK_FALSE(list.ordered);
    REQUIRE(list.children.size() == 2);
    CHECK(list.children[0].kind == BlockKind::item);
    CHECK(has_break(list.children[0].spans) == false);
    CHECK(all_text(list.children[0]).find("a") != std::string::npos);
    CHECK(all_text(list.children[0]).find("b") != std::string::npos);
    bool nested = false;
    for (const BlockKind kind : kinds(list.children[0]))
      if (kind == BlockKind::list) nested = true;
    CHECK(nested);
    CHECK(all_text(list.children[1]).find("c") != std::string::npos);
  }
  {
    // An ordered child nests inside an ordered list too.
    const Document d = parse("1. a\n   1. b\n2. c\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& list = d.blocks[0];
    CHECK(list.ordered);
    REQUIRE(list.children.size() == 2);
    bool nested = false;
    for (const BlockKind kind : kinds(list.children[0]))
      if (kind == BlockKind::list) nested = true;
    CHECK(nested);
    CHECK(all_text(list.children[0]).find("b") != std::string::npos);
  }
  {
    const Document d = parse("1. one\n2. two\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& list = d.blocks[0];
    CHECK(list.ordered);
    CHECK(list.level == 1);
    REQUIRE(list.children.size() == 2);
    CHECK(all_text(list.children[0]).find("one") != std::string::npos);
    CHECK(all_text(list.children[1]).find("two") != std::string::npos);
  }
  {
    const Document d = parse("5. five\n6. six\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].ordered);
    CHECK(d.blocks[0].level == 5);
  }
  // Another marker type starts a new list.
  {
    const Document d = parse("- a\n* b\n");
    REQUIRE(d.blocks.size() == 2);
    CHECK(d.blocks[0].kind == BlockKind::list);
    CHECK(d.blocks[1].kind == BlockKind::list);
  }
  {
    const Document d = parse("1. a\n1) b\n");
    REQUIRE(d.blocks.size() == 2);
    CHECK(d.blocks[0].kind == BlockKind::list);
    CHECK(d.blocks[1].kind == BlockKind::list);
  }
  // Task items.
  {
    const Document d = parse("- [ ] todo\n- [x] done\n- [X] also\n");
    REQUIRE(d.blocks.size() == 1);
    REQUIRE(d.blocks[0].children.size() == 3);
    CHECK(d.blocks[0].children[0].checked == std::optional<bool>(false));
    CHECK(d.blocks[0].children[1].checked == std::optional<bool>(true));
    CHECK(d.blocks[0].children[2].checked == std::optional<bool>(true));
    CHECK(all_text(d.blocks[0].children[0]).find("todo") != std::string::npos);
  }
  // Several blocks in one item.
  {
    const Document d = parse("- first\n\n  second paragraph\n\n  ```\n  code\n  ```\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& list = d.blocks[0];
    REQUIRE(list.children.size() == 1);
    const std::string text = all_text(list.children[0]);
    CHECK(text.find("first") != std::string::npos);
    CHECK(text.find("second paragraph") != std::string::npos);
    CHECK(text.find("code") != std::string::npos);
  }
  // Plus marker.
  {
    const Document d = parse("+ a\n");
    REQUIRE(d.blocks.size() == 1);
    CHECK(d.blocks[0].kind == BlockKind::list);
  }
}

TEST_CASE("MD6 nested quotes with a list and code inside") {
  const Document d = parse(
      "> outer\n"
      "> > inner\n"
      ">\n"
      "> - item\n"
      ">\n"
      "> ```\n"
      "> code\n"
      "> ```\n");
  REQUIRE(d.blocks.size() == 1);
  CHECK(d.blocks[0].kind == BlockKind::quote);
  const std::vector<BlockKind> inner = kinds(d.blocks[0]);
  CHECK(std::find(inner.begin(), inner.end(), BlockKind::quote) != inner.end());
  CHECK(std::find(inner.begin(), inner.end(), BlockKind::list) != inner.end());
  CHECK(std::find(inner.begin(), inner.end(), BlockKind::code) != inner.end());
  const std::string text = all_text(d.blocks[0]);
  CHECK(text.find("outer") != std::string::npos);
  CHECK(text.find("inner") != std::string::npos);
  CHECK(text.find("item") != std::string::npos);
  CHECK(text.find("code") != std::string::npos);
}

TEST_CASE("MD7 tables: alignment, short and long rows, escaped bar, 17 columns, no delimiter row") {
  {
    const Document d = parse("| a | b |\n| --- | ---: |\n| 1 | 2 |\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& table = d.blocks[0];
    CHECK(table.kind == BlockKind::table);
    REQUIRE(table.align.size() == 2);
    CHECK(table.align[0] == Align::none);
    CHECK(table.align[1] == Align::right);
    REQUIRE(table.rows.size() == 2);
    CHECK(cell_text(table, 0, 0) == "a");
    CHECK(cell_text(table, 0, 1) == "b");
    CHECK(cell_text(table, 1, 0) == "1");
    CHECK(cell_text(table, 1, 1) == "2");
  }
  {
    const Document d = parse("| a | b | c | d |\n| :--- | :---: | ---: | --- |\n| 1 | 2 | 3 | 4 |\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& table = d.blocks[0];
    REQUIRE(table.align.size() == 4);
    CHECK(table.align[0] == Align::left);
    CHECK(table.align[1] == Align::centre);
    CHECK(table.align[2] == Align::right);
    CHECK(table.align[3] == Align::none);
  }
  {
    // Short rows are filled, extra cells dropped.
    const Document d = parse("| a | b |\n| --- | --- |\n| 1 |\n| 1 | 2 | 3 |\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& table = d.blocks[0];
    REQUIRE(table.rows.size() == 3);
    REQUIRE(table.rows[1].size() == 2);
    CHECK(cell_text(table, 1, 1).empty());
    REQUIRE(table.rows[2].size() == 2);
    CHECK(cell_text(table, 2, 1) == "2");
  }
  {
    // An escaped bar is a cell content bar.
    const Document d = parse("| a \\| b | c |\n| --- | --- |\n| x | y |\n");
    REQUIRE(d.blocks.size() == 1);
    const Block& table = d.blocks[0];
    CHECK(table.kind == BlockKind::table);
    CHECK(cell_text(table, 0, 0) == "a | b");
    CHECK(cell_text(table, 0, 1) == "c");
  }
  {
    // Seventeen columns is a paragraph.
    std::string header = "|";
    std::string delimiter = "|";
    for (int i = 0; i < 17; ++i) {
      header += " c |";
      delimiter += " --- |";
    }
    const Document d = parse(header + "\n" + delimiter + "\n");
    REQUIRE_FALSE(d.blocks.empty());
    CHECK(d.blocks[0].kind == BlockKind::paragraph);
    for (const BlockKind kind : kinds(d.blocks[0])) CHECK(kind != BlockKind::table);
  }
  {
    // A header without a delimiter row is not a table.
    const Document d = parse("| a | b |\n| 1 | 2 |\n");
    REQUIRE_FALSE(d.blocks.empty());
    CHECK(d.blocks[0].kind != BlockKind::table);
  }
  {
    // A delimiter with another number of cells is not a table.
    const Document d = parse("| a | b |\n| --- |\n");
    REQUIRE_FALSE(d.blocks.empty());
    CHECK(d.blocks[0].kind != BlockKind::table);
  }
}

// ---- Inline rules ------------------------------------------------------------------------

TEST_CASE("MD8 links, bare URLs with punctuation, and openable_link") {
  {
    const Document d = parse("[text](https://example.com/a)");
    REQUIRE(d.blocks.size() == 1);
    bool found = false;
    for (const Span& span : d.blocks[0].spans) {
      if (span.text == "text") {
        CHECK(span.link == "https://example.com/a");
        found = true;
      }
    }
    CHECK(found);
  }
  {
    const Document d = parse("<https://example.com/x>");
    bool found = false;
    for (const Span& span : d.blocks[0].spans)
      if (span.text == "https://example.com/x") {
        CHECK(span.link == "https://example.com/x");
        found = true;
      }
    CHECK(found);
  }
  {
    const Document d = parse("See https://example.com/a.");
    REQUIRE(d.blocks.size() == 1);
    bool found = false;
    for (const Span& span : d.blocks[0].spans)
      if (span.link == "https://example.com/a") {
        CHECK(span.text == "https://example.com/a");
        found = true;
      }
    CHECK(found);
    CHECK(plain_text(d.blocks[0].spans) == "See https://example.com/a.");
  }
  {
    const Document d = parse("(https://example.com/a) and http://x.test/b, done");
    REQUIRE(d.blocks.size() == 1);
    std::vector<std::string> links;
    for (const Span& span : d.blocks[0].spans)
      if (!span.link.empty()) links.push_back(span.link);
    REQUIRE(links.size() == 2);
    CHECK(links[0] == "https://example.com/a");
    CHECK(links[1] == "http://x.test/b");
  }
  {
    // A closing bracket stays when the URL balances it.
    const Document d = parse("https://en.wikipedia.org/wiki/Foo_(bar)");
    bool found = false;
    for (const Span& span : d.blocks[0].spans)
      if (span.link == "https://en.wikipedia.org/wiki/Foo_(bar)") found = true;
    CHECK(found);
  }

  // openable_link.
  CHECK(openable_link("http://example.com"));
  CHECK(openable_link("HTTPS://EXAMPLE.COM/x"));
  CHECK(openable_link("https://example.com:8080/a?b=c#d"));
  CHECK(openable_link("https://example.com/\xC4\x8D"));
  for (const std::string url :
       {"file:///C:/x", "javascript:alert(1)", "data:text/html,x", "relative/path", "./x",
        "https://user@example.com/x", "https://example.com/a b", "https://example.com\\x",
        "https://", "ftp://example.com/x", "https://example.com/\x01"}) {
    CAPTURE(url);
    CHECK_FALSE(openable_link(url));
  }
  const std::string long_url = "https://example.com/" + std::string(2049, 'a');
  CHECK_FALSE(openable_link(long_url));
  CHECK(openable_link(long_url.substr(0, 2048)));
}

TEST_CASE("MD9 HTML stays text, an image gives text and a link, and entities decode") {
  {
    const Document d = parse("<b>bold</b> and <div>html</div>");
    REQUIRE(d.blocks.size() == 1);
    CHECK(plain_text(d.blocks[0].spans) == "<b>bold</b> and <div>html</div>");
  }
  {
    const Document d = parse("![alt text](https://example.com/i.png)");
    REQUIRE(d.blocks.size() == 1);
    bool found = false;
    for (const Span& span : d.blocks[0].spans)
      if (span.text == "[Image: alt text]") {
        CHECK(span.link == "https://example.com/i.png");
        found = true;
      }
    CHECK(found);
  }
  {
    const Document d = parse("&amp; &lt; &gt; &quot; &#39; &copy;");
    REQUIRE(d.blocks.size() == 1);
    CHECK(plain_text(d.blocks[0].spans) == "& < > \" ' &copy;");
  }
}

TEST_CASE("MD10 CRLF, CR and LF give equal documents; invalid UTF-8 and NUL become valid UTF-8") {
  const std::string lf = "# Head\n\npara\nsecond\n\n- item\n\n```\ncode\n```\n";
  std::string crlf, cr;
  for (const char c : lf) {
    if (c == '\n') crlf += "\r\n";
    else crlf += c;
  }
  for (const char c : lf) {
    if (c == '\n') cr += '\r';
    else cr += c;
  }
  const std::string lf_dump = dump(parse(lf));
  CHECK(dump(parse(crlf)) == lf_dump);
  CHECK(dump(parse(cr)) == lf_dump);

  const std::string bad = std::string("a\xFF") + std::string("b\0c", 3) + "d";
  const Document document = parse(bad);
  const std::string text = dump(document);
  CHECK(valid_utf8(text));
  const std::string joined = document.blocks.empty() ? "" : plain_text(document.blocks[0].spans);
  CHECK(joined.find("\xEF\xBF\xBD") != std::string::npos);
  CHECK(joined.find('a') != std::string::npos);
  CHECK(joined.find('d') != std::string::npos);
}

TEST_CASE("MD11 every prefix of a rich sample parses, and the full prefix equals the full parse") {
  const std::string sample =
      "# Title\n\nA **bold** and *italic* [link](https://example.com) with `code`.\n"
      "line two  \nline three\n\n"
      "- item one\n  - nested\n- [x] done\n\n"
      "> quote\n>\n> - list in quote\n\n"
      "```cpp\nint main() { return 0; }\n```\n\n"
      "| a | b |\n| --- | ---: |\n| 1 | 2 |\n\n"
      "---\n\n"
      "![alt](https://example.com/i.png) &amp; text\n";
  std::string previous;
  for (std::size_t length = 0; length <= sample.size(); ++length) {
    CAPTURE(length);
    const Document document = parse(std::string_view(sample).substr(0, length));
    const std::string current = dump(document);
    CHECK(valid_utf8(current));
    if (length == sample.size()) CHECK(current == dump(parse(sample)));
  }
}

TEST_CASE("MD12 64 KiB of hostile input ends within 2 s, depth at most 8, and large input truncates") {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"stars", std::string(kMaxBytes, '*')},
      {"brackets", std::string(kMaxBytes, '[')},
      {"quotes", std::string(kMaxBytes, '>')},
      {"pipes", std::string(kMaxBytes, '|')},
      {"backticks", std::string(kMaxBytes, '`')},
      {"lists", std::string(kMaxBytes / 2, '-')},
      {"nested lists", [] {
         std::string text;
         while (text.size() < kMaxBytes) text += "- ";
         return text;
       }()},
      {"one line", std::string(kMaxBytes, 'a')},
  };
  for (const auto& [name, text] : cases) {
    CAPTURE(name);
    const auto start = std::chrono::steady_clock::now();
    const Document document = parse(text);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    CHECK(elapsed <= 2000);
    CHECK(document_depth(document) <= static_cast<std::size_t>(kMaxDepth));
    CHECK(dump(document).size() < 4 * kMaxBytes);
  }
  // A file over kMaxBytes is cut and marked truncated.
  const Document cut = parse(std::string(kMaxBytes + 500, 'a'));
  CHECK(cut.truncated);
  // More blocks than kMaxBlocks is cut and marked truncated.
  std::string many;
  for (int i = 0; i < kMaxBlocks + 100; ++i) many += "- a\n";
  const Document blocks = parse(many);
  CHECK(blocks.truncated);
}

// ---- Highlighting and cache ---------------------------------------------------------------

TEST_CASE("MD13 highlight is ordered, non-overlapping, inside the text, and knows tokens") {
  const std::string cpp =
      "// a comment\n"
      "int main() { return 42; }\n"
      "const char* s = \"text\";\n";
  const std::vector<Token> tokens = highlight("cpp", cpp);
  REQUIRE_FALSE(tokens.empty());
  std::size_t previous_end = 0;
  for (const Token& token : tokens) {
    CAPTURE(token.begin);
    CAPTURE(token.end);
    CHECK(token.begin < token.end);
    CHECK(token.end <= cpp.size());
    CHECK(token.begin >= previous_end);
    previous_end = token.end;
  }
  bool keyword = false, number = false, string = false, comment = false;
  for (const Token& token : tokens) {
    const std::string_view part = std::string_view(cpp).substr(token.begin, token.end - token.begin);
    if (token.kind == TokenKind::keyword) keyword = true;
    if (token.kind == TokenKind::number && part == "42") number = true;
    if (token.kind == TokenKind::string &&
        part.find("\"text\"") != std::string_view::npos)
      string = true;
    if (token.kind == TokenKind::comment && part.find("// a comment") != std::string_view::npos)
      comment = true;
  }
  CHECK(keyword);
  CHECK(number);
  CHECK(string);
  CHECK(comment);

  // Diff lines: whole lines; +++ and --- are plain.
  const std::string diff =
      "--- a/file\n"
      "+++ b/file\n"
      "@@ -1 +1 @@\n"
      "-old\n"
      "+new\n";
  const std::vector<Token> diff_tokens = highlight("diff", diff);
  std::size_t last_end = 0;
  bool hunk = false, removed = false, added = false, plain_header = true;
  for (const Token& token : diff_tokens) {
    CHECK(token.begin >= last_end);
    CHECK(token.end <= diff.size());
    last_end = token.end;
    const std::string_view part =
        std::string_view(diff).substr(token.begin, token.end - token.begin);
    if (token.kind == TokenKind::hunk && part.starts_with("@@")) hunk = true;
    if (token.kind == TokenKind::removed && part.find("-old") != std::string_view::npos)
      removed = true;
    if (token.kind == TokenKind::added && part.find("+new") != std::string_view::npos)
      added = true;
    if ((part.starts_with("+++") || part.starts_with("---")) &&
        (token.kind == TokenKind::added || token.kind == TokenKind::removed))
      plain_header = false;
  }
  CHECK(hunk);
  CHECK(removed);
  CHECK(added);
  CHECK(plain_header);

  // An unknown language gives no tokens.
  CHECK(highlight("not-a-language", "int x = 1;").empty());
  // Over 16 KiB gives no tokens.
  CHECK(highlight("cpp", std::string(16 * 1024 + 1, 'a')).empty());
  // An open string and an open comment still give ordered tokens.
  for (const std::string open : {std::string("int x = \"unterminated"),
                                 std::string("int x; /* open")}) {
    const std::vector<Token> open_tokens = highlight("cpp", open);
    std::size_t end = 0;
    for (const Token& token : open_tokens) {
      CHECK(token.begin >= end);
      CHECK(token.end <= open.size());
      end = token.end;
      CHECK(token.begin < token.end);
    }
  }
}

TEST_CASE("MD14 the cache parses changed text, keeps keys apart, and holds at most 256 documents") {
  Cache cache;
  const auto first = cache.get("run1:lead:0:text", "hello");
  CHECK(cache.parses() == 1);
  const auto same = cache.get("run1:lead:0:text", "hello");
  CHECK(cache.parses() == 1);
  CHECK(dump(*first) == dump(*same));

  // Equal length with other content parses again.
  const auto changed = cache.get("run1:lead:0:text", "world");
  CHECK(cache.parses() == 2);
  CHECK(dump(*changed) != dump(*first));

  // Keys of two runs are separate.
  const auto other_key = cache.get("run2:lead:0:text", "world");
  CHECK(cache.parses() == 3);
  CHECK(dump(*other_key) == dump(*changed));

  // The cache keeps a copy of the text, not a view.
  std::string mutable_text = "copy";
  Cache copy_cache;
  const auto a = copy_cache.get("k", mutable_text);
  mutable_text[0] = 'X';
  const auto b = copy_cache.get("k", "copy");
  CHECK(copy_cache.parses() == 1);
  CHECK(dump(*a) == dump(*b));

  // At most 256 documents, least recently used goes first.
  Cache lru;
  for (int i = 0; i < 256; ++i) lru.get("k" + std::to_string(i), "text " + std::to_string(i));
  CHECK(lru.parses() == 256);
  lru.get("k0", "text 0");  // still cached; k0 becomes the most recently used
  CHECK(lru.parses() == 256);
  lru.get("k256", "text 256");  // evicts k1, the least recently used
  CHECK(lru.parses() == 257);
  lru.get("k0", "text 0");  // still cached
  CHECK(lru.parses() == 257);
  lru.get("k1", "text 1");  // evicted: parses again
  CHECK(lru.parses() == 258);

  // clear() makes the next get parse again (whether or not it resets the counter).
  const std::size_t before_clear = lru.parses();
  lru.clear();
  const auto after_clear = lru.get("k1", "text 1");
  CHECK(dump(*after_clear).size() > 0);
  CHECK((lru.parses() == before_clear + 1 || lru.parses() == 1));
}

TEST_CASE("MD15 whole_json accepts only one object or array with surrounding spaces") {
  CHECK(whole_json(R"({"a":1})"));
  CHECK(whole_json("  [1, 2]  \n"));
  CHECK(whole_json("{\n  \"a\": false\n}"));
  CHECK(whole_json("[ ]"));
  for (const std::string text :
       {"42", "true", "\"text\"", "null", "Here {\"a\":1}", "{\"a\":1} extra", "{\"a\":",
        "", "   ", "[] []", "{a:1}"}) {
    CAPTURE(text);
    CHECK_FALSE(whole_json(text));
  }
}
