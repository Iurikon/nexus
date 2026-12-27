#pragma once
#include <chrono>
#include <future>
#include <thread>
#include <utility>

namespace nexus::app {

// Like the native folder picker, these jobs own their inputs and can outlive
// the window if Windows is still waiting for a drive to respond.
template<class Work>
auto check_on_worker(Work work) {
  std::packaged_task task(std::move(work));
  auto result = task.get_future();
  std::thread(std::move(task)).detach();
  return result;
}

template<class Result>
bool check_ready(const std::future<Result>& result) {
  return result.valid() && result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

}  // namespace nexus::app
