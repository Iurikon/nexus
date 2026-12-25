#pragma once
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <vector>

// Remembers how high the rows of a scrolling list are, so that rows out of sight are not laid
// out. A row is measured again when anything that decides its height changes.
namespace nexus::app {

std::uint64_t row_signature(std::initializer_list<std::string_view> names,
                            std::initializer_list<std::size_t> numbers);

class RowHeights {
 public:
  void begin(bool follow);                  // inside the scrolling child
  bool skip(std::uint64_t signature, bool settled);   // true: out of sight, its place is kept
  void done();                              // after drawing a row that was not skipped
  void end(std::size_t rows);               // keeps what is in view in its place
  void clear() { rows_.clear(); }

 private:
  struct Row {
    std::uint64_t signature = 0;
    float height = 0;
  };
  std::vector<Row> rows_;
  std::size_t next_ = 0;
  std::uint64_t signature_ = 0;
  float top_ = 0, shift_ = 0, width_ = 0, scale_ = 0;
  bool follow_ = false;
};

}  // namespace nexus::app
