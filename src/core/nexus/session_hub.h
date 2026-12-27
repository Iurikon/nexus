#pragma once
#include <memory>

namespace nexus {

// What the sessions of one process share: settings, providers, account usage, saved runs,
// and which folders and chats are in use. It has nothing to call. One thread, the one of
// its sessions.
class SessionHub {
 public:
  SessionHub();
  ~SessionHub();                           // no child of it is alive when it returns
  SessionHub(const SessionHub&) = delete;
  SessionHub& operator=(const SessionHub&) = delete;
 private:
  friend class Session;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace nexus
