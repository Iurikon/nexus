// A child and everything it starts. For the _posix files only.
#pragma once
#include <sys/types.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace nexus {

inline constexpr std::chrono::milliseconds kLookTime{250};

// Killing the group of a child is not enough: agents start tools in sessions of their own. So this
// remembers every process whose parent, group or session belongs to the tree. One that leaves its
// session and loses its parent between two looks is not found.
class ProcessTree {
 public:
  // `child` comes from start_process and must not be waited for by others.
  explicit ProcessTree(pid_t child);
  ~ProcessTree();   // ends it
  ProcessTree(const ProcessTree&) = delete;
  ProcessTree& operator=(const ProcessTree&) = delete;

  int exit_fd() const;     // readable once the child has exited
  bool exited() const;
  void look();             // call it every kLookTime

  // Kills all of them and waits until they are gone, at most kKillTime. `meanwhile` is called
  // again and again. The exit code of the child, or 128 + the signal that ended it.
  int end(const std::function<void()>& meanwhile = {});

 private:
  struct Process {
    pid_t id, parent, group, session;
    std::uint64_t started;    // tells a process from a later one with the same number
    bool ended;               // only waits to be collected
  };
  struct Watch;

  static std::vector<Process> all_processes();
  static std::optional<std::uint64_t> start_time(pid_t);
  std::vector<Process> find_members();

  pid_t child_;
  std::map<pid_t, std::uint64_t> members_;
  std::set<pid_t> groups_, sessions_;
  std::shared_ptr<Watch> watch_;
  std::optional<int> code_;
};

}  // namespace nexus
