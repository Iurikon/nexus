#include <app/retire.h>

#include <algorithm>
#include <atomic>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::app {

struct Retirer::Impl {
  struct Entry {
    std::shared_ptr<std::atomic<bool>> done;
    std::jthread thread;
  };
  std::atomic<std::size_t> pending{0};
  std::vector<Entry> entries;
};

Retirer::Retirer() : impl_(std::make_unique<Impl>()) {}

Retirer::~Retirer() = default;

void Retirer::retire(std::shared_ptr<void> last_reference) {
  if (!last_reference) return;

  std::erase_if(impl_->entries, [](const Impl::Entry& entry) {
    return entry.done->load(std::memory_order_acquire);
  });

  auto done = std::make_shared<std::atomic<bool>>(false);
  impl_->pending.fetch_add(1, std::memory_order_relaxed);
  try {
    std::jthread worker(
        [ref = std::move(last_reference), pending = &impl_->pending, done]() mutable {
          ref.reset();
          pending->fetch_sub(1, std::memory_order_release);
          done->store(true, std::memory_order_release);
        });
    impl_->entries.push_back({std::move(done), std::move(worker)});
  } catch (const std::system_error&) {
    last_reference.reset();
    impl_->pending.fetch_sub(1, std::memory_order_release);
  }
}

std::size_t Retirer::pending() const { return impl_->pending.load(std::memory_order_acquire); }

}  // namespace nexus::app
