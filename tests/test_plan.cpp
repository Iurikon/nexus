// Done checks P1 to P10 of docs/design/nexus.md. Expected values come from
// section 4 (nexus/plan.h), section 5 (schemas) and the roles of section 3.
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <nexus/plan.h>

using namespace nexus;
using nlohmann::json;

namespace {

using Lines = std::vector<std::string>;

std::string show(const Lines& items) {
  std::string out = "[";
  for (const auto& item : items) out += "<" + item + ">";
  return out + "]";
}

std::string show(const Plan& plan) {
  std::string out = "reply=" + plan.reply;
  for (const auto& t : plan.tasks) {
    out += "\n" + t.id + " title=" + t.title + " role=" + t.role + " provider=" + t.provider +
           " instructions=" + t.instructions + " depends_on=" + show(t.depends_on) +
           " paths=" + show(t.paths) + " reviews=" + show(t.reviews) +
           " access=" + (t.access == Access::write ? "write" : "read");
  }
  return out;
}

PlanRules rules(int max_tasks = 8) {
  PlanRules r;
  r.providers = {"claude", "codex", "deepseek"};
  r.max_tasks = max_tasks;
  return r;
}

json list(const Lines& items) { return json(items); }

// A task with only the required fields, then whatever the test changes.
json task(const std::string& id, const json& changes = json::object()) {
  json t = {{"id", id}, {"title", "Title"}, {"role", "general"}, {"instructions", "Do it"}};
  t.update(changes);
  return t;
}

std::string plan_text(const std::vector<json>& tasks) {
  json doc = {{"reply", ""}, {"tasks", json::array()}};
  for (const auto& t : tasks) doc["tasks"].push_back(t);
  return doc.dump();
}

// The error lines of a plan that must be refused.
std::string plan_errors(const std::string& text, const PlanRules& r = rules()) {
  Lines errors;
  CHECK_FALSE(parse_plan(text, r, errors).has_value());
  return show(errors);
}

Plan good_plan(const std::string& text, const PlanRules& r = rules()) {
  Lines errors;
  const auto plan = parse_plan(text, r, errors);
  CHECK(show(errors) == "[]");
  REQUIRE(plan.has_value());
  return *plan;
}

std::string report_errors(const std::string& text) {
  Lines errors;
  CHECK_FALSE(parse_report(text, errors).has_value());
  return show(errors);
}

Report good_report(const std::string& text) {
  Lines errors;
  const auto report = parse_report(text, errors);
  CHECK(show(errors) == "[]");
  REQUIRE(report.has_value());
  return *report;
}

const std::string kPlan = R"({"reply":"Two steps.","tasks":[
  {"id":"t1","title":"Write it","role":"backend-implementer","provider":"codex",
   "depends_on":[],"access":"write","paths":["src"],"reviews":[],"instructions":"Write {it}."},
  {"id":"r1","title":"Check it","role":"reviewer","provider":"claude",
   "depends_on":["t1"],"access":"read","paths":[],"reviews":["t1"],"instructions":"Check it."}]})";

const std::string kPlanShown =
    "reply=Two steps."
    "\nt1 title=Write it role=backend-implementer provider=codex instructions=Write {it}."
    " depends_on=[] paths=[<src>] reviews=[] access=write"
    "\nr1 title=Check it role=reviewer provider=claude instructions=Check it."
    " depends_on=[<t1>] paths=[] reviews=[<t1>] access=read";

std::string normalized(std::string_view path) {
  const auto result = normalize_path(path);
  return result ? "ok:" + *result : "not allowed";
}

