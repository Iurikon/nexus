#include <app/app_args.h>

#include <charconv>
#include <optional>
#include <string_view>

namespace nexus::app {
namespace {

std::optional<int> number(std::string_view text, int low, int high) {
  int value = 0;
  const char* const end = text.data() + text.size();
  const auto [stop, error] = std::from_chars(text.data(), end, value);
  if (error != std::errc{} || stop != end || value < low || value > high) return std::nullopt;
  return value;
}

// Takes the value of one option. False: the value is not valid.
bool set_value(AppArgs& args, std::string_view option, const std::string& value) {
  if (option == "--screenshot") {
    args.screenshot = value;
    return !value.empty();
  }
  if (option == "--select") {
    args.select = value;
    return !value.empty();
  }
  if (option == "--frames") {
    const auto frames = number(value, 1, 100000);
    if (frames) args.frames = *frames;
    return frames.has_value();
  }
  const std::size_t x = value.find('x');
  if (x == std::string::npos) return false;
  const std::string_view text = value;
  const auto width = number(text.substr(0, x), 640, 7680);
  const auto height = number(text.substr(x + 1), 360, 4320);
  if (!width || !height) return false;
  args.width = *width;
  args.height = *height;
  return true;
}

}  // namespace

AppArgs parse_args(const std::vector<std::string>& args) {
  AppArgs result;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& option = args[i];
    if (option == "--demo") {
      result.demo = true;
      continue;
    }
    if (option != "--screenshot" && option != "--frames" && option != "--size" &&
        option != "--select") {
      result.error = "Unknown option: " + option;
      return result;
    }
    if (i + 1 == args.size() || args[i + 1].starts_with("--")) {
      result.error = "Missing value for " + option;
      return result;
    }
    const std::string& value = args[++i];
    if (!set_value(result, option, value)) {
      result.error = "Invalid value for " + option + ": " + value;
      return result;
    }
  }
  return result;
}

}  // namespace nexus::app
