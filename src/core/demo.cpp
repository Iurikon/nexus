#include "demo.h"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace nexus {
namespace {

using nlohmann::json;

// The steps of one turn, with times counted from its start.
class Scene {
 public:
  explicit Scene(const TurnRequest& request) {
    TurnEvent event = make(TurnEventKind::session);
    event.ref = request.session.empty() ? "demo-" + request.agent : request.session;
    add(200, std::move(event));
  }
  Scene& say(int at, const std::string& text) {
    TurnEvent event = make(TurnEventKind::text);
    event.text = text;
    return add(at, std::move(event));
  }
  Scene& tool(int from, int to, const std::string& label, const std::string& result) {
    TurnEvent begin = make(TurnEventKind::tool_started);
    begin.ref = "call-" + std::to_string(++tools_);
    begin.text = label;
    TurnEvent end = make(TurnEventKind::tool_finished);
    end.ref = begin.ref;
    end.text = result;
    return add(from, std::move(begin)).add(to, std::move(end));
  }
  std::vector<ScriptStep> answer(int at, const json& result, std::int64_t input,
                                 std::int64_t output) {
    TurnEvent usage = make(TurnEventKind::usage);
    usage.usage.input_tokens = input;
    usage.usage.output_tokens = output;
    TurnEvent tokens = make(TurnEventKind::tokens);
    tokens.tokens = {input, output, true};
    TurnEvent end = make(TurnEventKind::finished);
    end.result = result.dump();
    add(at, std::move(tokens));
    return std::move(add(at, std::move(usage)).add(at, std::move(end)).steps_);
  }

 private:
  static TurnEvent make(TurnEventKind kind) {
    TurnEvent event;
    event.kind = kind;
    return event;
  }
  Scene& add(int at, TurnEvent event) {
    steps_.push_back({at - time_, std::move(event)});
    time_ = at;
    return *this;
  }

