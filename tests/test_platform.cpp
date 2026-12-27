// Cross-platform adapter tests: C6, C7, C8, C12, C14 and platform helpers.
// Spec: docs/design/releases-ports-scores.md sections 3.2, 3.3, 3.6 and 3.7.
#include "platform_support.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include <app/asset_lookup.h>
#include <nexus/cli_runner.h>
#include <nexus/config.h>
#include <nexus/session.h>
#include <nlohmann/json.hpp>
#include <platform.h>
#include <replace_file.h>

namespace fs = std::filesystem;
using namespace nexus;

namespace {

std::string read_bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_bytes(const fs::path& path, std::string_view text) {
  if (path.has_parent_path()) fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

struct TempDir {
  fs::path root;
  explicit TempDir(const char* tag) {
    static int serial = 0;
    root = fs::temp_directory_path() /
           ("nexus-platform-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++serial) + "-" + tag);
    fs::create_directories(root);
  }
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

struct EnvRestore {
  std::string name;
  std::string old_value;
  bool had = false;
  explicit EnvRestore(const char* key) : name(key) {
    old_value = nexus_test::variable(key);
    had = !old_value.empty();
  }
  ~EnvRestore() {
    if (had) nexus_test::set_variable(name.c_str(), old_value);
    else nexus_test::unset_variable(name.c_str());
  }
};

}  // namespace

#if !defined(_WIN32) && !defined(__APPLE__)
TEST_CASE("C6 Linux data_dir respects absolute XDG_DATA_HOME and falls back to ~/.local/share") {
  EnvRestore save_home("HOME");
  EnvRestore save_xdg("XDG_DATA_HOME");

  nexus_test::set_variable("HOME", "/home/a");
  nexus_test::set_variable("XDG_DATA_HOME", "/data");
  CHECK((data_dir(HostEnv::system()) == fs::path("/data/Nexus")));

  nexus_test::set_variable("XDG_DATA_HOME", "rel");
  CHECK((data_dir(HostEnv::system()) == fs::path("/home/a/.local/share/Nexus")));
}
#endif

#ifdef __APPLE__
TEST_CASE("C6 macOS data_dir uses ~/Library/Application Support/Nexus") {
  EnvRestore save_home("HOME");
  nexus_test::set_variable("HOME", "/Users/a");
  CHECK((data_dir(HostEnv::system()) == fs::path("/Users/a/Library/Application Support/Nexus")));
}
#endif

#ifndef _WIN32
TEST_CASE("C7 data folder created by first start has mode 0700") {
  TempDir temp("c7");
  HostEnv host;
  host.home = temp.root / "home";
  host.local_app_data = temp.root / "local";
  fs::create_directories(host.home);
  fs::create_directories(host.local_app_data);

  const fs::path folder = data_dir(host);
  CHECK(make_private_folder(folder));
  CHECK(nexus_test::file_mode(folder) == 0700u);
  // Idempotent on a second call.
  CHECK(make_private_folder(folder));
}
#endif

TEST_CASE("C8 path case sensitivity matches platform rules") {
  TempDir temp("c8");
  const fs::path proj = temp.root / "proj";
  write_bytes(proj / "a", "hello");
  Config config = Config::defaults();
  TurnRequest turn;
  turn.agent = "t1";
  turn.provider = "claude";
  turn.access = Access::write;
  turn.workspace = proj;

  const std::string mixed = path_to_utf8(temp.root / "Proj" / "a");
  const std::string input = nlohmann::json{{"file_path", mixed}, {"content", "x"}}.dump();
  const PermissionCheck res = check_permission(config, turn, "Write", input, {});
#ifdef _WIN32
  CHECK(res.verdict == PermissionVerdict::allow);
#else
  CHECK(res.verdict == PermissionVerdict::deny);
#endif
}

TEST_CASE("C12 replace_file updates content, preserves mode on POSIX, and leaves no temporary file") {
  TempDir temp("c12");
  const fs::path target = temp.root / "config.json";
  write_bytes(target, "old");
  nexus_test::set_file_mode(target, 0640);

  std::string detail;
  REQUIRE(replace_file(target, "new", detail));
  CHECK(detail.empty());
  CHECK(read_bytes(target) == "new");
#ifndef _WIN32
  CHECK(nexus_test::file_mode(target) == 0640u);
#endif
  int tmp_files = 0;
  for (const auto& entry : fs::directory_iterator(temp.root))
    if (entry.path().extension() == ".tmp") ++tmp_files;
  CHECK(tmp_files == 0);
}

TEST_CASE("C14 find_assets prefers installed layout over parent assets folder") {
  TempDir temp("c14");
  const fs::path bin = temp.root / "bin";
  fs::create_directories(bin);
  const fs::path fallback_assets = temp.root / "assets";
  write_bytes(fallback_assets / "floor" / "manifest.json", "{}");

#if defined(_WIN32)
  CHECK((app::find_assets(bin) == fallback_assets));
#elif defined(__APPLE__)
  const fs::path installed = temp.root / "Resources" / "assets";
  write_bytes(installed / "floor" / "manifest.json", "{}");
  CHECK((app::find_assets(bin) == installed));
#else
  const fs::path installed = temp.root / "share" / "nexus" / "assets";
  write_bytes(installed / "floor" / "manifest.json", "{}");
  CHECK((app::find_assets(bin) == installed));
#endif
}

TEST_CASE("platform write_new_file and is_link semantics") {
  TempDir temp("helpers");
  const fs::path file = temp.root / "once.txt";
  CHECK(write_new_file(file, "first"));
  CHECK_FALSE(write_new_file(file, "second"));
  CHECK(read_bytes(file) == "first");

  const fs::path target = temp.root / "real_dir";
  fs::create_directories(target);
  const fs::path link = temp.root / "dir_link";
  REQUIRE(nexus_test::make_folder_link(link, target));
  CHECK(is_link(link));
  CHECK_FALSE(is_link(target));
  CHECK(is_link(temp.root / "missing_entry"));
  nexus_test::remove_folder_link(link);
}
