#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

struct ProcessSpec {
  std::filesystem::path exe;
  std::vector<std::string> args;           // without the program name
  std::filesystem::path cwd;
  std::map<std::string, std::string> env;  // the complete environment
  std::string stdin_text;                  // written, then the pipe is closed
  std::chrono::milliseconds idle_timeout{0};    // no output for this long; 0: none
  std::chrono::milliseconds total_timeout{0};   // 0: none
  std::function<bool()> waiting;                 // pauses limits while a permission prompt is open
  // Set: gets every stdout chunk exactly as read, on the calling thread, and
  // on_line is never called. Chunk limits mean nothing.
  std::function<void(std::string_view bytes)> on_bytes;
};

struct ProcessExit {
  enum class Reason { exited, start_failed, cancelled, idle_timeout, total_timeout };
  Reason reason = Reason::exited;
  int code = 0;
  std::string error;                       // start_failed: why
  std::string stderr_tail;                 // last 8 KiB
};

// Runs a child and returns when it and all its descendants are gone. on_line gets
// each stdout line on the calling thread, without its line ending.
ProcessExit run_process(const ProcessSpec&, std::stop_token,
                        const std::function<void(std::string_view line)>& on_line);

// A single-use duplex input queue. It must outlive the run that consumes it.
// close() drains queued writes before sending EOF.
class ProcessInput {
 public:
  ProcessInput();
  ~ProcessInput();
  bool write(std::string_view bytes);
  void close();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  static ProcessExit run(const ProcessSpec&, std::stop_token,
                         const std::function<void(std::string_view)>&, Impl*);
  friend ProcessExit run_process(const ProcessSpec&, std::stop_token,
                                 const std::function<void(std::string_view)>&);
  friend ProcessExit run_process(const ProcessSpec&, std::stop_token,
                                 const std::function<void(std::string_view)>&, ProcessInput&);
};

ProcessExit run_process(const ProcessSpec&, std::stop_token,
                        const std::function<void(std::string_view)>& on_line, ProcessInput&);

#ifdef _WIN32
std::wstring quote_arguments(const std::filesystem::path& exe,
                             const std::vector<std::string>& args);
#endif
}
