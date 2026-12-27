#pragma once
#include <cstddef>
#include <memory>

namespace nexus::app {

// Ends things whose destructor may wait for child processes, away from the UI thread.
class Retirer {
 public:
  Retirer();
  ~Retirer();                              // waits until all of them have ended
  Retirer(const Retirer&) = delete;
  Retirer& operator=(const Retirer&) = delete;
  void retire(std::shared_ptr<void> last_reference);   // returns at once; null: nothing
  std::size_t pending() const;             // not ended yet
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app
