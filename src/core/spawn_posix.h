// Starts programs without a shell. For the _posix files only.
#pragma once
#include <poll.h>
#include <sys/types.h>

#include <chrono>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nexus {

class Fd {
 public:
  Fd() = default;
  explicit Fd(int fd) : fd_(fd) {}
  Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Fd& operator=(Fd&& other) noexcept {
    if (this != &other) {
      reset();
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  ~Fd() { reset(); }
  void reset();
  int get() const { return fd_; }
  int release() { return std::exchange(fd_, -1); }
  explicit operator bool() const { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

// Held while descriptors are made and while a child is forked. macOS cannot make a pipe that is
// closed on exec from the start, so another child could keep it open.
std::mutex& start_mutex();

bool close_on_exec(int fd);
bool do_not_block(int fd);
bool make_pipe(Fd& read, Fd& write);   // locks start_mutex; both ends are closed on exec

// Wakes a thread that waits for descriptors. `wake` may be called from any thread.
class Wake {
 public:
  Wake();
  explicit operator bool() const { return read_ && write_; }
  void wake() const;
  void clear() const;
  int fd() const { return read_.get(); }

 private:
  Fd read_, write_;
};

struct ChildStart {
  std::filesystem::path exe;
  std::vector<std::string> args;      // without the program name
  std::filesystem::path cwd;          // empty: the one of Nexus
  std::vector<std::string> env;       // NAME=value
  int in = -1, out = -1, err = -1;    // become 0, 1 and 2; the child gets no others
  bool terminal = false;              // `in` becomes its controlling terminal
  bool detached = false;              // not a child of Nexus, so nobody has to wait for it
};

// The child leads a session of its own. Returns once the program runs. -1: `error` says why.
pid_t start_process(const ChildStart& start, std::string& error);

std::vector<std::string> own_environment();
std::string system_error_text(int code);

// Waits until one of them is ready or the time is over. Negative time: no limit.
void wait_for(std::span<pollfd> fds, std::chrono::milliseconds time);

// All bytes, or false.
bool write_all(int fd, std::string_view bytes);

}  // namespace nexus
