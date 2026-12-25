#include <nexus/payload_filter.h>

#include <nlohmann/json.hpp>
#include <utility>
#include <vector>

#include "text_util.h"
#include "turn_schema.h"

namespace nexus {
namespace {

enum class Probe { pending, ordinary, payload };

Probe probe_object(std::string_view text) {
  constexpr std::string_view space = " \t\r\n";
  const auto trim_left = [&](std::string_view value) {
    return value.substr(std::min(value.size(), value.find_first_not_of(space)));
  };
  if (text.empty()) return Probe::pending;
  if (text.front() != '{') return Probe::ordinary;
  text = trim_left(text.substr(1));
  if (text.empty()) return Probe::pending;
  if (text.front() != '"') return Probe::ordinary;
  text.remove_prefix(1);

  static const auto keys = [] {
    std::vector<std::string> result;
    for (const auto purpose : {TurnPurpose::plan, TurnPurpose::work}) {
      const auto parsed = nlohmann::json::parse(turn_schema(purpose, true));
      for (auto property = parsed.at("properties").begin(); property != parsed.at("properties").end();
           ++property) result.push_back(property.key() + '"');
    }
    return result;
  }();
  for (const auto& key : keys) {
    if (key.starts_with(text)) return Probe::pending;
    if (!text.starts_with(key)) continue;
    const auto rest = trim_left(text.substr(key.size()));
    if (rest.empty()) return Probe::pending;
    return rest.front() == ':' ? Probe::payload : Probe::ordinary;
  }
  return Probe::ordinary;
}

bool horizontal(char c) { return c == ' ' || c == '\t' || c == '\r'; }

}  // namespace

std::string PayloadFilter::feed(std::string_view delta) {
  std::string visible;
  const auto release = [&] {
    visible += held_;
    held_.clear();
  };
  for (char c : delta) {
    if (hidden_) break;
    bool again = true;
    while (again) {
      again = false;
      switch (mode_) {
        case Mode::text:
          if (!escaped_ && c == '{') {
            held_ = c;
            mode_ = Mode::object;
          } else if (!escaped_ && (c == '`' || (c == '~' && line_prefix_ && indent_ <= 3))) {
            marker_ = c;
            width_ = 1;
            closing_fence_ = line_prefix_ && indent_ <= 3;
            held_ = c;
            mode_ = Mode::ticks;
          } else {
            visible += c;
          }
          escaped_ = c == '\\' && !escaped_;
          if (c == '\n') {
            line_prefix_ = true;
            indent_ = 0;
          } else if (line_prefix_ && c == ' ') ++indent_;
          else line_prefix_ = false;
          break;
        case Mode::ticks:
          if (c == marker_) {
            ++width_;
            if (held_.empty()) visible += c;
            else held_ += c;
            if (held_.size() > 256) release();
          } else if (held_.empty()) {
            // The marker run exceeded the probe limit. Its full width still
            // matters when deciding where the inline code or fence ends.
            mode_ = closing_fence_ ? Mode::fence : Mode::inline_code;
            line_prefix_ = false;
            closing_fence_ = false;
            closing_width_ = 0;
            again = true;
          } else if (closing_fence_ && width_ >= 3) {
            mode_ = Mode::fence_header;
            again = true;
          } else {
            release();
            mode_ = marker_ == '`' ? Mode::inline_code : Mode::text;
            closing_width_ = 0;
            again = true;
          }
          break;
        case Mode::inline_code:
          if (c == marker_) {
            ++closing_width_;
            visible += c;
          } else {
            if (closing_width_ == width_) {
              mode_ = Mode::text;
              again = true;
            } else {
              visible += c;
            }
            closing_width_ = 0;
          }
          break;
        case Mode::fence_header:
          held_ += c;
          if (c == '\n') {
            const auto language = trim(std::string_view(held_).substr(width_));
            line_prefix_ = true;
            closing_fence_ = false;
            closing_width_ = 0;
            indent_ = 0;
            if (held_.size() <= 256 &&
                (language.empty() || equal_ignoring_case(language, "json"))) {
              content_ = held_.size();
              mode_ = Mode::fence_probe;
            } else {
              release();
              mode_ = Mode::fence;
            }
          } else if (held_.size() > 256) {
            release();
            mode_ = Mode::fence;
            line_prefix_ = false;
            closing_fence_ = false;
            closing_width_ = 0;
          }
          break;
        case Mode::object:
        case Mode::fence_probe: {
          const bool fenced = mode_ == Mode::fence_probe;
          held_ += c;
          auto value = std::string_view(held_);
          if (fenced) {
            value.remove_prefix(content_);
            value.remove_prefix(std::min(value.size(), value.find_first_not_of(" \t\r\n")));
          }
          const auto probe = held_.size() > 256 ? Probe::ordinary : probe_object(value);
          if (probe == Probe::payload) {
            held_.clear();
            hidden_ = true;
          } else if (probe == Probe::ordinary) {
            held_.pop_back();
            const auto prefix = std::string_view(held_).substr(fenced ? content_ : 0);
            const auto newline = prefix.rfind('\n');
            const auto line = prefix.substr(newline + 1);
            line_prefix_ = (fenced || newline != prefix.npos) &&
                           line.find_first_not_of(' ') == line.npos;
            indent_ = line_prefix_ ? static_cast<unsigned>(line.size()) : 0;
            release();
            mode_ = fenced ? Mode::fence : Mode::text;
            again = true;
          }
          break;
        }
        case Mode::fence:
          visible += c;
          if (c == '\n') {
            if (closing_fence_ && closing_width_ >= width_) mode_ = Mode::text;
            closing_fence_ = false;
            closing_width_ = 0;
            line_prefix_ = true;
            indent_ = 0;
          } else if (line_prefix_ && c == marker_) {
            closing_fence_ = true;
            ++closing_width_;
          } else if (!(line_prefix_ && c == ' ' && closing_width_ == 0 && ++indent_ <= 3)) {
            line_prefix_ = false;
            if (!horizontal(c) || closing_width_ < width_) closing_fence_ = false;
          }
          break;
      }
    }
  }
  return visible;
}

std::string PayloadFilter::finish() {
  return std::exchange(held_, {});
}

}  // namespace nexus
