# Executor profile: The Nexus

A native desktop command centre: one prompt, delegated to subagents of several
providers (Claude, Codex, Gemini, DeepSeek), shown as a Protoss-flavoured open-plan
office. No Electron, no web view, no browser stack.

Design document: `docs/design/nexus.md`. Art document: `docs/design/art.md`.

## Areas

| Implementer | Folder | Owns |
|---|---|---|
| `agent-implementer` | `src/core/` | Providers, processes, orchestration, sessions, event model. No raylib or ImGui includes |
| `frontend-implementer` | `src/app/`, root `CMakeLists.txt`, `CMakePresets.json`, `cmake/` | Window, floor view, panels, theme |
| `blender-implementer` | `art/`, `assets/` | Blender generator scripts, `.blend` files, rendered sprites and manifest |

## Tools

- MSVC (Visual Studio 2026), C++20, x64.
- CMake: the one on PATH (4.0.1) does not know Visual Studio 2026. Use
  `C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe`
  with generator `Visual Studio 18 2026`.
- Pinned libraries (FetchContent): raylib 6.2, Dear ImGui v1.93.1-docking,
  rlImGui 5c17e70e98ae9f50ca94bdcad0e3b3536b46a203, nlohmann/json v3.12.0,
  doctest v2.5.3.

## Blender

- 5.3.1: `C:/Program Files (x86)/Steam/steamapps/common/Blender/blender.exe`.
  Always run `-b --factory-startup`. There is no Blender MCP.
- Engine: `BLENDER_EEVEE`. The first render in a process takes about 12 s, so
  render many frames per process.

## Tests

Written by the `test-writer` only: `tests/`. Tests never call a real provider
or use the network; they use fake executables and recorded streams.

## Commands

- Keep any single command to about a minute where possible. Split slow suites
  into independent parts and run those together, without overloading the
  machine. Never skip a check to save time.

## Order and commits

- Core and art may run in parallel; the app follows both contracts.
- Commits: only when the user says so. Stage reviewed rounds by file name.
