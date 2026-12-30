#pragma once

#include "platform_support.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace multi_root_test {
namespace fs = std::filesystem;

inline std::string utf8(const fs::path& path, bool generic = false) {
  const auto bytes = generic ? path.generic_u8string() : path.u8string();
  return {bytes.begin(), bytes.end()};
}

inline fs::path path_from_utf8(std::string_view text) {
  std::u8string out;
  out.reserve(text.size());
  for (const char c : text) out.push_back(static_cast<char8_t>(c));
  return fs::path(out);
}

inline std::string case_alias(const fs::path& root, std::string_view original,
                              std::string_view alt) {
  std::error_code error;
  const fs::path probe = root.empty() ? path_from_utf8(alt) : root / path_from_utf8(alt);
  return fs::exists(probe, error) && !error ? std::string(alt) : std::string(original);
}

inline std::string read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  REQUIRE(input.good());
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

inline void write(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary);
  output << text;
  output.close();
  REQUIRE(output.good());
}

struct Scratch {
  fs::path root, ws, app, server, docs, file;

  Scratch() {
    static unsigned serial = 0;
    root = fs::temp_directory_path() /
           ("nexus-multi-root-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++serial));
    ws = root / "ws";
    app = ws / "app";
    server = root / "server";
    docs = root / "docs";
    file = ws / "a.code-workspace";
    for (const auto& path : {app, server, docs}) fs::create_directories(path);
    root = fs::canonical(root);
    ws = root / "ws";
    app = ws / "app";
    server = root / "server";
    docs = root / "docs";
    file = ws / "a.code-workspace";
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  ~Scratch() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
};

#ifdef _WIN32
struct FileLock {
  HANDLE handle;
  FileLock(const fs::path& path, DWORD share)
      : handle(CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr)) {}
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;
  ~FileLock() {
    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  }
};
#endif

struct Junction {
  fs::path path;
  Junction(const fs::path& link, const fs::path& target) : path(link) {
    REQUIRE(nexus_test::make_folder_link(link, target));
  }
  Junction(const Junction&) = delete;
  Junction& operator=(const Junction&) = delete;
  ~Junction() { nexus_test::remove_folder_link(path); }
};
}  // namespace multi_root_test
