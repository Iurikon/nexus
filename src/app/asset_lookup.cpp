#include <app/asset_lookup.h>

#include <initializer_list>
#include <system_error>

namespace nexus::app {
namespace {

namespace fs = std::filesystem;

bool is_folder(const fs::path& path) {
  std::error_code ignored;
  return fs::is_directory(path, ignored);
}

fs::path first_file(std::initializer_list<const char*> folders, std::initializer_list<const char*> names) {
  for (const char* folder : folders) {
    for (const char* name : names) {
      std::error_code ignored;
      if (fs::is_regular_file(fs::path(folder) / name, ignored)) return fs::path(folder) / name;
    }
  }
  return {};
}

}  // namespace

fs::path find_assets(const fs::path& program_folder) {
#if defined(__APPLE__)
  if (const auto installed = program_folder.parent_path() / "Resources" / "assets"; is_folder(installed))
    return installed;
#elif !defined(_WIN32)
  if (const auto installed = program_folder.parent_path() / "share" / "nexus" / "assets"; is_folder(installed))
    return installed;
#endif
  fs::path folder = program_folder;
  for (int level = 0; level <= 5; ++level) {
    if (is_folder(folder / "assets")) return folder / "assets";
    folder = folder.parent_path();
  }
  return {};
}

fs::path system_font(FontRole role) {
#if defined(_WIN32)
  switch (role) {
    case FontRole::text: return first_file({"C:/Windows/Fonts"}, {"segoeui.ttf"});
    case FontRole::strong: return first_file({"C:/Windows/Fonts"}, {"seguisb.ttf"});
    case FontRole::mono: return first_file({"C:/Windows/Fonts"}, {"consola.ttf"});
    case FontRole::letters: return first_file({"C:/Windows/Fonts"}, {"segoeuib.ttf"});
  }
#elif defined(__APPLE__)
  switch (role) {
    case FontRole::text: return first_file({"/System/Library/Fonts/Supplemental"}, {"Arial.ttf"});
    case FontRole::mono: return first_file({"/System/Library/Fonts"}, {"Menlo.ttc"});
    case FontRole::strong:
    case FontRole::letters: return first_file({"/System/Library/Fonts/Supplemental"}, {"Arial Bold.ttf"});
  }
#else
  const auto dejavu = [](const char* name) {
    return first_file({"/usr/share/fonts/truetype/dejavu", "/usr/share/fonts/dejavu-sans-fonts",
                       "/usr/share/fonts/dejavu-sans-mono-fonts", "/usr/share/fonts/TTF"}, {name});
  };
  switch (role) {
    case FontRole::text: return dejavu("DejaVuSans.ttf");
    case FontRole::mono: return dejavu("DejaVuSansMono.ttf");
    case FontRole::strong:
    case FontRole::letters: return dejavu("DejaVuSans-Bold.ttf");
  }
#endif
  return {};
}

}  // namespace nexus::app
