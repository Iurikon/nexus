// Small text helpers shared by the .cpp files of the core. Not part of its interface.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace nexus {

// Text over `limit` bytes is cut between UTF-8 characters and ends in "...". The
// result, dots included, is never longer than the limit.
std::string cut_text(std::string text, std::size_t limit);

std::string_view trim(std::string_view);         // without ASCII white space at both ends
bool contains_user_question(std::string_view);  // structured plan or report in provider text
std::string_view first_line(std::string_view);   // without its line ending

// Never fail: broken input becomes U+FFFD.
std::wstring wide_from_utf8(std::string_view);
std::string utf8_from_wide(std::wstring_view);
std::string with_valid_utf8(std::string);

bool is_utf8(std::string_view);

// Compares UTF-8 text the way Windows compares file and variable names. Other systems fold
// ASCII letters only. For labels and folder names; paths need same_path_name of platform.h.
bool equal_ignoring_case(std::string_view, std::string_view);

}  // namespace nexus
