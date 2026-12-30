// F1–F11 and N1–N5 in docs/design/multi-root-workspaces.md §5.8.
#include "multi_root_fixture.h"

#include <nlohmann/json.hpp>
#include <nexus/workspace.h>

using namespace multi_root_test;
using namespace nexus;
using nlohmann::json;

namespace {
const std::string example = R"({
  // relative paths
  "folders": [{"path":"app"}, {"path":"../server","name":"API"}, {"path":"../gone"}],
  "settings": {"editor.tabSize":2} /* keep this */
}
)";

const std::vector<WorkspaceFolder> nested = {
    {"mono", "C:/w/mono"}, {"web", "C:/w/mono/web"}, {"srv", "D:/srv"}};

Workspace load(const fs::path& path) {
  std::string error;
  const auto workspace = load_workspace(path, error);
  REQUIRE_MESSAGE(workspace.has_value(), error);
  CHECK(error.empty());
  return *workspace;
}

void check_load_error(const fs::path& file, const std::string& expected) {
  std::string error;
  CHECK_FALSE(load_workspace(file, error).has_value());
  CHECK(error == expected);
}
}  // namespace

TEST_CASE("F1 workspace resolves relative roots and keeps the missing entry") {
  Scratch t;
  write(t.file, example);
  const auto workspace = load(t.file);
  CHECK(workspace.file == utf8(t.file));
  CHECK_FALSE(workspace.untitled);
  CHECK((workspace.folders == std::vector<WorkspaceFolder>{
      {"app", utf8(t.app)}, {"API", utf8(t.server)}, {"gone", utf8(t.root / "gone"), true}}));
}

TEST_CASE("F2 JSONC scanner respects strings, BOM, CRLF and trailing commas") {
  Scratch t;
  write(t.file, "\xEF\xBB\xBF{\r\n"
                "  \"folders\": [],\r\n"
#ifdef _WIN32
                "  \"folders\": [/* before */ {\"path\":\".\\\\app\",\"name\":\"A//B/*C,]\\\"\",},],\r\n"
#else
                "  \"folders\": [/* before */ {\"path\":\"./app\",\"name\":\"A//B/*C,]\\\"\",},],\r\n"
#endif
                "  \"settings\": {\"literal\":\"// /* ,] \\\"\",}, // after\r\n"
                "}\r\n");
  CHECK((load(t.file).folders == std::vector<WorkspaceFolder>{{"A--B--C,]-", utf8(t.app)}}));
}

TEST_CASE("F3 each load error gives its prescribed message") {
  Scratch t;
  const auto path = utf8(t.file);
  const auto prefix = "The workspace file cannot be read: " + path + ". ";
  SUBCASE("missing file") {
    check_load_error(t.file, "The workspace file does not exist: " + path);
    CHECK_FALSE(fs::exists(t.file));
  }
#ifdef _WIN32
  // Windows-only: mandatory file lock via FileLock (POSIX has no mandatory lock, and CI runs as root).
  SUBCASE("file cannot be opened") {
    write(t.file, example);
    {
      FileLock lock(t.file, 0);
      REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
      check_load_error(t.file, prefix + "It cannot be opened.");
    }
    CHECK(read(t.file) == example);
  }
#endif
  SUBCASE("bad content remains byte identical") {
    auto too_many = json::array();
    too_many.push_back({{"path", "app"}});
    for (int i = 0; i < 16; ++i)
      too_many.push_back({{"path", "missing-" + std::to_string(i)}});
    const std::vector<std::pair<std::string, std::string>> cases = {
        {std::string(1024 * 1024 + 1, ' '), prefix + "It is larger than 1 MiB."},
        {"{", prefix + "It is not valid JSON."},
        {"[]", prefix + "It is not valid JSON."},
        {"{}", prefix + "It has no list of folders."},
        {R"({"folders":0})", prefix + "It has no list of folders."},
        {json{{"folders", too_many}}.dump(), prefix + "It has more than 16 folders."},
        {R"({"folders":[{"path":"gone"}]})", "None of the folders of this workspace exist: " + path}};
    for (const auto& [bytes, error] : cases) {
      CAPTURE(error);
      write(t.file, bytes);
      check_load_error(t.file, error);
      CHECK(read(t.file) == bytes);
    }
  }
}