// Checks that every object in a JSON Schema is closed and requires all its keys.
// Returns how many there are.
int check_closed_objects(const json& node, const std::string& where) {
  int seen = 0;
  if (node.is_object() && node.contains("type") && node["type"] == "object") {
    CAPTURE(where);
    ++seen;
    REQUIRE(node.contains("properties"));
    REQUIRE(node.contains("additionalProperties"));
    REQUIRE(node.contains("required"));
    CHECK(node["additionalProperties"] == json(false));
    std::set<std::string> keys, required;
    for (const auto& item : node["properties"].items()) keys.insert(item.key());
    for (const auto& key : node["required"]) required.insert(key.get<std::string>());
    CHECK((keys == required));
  }
  if (node.is_structured()) {
    for (const auto& item : node.items()) {
      seen += check_closed_objects(item.value(), where + "/" + item.key());
    }
  }
  return seen;
}

json parse_schema(const std::string& text) {
  json schema = json::parse(text, nullptr, false);
  REQUIRE_FALSE(schema.is_discarded());
  return schema;
}

std::string joined(const std::set<std::string>& items) {
  return show(Lines(items.begin(), items.end()));
}

// Sorted, so that the order in the schema does not matter.
std::string keys_of(const json& object_schema) {
  std::set<std::string> keys;
  for (const auto& item : object_schema.at("properties").items()) keys.insert(item.key());
  return joined(keys);
}

std::string enum_of(const json& object_schema, const std::string& key) {
  return joined(object_schema.at("properties").at(key).at("enum").get<std::set<std::string>>());
}

const std::set<std::string> kRoles = {
    "designer",             "test-writer",            "reviewer",
    "agent-implementer",    "ai-implementer",         "backend-implementer",
    "frontend-implementer", "web-server-implementer", "web-ui-implementer",
    "general",              "blender-designer",       "blender-implementer"};

}  // namespace

// ---- P1, P2: finding the JSON ------------------------------------------------

TEST_CASE("P1 a plan is read from the whole text") {
  CHECK(show(good_plan(kPlan)) == kPlanShown);
  CHECK(show(good_plan("\n  " + kPlan + " \n")) == kPlanShown);
}

TEST_CASE("P1 a plan is read from a json fence with words around it") {
  // The braces outside the fence would break a search from the first { to the last }.
  CHECK(show(good_plan("Here {as asked}:\n```json\n" + kPlan + "\n```\nDone {really}.")) ==
        kPlanShown);
}

TEST_CASE("P1a a standalone json fence may include a title") {
  CHECK(show(good_plan("Before {a}\n```json title=x\n" + kPlan + "\n```\nAfter {a}")) ==
        kPlanShown);
}

TEST_CASE("P1 a plan is read from between plain words") {
  CHECK(show(good_plan("Here is the plan: " + kPlan + " I hope it helps.")) == kPlanShown);
}

TEST_CASE("P1 the last json fence counts") {
  const std::string draft = plan_text({task("draft")});
  CHECK(show(good_plan("Draft:\n```json\n" + draft + "\n```\nFinal:\n```json\n" + kPlan +
                       "\n```\n")) == kPlanShown);
}

TEST_CASE("P1 the whole text comes before a fence inside a string") {
  const std::string instructions = "Answer like this:\n```json\n{\"reply\":\"x\"}\n```\n";
  const Plan plan = good_plan(plan_text({task("t1", {{"instructions", instructions}})}));
  REQUIRE(plan.tasks.size() == 1);
  CHECK(plan.tasks[0].instructions == instructions);
}

TEST_CASE("P1 fields that are not required take their defaults") {
  CHECK(show(good_plan(R"({"tasks":[{"id":"t1","title":"T","role":"general",)"
                       R"("instructions":"Go"}]})")) ==
        "reply=\nt1 title=T role=general provider= instructions=Go"
        " depends_on=[] paths=[] reviews=[] access=read");
}

TEST_CASE("P2 text without JSON") { CHECK(plan_errors("hello") == "[<not valid JSON>]"); }

// ---- P3, P4 --------------------------------------------------------------------

TEST_CASE("P3 two tasks that depend on each other") {
  CHECK(plan_errors(plan_text({task("t1", {{"depends_on", list({"t2"})}}),
                               task("t2", {{"depends_on", list({"t1"})}})})) ==
        "[<dependency cycle: t1 -> t2 -> t1>]");
}

