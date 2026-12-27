// Small facts about the system. platform_win32.cpp and platform_posix.cpp.
#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace nexus {

unsigned long process_id();
std::string program_name(std::string_view name);           // "codex" -> "codex.exe" or "codex"
#ifdef _WIN32
inline constexpr char kPathListSeparator = ';';
#else
inline constexpr char kPathListSeparator = ':';
#endif
bool is_program(const std::filesystem::path&);             // regular file that can be started
bool same_path_name(std::string_view, std::string_view);   // two names or paths in UTF-8
bool same_variable_name(std::string_view, std::string_view);
std::filesystem::path real_path(const std::filesystem::path&, std::error_code&);  // no links, true case
bool is_link(const std::filesystem::path&);                // link or junction; also if it cannot be read
bool write_new_file(const std::filesystem::path&, std::string_view text);   // fails if it exists
bool make_private_folder(const std::filesystem::path&);    // with parents; others cannot read it
bool start_detached(const std::filesystem::path& exe, const std::vector<std::string>& args);

// real_path of the part that exists, then the rest in its normal form.
std::filesystem::path weakly_real_path(const std::filesystem::path&, std::error_code&);
// Two parts of paths. Names that are not valid UTF-8 are told apart too.
bool same_path_part(const std::filesystem::path&, const std::filesystem::path&);
// `/` for `\`, where that is a separator. Elsewhere it is part of a name.
std::string forward_slashes(std::string_view path);

}  // namespace nexus
