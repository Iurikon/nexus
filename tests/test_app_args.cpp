// Command line of the app. Spec: docs/design/nexus.md, section 6 "app_args" and checks A1, A2.
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include <app/app_args.h>

using nexus::app::AppArgs;
using nexus::app::parse_args;

TEST_CASE("A1: every option is read") {
  const AppArgs args = parse_args({"--demo", "--screenshot", "a.png", "--frames", "600", "--size",
                                   "1920x1080", "--select", "t1"});
  CHECK(args.demo);
  CHECK(args.screenshot == "a.png");
  CHECK(args.frames == 600);
  CHECK(args.width == 1920);
  CHECK(args.height == 1080);
  CHECK(args.select == "t1");
  CHECK(args.error == "");
}

// Green against the stub, which returns the struct as it is. It fails for a parser that takes
// an empty command line for an error or leaves other values than those of section 6.
TEST_CASE("A1: without options the defaults hold") {
  const AppArgs args = parse_args({});
  CHECK_FALSE(args.demo);
  CHECK(args.screenshot == "");
  CHECK(args.frames == 1);
  CHECK(args.width == 1600);
  CHECK(args.height == 900);
  CHECK(args.select == "");
  CHECK(args.error == "");
}

TEST_CASE("A2: a wrong command line gives the exact error") {
  struct Case {
    std::vector<std::string> args;
    std::string error;
  };
  const std::vector<Case> cases = {
      {{"--wat"}, "Unknown option: --wat"},
      {{"--frames"}, "Missing value for --frames"},
      {{"--screenshot"}, "Missing value for --screenshot"},
      {{"--size"}, "Missing value for --size"},
      {{"--select"}, "Missing value for --select"},
      {{"--screenshot", "--demo"}, "Missing value for --screenshot"},
      {{"--frames", "abc"}, "Invalid value for --frames: abc"},
      {{"--frames", "12x"}, "Invalid value for --frames: 12x"},
      {{"--frames", "0"}, "Invalid value for --frames: 0"},
      {{"--frames", "-3"}, "Invalid value for --frames: -3"},
      {{"--frames", "100001"}, "Invalid value for --frames: 100001"},
      {{"--frames", "99999999999999999999"}, "Invalid value for --frames: 99999999999999999999"},
      {{"--size", "10x10"}, "Invalid value for --size: 10x10"},
      {{"--size", "639x360"}, "Invalid value for --size: 639x360"},
      {{"--size", "640x359"}, "Invalid value for --size: 640x359"},
      {{"--size", "7681x4320"}, "Invalid value for --size: 7681x4320"},
      {{"--size", "7680x4321"}, "Invalid value for --size: 7680x4321"},
      {{"--size", "1920"}, "Invalid value for --size: 1920"},
      {{"--size", "1920x"}, "Invalid value for --size: 1920x"},
      {{"--size", "1920x1080x2"}, "Invalid value for --size: 1920x1080x2"},
  };
  for (const Case& c : cases) {
    CAPTURE(c.error);
    CHECK(parse_args(c.args).error == c.error);
  }
}

TEST_CASE("A2: the limits themselves are allowed") {
  const AppArgs small = parse_args({"--frames", "1", "--size", "640x360"});
  CHECK(small.error == "");
  CHECK(small.width == 640);
  CHECK(small.height == 360);

  const AppArgs large = parse_args({"--frames", "100000", "--size", "7680x4320"});
  CHECK(large.error == "");
  CHECK(large.frames == 100000);
  CHECK(large.width == 7680);
  CHECK(large.height == 4320);
}

TEST_CASE("A2: the first error wins") {
  CHECK(parse_args({"--frames", "abc", "--wat"}).error == "Invalid value for --frames: abc");
  CHECK(parse_args({"--wat", "--frames", "abc"}).error == "Unknown option: --wat");
}


