#include "platform.h"

#include <algorithm>
#include <limits>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <nexus/config.h>
#include <nexus/process.h>

#include "text_util.h"

namespace nexus {

namespace fs = std::filesystem;

unsigned long process_id() { return GetCurrentProcessId(); }

std::string program_name(std::string_view name) { return std::string(name) + ".exe"; }

bool is_program(const fs::path& path) {
  std::error_code error;
  return equal_ignoring_case(path_to_utf8(path.extension()), ".exe") &&
         fs::is_regular_file(path, error);
}

bool same_path_name(std::string_view a, std::string_view b) { return equal_ignoring_case(a, b); }
bool same_variable_name(std::string_view a, std::string_view b) { return equal_ignoring_case(a, b); }

bool same_path_part(const fs::path& a, const fs::path& b) {
  return same_path_name(path_to_utf8(a), path_to_utf8(b));
}

fs::path real_path(const fs::path& path, std::error_code& error) { return fs::canonical(path, error); }

fs::path weakly_real_path(const fs::path& path, std::error_code& error) {
  return fs::weakly_canonical(path, error);
}

bool is_link(const fs::path& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool write_new_file(const fs::path& path, std::string_view text) {
  if (text.size() > std::numeric_limits<DWORD>::max()) return false;
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool success = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                       written == text.size();
  CloseHandle(file);
  if (!success) DeleteFileW(path.c_str());
  return success;
}

bool make_private_folder(const fs::path& path) {
  std::error_code error;
  fs::create_directories(path, error);
  return fs::is_directory(path, error);
}

bool start_detached(const fs::path& exe, const std::vector<std::string>& args) {
  if (!is_program(exe) || std::ranges::any_of(args, [](const std::string& arg) {
        return arg.find('\0') != arg.npos;
      })) return false;
  std::wstring command = quote_arguments(exe, args);
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr,
                      nullptr, &startup, &info)) return false;
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return true;
}

std::string forward_slashes(std::string_view path) {
  std::string out(path);
  std::ranges::replace(out, '\\', '/');
  return out;
}

}  // namespace nexus
