#pragma once
#include <filesystem>
#include <memory>

namespace nexus {

// Others can read the file, but not write, replace or delete it. `locked` is where it really is:
// `path` may lead through a link, which can lead to another file at any time.
// Elsewhere than on Windows only programs that ask for the lock respect it. Null: not possible.
std::shared_ptr<void> lock_file_for_reading(const std::filesystem::path& path,
                                            std::filesystem::path& locked);

}  // namespace nexus
