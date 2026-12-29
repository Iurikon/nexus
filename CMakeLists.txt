cmake_minimum_required(VERSION 3.30)
set(NEXUS_VERSION "0.0.0" CACHE STRING "MAJOR.MINOR.PATCH; 0.0.0 is a local build")
if(NOT NEXUS_VERSION MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$")
  message(FATAL_ERROR "NEXUS_VERSION must be MAJOR.MINOR.PATCH, not \"${NEXUS_VERSION}\"")
endif()
project(nexus VERSION ${NEXUS_VERSION} LANGUAGES C CXX)

# Static MSVC runtime (/MT /MTd) for every target, including FetchContent
# projects and tests, so nexus.exe runs without the VC++ Redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT MSVC AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug or Release" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(NOT WIN32)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
endif()

include(cmake/dependencies.cmake)

# Flags for our own code only.
add_library(nexus_flags INTERFACE)
if(MSVC)
  target_compile_options(nexus_flags INTERFACE /W4 /permissive- /utf-8 /MP4)
else()
  target_compile_options(nexus_flags INTERFACE -Wall -Wextra)
endif()

# --- nexus_core ---------------------------------------------------------------

file(GLOB_RECURSE core_sources CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/src/core/*.cpp" "${PROJECT_SOURCE_DIR}/src/core/*.h")
# A seam with two adapters is <name>_win32.cpp and <name>_posix.*.
if(WIN32)
  list(FILTER core_sources EXCLUDE REGEX "_posix\\.(cpp|h)$")
else()
  list(FILTER core_sources EXCLUDE REGEX "_win32\\.cpp$")
endif()
if(NOT core_sources MATCHES "\\.cpp")
  # A static library needs one source, also before src/core exists.
  set(core_placeholder "${CMAKE_BINARY_DIR}/core_placeholder.cpp")
  file(CONFIGURE OUTPUT "${core_placeholder}" CONTENT "namespace nexus {}\n")
  list(APPEND core_sources "${core_placeholder}")
endif()
add_library(nexus_core STATIC ${core_sources})
target_include_directories(nexus_core PUBLIC "${PROJECT_SOURCE_DIR}/src/core")
target_link_libraries(nexus_core PRIVATE nexus_flags nlohmann_json::nlohmann_json)
if(WIN32)
  target_link_libraries(nexus_core PRIVATE winhttp)
else()
  find_package(CURL REQUIRED)
  target_link_libraries(nexus_core PRIVATE CURL::libcurl PUBLIC Threads::Threads)
endif()

# --- nexus_ui: the part of the app that needs no window -------------------------

add_library(nexus_ui STATIC
  src/app/agent_windows.cpp
  src/app/agent_windows.h
  src/app/app_args.cpp
  src/app/app_args.h
  src/app/asset_lookup.cpp
  src/app/asset_lookup.h
  src/app/chat_view.cpp
  src/app/chat_view.h
  src/app/chrome.cpp
  src/app/theme_model.cpp
  src/app/theme_effects.cpp
  src/app/chrome.h
  src/app/editor_tab.cpp
  src/app/editor_tab.h
  src/app/floor_model.cpp
  src/app/floor_model.h
  src/app/folder_files.cpp
  src/app/folder_files.h
  src/app/markdown.cpp
  src/app/markdown.h
  src/app/office_model.cpp
  src/app/office_model.h
  src/app/palette.h
  src/app/prompt_notice.cpp
  src/app/prompt_notice.h
  src/app/retire.cpp
  src/app/retire.h
  src/app/screenshot_paste.cpp
  src/app/screenshot_paste.h
  src/app/source_control_model.cpp
  src/app/source_control_model.h
  src/app/version.cpp
  src/app/version.h
  src/app/workspace_model.cpp
  src/app/workspace_model.h
  src/app/workspace_tools.cpp
  src/app/workspace_tools.h
  src/app/sprite_manifest.cpp
  src/app/sprite_manifest.h)
# On this file only, so that a new version compiles only it.
set_source_files_properties(src/app/version.cpp PROPERTIES
  COMPILE_DEFINITIONS "NEXUS_VERSION=\"${NEXUS_VERSION}\"")
# The public application contract exposes the core terminal as app/terminal.h.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/include/app/terminal.h"
  CONTENT "#pragma once\n#include <nexus/terminal.h>\n")
target_include_directories(nexus_ui PUBLIC "${PROJECT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_BINARY_DIR}/include")
target_link_libraries(nexus_ui
  PUBLIC nexus_core
  PRIVATE nexus_flags nlohmann_json::nlohmann_json)

# --- nexus: the program -------------------------------------------------------

add_executable(nexus WIN32
  src/app/code_editor.cpp
  src/app/code_editor.h
  src/app/floor_view.cpp
  src/app/floor_view.h
  src/app/main.cpp
  src/app/markdown_view.cpp
  src/app/markdown_view.h
  src/app/native_key.h
  src/app/office.cpp
  src/app/office.h
  src/app/office_ids.h
  src/app/panels.cpp
  src/app/panels.h
  src/app/provider_marks_font.h
  src/app/row_heights.cpp
  src/app/row_heights.h
  src/app/setup_view.cpp
  src/app/setup_view.h
  src/app/source_control_view.cpp
  src/app/source_control_view.h
  src/app/sprite_store.cpp
  src/app/sprite_store.h
  src/app/theme.cpp
  src/app/theme.h
  src/app/terminal_view.cpp
  src/app/terminal_view.h
  src/app/windows.cpp
  src/app/windows.h
  src/app/win_shell.h)
target_link_libraries(nexus PRIVATE nexus_flags nexus_ui imgui raylib)
if(WIN32)
  target_sources(nexus PRIVATE
    src/app/native_key_win32.cpp
    src/app/nexus.manifest
    src/app/win_shell.cpp)
  target_link_options(nexus PRIVATE /ENTRY:mainCRTStartup)
  target_link_libraries(nexus PRIVATE dwmapi windowscodecs ole32)
else()
  target_sources(nexus PRIVATE src/app/win_shell_posix.cpp)
endif()
if(APPLE)
  set_target_properties(nexus PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in")
endif()

# --- tests ---------------------------------------------------------------------
# tests/test_<name>.cpp is a test, tests/fakes/<name>.cpp a program that tests run.
# After adding or removing one, configure before building (`cmake --preset msvc`).
# A build alone also notices, but MSBuild has read the solution by then, so the new
# program is only built by the build after that.

enable_testing()

file(GLOB fake_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/fakes/*.cpp")
file(GLOB test_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/test_*.cpp")
file(GLOB test_main CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/doctest_main.cpp")

set(fakes_dir "${CMAKE_BINARY_DIR}/fakes/$<CONFIG>")
set(fake_targets "")
foreach(source IN LISTS fake_sources)
  cmake_path(GET source STEM LAST_ONLY name)
  add_executable(${name} "${source}")
  target_link_libraries(${name} PRIVATE nexus_flags nlohmann_json::nlohmann_json)
  set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${fakes_dir}")
  list(APPEND fake_targets ${name})
endforeach()

if(test_sources AND NOT test_main)
  message(WARNING "tests/doctest_main.cpp is missing, so no test is built")
elseif(test_sources)
  add_library(doctest_main OBJECT "${test_main}")
  target_link_libraries(doctest_main PRIVATE nexus_flags doctest)

  foreach(source IN LISTS test_sources)
    cmake_path(GET source STEM LAST_ONLY name)
    add_executable(${name} "${source}")
    target_link_libraries(${name} PRIVATE
      nexus_flags doctest_main nexus_ui nexus_core nlohmann_json::nlohmann_json doctest)
    target_compile_definitions(${name} PRIVATE
      "NEXUS_FIXTURES=\"${PROJECT_SOURCE_DIR}/tests/fixtures\""
      "NEXUS_FAKES=\"${fakes_dir}\"")
    if(fake_targets)
      add_dependencies(${name} ${fake_targets})
    endif()
    if(name STREQUAL "test_provider_live")
      # Its cases wait for the pause of 10 s between two account reads. In three parts, which
      # together run every case, it stays far from the limit on a slow machine.
      add_test(NAME ${name}_1 COMMAND ${name} --last=5)
      add_test(NAME ${name}_2 COMMAND ${name} --first=6 --last=25)
      add_test(NAME ${name}_3 COMMAND ${name} --first=26)
      set_tests_properties(${name}_1 ${name}_2 ${name}_3 PROPERTIES TIMEOUT 60)
    else()
      add_test(NAME ${name} COMMAND ${name})
      set_tests_properties(${name} PROPERTIES TIMEOUT 60)
    endif()
  endforeach()
endif()

include(cmake/packaging.cmake)