TEST_CASE("P3 a task that depends on itself or reviews itself is a cycle") {
  CHECK(plan_errors(plan_text({task("t1", {{"depends_on", list({"t1"})}})})) ==
        "[<dependency cycle: t1 -> t1>]");
  CHECK(plan_errors(plan_text({task("r1", {{"role", "reviewer"}, {"reviews", list({"r1"})}})})) ==
        "[<dependency cycle: r1 -> r1>]");
}

TEST_CASE("P3 a cycle starts at its own first task in plan order") {
  // x only leads into the cycle, at a; b is the first member in plan order.
  CHECK(plan_errors(plan_text({task("x", {{"depends_on", list({"a"})}}),
                               task("b", {{"depends_on", list({"c"})}}),
                               task("c", {{"depends_on", list({"a"})}}),
                               task("a", {{"depends_on", list({"b"})}})})) ==
        "[<dependency cycle: b -> c -> a -> b>]");
}

TEST_CASE("P3 a review closes a cycle, because reviewed tasks are dependencies") {
  CHECK(plan_errors(plan_text({task("t1", {{"depends_on", list({"r1"})}}),
                               task("r1", {{"role", "reviewer"}, {"reviews", list({"t1"})}})})) ==
        "[<dependency cycle: t1 -> r1 -> t1>]");
}

TEST_CASE("P4 the number of tasks is limited") {
  std::vector<json> tasks;
  for (int i = 1; i <= 8; ++i) tasks.push_back(task("t" + std::to_string(i)));
  CHECK(good_plan(plan_text(tasks)).tasks.size() == 8);
  tasks.push_back(task("t9"));
  CHECK(plan_errors(plan_text(tasks)) == "[<too many tasks: 9, at most 8>]");
  CHECK(good_plan(plan_text(tasks), rules(9)).tasks.size() == 9);
}

TEST_CASE("P4 too many tasks comes before the lines about tasks") {
  CHECK(plan_errors(plan_text({task("t1"), task("t2", {{"role", "x"}})}), rules(1)) ==
        "[<too many tasks: 2, at most 1><task t2: unknown role \"x\">]");
}

// ---- P5: the other error lines ---------------------------------------------------

TEST_CASE("P5d plan and report errors keep the first 20 lines") {
  for (const int count : {20, 21, 25}) {
    CAPTURE(count);
    Lines paths;
    Lines expected;
    for (int i = 1; i <= count; ++i) {
      paths.push_back("../p" + std::to_string(i));
      if (i <= 20) expected.push_back("task t1: invalid path \"" + paths.back() + "\"");
    }
    if (count > 20) expected.push_back("and " + std::to_string(count - 20) + " more");
    CHECK(plan_errors(plan_text({task("t1", {{"paths", paths}})})) == show(expected));
  }

  json messages = json::array();
  Lines expected;
  for (int i = 0; i < 21; ++i) {
    messages.push_back({{"to", "t2"}});
    if (i < 20) expected.push_back("missing field: messages[" + std::to_string(i) + "].body");
  }
  expected.push_back("and 1 more");
  CHECK(report_errors(json{{"status", "done"}, {"messages", messages}}.dump()) == show(expected));
}

TEST_CASE("P5e an invalid path is reported on one line") {
  CHECK(plan_errors(plan_text({task("t1", {{"paths", list({"a\nb"})}})})) ==
        "[<task t1: invalid path \"a?b\">]");
}

TEST_CASE("P5 a required field is missing") {
  for (const std::string field : {"id", "title", "role", "instructions"}) {
    CAPTURE(field);
    json t = task("t1");
    t.erase(field);
    CHECK(plan_errors(plan_text({t})) == "[<missing field: tasks[0]." + field + ">]");
  }
}

