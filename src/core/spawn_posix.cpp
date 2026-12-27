#include "spawn_posix.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <spawn.h>
#else
#include <sys/syscall.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <system_error>

#include <nexus/config.h>

extern char** environ;

namespace nexus {
namespace {

enum class Step : int { session, folder, streams, terminal, files, program };
struct Failure {
  Step step;
  int code;
};

// Everything the child needs. It was made before the fork, because after it only calls that are
// safe in a signal handler are allowed: another thread may have held any lock.
struct Prepared {
  const char* exe;
  char* const* args;
  char* const* env;
  const char* cwd;
  int in, out, err;
  int status;                      // above 2, so nothing is put in its place
  bool terminal, detached;
#ifdef __APPLE__
  const posix_spawn_file_actions_t* files;
  const posix_spawnattr_t* how;
#endif
};

[[noreturn]] void give_up(int status, Step step) {
  const Failure failure{step, errno};
  // Smaller than PIPE_BUF, so it is written whole.
  [[maybe_unused]] const auto ignored = write(status, &failure, sizeof failure);
  _exit(127);
}

#ifndef __APPLE__
// All of them above 2. A limit says nothing about how high they are: it may have been lowered after
// they were opened. False: errno says why.
bool close_others_on_exec() {
#ifdef SYS_close_range
  constexpr unsigned kCloseOnExec = 4;   // CLOSE_RANGE_CLOEXEC, which old headers lack
  if (syscall(SYS_close_range, 3u, ~0u, kCloseOnExec) == 0) return true;
#endif
  // Old or forbidden: the list of the system. Not with readdir, which needs memory.
  const int list = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (list < 0) return false;
  constexpr long kLength = 16, kName = 19;   // where linux_dirent64 has them
  alignas(8) char entries[4096];
  for (;;) {
    const long size = syscall(SYS_getdents64, list, entries, sizeof entries);
    if (size < 0) return false;
    if (size == 0) return true;
    for (long at = 0; at < size;) {
      int fd = 0;
      const char* name = entries + at + kName;
      if (*name >= '0' && *name <= '9') {
        for (; *name >= '0' && *name <= '9'; ++name) fd = fd * 10 + (*name - '0');
        if (fd > 2 && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) return false;
      }
      at += *reinterpret_cast<const std::uint16_t*>(entries + at + kLength);
    }
  }
}
#endif

[[noreturn]] void run_child(const Prepared& prepared) {
  const int status = prepared.status;
  if (setsid() < 0) give_up(status, Step::session);
  if (prepared.detached) {
    const pid_t next = fork();
    if (next < 0) give_up(status, Step::session);
    if (next > 0) _exit(0);
  }
  // First above the three places they go to, so that none overwrites another one.
  const int in = fcntl(prepared.in, F_DUPFD_CLOEXEC, 3);
  const int out = fcntl(prepared.out, F_DUPFD_CLOEXEC, 3);
  const int err = fcntl(prepared.err, F_DUPFD_CLOEXEC, 3);
  if (in < 0 || out < 0 || err < 0 || dup2(in, 0) < 0 || dup2(out, 1) < 0 || dup2(err, 2) < 0)
    give_up(status, Step::streams);
  close(in);
  close(out);
  close(err);
  if (prepared.terminal && ioctl(0, TIOCSCTTY, 0) < 0) give_up(status, Step::terminal);
  if (prepared.cwd && chdir(prepared.cwd) < 0) give_up(status, Step::folder);
#ifndef __APPLE__
  if (!close_others_on_exec()) give_up(status, Step::files);
#endif

  struct sigaction usual {};
  usual.sa_handler = SIG_DFL;
  for (int number = 1; number < NSIG; ++number) sigaction(number, &usual, nullptr);
  sigset_t none;
  sigemptyset(&none);
  sigprocmask(SIG_SETMASK, &none, nullptr);

#ifdef __APPLE__
  // Like execve, but the system itself closes everything except 0, 1 and 2.
  errno = posix_spawn(nullptr, prepared.exe, prepared.files, prepared.how, prepared.args, prepared.env);
#else
  execve(prepared.exe, prepared.args, prepared.env);
#endif
  give_up(status, Step::program);
}

#ifdef __APPLE__
// Made before the fork, because it needs memory.
struct SpawnRules {
  posix_spawn_file_actions_t files{};
  posix_spawnattr_t how{};
  int error = 0;

