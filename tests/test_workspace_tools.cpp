// Workspace tools headless seams: the editor model, path containment and dirty guards.
// Spec: docs/design/nexus-live-workspace.md, tools.
#include "platform_support.h"

#ifdef _WIN32
#include <share.h>
#endif

#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <app/workspace_tools.h>

namespace fs = std::filesystem;
using namespace nexus::app;

namespace {

std::string read_bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_bytes(const fs::path& path, std::string_view bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

struct Scratch {
  fs::path root, ws;

  Scratch() {
    static int count = 0;
    root = fs::temp_directory_path() /
           ("nexus-tools-" + std::to_string(nexus_test::test_process_id()) + "-" +
            std::to_string(++count));
    ws = root / "ws";
    fs::create_directories(ws);
  }
  ~Scratch() {
    std::error_code ignored;
    // Remove folder links first so remove_all does not follow them.
    for (const auto& entry : fs::directory_iterator(ws, ignored)) {
      if (entry.is_symlink() || entry.is_directory()) {
        nexus_test::remove_folder_link(entry.path());
      }
    }
    fs::remove_all(root, ignored);
  }
};

bool refused(const std::string& error) {
  return error == "File is outside the workspace" || error == "Could not open file";
}

}  // namespace

TEST_CASE("Editor: UTF-8 BOM and CRLF survive edit and save; case alias is one tab") {
  Scratch scratch;
  const fs::path file = scratch.ws / "src" / "a.txt";
  write_bytes(file, std::string("\xEF\xBB\xBF") + "one\r\n");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;
  CHECK(tools.open_file("src/a.txt", error) == ToolResult::ok);
  CHECK(error.empty());
  REQUIRE(tools.documents().size() == 1);
  CHECK_FALSE(tools.has_dirty());

#ifdef _WIN32
  // Windows-only: case-insensitive file systems alias SRC/A.TXT to src/a.txt.
  error.clear();
  CHECK(tools.open_file("SRC/A.TXT", error) == ToolResult::ok);
  CHECK(tools.documents().size() == 1);

  CHECK(tools.edit_file("SRC/A.TXT", "two\n"));
#else
  CHECK(tools.edit_file("src/a.txt", "two\n"));
#endif
  CHECK(tools.has_dirty());
  REQUIRE(tools.documents().size() == 1);
  CHECK(tools.documents()[0].dirty);

  error.clear();
  CHECK(tools.save_file("src/a.txt", error) == ToolResult::ok);
  CHECK(error.empty());
  CHECK_FALSE(tools.has_dirty());
  CHECK_FALSE(tools.documents()[0].dirty);
  CHECK(read_bytes(file) == std::string("\xEF\xBB\xBF") + "two\r\n");

  error.clear();
  CHECK(tools.close_file("src/a.txt", std::nullopt, error) == ToolResult::ok);
  CHECK(tools.documents().empty());
}

TEST_CASE("Editor: an external replacement makes Save fail and preserves both contents") {
  Scratch scratch;
  const fs::path file = scratch.ws / "a.txt";
  write_bytes(file, "one\r\n");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;
  REQUIRE(tools.open_file("a.txt", error) == ToolResult::ok);
  REQUIRE(tools.edit_file("a.txt", "mine\n"));
  const std::string edited_text = tools.documents()[0].text;
  write_bytes(file, "external");

  error.clear();
  CHECK(tools.save_file("a.txt", error) == ToolResult::error);
  CHECK(error == "File changed on disk");
  CHECK(tools.has_dirty());
  CHECK(tools.documents()[0].dirty);
  CHECK(tools.documents()[0].text == edited_text);
  CHECK(read_bytes(file) == "external");
}

TEST_CASE("Editor: escapes, alternate streams, junctions and device paths are refused") {
  Scratch scratch;
  write_bytes(scratch.ws / "a.txt", "ok");
  const fs::path outside = scratch.root / "outside";
  write_bytes(outside / "secret.txt", "secret");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;

  error.clear();
  CHECK(tools.open_file("../outside/secret.txt", error) == ToolResult::error);
  CHECK(refused(error));

#ifdef _WIN32
  // Windows-only: NTFS alternate data streams.
  error.clear();
  CHECK(tools.open_file("a.txt:stream", error) == ToolResult::error);
  CHECK(refused(error));
#else
  // POSIX counterpart: backslash in a file name is refused off Windows.
  error.clear();
  CHECK(tools.open_file("sub\\a.txt", error) == ToolResult::error);
  CHECK(refused(error));
#endif

  error.clear();
  CHECK(tools.open_file((outside / "secret.txt").string(), error) == ToolResult::error);
  CHECK(refused(error));

  error.clear();
  CHECK(tools.open_file("NUL", error) == ToolResult::error);
  CHECK_FALSE(error.empty());

  const fs::path link = scratch.ws / "linked";
  REQUIRE(nexus_test::make_folder_link(link, outside));
  error.clear();
  CHECK(tools.open_file("linked/secret.txt", error) == ToolResult::error);
  CHECK(refused(error));
  CHECK(tools.documents().empty());
}

TEST_CASE("C11 Editor: parent folder replaced by a link between open and save fails safely") {
  Scratch scratch;
  const fs::path sub = scratch.ws / "sub";
  const fs::path outside = scratch.root / "outside";
  write_bytes(sub / "a.txt", "before\n");
  write_bytes(outside / "a.txt", "secret\n");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;
  REQUIRE(tools.open_file("sub/a.txt", error) == ToolResult::ok);
  REQUIRE(tools.edit_file("sub/a.txt", "evil\n"));

  fs::rename(sub, scratch.ws / "sub_orig");
  REQUIRE(nexus_test::make_folder_link(sub, outside));

  error.clear();
  CHECK(tools.save_file("sub/a.txt", error) == ToolResult::error);
  CHECK_FALSE(error.empty());
  CHECK(read_bytes(outside / "a.txt") == "secret\n");
}

TEST_CASE("Editor: binary, invalid UTF-8, oversized and missing or non-file paths") {
  Scratch scratch;
  write_bytes(scratch.ws / "nul.bin", std::string("\x00" "abc", 4));
  write_bytes(scratch.ws / "bad.txt", "\xFF\xFE");
  write_bytes(scratch.ws / "big.txt", std::string(2 * 1024 * 1024 + 1, 'a'));
  fs::create_directories(scratch.ws / "folder");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;

  error.clear();
  CHECK(tools.open_file("nul.bin", error) == ToolResult::error);
  CHECK(error == "File is not editable UTF-8 text");
  error.clear();
  CHECK(tools.open_file("bad.txt", error) == ToolResult::error);
  CHECK(error == "File is not editable UTF-8 text");
  error.clear();
  CHECK(tools.open_file("big.txt", error) == ToolResult::error);
  CHECK(error == "File exceeds 2 MiB");
  error.clear();
  CHECK(tools.open_file("missing.txt", error) == ToolResult::error);
  CHECK(error == "Could not open file");
  CHECK_FALSE(fs::exists(scratch.ws / "missing.txt"));
  error.clear();
  CHECK(tools.open_file("folder", error) == ToolResult::error);
  CHECK(error == "Could not open file");
  CHECK(tools.documents().empty());
}

TEST_CASE("Editor: dirty tab close needs a choice; cancel, discard and save all obey the guard") {
  Scratch scratch;
  const fs::path a = scratch.ws / "a.txt";
  const fs::path b = scratch.ws / "b.txt";
  write_bytes(a, "original-a\r\n");
  write_bytes(b, "original-b\r\n");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;
  REQUIRE(tools.open_file("a.txt", error) == ToolResult::ok);
  REQUIRE(tools.open_file("b.txt", error) == ToolResult::ok);
  REQUIRE(tools.edit_file("a.txt", "A\n"));
  REQUIRE(tools.edit_file("b.txt", "B\n"));

  error.clear();
  CHECK(tools.close_file("a.txt", std::nullopt, error) == ToolResult::needs_decision);
  CHECK(tools.documents().size() == 2);
  error.clear();
  CHECK(tools.close_file("a.txt", DirtyChoice::cancel, error) == ToolResult::cancelled);
  CHECK(tools.documents().size() == 2);
  CHECK(tools.has_dirty());

  error.clear();
  CHECK(tools.close_file("a.txt", DirtyChoice::discard, error) == ToolResult::ok);
  CHECK(tools.documents().size() == 1);
  CHECK(read_bytes(a) == "original-a\r\n");
  CHECK(tools.has_dirty());

  error.clear();
  CHECK(tools.resolve_dirty(DirtyChoice::cancel, error) == ToolResult::cancelled);
  CHECK(tools.has_dirty());
  CHECK(tools.documents().size() == 1);
  error.clear();
  CHECK(tools.resolve_dirty(DirtyChoice::save_all, error) == ToolResult::ok);
  CHECK_FALSE(tools.has_dirty());
  CHECK(read_bytes(b) == "B\r\n");

  // Discard approves leaving; the dirty buffer remains until set_workspace commits.
  REQUIRE(tools.edit_file("b.txt", "C\n"));
  error.clear();
  CHECK(tools.resolve_dirty(DirtyChoice::discard, error) == ToolResult::ok);
  CHECK(tools.has_dirty());
  CHECK(tools.documents().size() == 1);
  CHECK(read_bytes(b) == "B\r\n");

  const fs::path ws2 = scratch.root / "ws2";
  fs::create_directories(ws2);
  tools.set_workspace(ws2);
  CHECK(tools.documents().empty());
  CHECK_FALSE(tools.has_dirty());
}

#ifdef _WIN32
// Windows-only: mandatory write-deny file lock via _SH_DENYWR (POSIX has no mandatory lock, and CI runs as root).
TEST_CASE("Editor: Save All stops on a failed write, keeps failed clean/earlier committed state") {
  Scratch scratch;
  const fs::path a = scratch.ws / "a.txt";
  const fs::path b = scratch.ws / "b.txt";
  write_bytes(a, "old-a\r\n");
  write_bytes(b, "old-b\r\n");
  WorkspaceTools tools;
  tools.set_workspace(scratch.ws);
  std::string error;
  REQUIRE(tools.open_file("a.txt", error) == ToolResult::ok);
  REQUIRE(tools.open_file("b.txt", error) == ToolResult::ok);
  REQUIRE(tools.edit_file("a.txt", "new-a\n"));
  REQUIRE(tools.edit_file("b.txt", "new-b\n"));

  std::FILE* lock = _wfsopen(b.c_str(), L"rb", _SH_DENYWR);
  REQUIRE(lock != nullptr);
  error.clear();
  const ToolResult result = tools.resolve_dirty(DirtyChoice::save_all, error);
  std::fclose(lock);

  CHECK(result == ToolResult::error);
  CHECK(error == "Could not save file");
  CHECK(tools.has_dirty());
  REQUIRE(tools.documents().size() == 2);
  CHECK_FALSE(tools.documents()[0].dirty);
  CHECK(tools.documents()[1].dirty);
  CHECK(read_bytes(a) == "new-a\r\n");
  CHECK(read_bytes(b) == "old-b\r\n");
}
#endif
