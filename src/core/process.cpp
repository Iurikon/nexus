#include <nexus/process.h>

#include <utility>

#include "process_output.h"
#include "text_util.h"

namespace nexus {
namespace {

constexpr std::size_t kMaxLine = 16 * 1024 * 1024;
constexpr std::size_t kStderrTail = 8 * 1024;

}  // namespace

void LineSplitter::add(std::string_view bytes) {
  while (!bytes.empty()) {
    const std::size_t end = bytes.find('\n');
    append(bytes.substr(0, end));
    if (end == std::string_view::npos) return;
    finish();
    bytes.remove_prefix(end + 1);
  }
}

void LineSplitter::finish() {
  std::string line = std::exchange(line_, {});
  if (std::exchange(dropping_, false)) return;
  if (line.ends_with('\r')) line.pop_back();
  if (line.empty() || line.size() > kMaxLine) return;
  if (on_line_) on_line_(with_valid_utf8(std::move(line)));
}

void LineSplitter::append(std::string_view part) {
  // One more byte than allowed, as it can be the \r of the ending.
  if (!dropping_ && line_.size() + part.size() <= kMaxLine + 1) {
    line_ += part;
    return;
  }
  dropping_ = true;
  std::string().swap(line_);
}

void StderrTail::add(std::string_view bytes) {
  text_ += bytes;
  if (text_.size() > kStderrTail) {
    text_.erase(0, text_.size() - kStderrTail);
    cut_ = true;
  }
}

std::string StderrTail::finish() && {
  std::size_t begin = 0;
  while (cut_ && begin < 3 && begin < text_.size() &&
         (static_cast<unsigned char>(text_[begin]) & 0xC0) == 0x80) {
    ++begin;
  }
  return with_valid_utf8(text_.substr(begin));
}

ProcessExit run_process(const ProcessSpec& spec, std::stop_token stop,
                        const std::function<void(std::string_view)>& on_line) {
  return ProcessInput::run(spec, stop, on_line, nullptr);
}

ProcessExit run_process(const ProcessSpec& spec, std::stop_token stop,
                        const std::function<void(std::string_view)>& on_line, ProcessInput& input) {
  return ProcessInput::run(spec, stop, on_line, input.impl_.get());
}

}  // namespace nexus