  SpawnRules() {
    const auto check = [this](int result) { if (error == 0) error = result; };
    check(posix_spawn_file_actions_init(&files));
    check(posix_spawnattr_init(&how));
    if (error != 0) return;
    for (int fd = 0; fd < 3; ++fd) check(posix_spawn_file_actions_addinherit_np(&files, fd));
    check(posix_spawnattr_setflags(
        &how, static_cast<short>(POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT)));
  }
  ~SpawnRules() {
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&how);
  }
  SpawnRules(const SpawnRules&) = delete;
  SpawnRules& operator=(const SpawnRules&) = delete;
};
#endif

std::vector<char*> pointers(std::vector<std::string>& texts) {
  std::vector<char*> out;
  out.reserve(texts.size() + 1);
  for (std::string& text : texts) out.push_back(text.data());
  out.push_back(nullptr);
  return out;
}

// Writing to a child that has ended must be an error, not the end of Nexus.
void ignore_broken_pipes() {
  static std::once_flag once;
  std::call_once(once, [] {
    struct sigaction now {};
    if (sigaction(SIGPIPE, nullptr, &now) == 0 && now.sa_handler == SIG_DFL) {
      now.sa_handler = SIG_IGN;
      sigaction(SIGPIPE, &now, nullptr);
    }
  });
}

}  // namespace

void Fd::reset() {
  if (fd_ >= 0) close(fd_);
  fd_ = -1;
}

std::mutex& start_mutex() {
  static std::mutex mutex;
  return mutex;
}

bool close_on_exec(int fd) { return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0; }

bool do_not_block(int fd) {
  const int flags = fcntl(fd, F_GETFL);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool make_pipe(Fd& read, Fd& write) {
  const std::lock_guard lock(start_mutex());
  int ends[2];
  if (pipe(ends) != 0) return false;
  read = Fd(ends[0]);
  write = Fd(ends[1]);
  return close_on_exec(ends[0]) && close_on_exec(ends[1]);
}

Wake::Wake() {
  if (!make_pipe(read_, write_) || !do_not_block(read_.get()) || !do_not_block(write_.get()))
    read_.reset();
}

void Wake::wake() const {
  // A full pipe has already woken the reader.
  const char byte = 0;
  while (write(write_.get(), &byte, 1) < 0 && errno == EINTR) {}
}

void Wake::clear() const {
  char bytes[256];
  for (;;) {
    const auto count = read(read_.get(), bytes, sizeof bytes);
    if (count <= 0 && !(count < 0 && errno == EINTR)) return;
  }
}

pid_t start_process(const ChildStart& start, std::string& error) {
  ignore_broken_pipes();
  for (const std::string& arg : start.args) {
    if (arg.find('\0') != arg.npos) {
      error = "An argument contains a zero character";
      return -1;
    }
  }
  const std::string shown = path_to_utf8(start.exe);
  const auto failed = [&](const std::string& reason) {
    error = "Cannot start " + shown + ": " + reason;
    return -1;
  };

  // Absolute, as the child changes its folder. There is no search in PATH.
  std::error_code code;
  const std::string exe = std::filesystem::absolute(start.exe, code).native();
  if (code || start.exe.empty()) return failed(system_error_text(ENOENT));
  if (exe.find('\0') != exe.npos || start.cwd.native().find('\0') != std::string::npos)
    return failed(system_error_text(EINVAL));
  std::vector<std::string> args{exe};
  args.insert(args.end(), start.args.begin(), start.args.end());
  std::vector<std::string> env = start.env;
  const auto arg_pointers = pointers(args);
  const auto env_pointers = pointers(env);

  Fd status_read, status_write;
  if (!make_pipe(status_read, status_write)) return failed(system_error_text(errno));
  if (status_write.get() < 3) {
    // Here and not in the child, which could not tell that it failed.
    Fd higher(fcntl(status_write.get(), F_DUPFD_CLOEXEC, 3));
    if (!higher) return failed(system_error_text(errno));
    status_write = std::move(higher);
  }
#ifdef __APPLE__
  const SpawnRules rules;
  if (rules.error != 0) return failed(system_error_text(rules.error));
#endif
  const Prepared prepared{exe.c_str(), arg_pointers.data(), env_pointers.data(),
                          start.cwd.empty() ? nullptr : start.cwd.c_str(),
                          start.in, start.out, start.err, status_write.get(),
                          start.terminal, start.detached,
#ifdef __APPLE__
                          &rules.files, &rules.how,
#endif
  };
  pid_t pid = -1;
  int fork_error = 0;
  {
    const std::lock_guard lock(start_mutex());
    // No handler of Nexus may run in the child.
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);
    pid = fork();
    if (pid == 0) run_child(prepared);
    fork_error = errno;
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
  }
  if (pid < 0) return failed(system_error_text(fork_error));
  status_write.reset();

  Failure failure{};
  ssize_t count = 0;
  do count = read(status_read.get(), &failure, sizeof failure);
  while (count < 0 && errno == EINTR);
  const bool started = count == 0;
  if (!started || start.detached) {
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
  }
  if (started) return pid;
  if (count != sizeof failure) return failed(system_error_text(EIO));
  const std::string reason = system_error_text(failure.code);
  if (failure.step == Step::folder)
    return failed("cannot use the folder " + path_to_utf8(start.cwd) + ": " + reason);
  if (failure.step == Step::files) return failed("cannot close the files of Nexus: " + reason);
  return failed(reason);
}