// docs/design/parallel-offices.md §5.2 and A20.
TEST_CASE("A20 offices parse after all arguments and require demo screenshots") {
  CHECK(parse_args({}).offices == 1);
  SUBCASE("valid counts including both endpoints and reversed option order") {
    for (const int count : {1, 2, 3, 4}) {
      CAPTURE(count);
      const auto args = parse_args(count == 3
          ? std::vector<std::string>{"--demo", "--screenshot", "a.png", "--offices", "3"}
          : std::vector<std::string>{"--offices", std::to_string(count), "--screenshot", "a.png", "--demo"});
      CHECK(args.error.empty());
      CHECK(args.offices == count);
    }
  }
  SUBCASE("invalid office counts") {
    for (const std::string value : {"0", "5", "x", "2.0"}) {
      CAPTURE(value);
      CHECK(parse_args({"--offices", value}).error == "Invalid value for --offices: " + value);
    }
  }
  SUBCASE("missing count") {
    CHECK(parse_args({"--demo", "--screenshot", "a.png", "--offices"}).error ==
          "Missing value for --offices");
  }
  SUBCASE("requires both screenshot and demo even for one office") {
    const std::string message = "--offices needs --demo and --screenshot";
    CHECK(parse_args({"--offices", "1"}).error == message);
    CHECK(parse_args({"--demo", "--offices", "2"}).error == message);
    CHECK(parse_args({"--screenshot", "a.png", "--offices", "2"}).error == message);
  }
  SUBCASE("the unknown option error wins over the options dependency") {
    CHECK(parse_args({"--offices", "2", "--bogus"}).error == "Unknown option: --bogus");
  }
}


// docs/design/themes.md §7.4 and C10. Fields are compared in double brackets because doctest
// cannot print an optional enum.
TEST_CASE("C10 theme takes the three keys and needs no other option") {
  using nexus::app::ThemeId;
  CHECK_FALSE(parse_args({}).theme.has_value());
  CHECK_FALSE(parse_args({}).switch_from.has_value());
  CHECK((parse_args({"--theme", "nexus"}).theme == ThemeId::nexus));
  CHECK((parse_args({"--theme", "taldarim"}).theme == ThemeId::taldarim));
  const std::vector<std::vector<std::string>> lines = {
      {"--theme", "nerazim"},
      {"--demo", "--theme", "nerazim"},
      {"--theme", "nerazim", "--screenshot", "a.png"},
      {"--demo", "--screenshot", "a.png", "--theme", "nerazim", "--frames", "600"},
      {"--theme", "taldarim", "--theme", "nerazim"},  // the last one counts
  };
  for (std::size_t i = 0; i < lines.size(); ++i) {
    CAPTURE(i);
    const AppArgs args = parse_args(lines[i]);
    CHECK(args.error == "");
    CHECK((args.theme == ThemeId::nerazim));
    CHECK_FALSE(args.switch_from.has_value());
  }
}

TEST_CASE("C10 a wrong or missing theme gives the exact error") {
  for (const std::string value : {"Nerazim", "NEXUS", "zerg", "Tal'darim", "nerazim ", ""}) {
    CAPTURE(value);
    CHECK(parse_args({"--theme", value}).error == "Invalid value for --theme: " + value);
    CHECK(parse_args({"--demo", "--screenshot", "a.png", "--switch-from", value}).error ==
          "Invalid value for --switch-from: " + value);
  }
  CHECK(parse_args({"--theme"}).error == "Missing value for --theme");
  CHECK(parse_args({"--demo", "--theme"}).error == "Missing value for --theme");
  CHECK(parse_args({"--theme", "--demo"}).error == "Missing value for --theme");
  CHECK(parse_args({"--switch-from"}).error == "Missing value for --switch-from");
}

