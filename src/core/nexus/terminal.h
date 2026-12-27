#pragma once

#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app {

struct TerminalSize { int cols, rows; };
struct TerminalSpec { std::filesystem::path cwd, exe; std::vector<std::string> args; };
TerminalSpec user_shell(const std::filesystem::path& workspace);

enum class TerminalPhase { stopped, starting, running, exited, failed };
struct TerminalUpdate {
  TerminalPhase phase;
  std::string output, error;
  std::optional<int> exit_code;
};

class Terminal {
 public:
  Terminal();
  ~Terminal();
  bool start(const TerminalSpec&, TerminalSize);
  bool write(std::string_view bytes);
  void resize(TerminalSize);
  TerminalUpdate poll();
  void stop();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

struct TerminalCell {
  std::string text;
  std::optional<std::uint32_t> foreground, background;
  bool bold = false, inverse = false, continuation = false;
};

class TerminalScreen {
 public:
  explicit TerminalScreen(TerminalSize);
  void feed(std::string_view);
  void resize(TerminalSize);
  std::string line(int row) const;
  using Row = std::vector<TerminalCell>;
  const Row& display_row(int row) const;
  int history_size() const;
  int cursor_col() const;
  int cursor_row() const;
  bool cursor_visible() const { return cursor_visible_; }
  bool bracketed_paste() const { return bracketed_paste_; }
  bool application_cursor() const { return application_cursor_; }
  bool native_keys() const { return native_keys_; }
  bool report_focus() const { return report_focus_; }
  TerminalSize size() const { return size_; }
  static TerminalSize bounded_size(TerminalSize);

 private:
  struct Grid {
    std::vector<Row> rows;
    int x = 0, y = 0, saved_x = 0, saved_y = 0;
    bool wrapped = false;
  };
  enum class Parser { text, escape, intermediate, csi, osc, string };
  Grid& grid() { return alternate_ ? secondary_ : primary_; }
  const Grid& grid() const { return alternate_ ? secondary_ : primary_; }
  void put(std::string text, unsigned character);
  void csi(char final);
  void scroll(int lines);
  void index(bool reverse = false);
  void erase(int from, int to);
  void reset();
  void byte(unsigned char);

  TerminalSize size_{};
  Grid primary_, secondary_;
  std::deque<Row> history_;
  TerminalCell style_;
  int top_ = 0, bottom_ = 0, remaining_ = 0;
  unsigned character_ = 0, minimum_ = 0;
  Parser parser_ = Parser::text;
  std::string sequence_, utf8_;
  bool alternate_ = false, cursor_visible_ = true, bracketed_paste_ = false;
  bool application_cursor_ = false, auto_wrap_ = true, origin_ = false, osc_escape_ = false;
  bool native_keys_ = false, report_focus_ = false;
};

}