TEST_CASE("P5 a field has the wrong type") {
  CHECK(plan_errors(plan_text({task("t1", {{"paths", "src"}})})) ==
        "[<wrong type: tasks[0].paths>]");
  CHECK(plan_errors(plan_text({task("t1"), task("t2", {{"provider", false}})})) ==
        "[<wrong type: tasks[1].provider>]");
  CHECK(plan_errors(R"({"reply":"hi","tasks":"none"})") == "[<wrong type: tasks>]");
}

TEST_CASE("P5 missing and wrong fields are listed in the order of the design") {
  const json broken = {{"title", 1},     {"provider", 1}, {"depends_on", 1}, {"access", 1},
                       {"paths", 1},     {"reviews", 1}};
  CHECK(plan_errors(plan_text({broken, {{"id", "t2"}, {"title", "T"}, {"role", "general"}}})) ==
        "[<missing field: tasks[0].id>"
        "<wrong type: tasks[0].title>"
        "<missing field: tasks[0].role>"
        "<wrong type: tasks[0].provider>"
        "<wrong type: tasks[0].depends_on>"
        "<wrong type: tasks[0].access>"
        "<wrong type: tasks[0].paths>"
        "<wrong type: tasks[0].reviews>"
        "<missing field: tasks[0].instructions>"
        "<missing field: tasks[1].instructions>]");
}

TEST_CASE("P5 invalid ids") {
  const std::string longest(32, 'a');
  for (const std::string& id : Lines{"T1", "-a", "_a", "a b", "a.b", "", "lead", longest + "a"}) {
    CAPTURE(id);
    CHECK(plan_errors(plan_text({task(id)})) == "[<task " + id + ": invalid id>]");
  }
  for (const std::string& id : Lines{longest, "0", "a-b_c9"}) {
    CAPTURE(id);
    CHECK(show(good_plan(plan_text({task(id)}))).find("\n" + id + " title=") !=
          std::string::npos);
  }
}

TEST_CASE("P5 an unknown role, and lead is not a role for a task") {
  CHECK(plan_errors(plan_text({task("t1", {{"role", "wizard"}})})) ==
        "[<task t1: unknown role \"wizard\">]");
  CHECK(plan_errors(plan_text({task("t1", {{"role", "lead"}})})) ==
        "[<task t1: unknown role \"lead\">]");
}

TEST_CASE("P5 an unknown provider; an empty one is fine") {
  CHECK(plan_errors(plan_text({task("t1", {{"provider", "gemini"}})})) ==
        "[<task t1: unknown provider \"gemini\">]");
  CHECK(good_plan(plan_text({task("t1", {{"provider", ""}})})).tasks.size() == 1);
}

TEST_CASE("P5 empty instructions") {
  CHECK(plan_errors(plan_text({task("t1", {{"instructions", ""}})})) ==
        "[<task t1: empty instructions>]");
}

TEST_CASE("P5 an unknown dependency") {
  CHECK(plan_errors(plan_text({task("t1", {{"depends_on", list({"t9"})}})})) ==
        "[<task t1: unknown dependency \"t9\">]");
}

TEST_CASE("P5 an unknown review target is not also an unknown dependency") {
  CHECK(plan_errors(plan_text({task("r1", {{"role", "reviewer"}, {"reviews", list({"t9"})}})})) ==
        "[<task r1: unknown review target \"t9\">]");
}

TEST_CASE("P5 only a reviewer can review") {
  CHECK(plan_errors(plan_text({task("t1"), task("t2", {{"reviews", list({"t1"})}})})) ==
        "[<task t2: only a reviewer can review>]");
}

TEST_CASE("P5 an invalid path is quoted as it was written") {
  CHECK(plan_errors(plan_text({task("t1", {{"paths", list({"src", "..\\x"})}})})) ==
        "[<task t1: invalid path \"..\\x\">]");
}

