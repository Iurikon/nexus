// D1–D6 in docs/design/multi-root-workspaces.md §6.7.
#include "multi_root_fixture.h"

#include <app/folder_files.h>
#include <nexus/workspace.h>

using namespace multi_root_test;
using namespace nexus;
using namespace nexus::app;

namespace {
struct Editor {
  Scratch tree;
  const WorkspaceFolder app{"app", utf8(tree.app)}, server{"server", utf8(tree.server)};
  FolderFiles files;
  std::string error;

  void open(std::string_view path) {
    REQUIRE_MESSAGE(files.open_file(path, error) == ToolResult::ok, error);
  }
  void two_documents() {
    write(tree.app / "README.md", "app\n");
    write(tree.server / "README.md", "server\n");
    files.set_folders({app, server});
    open("app/README.md");
    open("server/README.md");
  }
};
}  // namespace

TEST_CASE("D1 a plain folder retains the editor's relative paths and file guards") {
  Editor e;
  e.files.set_folders({e.app});
  CHECK_FALSE(e.files.several());
  SUBCASE("UTF-8 BOM, CRLF and aliases survive editing") {
    const auto file = e.tree.app / "src/a.txt";
    write(file, "\xEF\xBB\xBFone\r\n");
    const std::string alias = case_alias(e.tree.app, "src/a.txt", "SRC/A.TXT");
    e.open("src/a.txt");
    e.open(alias);
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == "src/a.txt");
    REQUIRE(e.files.edit_file(alias, "two\n"));
    CHECK(e.files.has_dirty());
    CHECK(e.files.save_file("src/a.txt", e.error) == ToolResult::ok);
    CHECK_FALSE(e.files.has_dirty());
    CHECK(read(file) == "\xEF\xBB\xBFtwo\r\n");
    CHECK(e.files.close_file("src/a.txt", std::nullopt, e.error) == ToolResult::ok);
    CHECK(e.files.documents().empty());
  }
  SUBCASE("external replacement leaves the edit and the replacement intact") {
    const auto file = e.tree.app / "a.txt";
    write(file, "old\n");
    e.open("a.txt");
    REQUIRE(e.files.edit_file("a.txt", "edit\n"));
    write(file, "external\n");
    CHECK(e.files.save_file("a.txt", e.error) == ToolResult::error);
    CHECK(e.error == "File changed on disk");
    CHECK(e.files.has_dirty());
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().text == "edit\n");
    CHECK(read(file) == "external\n");
  }
  SUBCASE("escape paths, alternate streams, device names and unsafe files are refused") {
    write(e.tree.server / "a.txt", "outside");
    write(e.tree.app / "a.txt", "inside");
    const Junction escape(e.tree.app / "linked", e.tree.server);
    for (const auto& path : {std::string{"../../server/a.txt"}, std::string{"a.txt:stream"},
                             std::string{"NUL"}, std::string{"linked/a.txt"},
                             utf8(e.tree.server / "a.txt")}) {
      CAPTURE(path);
      CHECK(e.files.open_file(path, e.error) == ToolResult::error);
    }
    write(e.tree.app / "nul.bin", std::string("\0abc", 4));
    write(e.tree.app / "bad.txt", "\xFF\xFE");
    write(e.tree.app / "big.txt", std::string(2 * 1024 * 1024 + 1, 'a'));
    fs::create_directory(e.tree.app / "directory");
    for (const auto& [path, message] : std::vector<std::pair<std::string, std::string>>{
             {"nul.bin", "File is not editable UTF-8 text"},
             {"bad.txt", "File is not editable UTF-8 text"},
             {"big.txt", "File exceeds 2 MiB"},
             {"missing.txt", "Could not open file"},
             {"directory", "Could not open file"}}) {
      CAPTURE(path);
      CHECK(e.files.open_file(path, e.error) == ToolResult::error);
      CHECK(e.error == message);
    }
    CHECK(e.files.documents().empty());
    CHECK_FALSE(fs::exists(e.tree.app / "missing.txt"));
  }
  SUBCASE("dirty choices guard closing and saving") {
    const auto file = e.tree.app / "a.txt";
    write(file, "old\n");
    e.open("a.txt");
    REQUIRE(e.files.edit_file("a.txt", "discarded\n"));
    CHECK(e.files.close_file("a.txt", std::nullopt, e.error) == ToolResult::needs_decision);
    CHECK(e.files.close_file("a.txt", DirtyChoice::cancel, e.error) == ToolResult::cancelled);
    CHECK(e.files.has_dirty());
    CHECK(e.files.close_file("a.txt", DirtyChoice::discard, e.error) == ToolResult::ok);
    CHECK(e.files.documents().empty());
    CHECK(read(file) == "old\n");
    e.open("a.txt");
    REQUIRE(e.files.edit_file("a.txt", "saved\n"));
    CHECK(e.files.resolve_dirty(DirtyChoice::cancel, e.error) == ToolResult::cancelled);
    CHECK(e.files.has_dirty());
    CHECK(e.files.resolve_dirty(DirtyChoice::save_all, e.error) == ToolResult::ok);
    CHECK_FALSE(e.files.has_dirty());
    CHECK(read(file) == "saved\n");
    REQUIRE(e.files.edit_file("a.txt", "leaving\n"));
    CHECK(e.files.resolve_dirty(DirtyChoice::discard, e.error) == ToolResult::ok);
    CHECK(e.files.has_dirty());
    e.files.set_folders({e.server});
    CHECK(e.files.documents().empty());
    CHECK_FALSE(e.files.has_dirty());
    CHECK(read(file) == "saved\n");
  }