  std::vector<ScriptStep> steps_;
  int time_ = 0;
  int tools_ = 0;
};

// `{"x"}` alone can be read as a text, so lists are always made here.
template <class... Items>
json list(const Items&... items) {
  json out = json::array();
  (out.push_back(json(items)), ...);
  return out;
}

json report(const std::string& summary, const std::string& text, const json& more = json::object()) {
  json out = {{"status", "done"},
              {"summary", summary},
              {"report", text},
              {"files_changed", list()},
              {"messages", list()},
              {"verdict", "none"},
              {"findings", list()}};
  out.update(more);
  return out;
}

json message(const char* to, const char* kind, const char* body) {
  return {{"to", to}, {"kind", kind}, {"body", body}};
}

json finding(const char* about, const char* severity, const char* body) {
  return {{"task", about}, {"severity", severity}, {"body", body}};
}

// A task with paths writes.
json task(const char* id, const char* title, const char* role, const char* provider,
          const json& depends_on, const json& paths, const json& reviews,
          const char* instructions) {
  return {{"id", id},
          {"title", title},
          {"role", role},
          {"provider", provider},
          {"depends_on", depends_on},
          {"access", paths.empty() ? "read" : "write"},
          {"paths", paths},
          {"reviews", reviews},
          {"instructions", instructions}};
}

json plan() {
  return {
      {"reply", ""},
      {"tasks",
       list(task("t1", "Forecast layout", "designer", "claude", list(), list(), list(),
                 "Read src/ui and design a five-day forecast for the main window: what each day "
                 "shows, how it behaves in a narrow window, and what is shown without a network."),
            task("t2", "Weather icons", "blender-implementer", "codex", list(),
                 list("assets/icons"), list(),
                 "Render icons for sun, cloud, rain, snow, storm and fog in assets/icons, 128 "
                 "pixels square on a transparent background. Keep the light from the upper left."),
            task("t3", "Forecast tests", "test-writer", "deepseek", list("t1"), list("tests"),
                 list(),
                 "Write tests for the forecast from the design: days grouped by local time, "
                 "highs and lows, missing hours, and the notice for old data."),
            task("t4", "Forecast panel", "frontend-implementer", "claude", list("t1", "t3"),
                 list("src/ui"), list(),
                 "Build the forecast panel in src/ui from the design. Make the tests pass."),
            task("t5", "Offline cache", "backend-implementer", "deepseek", list("t1"),
                 list("src/data"), list(),
                 "Keep the last forecast in src/data so that the app can start without a network. "
                 "Store the time it was fetched."),
            task("t6", "Review", "reviewer", "codex", list(), list(), list("t4", "t5"),
                 "Review the forecast panel and the offline cache against the design."))}};
}

std::vector<ScriptStep> lead_turn(const TurnRequest& request) {
  if (request.purpose == TurnPurpose::steer) {
    return Scene(request)
        .say(700, "I have noted your direction for this demo.")
        .answer(1200, report("Direction received", ""), 230, 25);
  }
  if (request.purpose == TurnPurpose::plan) {
    return Scene(request)
        .say(900, "I will look at how the app is built before I split the work.")
        .tool(1500, 2300, "Glob src/**/*.cpp",
              "src/main.cpp\nsrc/data/client.cpp\nsrc/ui/window.cpp\nsrc/ui/today_card.cpp")
        .tool(2700, 3500, "Read src/ui/today_card.cpp", "142 lines")
        .say(4300,
             "The window has one card for today. The forecast needs a design first; the icons can "
             "start at once.")
        .answer(5800, plan(), 18'400, 1'350);
  }
  return Scene(request)
      .say(1500, "Everything is in. I am putting the results together.")
      .answer(5500,
              report("The forecast is built, reviewed and works offline",
                     "Aurora now shows a five-day forecast below today's weather.\n\n"
                     "- Each day has an icon, the high and low, and the chance of rain. In a "
                     "narrow window the days stack.\n"
                     "- The last forecast is kept, so the app also starts without a network. "
                     "Data older than three hours is marked.\n"
                     "- Six new icons are in assets/icons, with night versions of sun and cloud.\n"
                     "- The review found one error, days that were split at UTC midnight. It is "
                     "fixed and all 14 tests pass.\n\n"
                     "Open point: the name of the cache file is written out in two places and "
                     "could become a constant."),
              31'900, 620);
}

std::vector<ScriptStep> lead(const TurnRequest& request) {
  auto steps = lead_turn(request);
  auto& result = steps.back().event.result;
  auto answer = json::parse(result);
  answer["steering"] = json::array();
  constexpr std::string_view marker = "\n[Nexus steering s";
  const std::string_view prompt = request.prompt;
  for (auto position = prompt.find(marker); position != prompt.npos;
       position = prompt.find(marker, position + marker.size())) {
    const auto id_start = position + marker.size() - 1;
    const auto close = prompt.find(']', id_start);
    if (close == prompt.npos || close == id_start + 1 ||
        prompt.substr(id_start + 1, close - id_start - 1).find_first_not_of("0123456789") != prompt.npos) {
      continue;
    }
    const auto id = prompt.substr(id_start, close - id_start);
    answer["steering"].push_back({{"id", id}, {"ack", "Direction received for this demo."},
                                  {"forward", json::array()}});
  }
  result = answer.dump();
  return steps;
}

std::vector<ScriptStep> designer(const TurnRequest& request) {
  if (request.purpose == TurnPurpose::reply) {
    return Scene(request)
        .say(1200, "The night icons matter for the first day, which can start in the evening.")
        .answer(3400,
                report("Night icons are wanted", "",
                       {{"messages",
                         list(message("t2", "answer",
                                      "Yes. The first day can start in the evening, so sun and "
                                      "cloud need a night version. Name them sun_night and "
                                      "cloud_night."))}}),
                9'800, 160);
  }
  return Scene(request)
      .say(700, "Reading the window as it is today.")
      .tool(1100, 1900, "Read src/ui/window.cpp", "210 lines")
      .tool(2200, 2900, "Grep column_width", "src/ui/window.cpp:58\nsrc/ui/today_card.cpp:31")
      .say(3800, "Five equal columns fit from 720 pixels. Below that the days become rows.")
      .answer(5200,
              report("Five day cards that become rows in a narrow window",
                     "One card per day: weekday, icon, high, low, chance of rain. Days follow the "
                     "local time of the place, not UTC. Below 720 pixels the cards become rows. "
                     "Without a network the last forecast is shown, with its age if it is older "
                     "than three hours."),
              12'600, 780);
}

std::vector<ScriptStep> artist(const TurnRequest& request) {
  if (request.purpose == TurnPurpose::continue_) {
    return Scene(request)
        .say(600, "Night versions for sun and cloud, then. I will reuse the scene.")
        .tool(1000, 3800, "Shell blender -b icons.blend -P render_night.py",
              "sun_night.png\ncloud_night.png")
        .answer(5000,
                report("Six icons and two night versions",
                       "All icons are 128 pixels square with a transparent background and the "
                       "light from the upper left.",
                       {{"files_changed", list("assets/icons/sun_night.png",
                                               "assets/icons/cloud_night.png")}}),
                15'200, 410);
  }
  return Scene(request)
      .say(900, "One scene for all icons, so that light and scale stay the same.")
      .tool(1800, 5200, "Edit assets/icons/icons.blend", "saved")
      .tool(6000, 9500, "Shell blender -b icons.blend -P render.py -- sun cloud rain",
            "sun.png\ncloud.png\nrain.png")
      .say(10'200, "The rain is hard to read at 32 pixels. I am making the drops larger.")
      .tool(11'000, 16'000, "Shell blender -b icons.blend -P render.py -- rain snow storm fog",
            "rain.png\nsnow.png\nstorm.png\nfog.png")
      .say(17'200, "All six are readable now. One thing is open before I finish.")
      .answer(18'750,
              report("Six icons are ready, one question is open", "",
                     {{"status", "waiting"},
                      {"files_changed",
                       list("assets/icons/icons.blend", "assets/icons/sun.png",
                            "assets/icons/cloud.png", "assets/icons/rain.png",
                            "assets/icons/snow.png", "assets/icons/storm.png",
                            "assets/icons/fog.png")},
                      {"messages",
                       list(message("t1", "question",
                                    "Does the forecast also show hours after sunset? Then sun "
                                    "and cloud need a night version."))}}),
              22'700, 890);
}

std::vector<ScriptStep> tester(const TurnRequest& request) {
  return Scene(request)
      .say(600, "Starting with the rule that is easiest to get wrong: local days.")
      .tool(1100, 1800, "Read tests/test_client.cpp", "96 lines")
      .tool(2300, 4000, "Write tests/test_forecast.cpp", "14 tests")
      .answer(5000,
              report("14 tests for the forecast",
                     "They cover grouping by local day, highs and lows, missing hours and the "
                     "age of old data. They fail until the panel exists.",
                     {{"files_changed", list("tests/test_forecast.cpp")},
                      {"messages",
                       list(message("t4", "info",
                                    "The tests expect a function group_by_day(hours, "
                                    "utc_offset) in src/ui/forecast.h."))}}),
              10'900, 1'240);
}

std::vector<ScriptStep> frontend(const TurnRequest& request) {
  if (request.purpose == TurnPurpose::fix) {
    return Scene(request)
        .say(500, "Right: the panel passes 0 instead of the offset of the place.")
        .tool(1000, 2200, "Edit src/ui/forecast_panel.cpp", "1 change")
        .tool(2600, 4100, "Shell ctest -R forecast", "14 of 14 tests passed")
        .answer(5000,
                report("Days follow the local time of the place",
                       "The panel now passes the offset of the place to group_by_day. All 14 "
                       "tests pass.",
                       {{"files_changed", list("src/ui/forecast_panel.cpp")}}),
                16'300, 350);
  }
  return Scene(request)
      .say(500, "The design and the tests agree. I am building the panel now.")
      .tool(1000, 2800, "Write src/ui/forecast.h", "48 lines")
      .tool(3200, 5000, "Write src/ui/forecast_panel.cpp", "167 lines")
      .tool(5300, 6300, "Shell ctest -R forecast", "14 of 14 tests passed")
      .answer(7000,
              report("The forecast panel works in both layouts",
                     "Five cards, or five rows below 720 pixels. All 14 tests pass.",
                     {{"files_changed", list("src/ui/forecast.h", "src/ui/forecast_panel.cpp",
                                             "src/ui/window.cpp")}}),
              19'500, 2'310);
}

std::vector<ScriptStep> backend(const TurnRequest& request) {
  return Scene(request)
      .say(800, "The client keeps nothing today, so I am adding a small file cache.")
      .tool(1500, 2300, "Read src/data/client.cpp", "118 lines")
      .tool(3100, 6000, "Write src/data/cache.cpp", "74 lines")
      .say(7000, "A half-written file must not break the start. I write to a second file first.")
      .tool(7600, 9600, "Edit src/data/client.cpp", "3 changes")
      .answer(11'000,
              report("The last forecast survives a restart",
                     "The cache is replaced in one step and holds the time it was fetched. A "
                     "damaged file counts as no cache.",
                     {{"files_changed", list("src/data/cache.cpp", "src/data/cache.h",
                                             "src/data/client.cpp")}}),
              14'100, 1'480);
}

std::vector<ScriptStep> reviewer(const TurnRequest& request) {
  if (request.purpose == TurnPurpose::review) {
    return Scene(request)
        .tool(700, 1700, "Shell git diff src/ui/forecast_panel.cpp", "1 file changed")
        .say(2600, "The offset now comes from the place. Nothing else has changed.")
        .answer(4000,
                report("Approved",
                       "The blocker is fixed. The panel and the cache follow the design. One "
                       "note is left: the name of the cache file could be a constant.",
                       {{"verdict", "approved"}}),
                13'700, 210);
  }
  return Scene(request)
      .say(600, "Comparing the panel and the cache with the design.")
      .tool(1100, 2200, "Shell git diff --stat", "6 files changed")
      .tool(2700, 3700, "Shell rg group_by_day src", "src/ui/forecast_panel.cpp:41")
      .say(4600, "The cache is fine. The panel groups the hours by UTC.")
      .answer(6000,
              report("One blocker in the panel",
                     "The cache follows the design. The panel does not.",
                     {{"verdict", "changes_requested"},
                      {"findings",
                       list(finding("t4", "blocker",
                                    "forecast_panel.cpp:41 calls group_by_day(hours, 0). For a "
                                    "place outside UTC the late hours land in the wrong day. Pass "
                                    "the offset of the place."),
                            finding("t5", "note",
                                    "The name of the cache file could be a constant."))}}),
              20'800, 720);
}

}  // namespace

const char* const kDemoPrompt =
    "Add a five-day forecast to Aurora, our small desktop weather app. It should fit the look of "
    "the main window and also work without a network.";
const char* const kDemoWorkspace = "C:/Demo/aurora";

static std::vector<ScriptStep> demo_steps(const TurnRequest& request) {
  if (request.agent == "t1") return designer(request);
  if (request.agent == "t2") return artist(request);
  if (request.agent == "t3") return tester(request);
  if (request.agent == "t4") return frontend(request);
  if (request.agent == "t5") return backend(request);
  if (request.agent == "t6") return reviewer(request);
  return lead(request);
}

static void replace_all(std::string& text, std::string_view from, std::string_view to) {
  for (std::size_t pos = text.find(from); pos != std::string::npos;
       pos = text.find(from, pos + to.size())) {
    text.replace(pos, from.size(), to);
  }
}

static void rewrite_demo_text(std::string& text) {
  replace_all(text, "assets/icons", "aurora-assets/icons");
  replace_all(text, "src/data", "forecast-service/src");
  replace_all(text, "src/ui", "aurora/src/ui");
  replace_all(text, "\"tests\"", "\"aurora/tests\"");
  replace_all(text, "tests/", "aurora/tests/");
}

std::vector<ScriptStep> demo_script(const TurnRequest& request) {
  auto steps = demo_steps(request);
  if (!request.folders.empty()) {
    for (ScriptStep& step : steps) {
      rewrite_demo_text(step.event.text);
      rewrite_demo_text(step.event.result);
    }
  }
  TurnEvent model;
  model.kind = TurnEventKind::model;
  model.model = {"demo-" + request.provider, "medium"};
  steps.insert(steps.begin(), {0, std::move(model)});
  return steps;
}

}  // namespace nexus