TEST_CASE("P5 all errors are listed task by task, a duplicate id at the later task, no cycle") {
  const std::string text = plan_text({
      task("t1", {{"role", "wizard"},
                  {"provider", "gemini"},
                  {"instructions", ""},
                  {"depends_on", list({"zz"})},
                  {"paths", list({"../x"})}}),
      task("t2", {{"reviews", list({"yy"})}, {"paths", list({"/x"})}}),
      task("t1", {{"role", "wizard"}}),
      task("t3", {{"depends_on", list({"t3"})}}),
  });
  CHECK(plan_errors(text) ==
        "[<task t1: unknown role \"wizard\">"
        "<task t1: unknown provider \"gemini\">"
        "<task t1: empty instructions>"
        "<task t1: unknown dependency \"zz\">"
        "<task t1: invalid path \"../x\">"
        "<task t2: unknown review target \"yy\">"
        "<task t2: only a reviewer can review>"
        "<task t2: invalid path \"/x\">"
        "<task t1: duplicate id>"
        "<task t1: unknown role \"wizard\">]");
}

TEST_CASE("P5a JSON that is not an object, and a plan that says nothing") {
  CHECK(plan_errors("[1]") == "[<not valid JSON>]");
  CHECK(plan_errors("{}") == "[<missing field: tasks>]");
  CHECK(plan_errors(R"({"tasks":[],"reply":" "})") == "[<missing field: tasks>]");
}

TEST_CASE("P5a a reply alone is a plan without tasks") {
  CHECK(show(good_plan(R"({"reply":"hi"})")) == "reply=hi");
}

TEST_CASE("P5a an unknown access is a wrong type") {
  CHECK(plan_errors(plan_text({task("t1", {{"access", "rw"}})})) ==
        "[<wrong type: tasks[0].access>]");
}

TEST_CASE("P5b missing fields stop the search for other errors") {
  json first = task("t1");
  first.erase("title");
  CHECK(plan_errors(plan_text({first, task("t2", {{"role", "x"}})})) ==
        "[<missing field: tasks[0].title>]");
  CHECK(plan_errors(plan_text(
            {task("t1"), task("t2", {{"role", "x"}, {"paths", list({"../y"})}})})) ==
        "[<task t2: unknown role \"x\"><task t2: invalid path \"../y\">]");
}

TEST_CASE("P5c a wrong entry in a list is named by its list or its task") {
  json paths = json::array({"src", 1});
  CHECK(plan_errors(plan_text({task("t1", {{"paths", paths}})})) ==
        "[<wrong type: tasks[0].paths>]");
  CHECK(plan_errors(R"({"tasks":[7]})") == "[<wrong type: tasks[0]>]");
}

TEST_CASE("P5c instructions of only white space are empty") {
  CHECK(plan_errors(plan_text({task("t1", {{"instructions", " \n"}})})) ==
        "[<task t1: empty instructions>]");
}

// ---- P6: corrections ---------------------------------------------------------------

TEST_CASE("P6 a review adds the dependency and takes write access away") {
  const Plan plan = good_plan(plan_text(
      {task("t1"),
       task("r1", {{"role", "reviewer"}, {"access", "write"}, {"reviews", list({"t1"})}})}));
  REQUIRE(plan.tasks.size() == 2);
  CHECK(show(plan.tasks[1].depends_on) == "[<t1>]");
  CHECK(show(plan.tasks[1].reviews) == "[<t1>]");
  CHECK(plan.tasks[1].access == Access::read);
}

TEST_CASE("P6 only a task with reviews loses write access") {
  const Plan plan =
      good_plan(plan_text({task("r1", {{"role", "reviewer"}, {"access", "write"}})}));
  REQUIRE(plan.tasks.size() == 1);
  CHECK(plan.tasks[0].access == Access::write);
}

TEST_CASE("P6 duplicate entries in a list go") {
  const Plan plan = good_plan(plan_text(
      {task("t1"), task("t2"),
       task("r1", {{"role", "reviewer"},
                   {"depends_on", list({"t2", "t1", "t2"})},
                   {"reviews", list({"t1", "t1"})},
                   {"paths", list({"src", "docs", "src"})}})}));
  REQUIRE(plan.tasks.size() == 3);
  CHECK(show(plan.tasks[2].depends_on) == "[<t2><t1>]");
  CHECK(show(plan.tasks[2].reviews) == "[<t1>]");
  CHECK(show(plan.tasks[2].paths) == "[<src><docs>]");
}