#ifdef _WIN32
  // Windows-only: mandatory deny-write lock via FileLock (POSIX has no mandatory lock, and CI runs as root).
  SUBCASE("Save All leaves the failed buffer and earlier committed file intact") {
    const auto a = e.tree.app / "a.txt";
    const auto b = e.tree.app / "b.txt";
    write(a, "old-a\n");
    write(b, "old-b\n");
    e.open("a.txt");
    e.open("b.txt");
    REQUIRE(e.files.edit_file("a.txt", "new-a\n"));
    REQUIRE(e.files.edit_file("b.txt", "new-b\n"));
    FileLock lock(b, FILE_SHARE_READ);
    REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
    CHECK(e.files.resolve_dirty(DirtyChoice::save_all, e.error) == ToolResult::error);
    CHECK(e.error == "Could not save file");
    REQUIRE(e.files.documents().size() == 2);
    CHECK_FALSE(e.files.documents()[0].dirty);
    CHECK(e.files.documents()[1].dirty);
    CHECK(read(a) == "new-a\n");
    CHECK(read(b) == "old-b\n");
  }
#endif
}

TEST_CASE("D2 same-named files are separate documents and only one is saved") {
  Editor e;
  e.two_documents();
  REQUIRE(e.files.several());
  REQUIRE(e.files.documents().size() == 2);
  CHECK(e.files.documents()[0].path == "app/README.md");
  CHECK(e.files.documents()[1].path == "server/README.md");
  REQUIRE(e.files.edit_file("server/README.md", "changed\n"));
  CHECK(e.files.save_file("server/README.md", e.error) == ToolResult::ok);
  CHECK(read(e.tree.app / "README.md") == "app\n");
  CHECK(read(e.tree.server / "README.md") == "changed\n");
}

TEST_CASE("D3 a dirty document stays open and changes labels as roots change") {
  Editor e;
  const auto file = e.tree.app / "README.md";
  write(file, "original\n");
  e.files.set_folders({e.app});
  e.open("README.md");
  REQUIRE(e.files.edit_file("README.md", "pending\n"));
  const auto check = [&](std::string_view path) {
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == path);
    CHECK(e.files.documents().front().text == "pending\n");
    CHECK(e.files.documents().front().dirty);
    CHECK(read(file) == "original\n");
  };
  check("README.md");
  e.files.set_folders({e.app, e.server});
  check("app/README.md");
  e.files.set_folders({e.app});
  check("README.md");
}

TEST_CASE("D4 a folder-scoped dirty decision never settles the other folder") {
  Editor e;
  e.two_documents();
  REQUIRE(e.files.edit_file("app/README.md", "pending app\n"));
  REQUIRE(e.files.edit_file("server/README.md", "discard me\n"));
  REQUIRE(e.files.resolve_dirty_in(e.server.path, DirtyChoice::discard, e.error) == ToolResult::ok);
  CHECK_FALSE(e.files.has_dirty_in(e.server.path));
  CHECK(e.files.has_dirty_in(e.app.path));
  CHECK(read(e.tree.server / "README.md") == "server\n");
  e.open("server/README.md");
  REQUIRE(e.files.edit_file("server/README.md", "pending server\n"));
  write(e.tree.server / "README.md", "external\n");
  CHECK(e.files.resolve_dirty_in(e.server.path, DirtyChoice::save_all, e.error) == ToolResult::error);
  CHECK(e.error == "File changed on disk");
  CHECK(e.files.has_dirty_in(e.app.path));
  CHECK(e.files.has_dirty_in(e.server.path));
  CHECK(read(e.tree.app / "README.md") == "app\n");
  CHECK(read(e.tree.server / "README.md") == "external\n");
}

