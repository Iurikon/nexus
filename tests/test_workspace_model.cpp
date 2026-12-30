// M1–M5 in docs/design/multi-root-workspaces.md §6.7.
#include <doctest/doctest.h>

#include <app/office_model.h>
#include <app/workspace_model.h>
#include <nexus/workspace.h>

using namespace nexus;
using namespace nexus::app;

namespace {
const WorkspaceFolder app_root{"app", "C:/w/app"};
const WorkspaceFolder server{"server", "C:/w/server"};
const WorkspaceFolder docs{"docs", "C:/w/docs"};
const Workspace plain{"", false, {app_root}};
const Workspace untitled{"C:/data/workspaces/untitled-1.code-workspace", true, {app_root, server}};

void check_blocks(const Workspace& workspace, bool busy, bool demo,
                  std::string_view open, std::string_view add, std::string_view remove,
                  std::string_view save_as) {
  const auto blocks = workspace_blocks(workspace, busy, demo);
  CHECK(blocks.open == open);
  CHECK(blocks.add == add);
  CHECK(blocks.remove == remove);
  CHECK(blocks.save_as == save_as);
}
}  // namespace

TEST_CASE("M1 office names distinguish saved, plain and untitled offices") {
  const Workspace saved{"C:/p/aurora.code-workspace", false, {app_root, server}};
  const Workspace same_name{"", false, {{"aurora", "C:/q/aurora"}}};
  CHECK((office_names({office_place(saved), office_place(same_name), office_place(untitled),
                       office_place(untitled)}) ==
         std::vector<std::string>{"aurora (p)", "aurora (q)", "app + server", "app + server 2"}));
}

TEST_CASE("M2 target text uses the single path and counts extra folders") {
  CHECK(target_text({app_root}) == "C:/w/app");
  CHECK(target_text({app_root, server, docs}) == "app + 2 more");
}

TEST_CASE("M3 workspace actions give the exact reason they are unavailable") {
  const std::string_view demo = "Not available in demo mode";
  const std::string_view busy = "A run is active";
  const std::string_view empty = "Choose a workspace folder";
  const std::string_view single = "A workspace needs at least one folder that exists";
  check_blocks(untitled, false, true, demo, demo, demo, demo);
  check_blocks(untitled, true, true, demo, demo, demo, demo);
  check_blocks(untitled, true, false, busy, busy, busy, busy);
  check_blocks({}, false, false, "", "", empty, empty);
  check_blocks(plain, false, false, "", "", single, "");
  check_blocks(untitled, false, false, "", "", "", "");
  auto missing = untitled;
  missing.folders.back().missing = true;
  check_blocks(missing, false, false, "", "", single, "");
}

TEST_CASE("M4 recent file confirmation ignores letter case and slash style") {
#ifdef _WIN32
  CHECK_FALSE(must_confirm({R"(c:\W\PROJECT.code-workspace)"}, "C:/w/project.code-workspace"));
  CHECK(must_confirm({"C:/other/project.code-workspace"}, "C:/w/project.code-workspace"));
#else
  CHECK_FALSE(must_confirm({"/w/project.code-workspace"}, "/w/project.code-workspace"));
  CHECK(must_confirm({"/W/PROJECT.code-workspace"}, "/w/project.code-workspace"));
  CHECK(must_confirm({"/other/project.code-workspace"}, "/w/project.code-workspace"));
#endif
}

TEST_CASE("M5 Save As suggestions use the folder title or existing filename") {
  CHECK(save_name(plain) == "app.code-workspace");
  CHECK(save_name(untitled) == "app + server.code-workspace");
  CHECK(save_name({"C:/w/x.code-workspace", false, {app_root, server}}) == "x.code-workspace");
}
