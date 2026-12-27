// Windowless deferred destruction, docs/design/parallel-offices.md §5.2 and §5.7.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include <app/retire.h>

using nexus::app::Retirer;
using namespace std::chrono_literals;

namespace {
using Clock = std::chrono::steady_clock;

struct SlowDestructor {
  explicit SlowDestructor(std::atomic<int>& ended) : ended(ended) {}
  ~SlowDestructor() {
    std::this_thread::sleep_for(300ms);
    ++ended;
  }
  std::atomic<int>& ended;
};
}  // namespace

TEST_CASE("T1 retiring one slow destructor returns within 100 ms") {
  std::atomic<int> ended{0};
  Retirer retirer;
  auto item = std::make_shared<SlowDestructor>(ended);
  const auto start = Clock::now();
  retirer.retire(std::move(item));
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
  CHECK(elapsed.count() < 100);
  CHECK(retirer.pending() == 1);
}

TEST_CASE("T2 Retirer joins two slow destructors that run concurrently") {
  std::atomic<int> ended{0};
  const auto start = Clock::now();
  {
    Retirer retirer;
    retirer.retire(std::make_shared<SlowDestructor>(ended));
    retirer.retire(std::make_shared<SlowDestructor>(ended));
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
  CHECK(ended.load() == 2);
  CHECK(elapsed.count() < 550);
}

TEST_CASE("T3 retiring a null pointer adds no pending work") {
  Retirer retirer;
  retirer.retire(nullptr);
  CHECK(retirer.pending() == 0);
}
