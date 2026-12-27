#include "replace_file.h"

#include <atomic>
#include <limits>
#include <system_error>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nexus {

bool replace_file(const std::filesystem::path& file, std::string_view text, std::string& detail) {
  detail.clear();
  namespace fs = std::filesystem;

  fs::path temporary = file;
  // Several threads may write the same file.
  static std::atomic<unsigned> serial{0};
  temporary += "." + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++serial) + ".tmp";
  const HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    detail = "cannot create temporary file";
    return false;
  }
  const auto fail_clean = [&](std::string_view reason) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    detail = std::string(reason);
    return false;
  };
  DWORD written = 0;
  const bool flushed = text.size() <= std::numeric_limits<DWORD>::max() &&
                       WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                       written == text.size() && FlushFileBuffers(handle);
  const bool closed = CloseHandle(handle);
  if (!flushed || !closed) {
    return fail_clean("cannot write temporary file");
  }
  if (!MoveFileExW(temporary.c_str(), file.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return fail_clean("cannot replace the file");
  }
  return true;
}

}  // namespace nexus
