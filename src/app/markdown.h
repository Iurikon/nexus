#pragma once
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// A bounded subset of Markdown for text that models write, also while it still streams.
// No ImGui here. The rules are in docs/design/chat-markdown-chrome.md, section 2.1.
namespace nexus::app::markdown {

enum Style : std::uint8_t { plain = 0, bold = 1, italic = 2, strike = 4, code = 8 };
struct Span {
  std::string text;                        // never contains a newline
  std::uint8_t style = plain;
  std::string link;                        // destination as written; empty: no link
  bool line_break = false;                 // a hard break; text is empty
};
enum class BlockKind { paragraph, heading, code, quote, list, item, rule, table };
enum class Align { none, left, centre, right };
struct Block {
  BlockKind kind = BlockKind::paragraph;
  int level = 0;                           // heading 1 to 6; ordered list: first number
  bool ordered = false;
  std::optional<bool> checked;             // task item
  std::vector<Span> spans;                 // paragraph, heading
  std::string text, language;              // code; text has \n endings, no last newline
  bool closed = true;                      // false: fence still open at the end
  std::vector<Block> children;             // quote, list (items), item
  std::vector<Align> align;                // table: one per column
  std::vector<std::vector<std::vector<Span>>> rows;   // table, header first
};
struct Document {
  std::vector<Block> blocks;
  bool truncated = false;
};

inline constexpr std::size_t kMaxBytes = 64 * 1024, kMaxBlocks = 4096;
inline constexpr int kMaxDepth = 8, kMaxColumns = 16;
Document parse(std::string_view text);     // never throws on bad input

bool openable_link(std::string_view url);
bool whole_json(std::string_view text);    // the trimmed text is one JSON object or array

enum class TokenKind { plain, keyword, string, number, comment, added, removed, hunk };
struct Token {
  std::size_t begin = 0, end = 0;
  TokenKind kind = TokenKind::plain;
};
std::vector<Token> highlight(std::string_view language, std::string_view code);

// Parses again only if the text changed. Keeps the 256 documents used last.
class Cache {
 public:
  std::shared_ptr<const Document> get(std::string_view key, std::string_view text);
  std::size_t parses() const { return parses_; }
  void clear();

 private:
  struct Entry {
    std::string key, text;
    std::shared_ptr<const Document> document;
  };
  std::list<Entry> entries_;               // used last first
  std::unordered_map<std::string_view, std::list<Entry>::iterator> index_;   // views of the keys
  std::size_t parses_ = 0;
};

}  // namespace nexus::app::markdown
