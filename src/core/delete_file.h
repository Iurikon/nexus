// Deletes an untracked file that git named, without following a link.
#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace nexus {

struct DeleteResult {
  bool changed = false;   // not the file that git named, or a link leads to it
  std::string error = {}; // of the system; empty if deleted
};

// `name`: relative to the root, with `/`, exactly as git gives it.
DeleteResult delete_file(const std::filesystem::path& root, std::string_view name);

}  // namespace nexus
