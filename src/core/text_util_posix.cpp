#include "text_util.h"

#include <algorithm>
#include <optional>

namespace nexus {
namespace {

static_assert(sizeof(wchar_t) == 4);

// Takes one character off the front. Null if it is broken; then what was wrong is taken off.
std::optional<char32_t> take_character(std::string_view& text) {
  const auto at = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
  const unsigned char lead = at(0);
  std::size_t size = 1;
  char32_t character = lead;
  unsigned char low = 0x80, high = 0xBF;   // of the second byte
  if (lead >= 0xC2 && lead <= 0xDF) {
    size = 2;
    character = lead & 0x1Fu;
  } else if (lead >= 0xE0 && lead <= 0xEF) {
    size = 3;
    character = lead & 0x0Fu;
    if (lead == 0xE0) low = 0xA0;    // else it would be longer than needed
    if (lead == 0xED) high = 0x9F;   // half of a UTF-16 pair
  } else if (lead >= 0xF0 && lead <= 0xF4) {
    size = 4;
    character = lead & 0x07u;
    if (lead == 0xF0) low = 0x90;
    if (lead == 0xF4) high = 0x8F;   // above U+10FFFF
  } else if (lead >= 0x80) {
    text.remove_prefix(1);
    return std::nullopt;
  }
  for (std::size_t i = 1; i < size; ++i) {
    if (i >= text.size() || at(i) < low || at(i) > high) {
      text.remove_prefix(i);
      return std::nullopt;
    }
    character = character << 6 | (at(i) & 0x3Fu);
    low = 0x80;
    high = 0xBF;
  }
  text.remove_prefix(size);
  return character;
}

char lower(char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; }

}  // namespace

bool is_utf8(std::string_view text) {
  while (!text.empty()) {
    if (!take_character(text)) return false;
  }
  return true;
}

std::wstring wide_from_utf8(std::string_view text) {
  std::wstring out;
  out.reserve(text.size());
  while (!text.empty()) out += static_cast<wchar_t>(take_character(text).value_or(U'\uFFFD'));
  return out;
}

std::string utf8_from_wide(std::wstring_view text) {
  std::string out;
  out.reserve(text.size());
  for (const wchar_t wide : text) {
    auto ch = static_cast<char32_t>(wide);
    if (ch > 0x10FFFF || (ch >= 0xD800 && ch <= 0xDFFF)) ch = U'\uFFFD';
    if (ch < 0x80) {
      out += static_cast<char>(ch);
      continue;
    }
    if (ch < 0x800) {
      out += static_cast<char>(0xC0 | ch >> 6);
    } else {
      if (ch < 0x10000) {
        out += static_cast<char>(0xE0 | ch >> 12);
      } else {
        out += static_cast<char>(0xF0 | ch >> 18);
        out += static_cast<char>(0x80 | (ch >> 12 & 0x3F));
      }
      out += static_cast<char>(0x80 | (ch >> 6 & 0x3F));
    }
    out += static_cast<char>(0x80 | (ch & 0x3F));
  }
  return out;
}

bool equal_ignoring_case(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, {}, lower, lower);
}

}  // namespace nexus
