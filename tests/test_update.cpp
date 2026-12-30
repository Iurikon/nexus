// Update check and version number core contract tests.
// Spec: docs/design/update-check.md, section 2.
// No network: pure parsers and UpdateCheck with injected fake fetches only.
#include <doctest/doctest.h>

#include <nexus/cli_runner.h>
#include <nexus/update.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

using namespace std::chrono_literals;
using namespace nexus;
using Clock = std::chrono::steady_clock;

namespace doctest {

template <>
struct StringMaker<UpdateState> {
  static String convert(UpdateState s) {
    switch (s) {
      case UpdateState::idle: return "idle";
      case UpdateState::checking: return "checking";
      case UpdateState::current: return "current";
      case UpdateState::available: return "available";
      case UpdateState::local_build: return "local_build";
      case UpdateState::failed: return "failed";
    }
    return "?";
  }
};

}  // namespace doctest

namespace {

constexpr std::string_view kPageBase = "https://github.com/Iurikon/nexus/releases/tag/v";
constexpr std::string_view kBadAnswer = "GitHub sent an answer Nexus cannot read.";
constexpr std::string_view kNotFound = "No release was found.";
constexpr std::string_view kRateLimited = "GitHub is limiting requests. Try again later.";
constexpr std::string_view kUnreachable = "Could not reach GitHub.";

bool wait_for_result(UpdateCheck& check, std::chrono::milliseconds limit = 5s) {
  const auto end = Clock::now() + limit;
  while (Clock::now() < end) {
    check.poll();
    if (check.status().state != UpdateState::checking) return true;
    std::this_thread::sleep_for(5ms);
  }
  check.poll();
  return check.status().state != UpdateState::checking;
}

void check_failed(const UpdateStatus& status, std::string_view expected_error) {
  CHECK(status.state == UpdateState::failed);
  CHECK(status.latest.empty());
  CHECK(status.url.empty());
  CHECK(status.error == expected_error);
}

}  // namespace

TEST_CASE("parse_version accepts only three plain decimal parts up to six digits each") {
  CHECK(parse_version("0.0.0") == Version{0, 0, 0});
  CHECK(parse_version("0.0.4") == Version{0, 0, 4});
  CHECK(parse_version("0.0.10") == Version{0, 0, 10});
  CHECK(parse_version("1.2.3") == Version{1, 2, 3});
  CHECK(parse_version("999999.999999.999999") == Version{999999, 999999, 999999});

  for (const std::string_view bad : {
           "",
           // Leading v
           "v1.2.3",
           "V1.2.3",
           // Leading zeros
           "01.2.3",
           "1.02.3",
           "1.2.03",
           "00.0.0",
           // Spaces and control characters
           " 1.2.3",
           "1.2.3 ",
           "1. 2.3",
           "\t1.2.3",
           "1.2.3\n",
           // Missing or extra parts
           "1",
           "1.2",
           "1.2.3.4",
           "1.2.",
           ".1.2",
           "1..3",
           // Signs
           "+1.2.3",
           "-1.2.3",
           "1.-2.3",
           "1.2.+3",
           // Overflow (more than 6 digits per part)
           "1000000.0.0",
           "0.1000000.0",
           "0.0.1000000",
           "999999999999999.0.0",
           // Suffixes and non-digits
           "1.2.3-rc1",
           "1.2.3+meta",
           "1.2.a",
           "a.b.c",
       }) {
    CAPTURE(bad);
    CHECK_FALSE(parse_version(bad).has_value());
  }
}

TEST_CASE("version_text and release_page format canonical values") {
  CHECK(version_text({0, 0, 0}) == "0.0.0");
  CHECK(version_text({0, 0, 10}) == "0.0.10");
  CHECK(version_text({1, 2, 3}) == "1.2.3");

  CHECK(release_page({0, 0, 5}) == std::string(kPageBase) + "0.0.5");
  CHECK(release_page({1, 10, 2}) == std::string(kPageBase) + "1.10.2");
}