TEST_CASE("C10 switch-from needs a demo screenshot, checked last") {
  using nexus::app::ThemeId;
  const AppArgs both =
      parse_args({"--switch-from", "nexus", "--theme", "taldarim", "--demo", "--screenshot", "a.png"});
  CHECK(both.error == "");
  CHECK((both.switch_from == ThemeId::nexus));
  CHECK((both.theme == ThemeId::taldarim));

  // Without --theme the switch goes to nexus, which the app decides, not the parser.
  const AppArgs alone = parse_args({"--demo", "--screenshot", "a.png", "--switch-from", "taldarim"});
  CHECK(alone.error == "");
  CHECK((alone.switch_from == ThemeId::taldarim));
  CHECK_FALSE(alone.theme.has_value());

  const std::string message = "--switch-from needs --demo and --screenshot";
  CHECK(parse_args({"--switch-from", "nexus"}).error == message);
  CHECK(parse_args({"--switch-from", "nexus", "--demo"}).error == message);
  CHECK(parse_args({"--switch-from", "nexus", "--screenshot", "a.png"}).error == message);
  // After all words, and after the check of --offices.
  CHECK(parse_args({"--switch-from", "nexus", "--wat"}).error == "Unknown option: --wat");
  CHECK(parse_args({"--switch-from", "nexus", "--offices", "2"}).error ==
        "--offices needs --demo and --screenshot");
}

TEST_CASE("multi-root A21 demo screenshots accept a valueless flag") {
  CHECK_FALSE(parse_args({}).multi_root);
  auto args = parse_args({"--demo", "--screenshot", "a.png", "--multi-root"});
  CHECK(args.error.empty());
  CHECK(args.multi_root);
  auto with_offices = parse_args({"--demo", "--screenshot", "a.png", "--offices", "2", "--multi-root"});
  CHECK(with_offices.error.empty());
  CHECK(with_offices.multi_root);
  CHECK(with_offices.offices == 2);
  CHECK(parse_args({"--multi-root"}).error ==
        "--multi-root needs --demo and --screenshot");
  CHECK(parse_args({"--screenshot", "a.png", "--multi-root"}).error ==
        "--multi-root needs --demo and --screenshot");
  CHECK(parse_args({"--demo", "--multi-root"}).error ==
        "--multi-root needs --demo and --screenshot");
  CHECK(parse_args({"--multi-root", "--switch-from", "nexus"}).error ==
        "--switch-from needs --demo and --screenshot");
  CHECK(parse_args({"--demo", "--screenshot", "a.png", "--multi-root", "3"}).error ==
        "Unknown option: 3");
}

// docs/design/first-run-setup.md, section 1.
TEST_CASE("first-run setup: --setup defaults false and works alone or with --demo and --screenshot") {
  CHECK_FALSE(parse_args({}).setup);

  const AppArgs alone = parse_args({"--setup"});
  CHECK(alone.error.empty());
  CHECK(alone.setup);
  CHECK_FALSE(alone.demo);
  CHECK(alone.screenshot.empty());

  const AppArgs with_demo = parse_args({"--demo", "--setup"});
  CHECK(with_demo.error.empty());
  CHECK(with_demo.setup);
  CHECK(with_demo.demo);

  const AppArgs demo_after = parse_args({"--setup", "--demo"});
  CHECK(demo_after.error.empty());
  CHECK(demo_after.setup);
  CHECK(demo_after.demo);

  const AppArgs with_shot = parse_args({"--setup", "--screenshot", "out.png"});
  CHECK(with_shot.error.empty());
  CHECK(with_shot.setup);
  CHECK_FALSE(with_shot.demo);
  CHECK(with_shot.screenshot == "out.png");

  const AppArgs all = parse_args({"--demo", "--setup", "--screenshot", "out.png"});
  CHECK(all.error.empty());
  CHECK(all.setup);
  CHECK(all.demo);
  CHECK(all.screenshot == "out.png");

  CHECK(parse_args({"--setup", "extra"}).error == "Unknown option: extra");
}

// docs/design/update-check.md, section 3.
TEST_CASE("update: --update is a valueless demo helper") {
  CHECK_FALSE(parse_args({}).update);
  for (const auto& args : {parse_args({"--demo", "--update"}),
                           parse_args({"--update", "--demo", "--screenshot", "out.png"})}) {
    CHECK(args.error.empty());
    CHECK(args.demo);
    CHECK(args.update);
  }
  const AppArgs alone = parse_args({"--update"});
  CHECK(alone.error.empty());
  CHECK_FALSE(alone.demo);
  CHECK(alone.update);  // the app only uses the fixture in demo mode
  CHECK(parse_args({"--update", "extra"}).error == "Unknown option: extra");
}
