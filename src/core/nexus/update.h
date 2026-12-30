#pragma once
#include <array>
#include <functional>
#include <future>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include <nexus/cli_runner.h>

namespace nexus {

using Version = std::array<int, 3>;
std::optional<Version> parse_version(std::string_view);
std::string version_text(const Version&);
std::string release_page(const Version&);

enum class UpdateState { idle, checking, current, available, local_build, failed };
struct UpdateStatus {
  UpdateState state = UpdateState::idle;
  std::string latest;
  std::string url;
  std::string error;
};

UpdateStatus read_update(std::string_view local_version, const HttpReply&);
using UpdateFetch = std::function<HttpReply(std::stop_token)>;
HttpReply fetch_latest_release(std::stop_token);

// One owner. Only poll publishes the worker's result.
class UpdateCheck {
 public:
  explicit UpdateCheck(std::string local_version, UpdateFetch = fetch_latest_release);
  ~UpdateCheck();
  void start();
  void poll();
  const UpdateStatus& status() const;

 private:
  std::string local_version_;
  UpdateFetch fetch_;
  UpdateStatus status_;
  std::future<UpdateStatus> result_;
  std::jthread worker_;  // stops and joins before the objects it uses are destroyed
};

}  // namespace nexus