TEST_CASE("F4 duplicate aliases and remote entries do not add roots") {
  Scratch t;
#ifdef _WIN32
  write(t.file, R"({"folders":[{"path":"app"},{"path":"./app/"},{"path":"APP","name":"duplicate"},{"uri":"vscode-remote://x"}]})");
#else
  write(t.file, R"({"folders":[{"path":"app"},{"path":"./app/"},{"path":"../ws/app","name":"duplicate"},{"uri":"vscode-remote://x"}]})");
#endif
  CHECK((load(t.file).folders == std::vector<WorkspaceFolder>{{"app", utf8(t.app)}}));
}

TEST_CASE("F5 add replaces only the last folders value and keeps CRLF") {
  Scratch t;
  const std::string before = "{\r\n\t\"folders\": null,\r\n\t/* before */ \"folders\": ";
  const std::string after = ", /* after */\r\n\t\"settings\": {\"editor.tabSize\": 7}\r\n}\r\n";
  write(t.file, before + "[/* inside */ {\"path\":\"app\"}]" + after);
  std::string error;
  REQUIRE_MESSAGE(change_workspace(t.file, {.add = utf8(t.docs)}, error), error);
  const std::string value =
      "[\r\n\t\t{\r\n\t\t\t\"path\": \"app\"\r\n\t\t},"
      "\r\n\t\t{\r\n\t\t\t\"path\": \"../docs\"\r\n\t\t}\r\n\t]";
  CHECK(read(t.file) == before + value + after);
}

TEST_CASE("F6 remove drops all aliases and keeps unused entries and unknown keys in order") {
  Scratch t;
#ifdef _WIN32
  write(t.file, R"({"folders":[{"path":"app","name":"UI","extra":7},{"path":"../server","name":"API"},{"uri":"vscode-remote://x"},{"path":"../SERVER"},{"path":"../gone"}]})");
#else
  write(t.file, R"({"folders":[{"path":"app","name":"UI","extra":7},{"path":"../server","name":"API"},{"uri":"vscode-remote://x"},{"path":"../server/."},{"path":"../gone"}]})");
#endif
  std::string error;
  REQUIRE_MESSAGE(change_workspace(t.file, {.remove = utf8(t.server)}, error), error);
  CHECK(json::parse(read(t.file)).at("folders") ==
        json::parse(R"([{"path":"app","name":"UI","extra":7},{"uri":"vscode-remote://x"},{"path":"../gone"}])"));
}

TEST_CASE("F7 create writes the exact relative format and refuses to replace it") {
  Scratch t;
  std::string error;
  REQUIRE_MESSAGE(create_workspace(t.file, {utf8(t.app), utf8(t.server)}, false, error), error);
  const std::string expected =
      "{\n\t\"folders\": [\n\t\t{\n\t\t\t\"path\": \"app\"\n\t\t},\n"
      "\t\t{\n\t\t\t\"path\": \"../server\"\n\t\t}\n\t]\n}\n";
  CHECK(read(t.file) == expected);
  CHECK_FALSE(create_workspace(t.file, {utf8(t.docs)}, false, error));
  CHECK(read(t.file) == expected);
}

TEST_CASE("F8 absolute creation uses forward slashes") {
  Scratch t;
  std::string error;
  REQUIRE_MESSAGE(create_workspace(t.file, {utf8(t.app), utf8(t.server)}, true, error), error);
  const auto entries = json::parse(read(t.file)).at("folders");
  const auto root = utf8(t.root, true);
  CHECK(entries == json::array({{{"path", root + "/ws/app"}}, {{"path", root + "/server"}}}));
}

TEST_CASE("F9 Save As rebases roots and preserves the source and surrounding bytes") {
  Scratch t;
  write(t.file, example);
  const auto target = t.docs / "b.code-workspace";
  write(target, "previous destination");
  std::string error;
  REQUIRE_MESSAGE(change_workspace(t.file, {.save_as = target}, error), error);
  CHECK(read(t.file) == example);
  const auto saved = read(target);
  CHECK(saved.starts_with("{\n  // relative paths\n  \"folders\": "));
  CHECK(saved.ends_with(",\n  \"settings\": {\"editor.tabSize\":2} /* keep this */\n}\n"));
  const auto entries = json::parse(saved, nullptr, true, true).at("folders");
  CHECK(entries == json::parse(R"([{"path":"../ws/app"},{"path":"../server","name":"API"},{"path":"../gone"}])"));
}

#ifdef _WIN32
// Windows-only: mandatory deny-write lock via FileLock (POSIX has no mandatory lock, and CI runs as root).
TEST_CASE("F10 failed replacement leaves the old bytes and removes its temporary file") {
  Scratch t;
  write(t.file, example);
  // Readers can still load the file. The held handle prevents the atomic replacement.
  FileLock lock(t.file, FILE_SHARE_READ);
  REQUIRE(lock.handle != INVALID_HANDLE_VALUE);
  std::string error;
  CHECK_FALSE(change_workspace(t.file, {.add = utf8(t.docs)}, error));
  CHECK(error.starts_with("The workspace could not be saved: " + utf8(t.file) + ". "));
  CHECK(read(t.file) == example);
  for (const auto& entry : fs::directory_iterator(t.ws))
    CHECK(entry.path().extension() != ".tmp");
}
#endif

TEST_CASE("F11 invalid JSON is never replaced") {
  Scratch t;
  write(t.file, "{ broken");
  std::string error;
  CHECK_FALSE(change_workspace(t.file, {.add = utf8(t.docs)}, error));
  CHECK(error == "The workspace file cannot be read: " + utf8(t.file) + ". It is not valid JSON.");
  CHECK(read(t.file) == "{ broken");
}

TEST_CASE("N1 names are cleaned and made unique in order") {
  std::vector<WorkspaceFolder> folders = {{"", "C:/a/api"}, {"", "D:/b/API"},
      {"api-2", "D:/c"}, {"", "C:/"}, {"x/y: z.", "D:/d"}, {" .. ", "D:/e"}};
  name_folders(folders);
  std::vector<std::string> names;
  for (const auto& folder : folders) names.push_back(folder.name);
  CHECK((names == std::vector<std::string>{"api", "API-2", "api-2-2", "C", "x-y- z", "folder"}));
}

TEST_CASE("N2 named paths require a known root and cannot traverse upward") {
  CHECK(folder_path(nested, "srv/a") == "D:/srv/a");
  CHECK(folder_path(nested, "SRV") == "D:/srv");
  for (const auto* path : {"", "x/a", "srv/../a"}) {
    CAPTURE(path);
    CHECK_FALSE(folder_path(nested, path).has_value());
  }
}

TEST_CASE("N3 paths choose the deepest root by whole parts") {
#ifdef _WIN32
  CHECK(name_path(nested, R"(C:\w\mono\web\a.ts)") == "web/a.ts");
  CHECK(name_path(nested, "mono/web/a.ts") == "web/a.ts");
  CHECK(name_path(nested, "c:/W/Mono/b") == "mono/b");
  CHECK(name_path(nested, "D:/srv/../srv/c") == "srv/c");
  CHECK(name_path(nested, "D:/srv2/c") == "D:/srv2/c");
  CHECK(name_path(nested, "src/a") == "src/a");
#else
  const std::vector<WorkspaceFolder> posix_nested = {
      {"mono", "/w/mono"}, {"web", "/w/mono/web"}, {"srv", "/srv"}};
  CHECK(name_path(posix_nested, "/w/mono/web/a.ts") == "web/a.ts");
  CHECK(name_path(posix_nested, "mono/web/a.ts") == "web/a.ts");
  CHECK(name_path(posix_nested, "/w/mono/b") == "mono/b");
  CHECK(name_path(posix_nested, "/W/Mono/b") == "/W/Mono/b");
  CHECK(name_path(posix_nested, "/srv/../srv/c") == "srv/c");
  CHECK(name_path(posix_nested, "/srv2/c") == "/srv2/c");
  CHECK(name_path(posix_nested, R"(/w/mono/a\b.ts)") == R"(mono/a\b.ts)");
  CHECK(name_path(posix_nested, "src/a") == "src/a");
#endif
}

TEST_CASE("N4 scopes overlap across names when their absolute paths overlap") {
  CHECK(scopes_overlap(nested, {"mono"}, {"web/a"}));
  CHECK(scopes_overlap(nested, {"mono/web"}, {"web"}));
  CHECK_FALSE(scopes_overlap(nested, {"mono/src"}, {"web"}));
  CHECK_FALSE(scopes_overlap(nested, {"srv/a"}, {"mono/a"}));
  CHECK(scopes_overlap(nested, {}, {"srv"}));
  CHECK(scopes_overlap(nested, {"x"}, {"srv"}));
}

TEST_CASE("N5 titles name up to two folders and count the rest") {
  const WorkspaceFolder app{"app", "C:/Work/app"}, server{"server", "C:/Work/server"},
      docs{"docs", "C:/Work/docs"};
  CHECK(folders_title({}).empty());
  CHECK(folders_title({app}) == "app");
  CHECK(folders_title({app, server}) == "app + server");
  CHECK(folders_title({app, server, docs}) == "app + 2 more");
}
