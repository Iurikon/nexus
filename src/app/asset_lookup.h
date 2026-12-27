#pragma once
#include <filesystem>

namespace nexus::app {

// Of an installed program, else the nearest assets folder upwards. Empty: none.
std::filesystem::path find_assets(const std::filesystem::path& program_folder);

enum class FontRole { text, strong, mono, letters };
// A font of the system. Empty: none of the known ones is there.
std::filesystem::path system_font(FontRole);

}
