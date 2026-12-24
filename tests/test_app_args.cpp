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