// ---- P7, P8: paths -------------------------------------------------------------

TEST_CASE("P7 paths that are allowed") {
  CHECK(normalized("src\\app\\") == "ok:src/app");
  CHECK(normalized("./src") == "ok:src");
  CHECK(normalized("src//a/./b") == "ok:src/a/b");
  CHECK(normalized(".") == "ok:");
  CHECK(normalized("") == "ok:");
}

TEST_CASE("P7 paths that are not allowed") {
  // Without this line, a function that refuses everything would pass.
  REQUIRE(normalized("a/b") == "ok:a/b");
  for (const std::string& path :
       Lines{"../x", "C:/x", "/x", "//s/x", "src/*.cpp", "a/../b", "a/..", "..", "\\x", "C:x",
             "\\\\s\\x", "a?", "a<b", "a>b", "a|b", "a\"b"}) {
    CAPTURE(path);
    CHECK(normalized(path) == "not allowed");
  }
}

TEST_CASE("P7a Windows aliases and control characters are refused") {
  for (const std::string& path :
       Lines{"src./app", "src/a.txt.", "src/a.txt ", ".. ", "...", ". ", " ", " src", "src/ a",
             "src::$INDEX_ALLOCATION", "src/a.txt::$DATA", "a:b", "c:/x", "./C:/x",
             std::string("a\0", 2), "a\t", "a\n", "a\x7f"}) {
    CAPTURE(json(path).dump());
    CHECK_FALSE(normalize_path(path).has_value());
  }
}

TEST_CASE("P7b dotfiles and ordinary spaces and dots remain valid") {
  for (const std::string& path : Lines{".github/x", "src/.env", "a b/c", "src/a.b.c", "src/nul"}) {
    CAPTURE(path);
    CHECK(normalized(path) == "ok:" + path);
  }
}

TEST_CASE("P7 a plan holds normalized paths, and the workspace makes the list empty") {
  const Plan plan = good_plan(plan_text({task("t1", {{"paths", list({"src\\app\\", "./docs"})}}),
                                         task("t2", {{"paths", list({"src", "."})}}),
                                         task("t3", {{"paths", list({"", "src"})}})}));
  REQUIRE(plan.tasks.size() == 3);
  CHECK(show(plan.tasks[0].paths) == "[<src/app><docs>]");
  CHECK(show(plan.tasks[1].paths) == "[]");
  CHECK(show(plan.tasks[2].paths) == "[]");
}

TEST_CASE("P8 paths overlap by whole components, ignoring case, in both directions") {
  const auto overlap = [](const Lines& a, const Lines& b) {
    const bool result = paths_overlap(a, b);
    CHECK(paths_overlap(b, a) == result);
    return result;
  };
  CHECK(overlap({"src"}, {"SRC/app"}));
  CHECK_FALSE(overlap({"src/app"}, {"src/application"}));
  CHECK(overlap({}, {"docs"}));
  CHECK(overlap({}, {}));
  CHECK(overlap({"src/App.cpp"}, {"src/app.cpp"}));
  CHECK(overlap({"docs", "src/app"}, {"lib", "src"}));
  CHECK_FALSE(overlap({"docs", "src/app"}, {"lib", "src/core"}));
}

// ---- P9: reports ---------------------------------------------------------------

TEST_CASE("P9 waiting needs a question") {
  CHECK(report_errors(R"({"status":"waiting"})") == "[<waiting needs a question>]");
  CHECK(report_errors(
            R"({"status":"waiting","messages":[{"to":"t2","kind":"info","body":"Hi"}]})") ==
        "[<waiting needs a question>]");
  const Report report = good_report(
      R"({"status":"waiting","messages":[{"to":"t2","kind":"question","body":"Which?"}]})");
  CHECK(report.status == ReportStatus::waiting);
}

