// Done checks D1 to D5 of docs/design/chat-markdown-chrome.md, section 2.4: hiding only a
// structured plan or report answer while streaming. Expected values come from section 2.4 and
// the plan and report schemas of docs/design/nexus.md, section 5.
#include <doctest/doctest.h>

#include <ostream>

#include <string>
#include <string_view>
#include <vector>

#include <nexus/payload_filter.h>

using namespace nexus;

namespace {

// Feeds the whole text at once and returns everything that would be shown.
std::string shown_whole(std::string_view text, bool& hidden) {
  PayloadFilter filter;
  std::string out = filter.feed(text);
  out += filter.finish();
  hidden = filter.hidden();
  return out;
}

// Feeds a text in pieces of the given sizes and returns everything shown, plus the filter.
std::string shown_in_parts(std::string_view text, const std::vector<std::size_t>& sizes,
                           bool& hidden) {
  PayloadFilter filter;
  std::string out;
  std::size_t at = 0;
  for (const std::size_t size : sizes) {
    if (at >= text.size()) break;
    const std::size_t take = std::min(size, text.size() - at);
    out += filter.feed(text.substr(at, take));
    at += take;
  }
  if (at < text.size()) out += filter.feed(text.substr(at));
  out += filter.finish();
  hidden = filter.hidden();
  return out;
}

// Every two-part split position and every byte on its own.
void check_same_for_all_splits(std::string_view sample, bool& hidden) {
  const std::string whole = shown_whole(sample, hidden);
  for (std::size_t split = 0; split <= sample.size(); ++split) {
    CAPTURE(sample);
    CAPTURE(split);
    bool split_hidden = false;
    CHECK(shown_in_parts(sample, {split, sample.size() - split}, split_hidden) == whole);
    CHECK(split_hidden == hidden);
  }
  std::vector<std::size_t> bytes(sample.size(), 1);
  bool byte_hidden = false;
  CHECK(shown_in_parts(sample, bytes, byte_hidden) == whole);
  CHECK(byte_hidden == hidden);
}

}  // namespace

TEST_CASE("D1 prose with inline code, a cpp fence and {x} passes unchanged") {
  const std::string sample =
      "The answer is `int f() { return 0; }`.\n"
      "```cpp\n"
      "int main() { return 7; }\n"
      "```\n"
      "and {x} stays as written.\n";
  bool hidden = true;
  CHECK(shown_whole(sample, hidden) == sample);
  CHECK_FALSE(hidden);
}

TEST_CASE("D2 a plan or report object is hidden bare, after prose, in a bare fence and a json fence") {
  const std::string report = R"({"status":"done","summary":"ok","report":"text"})";
  const std::string plan = R"({"reply":"Hi","tasks":[]})";

  SUBCASE("bare") {
    for (const std::string& object : {report, plan}) {
      CAPTURE(object);
      PayloadFilter filter;
      CHECK(filter.feed(object).empty());
      CHECK(filter.hidden());
      CHECK(filter.finish().empty());
    }
  }
  SUBCASE("after prose") {
    PayloadFilter filter;
    const std::string prose = "Here is what I did:\n";
    CHECK(filter.feed(prose + report) == prose);
    CHECK(filter.hidden());
  }
  SUBCASE("in a bare fence") {
    PayloadFilter filter;
    const std::string before = "Some prose.\n```\n";
    CHECK(filter.feed(before) == "Some prose.\n");
    CHECK(filter.feed(report + "\n```\n").empty());
    CHECK(filter.hidden());
    CHECK(filter.finish().empty());
  }
  SUBCASE("in a json fence") {
    PayloadFilter filter;
    CHECK(filter.feed("```json\n" + report + "\n```").empty());
    CHECK(filter.hidden());
    CHECK(filter.finish().empty());
  }
}

TEST_CASE("D3 a json fence and an object with other keys are shown") {
  const std::vector<std::string> samples = {
      "```json\n{\"name\":\"value\"}\n```\n",
      "{\"name\":\"value\"}\n",
      "Prose first.\n```json\n{\"answer\":42}\n```\n",
      "An object: {\"a\":1} follows.\n",
  };
  for (const std::string& sample : samples) {
    CAPTURE(sample);
    bool hidden = true;
    CHECK(shown_whole(sample, hidden) == sample);
    CHECK_FALSE(hidden);
  }
}

TEST_CASE("D4 every split gives the same total as one piece") {
  const std::vector<std::string> samples = {
      "The answer is `int f() { return 0; }`.\n```cpp\nint main() { return 7; }\n```\nand {x}.\n",
      R"({"status":"done","summary":"ok"})",
      "Here is the result:\n" + std::string(R"({"reply":"Hi","tasks":[]})") + "\nDone.\n",
      "A short note.\n```\n" + std::string(R"({"summary":"ok"})") + "\n```\n",
      "```json\n{\"name\":\"value\"}\n```\n",
      "Plain text with no structure at all.",
  };
  for (const std::string& sample : samples) {
    bool hidden = false;
    check_same_for_all_splits(sample, hidden);
  }
}

TEST_CASE("D5 an undecided beginning is held and returned by finish; over 256 bytes is released") {
  SUBCASE("an unfinished key prefix is held") {
    PayloadFilter filter;
    CHECK(filter.feed("{ \"sta") == "");
    CHECK_FALSE(filter.hidden());
    CHECK(filter.finish() == "{ \"sta");
  }
  SUBCASE("an unfinished fence line is held") {
    PayloadFilter filter;
    CHECK(filter.feed("``") == "");
    CHECK(filter.feed("`c") == "");
    CHECK(filter.feed("pp\nhello\n") == "```cpp\nhello\n");
    CHECK_FALSE(filter.hidden());
  }
  SUBCASE("256 undecided bytes are held and 257 are released") {
    PayloadFilter held;
    const std::string at_limit = "{" + std::string(255, ' ');
    CHECK(held.feed(at_limit).empty());
    CHECK_FALSE(held.hidden());
    CHECK(held.finish() == at_limit);

    PayloadFilter released;
    const std::string over_limit = "{" + std::string(256, ' ');  // 257 bytes
    CHECK(released.feed(over_limit) == over_limit);
    CHECK_FALSE(released.hidden());
    CHECK(released.finish().empty());
  }
  SUBCASE("once hidden it stays hidden") {
    PayloadFilter filter;
    CHECK(filter.feed("Prose ") == "Prose ");
    CHECK(filter.feed(R"({"status":"done")") == "");
    CHECK(filter.hidden());
    CHECK(filter.feed("} trailing text") == "");
    CHECK(filter.finish().empty());
  }
}
