# Pinned third-party code. Sources and archives live in <repo>/.deps, which all
# build trees share; everything that is built goes into the tree itself.

include(FetchContent)

set(FETCHCONTENT_BASE_DIR "${PROJECT_SOURCE_DIR}/.deps" CACHE PATH "Sources of the libraries")

# Archive times, so that a second build tree does not make the first one stale.
set(keep_times DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

# nexus_declare(<name> <url> <sha256> [more FetchContent_Declare arguments])
function(nexus_declare name url sha256)
  FetchContent_Declare(${name}
    URL "${url}"
    URL_HASH "SHA256=${sha256}"
    BINARY_DIR "${CMAKE_BINARY_DIR}/_deps/${name}-build"
    SYSTEM
    EXCLUDE_FROM_ALL   # nothing of a library goes into our packages
    ${ARGN})
endfunction()

nexus_declare(raylib
  "https://github.com/raysan5/raylib/archive/refs/tags/6.2.tar.gz"
  df7a13129b1bec9e73a6962efff170beba310ee6eab8f94cd000b7316b4db5ee
  ${keep_times})
nexus_declare(imgui
  "https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1-docking.tar.gz"
  055a0b9023905e7ad9c0852706a7b19ca4cc8a34e56f4b25732edb9d8efda961
  SOURCE_SUBDIR none ${keep_times})
nexus_declare(rlimgui
  "https://github.com/raylib-extras/rlImGui/archive/5c17e70e98ae9f50ca94bdcad0e3b3536b46a203.tar.gz"
  008e1f8012549c561ae00fce52a5b2c81e3d52604f270cd8ade9ee6d299a166d
  SOURCE_SUBDIR none ${keep_times})
nexus_declare(json
  "https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz"
  42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
  ${keep_times})
nexus_declare(doctest
  "https://raw.githubusercontent.com/doctest/doctest/v2.5.3/doctest/doctest.h"
  cfd518a3ef90f67e1f3ba514df23fb3627437de1a2feeba78cf5062a40021421
  DOWNLOAD_NO_EXTRACT TRUE
  SOURCE_SUBDIR none)

set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(raylib imgui rlimgui json doctest)

add_library(imgui STATIC
  "${imgui_SOURCE_DIR}/imgui.cpp"
  "${imgui_SOURCE_DIR}/imgui_demo.cpp"
  "${imgui_SOURCE_DIR}/imgui_draw.cpp"
  "${imgui_SOURCE_DIR}/imgui_tables.cpp"
  "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
  "${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp"
  "${rlimgui_SOURCE_DIR}/rlImGui.cpp")
target_include_directories(imgui SYSTEM PUBLIC
  "${imgui_SOURCE_DIR}"
  "${imgui_SOURCE_DIR}/misc/cpp"
  "${rlimgui_SOURCE_DIR}")
if(MSVC)
  target_compile_options(imgui PRIVATE /MP4 /utf-8)
endif()
target_compile_definitions(imgui PUBLIC IMGUI_USE_WCHAR32)
target_link_libraries(imgui PUBLIC raylib)

# Found as <doctest/doctest.h> and as <doctest.h>.
set(doctest_include "${CMAKE_BINARY_DIR}/_deps/doctest-include")
file(MAKE_DIRECTORY "${doctest_include}/doctest")
file(COPY_FILE "${doctest_SOURCE_DIR}/doctest.h" "${doctest_include}/doctest/doctest.h"
     ONLY_IF_DIFFERENT)
add_library(doctest INTERFACE)
target_include_directories(doctest SYSTEM INTERFACE
  "${doctest_include}" "${doctest_include}/doctest")