TEST_CASE("P9 a full report") {
  const Report report = good_report(R"(Finished.
```json
{"status":"failed","summary":"S","report":"R","files_changed":["src/a.cpp","b.txt"],
 "messages":[{"to":"t2","kind":"question","body":"Q"},{"to":"lead","kind":"info","body":"I"},
             {"to":"t3","kind":"answer","body":"A"}],
 "verdict":"changes_requested",
 "findings":[{"task":"t1","severity":"blocker","body":"B"},
             {"task":"t2","severity":"note","body":"N"}]}
```)");
  CHECK(report.status == ReportStatus::failed);
  CHECK(report.summary == "S");
  CHECK(report.report == "R");
  CHECK(show(report.files_changed) == "[<src/a.cpp><b.txt>]");
  REQUIRE(report.messages.size() == 3);
  CHECK(report.messages[0].to == "t2");
  CHECK(report.messages[0].kind == MessageKind::question);
  CHECK(report.messages[0].body == "Q");
  CHECK(report.messages[1].kind == MessageKind::info);
  CHECK(report.messages[2].kind == MessageKind::answer);
  CHECK(report.verdict == Verdict::changes_requested);
  REQUIRE(report.findings.size() == 2);
  CHECK(report.findings[0].task == "t1");
  CHECK(report.findings[0].blocker);
  CHECK(report.findings[0].body == "B");
  CHECK_FALSE(report.findings[1].blocker);
}

TEST_CASE("P9 only the status of a report is required") {
  const Report report = good_report(R"({"status":"done"})");
  CHECK(report.status == ReportStatus::done);
  CHECK(report.summary == "");
  CHECK(report.report == "");
  CHECK(report.files_changed.empty());
  CHECK(report.messages.empty());
  CHECK(report.verdict == Verdict::none);
  CHECK(report.findings.empty());
  CHECK(good_report(R"({"status":"done","verdict":"approved"})").verdict == Verdict::approved);
}

TEST_CASE("P9 reports that cannot be used") {
  CHECK(report_errors("All good, I changed two files.") == "[<not valid JSON>]");
  CHECK(report_errors("[1]") == "[<not valid JSON>]");
  CHECK(report_errors("{}") == "[<missing field: status>]");
  CHECK(report_errors(R"({"status":"maybe"})") == "[<wrong type: status>]");
  CHECK(report_errors(R"({"status":"done","summary":3})") == "[<wrong type: summary>]");
  CHECK(report_errors(R"({"status":"done","verdict":"fine"})") == "[<wrong type: verdict>]");
}

TEST_CASE("P9 an agent cannot send a message of kind findings") {
  CHECK(report_errors(
            R"({"status":"done","messages":[{"to":"t1","kind":"findings","body":"B"}]})") ==
        "[<wrong type: messages[0].kind>]");
}

TEST_CASE("P9a a message needs a recipient and a body, a finding needs a body") {
  CHECK(report_errors(R"({"status":"done","messages":[{"body":"x"}]})") ==
        "[<missing field: messages[0].to>]");
  CHECK(report_errors(R"({"status":"done","messages":[{"to":"t2"}]})") ==
        "[<missing field: messages[0].body>]");
  CHECK(report_errors(R"({"status":"done","findings":[{"task":"t1"}]})") ==
        "[<missing field: findings[0].body>]");
}

TEST_CASE("P9a a missing kind is info, a missing task is empty") {
  const Report report = good_report(
      R"({"status":"done","messages":[{"to":"t2","body":"x"}],"findings":[{"body":"y"}]})");
  REQUIRE(report.messages.size() == 1);
  CHECK(report.messages[0].kind == MessageKind::info);
  REQUIRE(report.findings.size() == 1);
  CHECK(report.findings[0].task == "");
  CHECK(report.findings[0].body == "y");
}

