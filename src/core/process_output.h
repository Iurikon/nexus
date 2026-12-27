// What process_win32.cpp and process_posix.cpp share.
#pragma once
#include <chrono>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace nexus {

inline constexpr std::chrono::milliseconds kDrainTime{2000};
inline constexpr std::chrono::milliseconds kKillTime{5000};

// Cuts a stream of bytes into lines.
class LineSplitter {
 public:
  explicit LineSplitter(const std::function<void(std::string_view)>& on_line)
      : on_line_(on_line) {}
  void add(std::string_view bytes);
  void finish();

 private:
  void append(std::string_view part);

  const std::function<void(std::string_view)>& on_line_;
  std::string line_;
  bool dropping_ = false;
};

// Keeps the last bytes of stderr.
class StderrTail {
 public:
  void add(std::string_view bytes);
  std::string finish() &&;   // without half a character at the front

 private:
  std::string text_;
  bool cut_ = false;
};

}  // namespace nexus