std::vector<std::string> own_environment() {
  std::vector<std::string> out;
  for (char** entry = environ; entry && *entry; ++entry) out.emplace_back(*entry);
  return out;
}

std::string system_error_text(int code) { return std::generic_category().message(code); }

void wait_for(std::span<pollfd> fds, std::chrono::milliseconds time) {
  for (pollfd& one : fds) one.revents = 0;
#ifdef __APPLE__
  // poll of macOS does not work with every terminal.
  if (std::ranges::all_of(fds, [](const pollfd& one) { return one.fd < FD_SETSIZE; })) {
    fd_set in, out;
    FD_ZERO(&in);
    FD_ZERO(&out);
    int highest = -1;
    for (const pollfd& one : fds) {
      if (one.fd < 0) continue;
      if (one.events & POLLIN) FD_SET(one.fd, &in);
      if (one.events & POLLOUT) FD_SET(one.fd, &out);
      highest = std::max(highest, one.fd);
    }
    timeval left{};
    left.tv_sec = static_cast<decltype(left.tv_sec)>(time.count() / 1000);
    left.tv_usec = static_cast<decltype(left.tv_usec)>(time.count() % 1000 * 1000);
    if (select(highest + 1, &in, &out, nullptr, time.count() < 0 ? nullptr : &left) <= 0) return;
    for (pollfd& one : fds) {
      if (one.fd < 0) continue;
      if ((one.events & POLLIN) && FD_ISSET(one.fd, &in)) one.revents |= POLLIN;
      if ((one.events & POLLOUT) && FD_ISSET(one.fd, &out)) one.revents |= POLLOUT;
    }
    return;
  }
#endif
  // Interrupted: nothing is ready, and every caller waits in a loop.
  if (poll(fds.data(), static_cast<nfds_t>(fds.size()),
           static_cast<int>(std::clamp<long long>(time.count(), -1, 60'000))) < 0) {
    for (pollfd& one : fds) one.revents = 0;
  }
}

bool write_all(int fd, std::string_view bytes) {
  while (!bytes.empty()) {
    const auto count = write(fd, bytes.data(), bytes.size());
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    bytes.remove_prefix(static_cast<std::size_t>(count));
  }
  return true;
}

}  // namespace nexus