TEST_CASE("D5 nested paths open one tab owned by the inner folder") {
  Editor e;
  const auto mono = e.tree.root / "mono";
  const auto web = mono / "web";
  write(web / "a.ts", "text\n");
  e.files.set_folders({{"mono", utf8(mono)}, {"web", utf8(web)}});
  e.open("mono/web/a.ts");
  e.open("web/a.ts");
  REQUIRE(e.files.documents().size() == 1);
  CHECK(e.files.documents().front().path == "web/a.ts");
}

TEST_CASE("D5 adding a nested folder transfers ownership of an already-open file") {
  Editor e;
  const auto mono_dir = e.tree.root / "mono";
  const auto web_dir = mono_dir / "web";
  const auto file = web_dir / "a.ts";
  write(file, "original\n");
  const WorkspaceFolder mono{"mono", utf8(mono_dir)};
  const WorkspaceFolder web{"web", utf8(web_dir)};

  SUBCASE("opened under outer folder in multi-root workspace, then nested folder added and outer removed") {
    e.files.set_folders({mono, e.server});
    e.open("mono/web/a.ts");
    REQUIRE(e.files.edit_file("mono/web/a.ts", "pending\n"));

    // Adding nested folder `web` transfers ownership from `mono` to `web`.
    e.files.set_folders({mono, e.server, web});
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == "web/a.ts");
    CHECK(e.files.documents().front().text == "pending\n");
    CHECK(e.files.documents().front().dirty);
    CHECK_FALSE(e.files.has_dirty_in(mono.path));
    CHECK(e.files.has_dirty_in(web.path));
    CHECK(e.files.resolve_dirty_in(mono.path, DirtyChoice::discard, e.error) == ToolResult::ok);
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().dirty);
    CHECK(e.files.documents().front().text == "pending\n");

    // Removing `mono` must leave the buffer open and dirty under `web`.
    e.files.set_folders({e.server, web});
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == "web/a.ts");
    CHECK(e.files.documents().front().text == "pending\n");
    CHECK(e.files.documents().front().dirty);
    CHECK(e.files.has_dirty_in(web.path));
    CHECK(read(file) == "original\n");
  }

  SUBCASE("opened under plain outer folder, then nested folder added and outer removed") {
    e.files.set_folders({mono});
    e.open("web/a.ts");
    REQUIRE(e.files.edit_file("web/a.ts", "pending\n"));

    e.files.set_folders({mono, web});
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == "web/a.ts");
    CHECK(e.files.documents().front().text == "pending\n");
    CHECK(e.files.documents().front().dirty);
    CHECK_FALSE(e.files.has_dirty_in(mono.path));
    CHECK(e.files.has_dirty_in(web.path));

    e.files.set_folders({web});
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == "a.ts");
    CHECK(e.files.documents().front().text == "pending\n");
    CHECK(e.files.documents().front().dirty);
    CHECK(e.files.has_dirty_in(web.path));
    CHECK(read(file) == "original\n");
  }
}

TEST_CASE("D6 root listing omits missing roots and lists named files inside a root") {
  Editor e;
  const WorkspaceFolder missing{"gone", utf8(e.tree.root / "gone"), true};
  write(e.tree.server / "README.md", "server\n");
  e.files.set_folders({e.app, e.server, missing});
  CHECK((e.files.folders() == std::vector<WorkspaceFolder>{e.app, e.server, missing}));
  const auto roots = e.files.list("", e.error);
  REQUIRE(roots.size() == 2);
  CHECK(roots[0].name == "app");
  CHECK(roots[0].path == "app");
  CHECK(roots[0].directory);
  CHECK(roots[1].name == "server");
  CHECK(roots[1].path == "server");
  CHECK(roots[1].directory);
  const auto entries = e.files.list("server", e.error);
  REQUIRE(entries.size() == 1);
  CHECK(entries[0].name == "README.md");
  CHECK(entries[0].path == "server/README.md");
  CHECK_FALSE(entries[0].directory);
  CHECK(e.files.open_file("x/a", e.error) == ToolResult::error);
  CHECK(e.error == "Could not open file");
  CHECK(e.files.open_file("app/../../server/README.md", e.error) == ToolResult::error);
  CHECK(e.files.documents().empty());
}

