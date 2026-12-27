#include "delete_file.h"

#include <system_error>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "text_util.h"

namespace nexus {

namespace fs = std::filesystem;

DeleteResult delete_file(const fs::path& root, std::string_view name) {
  // Git reports Windows paths with forward slashes. Reject other Windows path
  // syntax before converting a status entry into a filesystem operation.
  if (name.find_first_of("\\:") != name.npos) return {.changed = true};
  const auto relative = fs::path(wide_from_utf8(name));
  if (utf8_from_wide(relative.native()) != name) return {.changed = true};
  // The \\?\ form from the start, so that long paths work in every call.
  auto base = fs::path(root).make_preferred().native();
  if (!base.starts_with(L"\\\\?\\")) {
    if (base.starts_with(L"\\\\")) base = L"\\\\?\\UNC\\" + base.substr(2);
    else base = L"\\\\?\\" + base;
  }
  const fs::path top(base);
  fs::path path = top;
  for (const auto& part : relative) {
    if (part == L"." || part == L"..") return {.changed = true};
    path /= part;
    if (path == top / relative) break;
    const auto flags = GetFileAttributesW(path.c_str());
    if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT))
      return {.changed = true};
  }
  if (DeleteFileW(path.c_str())) return {};
  const std::error_code error(static_cast<int>(GetLastError()), std::system_category());
  return {.error = error.message()};
}

}  // namespace nexus