TEST_CASE("read_update covers every contract case and compares versions numerically") {
  SUBCASE("local 0.0.0 and invalid local versions yield local_build") {
    const HttpReply reply{200, R"({"tag_name":"v0.0.5"})"};
    for (const std::string_view local : {"0.0.0", "", "not-a-version", "v0.0.4", "01.0.0"}) {
      CAPTURE(local);
      const UpdateStatus status = read_update(local, reply);
      CHECK(status.state == UpdateState::local_build);
      CHECK(status.latest == "0.0.5");
      CHECK(status.url == std::string(kPageBase) + "0.0.5");
      CHECK(status.error.empty());
    }
  }

  SUBCASE("newer tag yields available, including 0.0.10 over 0.0.9") {
    const UpdateStatus status = read_update("0.0.9", {200, R"({"tag_name":"v0.0.10"})"});
    CHECK(status.state == UpdateState::available);
    CHECK(status.latest == "0.0.10");
    CHECK(status.url == std::string(kPageBase) + "0.0.10");
    CHECK(status.error.empty());
  }

  SUBCASE("equal or older tag yields current, including 0.0.9 against 0.0.10") {
    const UpdateStatus same = read_update("0.0.5", {200, R"({"tag_name":"v0.0.5"})"});
    CHECK(same.state == UpdateState::current);
    CHECK(same.latest == "0.0.5");
    CHECK(same.url == std::string(kPageBase) + "0.0.5");
    CHECK(same.error.empty());

    const UpdateStatus older = read_update("0.0.10", {200, R"({"tag_name":"v0.0.9"})"});
    CHECK(older.state == UpdateState::current);
    CHECK(older.latest == "0.0.9");
    CHECK(older.url == std::string(kPageBase) + "0.0.9");
    CHECK(older.error.empty());
  }

  SUBCASE("hostile html_url in the answer is ignored") {
    const HttpReply reply{
        200, R"({"tag_name":"v0.0.5","html_url":"https://evil.example/payload"})"};
    const UpdateStatus status = read_update("0.0.4", reply);
    CHECK(status.state == UpdateState::available);
    CHECK(status.latest == "0.0.5");
    CHECK(status.url == std::string(kPageBase) + "0.0.5");
    CHECK(status.url.find("evil.example") == std::string::npos);
  }

  SUBCASE("200 with bad JSON, missing or invalid tag, or wrong tag type fails cleanly") {
    for (const std::string_view body : {
             "",
             "not json",
             "[]",
             "null",
             "{}",
             R"({"tag_name":null})",
             R"({"tag_name":123})",
             R"({"tag_name":true})",
             R"({"tag_name":["v0.0.5"]})",
             R"({"tag_name":{"v":"0.0.5"}})",
             R"({"tag_name":""})",
             R"({"tag_name":"0.0.5"})",
             R"({"tag_name":"V0.0.5"})",
             R"({"tag_name":"v00.0.5"})",
             R"({"tag_name":"v0.0.5-beta.1"})",
             R"({"tag_name":" v0.0.5"})",
             R"({"tag_name":"v0.0.5 "})",
             R"({"tag_name":"v1000000.0.0"})",
         }) {
      CAPTURE(body);
      check_failed(read_update("0.0.4", {200, std::string(body)}), kBadAnswer);
    }
  }

  SUBCASE("broken UTF-8 and deeply nested JSON never throw") {
    std::string broken_tag = "{\"tag_name\":\"v0.0.5\xFF\xFE\"}";
    CHECK_NOTHROW(check_failed(read_update("0.0.4", {200, broken_tag}), kBadAnswer));

    std::string broken_body = "\xFF\xFE\x80{\"tag_name\":\"v0.0.5\"}";
    CHECK_NOTHROW(check_failed(read_update("0.0.4", {200, broken_body}), kBadAnswer));

    std::string deep(4096, '[');
    deep.append(4096, ']');
    CHECK_NOTHROW(check_failed(read_update("0.0.4", {200, deep}), kBadAnswer));
  }

  SUBCASE("HTTP error statuses map to their exact messages") {
    check_failed(read_update("0.0.4", {404, ""}), kNotFound);
    check_failed(read_update("0.0.4", {403, ""}), kRateLimited);
    check_failed(read_update("0.0.4", {429, ""}), kRateLimited);
    check_failed(read_update("0.0.4", {0, ""}), kUnreachable);
    check_failed(read_update("0.0.4", {500, ""}), "GitHub answered with error 500.");
    check_failed(read_update("0.0.4", {503, ""}), "GitHub answered with error 503.");
  }
}

TEST_CASE("UpdateCheck runs asynchronously, publishes on poll, and ignores overlapping starts") {
  std::mutex mutex;
  std::condition_variable_any cv;
  bool allow_finish = false;
  bool fetch_entered = false;
  std::atomic<int> calls{0};
  std::atomic<int> next_status{200};
  std::string next_body = R"({"tag_name":"v0.0.5"})";

  UpdateCheck check("0.0.4", [&](std::stop_token stop) -> HttpReply {
    const int call = ++calls;
    if (call == 1) {
      std::unique_lock lock(mutex);
      fetch_entered = true;
      cv.notify_all();
      cv.wait(lock, stop, [&] { return allow_finish; });
    }
    std::lock_guard lock(mutex);
    return {next_status.load(), next_body};
  });

  // Starts idle.
  CHECK(check.status().state == UpdateState::idle);
  CHECK(check.status().latest.empty());
  CHECK(check.status().url.empty());
  CHECK(check.status().error.empty());

  // Checking immediately after start, and overlapping start makes no second fetch.
  check.start();
  CHECK(check.status().state == UpdateState::checking);
  {
    std::unique_lock lock(mutex);
    REQUIRE(cv.wait_for(lock, 5s, [&] { return fetch_entered; }));
  }
  check.start();
  CHECK(check.status().state == UpdateState::checking);
  CHECK(calls.load() == 1);

  // Result is not published until poll() runs.
  {
    std::lock_guard lock(mutex);
    allow_finish = true;
    cv.notify_all();
  }
  CHECK(check.status().state == UpdateState::checking);
  REQUIRE(wait_for_result(check));
  CHECK(check.status().state == UpdateState::available);
  CHECK(check.status().latest == "0.0.5");
  CHECK(check.status().url == std::string(kPageBase) + "0.0.5");
  CHECK(calls.load() == 1);

  // Second check clears the earlier result right away and publishes the new one on poll.
  {
    std::lock_guard lock(mutex);
    next_status.store(200);
    next_body = R"({"tag_name":"v0.0.4"})";
  }
  check.start();
  CHECK(check.status().state == UpdateState::checking);
  CHECK(check.status().latest.empty());
  CHECK(check.status().url.empty());
  CHECK(check.status().error.empty());

  REQUIRE(wait_for_result(check));
  CHECK(check.status().state == UpdateState::current);
  CHECK(check.status().latest == "0.0.4");
  CHECK(calls.load() == 2);
}

TEST_CASE("UpdateCheck turns a throwing fetch into the status 0 failure") {
  UpdateCheck check("0.0.4", [](std::stop_token) -> HttpReply {
    throw std::runtime_error("boom");
  });
  check.start();
  CHECK(check.status().state == UpdateState::checking);
  REQUIRE(wait_for_result(check));
  check_failed(check.status(), kUnreachable);
}

TEST_CASE("UpdateCheck destructor requests stop and joins within a bounded time") {
  std::mutex mutex;
  std::condition_variable cv;
  bool entered = false;
  std::atomic<bool> saw_stop{false};

  const auto began = Clock::now();
  {
    UpdateCheck check("0.0.4", [&](std::stop_token stop) -> HttpReply {
      std::mutex wait_mutex;
      std::condition_variable_any wait_cv;
      {
        std::lock_guard lock(mutex);
        entered = true;
        cv.notify_all();
      }
      std::unique_lock lock(wait_mutex);
      wait_cv.wait(lock, stop, [] { return false; });
      saw_stop.store(stop.stop_requested());
      return {0, ""};
    });
    check.start();
    {
      std::unique_lock lock(mutex);
      REQUIRE(cv.wait_for(lock, 5s, [&] { return entered; }));
    }
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began);
  CHECK(saw_stop.load());
  CHECK(elapsed < 2s);
}
