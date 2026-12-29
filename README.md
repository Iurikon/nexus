![The Nexus](docs/images/banner.png)

The Nexus is a native desktop app for running coding agents from Claude, Codex, Gemini and DeepSeek on your own project folders. You write one prompt, a lead agent breaks it into tasks, and the agents work, ask each other questions and review each other's changes in an isometric office view.

![The Nexus running a session with the task list, isometric office floor, agent messages and prompt bar](docs/images/office.png)

## Download

| System | Download | Notes |
| --- | --- | --- |
| Windows 10 or 11 (64-bit) | [nexus-windows-x64.zip](https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip) | Extract the zip and keep the `assets` folder beside `nexus.exe`. Use the zip rather than the standalone `nexus.exe` on the release page, which has no art files. |
| macOS 14+ (Apple silicon) | [nexus-macos-arm64.zip](https://github.com/Iurikon/nexus/releases/latest/download/nexus-macos-arm64.zip) | Extract and move `Nexus.app` to `/Applications`, or run it in place. |
| macOS 14+ (Intel) | [nexus-macos-x64.zip](https://github.com/Iurikon/nexus/releases/latest/download/nexus-macos-x64.zip) | Extract and move `Nexus.app` to `/Applications`, or run it in place. |
| Linux (Debian 13+, Fedora 44+, Arch, x86_64) | [Latest release](https://github.com/Iurikon/nexus/releases/latest) | Download the `.deb`, `.rpm` or `.pkg.tar.zst` package for your distribution. |

Windows and Linux need graphics drivers with OpenGL 3.3. Checksums for all packages are in `SHA256SUMS.txt` on the [latest release](https://github.com/Iurikon/nexus/releases/latest) page.

Because the builds are not signed with a paid certificate, your system will warn you on the first launch:

- On Windows, SmartScreen may show "Windows protected your PC". Click **More info**, then **Run anyway**.
- On macOS, Gatekeeper blocks the first launch. Try opening `Nexus.app` once, then open **System Settings > Privacy & Security** and click **Open Anyway**.

## First start

1. Open The Nexus. On the first launch, the setup screen checks which provider CLIs (Claude, Codex, Gemini, DeepSeek) and Git are installed and ready.
2. Follow the commands shown on that screen for at least one provider you already have an account for. One ready provider is enough to start, and you can add more later.
3. Click **Check again** (or switch back to the window), pick your lead provider and click **Start using The Nexus**.
4. Choose a project folder and write your first prompt.

For step-by-step install commands, sign-in checks and troubleshooting, see [docs/SETUP.md](docs/SETUP.md).

## What it does

- Splits one prompt into parallel tasks across Claude, Codex, Gemini and DeepSeek, with agents asking each other questions and reviewers sending blockers back for fixes.
- Opens up to four independent offices side by side in one window, each with its own workspace, chat, terminal, editor and source control, and supports multi-folder `.code-workspace` files.
- Includes a built-in code editor, an interactive terminal and a Source Control panel backed by Git for diffs, staging, commits, branches, tags and syncing.
- Tracks provider usage meters and round scores, and can move tasks to another ready provider if one hits a limit.
- Switches between three visual themes (Nexus, Nerazim and Tal'darim) at any time in Settings.
- Runs natively in C++20 with raylib and Dear ImGui, with no browser engine or Electron runtime.

![Three parallel offices running side by side on the floor](docs/images/offices.png)

| Nerazim | Tal'darim |
| --- | --- |
| ![The Nexus in the Nerazim theme](docs/images/theme-nerazim.png) | ![The Nexus in the Tal'darim theme](docs/images/theme-taldarim.png) |

## Good to know

The Nexus does not bundle models or accounts. It drives the external CLIs you install and uses your own subscriptions, API keys and quotas.

Agents in write tasks edit files directly inside the folder (or folders) you pick. Use Git or work on a copy if you want an easy way to inspect or undo changes.

Shell commands from Claude, Gemini and DeepSeek agents ask for your permission by default. You can change that in Settings with **Allow commands**.

API keys such as `DEEPSEEK_API_KEY` are read from environment variables and are never written to `config.json`. CLI logins stay inside each CLI, and The Nexus never saves passwords or keys.

## Build from source

You need CMake 3.30 or newer, a C++20 compiler, Git and internet access on the first configure so CMake can fetch raylib, Dear ImGui, rlImGui, nlohmann/json and doctest.

### Windows

Requires Visual Studio 2022 (or 2026) with the C++ desktop workload:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel --target nexus
```

With Visual Studio 2026, pass `-G "Visual Studio 18 2026"` using the CMake bundled with Visual Studio.

### macOS

Requires macOS 14+ and Xcode command-line tools (Apple clang 21 or newer):

```bash
cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0
cmake --build build --parallel 4 --target nexus
```

### Linux

Install the build dependencies for your distribution:

- Debian 13+:
  ```bash
  sudo apt-get install -y build-essential ca-certificates cmake git libcurl4-openssl-dev libgl-dev libx11-dev libxcursor-dev libxext-dev libxi-dev libxinerama-dev libxrandr-dev
  ```
- Fedora 44+:
  ```bash
  sudo dnf install -y cmake curl-devel gcc-c++ git make libX11-devel libXcursor-devel libXext-devel libXi-devel libXinerama-devel libXrandr-devel mesa-libGL-devel
  ```
- Arch Linux:
  ```bash
  sudo pacman -S --needed base-devel cmake curl git libglvnd libx11 libxcursor libxext libxi libxinerama libxrandr mesa ttf-dejavu
  ```

Then configure and build:

```bash
cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4 --target nexus
```

See [docs/RELEASING.md](docs/RELEASING.md) for how release builds and packages are produced, and [docs/design/](docs/design/) for the architecture and feature design documents.

## Licence

Nexus is released under the [MIT License](LICENSE). The libraries and fonts it contains are listed in [THIRD-PARTY-LICENSES.txt](THIRD-PARTY-LICENSES.txt).