TEST_CASE("D7 prepared workspace roots switch in memory without disk I/O and keep staying documents") {
  Editor e;

  SUBCASE("WorkspaceFiles::set_workspace(PreparedWorkspaceRoot) matches set_workspace(path) and needs no disk I/O") {
    write(e.tree.app / "note.txt", "hello\n");
    const auto prepared = prepare_workspace_root(e.tree.app);
    CHECK(prepared.requested == e.tree.app);
    CHECK_FALSE(prepared.root.empty());
    CHECK_FALSE(prepared.identity.empty());

    WorkspaceFiles direct, from_prepared;
    REQUIRE(direct.set_workspace(e.tree.app));
    REQUIRE(from_prepared.set_workspace(prepared));
    CHECK(from_prepared.workspace() == direct.workspace());
    std::string error;
    CHECK(from_prepared.open_file("note.txt", error) == ToolResult::ok);
    REQUIRE(from_prepared.documents().size() == 1);
    CHECK(from_prepared.documents().front().text == "hello\n");

    const fs::path missing = e.tree.root / "missing-root";
    const auto invalid = prepare_workspace_root(missing);
    CHECK(invalid.requested == missing);
    CHECK(invalid.root.empty());
    CHECK(invalid.identity.empty());
    WorkspaceFiles direct_missing, prepared_missing;
    CHECK_FALSE(direct_missing.set_workspace(missing));
    CHECK_FALSE(prepared_missing.set_workspace(invalid));
    CHECK(prepared_missing.workspace().empty());

    // Remove the directory after prepare_workspace_root to prove set_workspace does no disk I/O.
    const fs::path ephemeral = e.tree.root / "ephemeral";
    fs::create_directory(ephemeral);
    const auto prepared_ephemeral = prepare_workspace_root(ephemeral);
    REQUIRE_FALSE(prepared_ephemeral.root.empty());
    REQUIRE(fs::remove(ephemeral));
    WorkspaceFiles in_memory;
    CHECK(in_memory.set_workspace(prepared_ephemeral));
    CHECK(in_memory.workspace() == prepared_ephemeral.root);
  }

  SUBCASE("FolderFiles::set_folders applies prepared_roots without disk I/O and keeps open documents") {
    write(e.tree.app / "README.md", "app\n");
    write(e.tree.server / "README.md", "server\n");
    e.files.set_folders({e.app});
    e.open("README.md");
    REQUIRE(e.files.edit_file("README.md", "unsaved\n"));

    const fs::path ephemeral = e.tree.root / "ephemeral";
    fs::create_directory(ephemeral);
    const WorkspaceFolder ephemeral_folder{"ephemeral", utf8(ephemeral)};
    const WorkspaceFolder bad_folder{"bad", utf8(e.tree.root / "bad")};

    const auto prep_app = prepare_workspace_root(e.tree.app);
    const auto prep_server = prepare_workspace_root(e.tree.server);
    const auto prep_ephemeral = prepare_workspace_root(ephemeral);
    const auto prep_bad = prepare_workspace_root(e.tree.root / "bad");
    REQUIRE_FALSE(prep_ephemeral.root.empty());
    REQUIRE(fs::remove(ephemeral));

    e.files.set_folders({e.app, e.server, ephemeral_folder, bad_folder}, false,
                        {prep_app, prep_server, prep_ephemeral, prep_bad});

    // Staying folder keeps its open dirty document under the new named path.
    REQUIRE(e.files.documents().size() == 1);
    CHECK(e.files.documents().front().path == "app/README.md");
    CHECK(e.files.documents().front().text == "unsaved\n");
    CHECK(e.files.documents().front().dirty);

    // Newly added server root works and ephemeral root was accepted from prepared_roots without disk I/O.
    e.open("server/README.md");
    CHECK(e.files.documents().size() == 2);
    CHECK(e.files.directory(ephemeral_folder.path) == prep_ephemeral.root);
    CHECK(e.files.directory(bad_folder.path).empty());
  }
}
