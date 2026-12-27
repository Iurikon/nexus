#include "lock_file.h"

#include <string>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nexus {

namespace fs = std::filesystem;

std::shared_ptr<void> lock_file_for_reading(const fs::path& path, fs::path& locked) {
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  std::shared_ptr<void> guard(file, [](void* handle) { CloseHandle(handle); });
  std::wstring name(32768, L'\0');
  const DWORD size = GetFinalPathNameByHandleW(file, name.data(), static_cast<DWORD>(name.size()),
                                               FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (size == 0 || size >= name.size()) return {};
  name.resize(size);
  if (name.starts_with(L"\\\\?\\UNC\\")) name.replace(0, 8, L"\\\\");
  else if (name.starts_with(L"\\\\?\\")) name.erase(0, 4);
  locked = std::move(name);
  return guard;
}

}  // namespace nexus