TEST_CASE("P9a all errors of a report are listed in order, without the waiting rule") {
  CHECK(report_errors(R"({"status":"waiting","summary":1,"report":1,"files_changed":"a",
            "messages":[{"to":"t1","kind":"findings","body":"x"},{"body":"x"}],
            "verdict":"fine","findings":[{"task":"t1"}]})") ==
        "[<wrong type: summary>"
        "<wrong type: report>"
        "<wrong type: files_changed>"
        "<wrong type: messages[0].kind>"
        "<missing field: messages[1].to>"
        "<wrong type: verdict>"
        "<missing field: findings[0].body>]");
}

TEST_CASE("P9b a finding without severity blocks only when changes are requested") {
  const auto blocks = [](const std::string& verdict) {
    const Report report = good_report(
        R"({"status":"done","findings":[{"task":"t1","body":"x"}])" + verdict + "}");
    REQUIRE(report.findings.size() == 1);
    return report.findings[0].blocker;
  };
  CHECK(blocks(R"(,"verdict":"changes_requested")") == true);
  CHECK(blocks(R"(,"verdict":"approved")") == false);
  CHECK(blocks("") == false);
}

// ---- P10: schemas ----------------------------------------------------------------

TEST_CASE("P10 every object of both schemas is closed and requires all its keys") {
  // Plan: the plan and a task. Report: the report, a message and a finding.
  CHECK(check_closed_objects(parse_schema(plan_schema()), "plan") == 2);
  CHECK(check_closed_objects(parse_schema(report_schema()), "report") == 3);
}

TEST_CASE("P10 the plan schema has the fields and values of section 5") {
  const json schema = parse_schema(plan_schema());
  CHECK(keys_of(schema) == "[<reply><tasks><user_question>]");
  const json item = schema.at("properties").at("tasks").at("items");
  CHECK(keys_of(item) ==
        "[<access><depends_on><id><instructions><paths><provider><reviews><role><title>]");
  CHECK(enum_of(item, "role") == joined(kRoles));
  CHECK(enum_of(item, "access") == "[<read><write>]");
}

TEST_CASE("P10 the report schema has the fields and values of section 5") {
  const json schema = parse_schema(report_schema());
  CHECK(keys_of(schema) ==
        "[<files_changed><findings><messages><report><status><summary><user_question><verdict>]");
  CHECK(enum_of(schema, "status") == "[<done><failed><waiting>]");
  CHECK(enum_of(schema, "verdict") == "[<approved><changes_requested><none>]");
  const json message = schema.at("properties").at("messages").at("items");
  CHECK(keys_of(message) == "[<body><kind><to>]");
  CHECK(enum_of(message, "kind") == "[<answer><info><question>]");
  const json finding = schema.at("properties").at("findings").at("items");
  CHECK(keys_of(finding) == "[<body><severity><task>]");
  CHECK(enum_of(finding, "severity") == "[<blocker><note>]");
}

TEST_CASE("P10 the roles of a plan are those of section 3 without lead, each accepted") {
  const auto& roles = plan_roles();
  CHECK(joined(std::set<std::string>(roles.begin(), roles.end())) == joined(kRoles));
  CHECK(roles.size() == kRoles.size());
  for (const auto& role : kRoles) {
    CAPTURE(role);
    CHECK(good_plan(plan_text({task("t1", {{"role", role}})})).tasks.size() == 1);
  }
}

TEST_CASE("multi-root P1 plan paths start with a workspace folder name") {
  auto r = rules();
  r.folders = {"app", "server"};
  const auto with_path = [](const char* path) {
    return plan_text({task("t1", {{"paths", list({path})}})});
  };
  CHECK((good_plan(with_path("APP/src"), r).tasks.at(0).paths == Lines{"app/src"}));
  CHECK(good_plan(with_path("."), r).tasks.at(0).paths.empty());
  CHECK(plan_errors(with_path("src"), r) ==
        R"([<task t1: path "src" must start with the name of a workspace folder: app, server>])");
}
