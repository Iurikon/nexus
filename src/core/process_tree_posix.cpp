#include "process_tree_posix.h"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#else
#include <dirent.h>
#include <fcntl.h>
#endif

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include "process_output.h"
#include "spawn_posix.h"

namespace nexus {

// A thread that waits for the child without collecting it, so that its number stays taken until the
// whole tree is gone.
struct ProcessTree::Watch {
  std::mutex mutex;
  bool ended = false, abandoned = false;
  Fd read, write;
  std::thread thread;

  static int collect(pid_t child) {
    int status = 0;
    pid_t result = 0;
    do result = waitpid(child, &status, 0);
    while (result < 0 && errno == EINTR);
    if (result != child) return 1;
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
  }

  static void run(const std::shared_ptr<Watch>& watch, pid_t child) {
    siginfo_t info{};
    while (waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
    const std::lock_guard lock(watch->mutex);
    watch->ended = true;
    watch->write.reset();
    if (watch->abandoned) collect(child);
  }
};

ProcessTree::ProcessTree(pid_t child) : child_(child) {
  try {
    watch_ = std::make_shared<Watch>();
    if (!make_pipe(watch_->read, watch_->write))
      throw std::system_error(errno, std::generic_category());
    watch_->thread = std::thread([watch = watch_, child] { Watch::run(watch, child); });
  } catch (...) {
    kill(-child, SIGKILL);
    Watch::collect(child);
    throw;
  }
  if (const auto started = start_time(child)) members_.emplace(child, *started);
  groups_.insert(child);
  sessions_.insert(child);
  look();
}

ProcessTree::~ProcessTree() { end(); }

int ProcessTree::exit_fd() const { return watch_->read.get(); }

bool ProcessTree::exited() const {
  const std::lock_guard lock(watch_->mutex);
  return watch_->ended;
}

void ProcessTree::look() { find_members(); }

std::vector<ProcessTree::Process> ProcessTree::find_members() {
  const auto all = all_processes();
  // Nothing of an ended process counts any more: its numbers may belong to others soon.
  std::set<pid_t> groups, sessions;
  std::map<pid_t, std::uint64_t> alive;
  for (const Process& process : all) {
    if (groups_.contains(process.group)) groups.insert(process.group);
    if (sessions_.contains(process.session)) sessions.insert(process.session);
    if (const auto known = members_.find(process.id);
        known != members_.end() && known->second == process.started)
      alive.insert(*known);
  }
  groups_ = std::move(groups);
  sessions_ = std::move(sessions);
  members_ = std::move(alive);

  const pid_t self = getpid(), own_group = getpgrp(), own_session = getsid(0);
  std::vector<Process> found;
  std::vector<bool> taken(all.size());
  for (bool more = true; more;) {
    more = false;
    for (std::size_t i = 0; i < all.size(); ++i) {
      const Process& process = all[i];
      if (taken[i] || process.id <= 1 || process.id == self) continue;
      if (!members_.contains(process.id) && !members_.contains(process.parent) &&
          !groups_.contains(process.group) && !sessions_.contains(process.session)) continue;
      taken[i] = true;
      more = true;
      members_[process.id] = process.started;
      if (process.group > 1 && process.group != own_group) groups_.insert(process.group);
      if (process.session > 1 && process.session != own_session) sessions_.insert(process.session);
      found.push_back(process);
    }
  }
  return found;
}

int ProcessTree::end(const std::function<void()>& meanwhile) {
  if (code_) return *code_;
  const auto limit = std::chrono::steady_clock::now() + kKillTime;
  // A list is not made in one moment. Only two empty ones prove that nothing is left.
  for (int empty = 0;;) {
    bool left = false;
    for (const Process& process : find_members()) {
      if (process.ended) continue;
      left = true;
      if (start_time(process.id) == process.started) kill(process.id, SIGKILL);
    }
    if (meanwhile) meanwhile();
    empty = left ? 0 : empty + 1;
    if ((empty >= 2 && exited()) || std::chrono::steady_clock::now() >= limit) break;
    if (left || empty >= 2) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  bool ended = false;
  {
    const std::lock_guard lock(watch_->mutex);
    ended = watch_->ended;
    watch_->abandoned = !ended;
  }
  if (ended) {
    watch_->thread.join();
    code_ = Watch::collect(child_);
  } else {
    watch_->thread.detach();   // collects the child when it ends after all
    code_ = 128 + SIGKILL;
  }
  return *code_;
}

#ifdef __APPLE__

namespace {

std::vector<kinfo_proc> process_table(int what, int which) {
  int name[] = {CTL_KERN, KERN_PROC, what, which};
  for (int attempt = 0; attempt < 8; ++attempt) {
    std::size_t bytes = 0;
    if (sysctl(name, 4, nullptr, &bytes, nullptr, 0) != 0) return {};
    std::vector<kinfo_proc> table(bytes / sizeof(kinfo_proc) + 32);   // room for new ones
    bytes = table.size() * sizeof(kinfo_proc);
    if (sysctl(name, 4, table.data(), &bytes, nullptr, 0) == 0) {
      table.resize(bytes / sizeof(kinfo_proc));
      return table;
    }
    if (errno != ENOMEM) return {};
  }
  return {};
}

std::uint64_t started_at(const kinfo_proc& process) {
  const timeval& time = process.kp_proc.p_starttime;
  return static_cast<std::uint64_t>(time.tv_sec) * 1'000'000 + static_cast<std::uint64_t>(time.tv_usec);
}

}  // namespace

std::vector<ProcessTree::Process> ProcessTree::all_processes() {
  std::vector<Process> out;
  for (const kinfo_proc& process : process_table(KERN_PROC_ALL, 0)) {
    const pid_t id = process.kp_proc.p_pid;
    if (id <= 0) continue;
    out.push_back({id, process.kp_eproc.e_ppid, process.kp_eproc.e_pgid, getsid(id),
                   started_at(process), process.kp_proc.p_stat == SZOMB});
  }
  return out;
}

std::optional<std::uint64_t> ProcessTree::start_time(pid_t id) {
  const auto table = process_table(KERN_PROC_PID, id);
  if (table.empty()) return std::nullopt;
  return started_at(table.front());
}

#else

namespace {

struct Stat {
  char state = 0;
  long long parent = 0, group = 0, session = 0;
  std::uint64_t started = 0;
};

std::optional<Stat> read_stat(pid_t id) {
  const std::string path = "/proc/" + std::to_string(id) + "/stat";
  const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (!file) return std::nullopt;
  char bytes[2048];
  ssize_t count = 0;
  do count = read(file.get(), bytes, sizeof bytes);
  while (count < 0 && errno == EINTR);
  if (count <= 0) return std::nullopt;
  std::string_view text(bytes, static_cast<std::size_t>(count));
  // The name before the last bracket can have any characters.
  const std::size_t name_end = text.rfind(')');
  if (name_end == text.npos || text.size() < name_end + 3) return std::nullopt;
  text.remove_prefix(name_end + 2);

  Stat stat;
  for (int field = 3; field <= 22 && !text.empty(); ++field) {
    const std::string_view value = text.substr(0, text.find(' '));
    text.remove_prefix(std::min(text.size(), value.size() + 1));
    const auto parse = [&](auto& to) { std::from_chars(value.data(), value.data() + value.size(), to); };
    if (field == 3 && !value.empty()) stat.state = value[0];
    if (field == 4) parse(stat.parent);
    if (field == 5) parse(stat.group);
    if (field == 6) parse(stat.session);
    if (field == 22) {
      parse(stat.started);
      return stat;
    }
  }
  return std::nullopt;
}

}  // namespace

std::vector<ProcessTree::Process> ProcessTree::all_processes() {
  std::vector<Process> out;
  const std::unique_ptr<DIR, int (*)(DIR*)> folder(opendir("/proc"), closedir);
  if (!folder) return out;
  while (const dirent* entry = readdir(folder.get())) {
    const std::string_view name(entry->d_name);
    pid_t id = 0;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), id);
    if (error != std::errc{} || end != name.data() + name.size()) continue;
    if (const auto stat = read_stat(id))
      out.push_back({id, static_cast<pid_t>(stat->parent), static_cast<pid_t>(stat->group),
                     static_cast<pid_t>(stat->session), stat->started,
                     stat->state == 'Z' || stat->state == 'X'});
  }
  return out;
}

std::optional<std::uint64_t> ProcessTree::start_time(pid_t id) {
  const auto stat = read_stat(id);
  if (!stat) return std::nullopt;
  return stat->started;
}

#endif

}  // namespace nexus
