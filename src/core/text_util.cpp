#include "text_util.h"

namespace nexus {

std::string cut_text(std::string text, std::size_t limit) {
  constexpr std::string_view dots = "...";
  if (text.size() <= limit) return text;
  if (limit <= dots.size()) return std::string(dots.substr(0, limit));
  std::size_t end = limit - dots.size();
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
  text.resize(end);
  text += dots;
  return text;
}

std::string_view trim(std::string_view text) {
  constexpr std::string_view space = " \t\r\n\f\v";
  const std::size_t begin = text.find_first_not_of(space);
  if (begin == std::string_view::npos) return {};
  return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

std::string_view first_line(std::string_view text) {
  return text.substr(0, text.find_first_of("\r\n"));
}

std::string with_valid_utf8(std::string text) {
  if (is_utf8(text)) return text;
  return utf8_from_wide(wide_from_utf8(text));
}

}  // namespace nexus
