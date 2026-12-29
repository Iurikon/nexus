# Releases, ports, tags, provider refresh and scores

One design for six parts. Facts were checked on 2026-12-27. Words: a **module** has an
**interface** and hides its implementation; a **seam** is where one implementation can be swapped
for another; an **adapter** is one implementation behind a seam.

| Part | What | Implementer | Tests |
|---|---|---|---|
| A | Why CI fails, and what must be committed | t2 corrects the tests | t2 |
| B | Tag-only release pipeline for five platforms | t4 | t2, `tests/release/` |
| C | Port to macOS and Linux | t6 | t7 |
| D | Tags in Source Control | t3 | t2 |
| E | Refresh button of the Providers panel | t3 | t2 |
| F | Scores, next lead, fallback order | t3 | t2 |

`release-pipeline.md` keeps the details of the Windows package. Where the two differ, this file
wins. Section 7 has file ownership and order; section 8 the open points.

**The most important limit:** this computer cannot build the Linux or macOS version. Docker has no
running engine and WSL has no distribution. Until the user starts Docker or runs the workflow by
hand on GitHub, everything in part C, and the packages of part B other than Windows, is unproven.

---

## 1. Part A: why CI fails

### 1.1 Cause (reproduced)

The step **"Run CTest suites (Release)"** fails. The build itself works.

| Run | Commit | Result |
|---|---|---|
| 51875488591 | 3e352b7 "Source control and terminal fixes" | first failure; it added these tests |
| 51880755227 | 901a9d7 (HEAD) | `91% tests passed, 3 tests failed out of 33`, `Process completed with exit code 1.` |

Failing in both: `test_git`, `test_git_service_io`, `test_git_service_mutations`. The same
assertions fail on this computer with the current build. **The tests expect the wrong thing; the
product code is right.** Earlier failures (short and long paths in `test_chats`, a CR in the
readme) were already fixed by 1518e1f and 09e46a8.

| # | First error in the log | Why the test is wrong | Correction |
|---|---|---|---|
| 1 | `test_git.cpp(49): FATAL ERROR: REQUIRE( ok ) is NOT correct!` | `header()` ends in NUL and `with_nul()` adds another, which makes an empty record; the parser rejects that rightly | `header()` returns its text without the NUL |
| 2 | `test_git.cpp(623): CHECK( 3 == 2 )` | the diff has a file line, a hunk line and an added line | expect 3 lines, and `lines[2].text == "one"` |
| 3 | `test_git.cpp(1042): CHECK( error.detail == detail )` | `detail` always holds git's own text; the helper expects it empty by default | pass the expected text, or do not check it in rows that are not about it |
| 4 | `test_git_service_io.cpp(393): CHECK( line1 line2 == line1 )` | git's `%s` joins the lines of the first paragraph | expect `line1 line2` |
| 5 | `test_git_service_mutations.cpp(308): CHECK( 7 == 6 )` | on Windows git marks the `.git` file of a worktree hidden, so the test's overwrite fails unnoticed and the worktree stays valid | delete the file first, write it again, and assert the write |

Because of `REQUIRE` in row 1, later subcases of the same test cases have not run yet. They may
show more; judge each against `docs/design/source-control.md`, not against the code's output.

### 1.2 What must be committed

- HEAD is complete in itself: it configures and builds on GitHub. No missing file causes the failure.
- **Committing the present working tree does not make CI green**: the three test files are
  unchanged in it. The corrections above are needed.
- When the working tree is committed, these untracked files must go with it, because
  `CMakeLists.txt`, the sources, the tests or `--themes assets/themes` name them:
  - `src/app/`: `folder_files`, `office`, `office_model`, `retire`, `theme_effects`, `theme_model`,
    `workspace_model` (each `.cpp` and `.h`), `office_ids.h`, `worker.h`
  - `src/core/`: `replace_file.cpp`, `replace_file.h`, `workspace.cpp`, `nexus/session_hub.h`,
    `nexus/workspace.h`
  - `assets/themes/`, `art/themes/`
  - `tests/`: `multi_root_fixture.h`, `art/`, `test_folder_files.cpp`, `test_office_model.cpp`,
    `test_retire.cpp`, `test_session_hub.cpp`, `test_theme_assets.cpp`, `test_theme_effects.cpp`,
    `test_theme_model.cpp`, `test_workspace.cpp`, `test_workspace_model.cpp`, the three
    `nexus-*-smoke.md`
  - `docs/design/`: `multi-root-workspaces.md`, `parallel-offices.md`, `themes.md`, and this file
  - every new file of parts B to F
- Not to be committed: `scripts/__pycache__/`, `tests/release/__pycache__/`. t4 adds
  `__pycache__/` to `.gitignore`.

Not a cause: the Node 20 warning of the old actions, and the skipped `publish` job, which was
skipped because `build` failed.

**Done checks**

| ID | Kind | Check |
|---|---|---|
| A1 | automated | `test_git`, `test_git_service_io`, `test_git_service_mutations` exit 0 on Windows |
| A2 | inspect | the correction changes only tests; no file in `src/` changes for it |
| A3 | inspect | in a fresh clone of the commit, configure and build succeed |

---

## 2. Part B: release pipeline (t4)

### 2.1 Decisions

- A release is made only by pushing a tag `MAJOR.MINOR.PATCH`, without `v`. The first is `0.0.1`.
- `workflow_dispatch` builds, tests and packages, and never publishes, also when started on a tag.
- No `push` on branches, no `pull_request`, no rolling `latest`.
- One GitHub Release, made after every platform has succeeded, with one `SHA256SUMS.txt`.
- The existing release and tag named `latest` are not touched by the workflow. The user deletes
  them by hand once; `docs/RELEASING.md` says how.

Verified facts behind the choices:

| Thing | Fact |
|---|---|
| Actions | newest: checkout v7.0.1, setup-python v7.1.0, upload-artifact v7.0.2, download-artifact v8.0.2; all use Node 24 |
| `windows-2022` | still offered; Visual Studio 2022, CMake 3.31.6 |
| macOS | `macos-26` is Apple silicon, `macos-26-intel` is Intel and still hosted. Xcode 26.6, clang 21, CMake 4.4 or newer |
| Why not `macos-15` | its default clang 17 predates LLVM 20, where libc++ stopped hiding `std::jthread` and `std::stop_token` behind `-fexperimental-library` |
| `debian:13` | CMake 3.31.6. Debian 12 has 3.25.1, too old |
| `fedora:44` | CMake 4.3.0; supported until 2027-06-02 |
| `archlinux:base-devel` | CMake 4.5.2 |

The container versions come from the package databases, not from running the containers.

### 2.2 Version

In `CMakeLists.txt`, replacing the `project` line:

```cmake
set(NEXUS_VERSION "0.0.0" CACHE STRING "MAJOR.MINOR.PATCH; 0.0.0 is a local build")
if(NOT NEXUS_VERSION MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$")
  message(FATAL_ERROR "NEXUS_VERSION must be MAJOR.MINOR.PATCH, not \"${NEXUS_VERSION}\"")
endif()
project(nexus VERSION ${NEXUS_VERSION} LANGUAGES C CXX)
```

New `src/app/version.h` and `version.cpp`, part of `nexus_ui`. Only `version.cpp` gets the
definition `NEXUS_VERSION="<version>"`, so that a new version recompiles one file.

```cpp
namespace nexus::app { const char* app_version(); }   // "0.0.1"; "0.0.0" for a local build
```

- `AppArgs` gets `bool version = false;`, set by `--version`. `main` then prints `nexus 0.0.1` and a
  newline to stdout and returns 0, before it opens a window or reads settings.
- The end of the Settings panel shows `Version 0.0.1`, or `Development build` for `0.0.0` (t3).

### 2.3 Jobs

| Job | Runs on | Needs | Artifact | File in it |
|---|---|---|---|---|
| `version` | `ubuntu-24.04` | | | |
| `windows` | `windows-2022` | `version` | `nexus-windows` | `nexus.exe`, `nexus-windows-x64.zip` |
| `macos` (matrix) | `macos-26`, `macos-26-intel` | `version` | `nexus-macos-arm64`, `nexus-macos-x64` | `nexus-macos-arm64.zip`, `nexus-macos-x64.zip` |
| `debian` | `ubuntu-24.04`, container `debian:13` | `version` | `nexus-debian` | `nexus_<v>-1_amd64.deb` |
| `fedora` | `ubuntu-24.04`, container `fedora:44` | `version` | `nexus-fedora` | `nexus-<v>-1.fc44.x86_64.rpm` |
| `arch` | `ubuntu-24.04`, container `archlinux:base-devel` | `version` | `nexus-arch` | `nexus-<v>-1-x86_64.pkg.tar.zst` |
| `publish` | `ubuntu-24.04` | all six above | | all seven packages and `SHA256SUMS.txt` |

`<v>` is the version. Every release has exactly these eight assets. The Windows and macOS names
have no version, so `/releases/latest/download/<name>` stays a fixed address.

Reference workflow. Formatting may differ; triggers, names, conditions, permissions and commands
may not.

```yaml
name: Release

on:
  push:
    tags: ['[0-9]+.[0-9]+.[0-9]+']
  workflow_dispatch:

permissions:
  contents: read

concurrency:
  group: nexus-release-${{ github.ref }}
  cancel-in-progress: false

defaults:
  run:
    shell: bash

jobs:
  version:
    runs-on: ubuntu-24.04
    outputs:
      version: ${{ steps.version.outputs.version }}
    steps:
      - uses: actions/checkout@v7
        with:
          persist-credentials: false
      - name: Run offline release tests
        run: python3 -m unittest discover -s tests/release -v
      - name: Choose the version
        id: version
        run: |
          set -euo pipefail
          version=0.0.0
          if [[ "$GITHUB_EVENT_NAME" == push ]]; then
            version="$GITHUB_REF_NAME"
            python3 scripts/package_release.py check-version "$version"
          fi
          echo "version=$version" >> "$GITHUB_OUTPUT"

  windows:
    needs: version
    runs-on: windows-2022
    env:
      VERSION: ${{ needs.version.outputs.version }}
    steps:
      - uses: actions/checkout@v7
        with:
          persist-credentials: false
      - uses: actions/setup-python@v7
        with:
          python-version: '3.x'
      - name: Configure
        run: cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DNEXUS_VERSION="$VERSION"
      - name: Build
        run: cmake --build build --config Release --parallel
      - name: Verify static MSVC runtime
        shell: pwsh
        run: |
          # unchanged, see release-pipeline.md section 4
      - name: Test
        run: ctest --test-dir build -C Release --output-on-failure --no-tests=error
      - name: Package
        run: python scripts/package_release.py windows --exe build/Release/nexus.exe --assets assets/floor --themes assets/themes --readme packaging/README.txt --license LICENSE --notices THIRD-PARTY-LICENSES.txt --out dist
      - uses: actions/upload-artifact@v7
        with:
          name: nexus-windows
          path: dist/
          if-no-files-found: error

  macos:
    needs: version
    strategy:
      fail-fast: false
      matrix:
        include:
          - {arch: arm64, runner: macos-26}
          - {arch: x64, runner: macos-26-intel}
    runs-on: ${{ matrix.runner }}
    env:
      VERSION: ${{ needs.version.outputs.version }}
      ARCH: ${{ matrix.arch }}
    steps:
      - uses: actions/checkout@v7
        with:
          persist-credentials: false
      - name: Configure
        run: cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DNEXUS_VERSION="$VERSION"
      - name: Build
        run: cmake --build build --parallel 4
      - name: Test
        run: ctest --test-dir build --output-on-failure --no-tests=error
      - name: Make the bundle
        run: |
          set -euo pipefail
          cmake --install build --prefix stage
          codesign --force --deep --sign - stage/Nexus.app
          codesign --verify --deep --strict stage/Nexus.app
          test "$(stage/Nexus.app/Contents/MacOS/nexus --version)" = "nexus $VERSION"
      - name: Package
        run: python3 scripts/package_release.py macos --app stage/Nexus.app --arch "$ARCH" --readme packaging/README-macos.txt --license LICENSE --notices THIRD-PARTY-LICENSES.txt --out dist
      - uses: actions/upload-artifact@v7
        with:
          name: nexus-macos-${{ matrix.arch }}
          path: dist/
          if-no-files-found: error

  debian:
    needs: version
    runs-on: ubuntu-24.04
    container: debian:13
    env:
      VERSION: ${{ needs.version.outputs.version }}
    steps:
      - name: Install build tools
        run: |
          apt-get update
          DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends build-essential ca-certificates cmake dpkg-dev file git python3 libcurl4-openssl-dev libgl-dev libx11-dev libxcursor-dev libxext-dev libxi-dev libxinerama-dev libxrandr-dev
      - uses: actions/checkout@v7
        with:
          persist-credentials: false
      - name: Configure
        run: cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DNEXUS_VERSION="$VERSION"
      - name: Build
        run: cmake --build build --parallel 4
      - name: Test
        run: ctest --test-dir build --output-on-failure --no-tests=error
      - name: Package
        run: |
          set -euo pipefail
          cpack --config build/CPackConfig.cmake -G DEB -B dist
          rm -rf dist/_CPack_Packages
          apt-get install -y ./dist/nexus_"$VERSION"-1_amd64.deb
          test "$(nexus --version)" = "nexus $VERSION"
      - uses: actions/upload-artifact@v7
        with:
          name: nexus-debian
          path: dist/*.deb
          if-no-files-found: error
```

`fedora` and `arch` are the same as `debian` except for these steps:

```yaml
  # fedora: container fedora:44, artifact nexus-fedora, path dist/*.rpm
      - name: Install build tools
        run: dnf install -y cmake curl-devel findutils gcc-c++ git make python3 rpm-build tar xz libX11-devel libXcursor-devel libXext-devel libXi-devel libXinerama-devel libXrandr-devel mesa-libGL-devel
      - name: Package
        run: |
          set -euo pipefail
          cpack --config build/CPackConfig.cmake -G RPM -B dist
          rm -rf dist/_CPack_Packages
          dnf install -y ./dist/nexus-"$VERSION"-1.fc44.x86_64.rpm
          test "$(nexus --version)" = "nexus $VERSION"

  # arch: container archlinux:base-devel, artifact nexus-arch, path dist/*.pkg.tar.zst
      - name: Install build tools
        run: pacman -Syu --noconfirm --needed cmake curl git libglvnd libx11 libxcursor libxext libxi libxinerama libxrandr mesa python ttf-dejavu
      - name: Package
        run: |
          set -euo pipefail
          DESTDIR="$PWD/stage" cmake --install build
          useradd -m builder
          mkdir -p dist
          cp packaging/arch/PKGBUILD dist/
          chown -R builder dist
          (cd dist && runuser -u builder -- env NEXUS_VERSION="$VERSION" NEXUS_STAGE="$OLDPWD/stage" makepkg --nodeps)
          pacman -U --noconfirm dist/nexus-"$VERSION"-1-x86_64.pkg.tar.zst
          test "$(nexus --version)" = "nexus $VERSION"
```

```yaml
  publish:
    needs: [version, windows, macos, debian, fedora, arch]
    if: ${{ github.event_name == 'push' && github.ref_type == 'tag' }}
    runs-on: ubuntu-24.04
    permissions:
      contents: write
    concurrency:
      group: nexus-publish
      cancel-in-progress: false
    env:
      GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
      GH_REPO: ${{ github.repository }}
      VERSION: ${{ needs.version.outputs.version }}
    steps:
      - uses: actions/checkout@v7
        with:
          persist-credentials: false
      - uses: actions/download-artifact@v8
        with:
          pattern: nexus-*
          path: packages
          merge-multiple: true
      - name: Collect the assets
        run: python3 scripts/package_release.py collect --in packages --version "$VERSION" --out dist
      - name: Publish the release
        run: |
          set -euo pipefail
          if gh release view "$VERSION" >/dev/null 2>&1; then
            gh release upload "$VERSION" dist/* --clobber
          else
            gh release create "$VERSION" dist/* --verify-tag --latest \
              --title "Nexus $VERSION" --notes "Nexus $VERSION, built from $GITHUB_SHA."
          fi
```

Rules:

- The `if` of `publish` has no `always()`, so one failed or skipped platform stops the release.
- Only `publish` has `contents: write`; the only secret is `GITHUB_TOKEN`.
- A version reaches a shell only through `env`, never through `${{ }}` inside `run`.
- git is installed before checkout in the containers, or checkout downloads no repository.
- The containers run as root. Tests must not rely on "permission denied" (section 3.6).

### 2.4 `scripts/package_release.py`

Python standard library only, no subprocess, no network, no environment. The old flat command
line goes away. `python scripts/package_release.py <command> ...`:

| Command | Flags, all required | Writes into `--out` |
|---|---|---|
| `check-version <text>` | | nothing |
| `windows` | `--exe --assets --themes --readme --license --notices --out` | `nexus.exe`, `nexus-windows-x64.zip` |
| `macos` | `--app --arch {arm64,x64} --readme --license --notices --out` | `nexus-macos-<arch>.zip` |
| `collect` | `--in --version --out` | the seven packages, `SHA256SUMS.txt` |

```python
def check_version(text: str) -> str                        # returns it, or raises PackageError
def package_windows(exe, assets_dir, themes_dir, readme, license_file, notices, out_dir) -> None
def package_macos(app, arch, readme, license_file, notices, out_dir) -> None
def collect(in_dir, version, out_dir) -> None
def expected_assets(version: str) -> list[str]             # the seven names of 2.3, sorted
def main(argv: list[str] | None = None) -> int             # 0; 1 with "error: ..."; argparse 2
```

- `windows` keeps the validation, texts, zip layout and determinism of `release-pipeline.md`
  section 5. Only the checksum file is gone.
- `macos`: the zip has `LICENSE.txt`, `README.txt`, `THIRD-PARTY-LICENSES.txt` and `Nexus.app/...`, sorted by name, dates 1980-01-01,
  `create_system = 3`. Mode is `0o100755` for files in `Contents/MacOS/`, else `0o100644`.
- `collect` looks at the files directly in `--in`.
- `SHA256SUMS.txt`: one line `<64 lowercase hex>  <name>\n` per package, sorted by name, LF.

| Case | stderr, exit 1 |
|---|---|
| version `v0.0.1`, `0.0.0`, `01.0.0`, `1.2`, `1.2.3-rc1`, empty | `error: not a release version: <text>` |
| `--app` missing or without `Contents/MacOS/nexus` | `error: app bundle not found: <path>` |
| a symlink in the bundle | `error: app bundle contains a link: <path>` |
| a package is missing | `error: missing package: <name>` (the first by name) |
| another file or folder is there | `error: unexpected package: <name>` |
| a package has 0 bytes | `error: package is empty: <name>` |

Nothing is written or cleaned before all validation has passed. `collect` accepts `0.0.0` as
version, so that it can be tried on a manual build.

### 2.5 Install layout and packages

New `cmake/packaging.cmake`, included at the end of `CMakeLists.txt` by one line. It holds all
`install()` and `CPACK_` settings.

| Content | Linux (`/usr`) | macOS (`Nexus.app/Contents`) |
|---|---|---|
| program | `bin/nexus` | `MacOS/nexus` |
| `assets/floor`, `assets/themes` | `share/nexus/assets/{floor,themes}` | `Resources/assets/{floor,themes}` |
| readme | `share/doc/nexus/README.txt` | (in the zip) |
| licence | `share/licenses/nexus/LICENSE`, `share/doc/nexus/copyright` | (in the zip) |
| third-party licences | `share/licenses/nexus/THIRD-PARTY-LICENSES.txt` | (in the zip) |
| start menu | `share/applications/nexus.desktop`, `share/icons/hicolor/256x256/apps/nexus.png` | `Info.plist` |

- Package name `nexus`, release `1`, x86-64. Maintainer text: `The Nexus project`, no email of a
  person. CPack requires a contact: use the repository address.
- `nexus.desktop`: `Type=Application`, `Name=The Nexus`, `Exec=nexus`, `Icon=nexus`,
  `Terminal=false`, `Categories=Development;`.
- `Info.plist`: identifier `io.github.iurikon.nexus`, `CFBundleShortVersionString` and
  `CFBundleVersion` = version, `LSMinimumSystemVersion` 14.0, `NSHighResolutionCapable` true.
- Libraries that are linked are found by `dpkg-shlibdeps` and `rpmbuild`. GLFW loads others at run
  time, and the fonts are read from the system, so these must be listed by hand:

| | Required | Recommended |
|---|---|---|
| deb | `libgl1, libxcursor1, libxext6, libxi6, libxinerama1, libxrandr2, fonts-dejavu-core, fonts-dejavu-mono` | `git, zenity \| kdialog, xclip, wl-clipboard, xdg-utils` |
| rpm | `libglvnd-glx, libXcursor, libXext, libXi, libXinerama, libXrandr, dejavu-sans-fonts, dejavu-sans-mono-fonts` | `git, zenity, xclip, wl-clipboard, xdg-utils` |
| arch | `curl gcc-libs glibc libglvnd libx11 libxcursor libxext libxi libxinerama libxrandr ttf-dejavu` | `optdepends`: the same as rpm |

- `packaging/arch/PKGBUILD` only packs the staged install: `pkgver=$NEXUS_VERSION`, `pkgrel=1`,
  `options=(!strip !debug)`, `package() { cp -a "$NEXUS_STAGE/." "$pkgdir/"; }`.
- The macOS bundle is signed ad hoc, not notarized. macOS blocks the first start;
  `README-macos.txt` explains System Settings > Privacy & Security > Open Anyway.
- New texts: `packaging/README-macos.txt`, `packaging/README-linux.txt`: requirements, where the
  data folder is, provider CLIs, `DEEPSEEK_API_KEY`. `docs/RELEASING.md` is rewritten: tag
  procedure, manual run, assets, deleting the old `latest`, macOS warning.

### 2.6 Done checks

Automated, in `tests/release/`, offline:

| ID | Input | Expected |
|---|---|---|
| B1 | the workflow text | `on` has only `push` with `tags: ['[0-9]+.[0-9]+.[0-9]+']` and `workflow_dispatch`; the file has none of `branches:`, `pull_request`, `release delete`, `--cleanup-tag`, `cmake --preset` |
| B2 | the workflow | job names are exactly the seven of 2.3; `publish` needs the other six; its `if` is as in 2.3 |
| B3 | the workflow | `contents: write` occurs once, in `publish`; `secrets.` is only `secrets.GITHUB_TOKEN` |
| B4 | the workflow | containers `debian:13`, `fedora:44`, `archlinux:base-devel`; runners as in 2.3; no `${{ needs.version` or `${{ github.ref_name` within a `run` text |
| B5 | `check-version 0.0.1`; each bad text of 2.4 | exit 0; exit 1 with the exact text |
| B6 | the seven files of version `0.0.1`, contents `b"x"` | exit 0; `--out` has them and `SHA256SUMS.txt` with 7 lines sorted by name, first name `nexus-0.0.1-1-x86_64.pkg.tar.zst` |
| B7 | B6 without the rpm; with an extra `notes.txt`; with an empty deb | the three errors of 2.4; an existing file in `--out` is still there |
| B8 | `macos` with a bundle that has `Contents/MacOS/nexus` and `Contents/Resources/assets/floor/manifest.json` | exact names; modes 755 and 644; two runs give the same bytes |
| B9 | `windows` | cases P1, P3 to P14 of `release-pipeline.md`, with the new command line and no checksum file |
| B10 | `CMakeLists.txt` | the version block of 2.2 is there, before `project` |
| B11 | `parse_args({"--version"})` | `version == true`, `error == ""` |
| B12 | `nexus --version` of a local build | stdout `nexus 0.0.0`, exit 0 |

Inspect, on GitHub, by the user:

| ID | Check |
|---|---|
| B13 | a manual run on `master`: six jobs green, `publish` skipped, no release or tag changed |
| B14 | push of `0.0.1`: one release `Nexus 0.0.1` with the eight assets; `sha256sum -c SHA256SUMS.txt` passes |
| B15 | the packages start on a real Debian 13, Fedora 44, Arch, macOS desktop and show the floor |

---

## 3. Part C: macOS and Linux (t6)

### 3.1 Rule for platform code

- A seam with two adapters is two files: `<name>_win32.cpp` and `<name>_posix.cpp`. CMake leaves
  out `_posix.cpp` on Windows and `_win32.cpp` elsewhere. Only these files include system headers.
- A difference of one or two lines may be `#ifdef _WIN32` / `__APPLE__` in place.
- Windows code moves unchanged. Its texts, limits and behaviour stay as they are.

### 3.2 Seams

| Seam | Interface | Windows adapter | macOS and Linux adapter |
|---|---|---|---|
| Small system facts | `src/core/platform.h` (new) | `platform_win32.cpp` | `platform_posix.cpp` |
| Child processes | `nexus/process.h`, unchanged | `process_win32.cpp` (today's code) | `process_posix.cpp`, `process_tree_posix.{h,cpp}` |
| Pseudo terminal | class `Terminal` in `nexus/terminal.h` | `terminal_win32.cpp` | `terminal_posix.cpp` |
| Atomic replace | `replace_file.h`, unchanged | `replace_file_win32.cpp` | `replace_file_posix.cpp` |
| Editor files | `src/core/workspace_handles.h` (new, internal) | `workspace_handles_win32.cpp` | `workspace_handles_posix.cpp` |
| Balance request | `deepseek_http_get`, unchanged | `https_win32.cpp` (WinHTTP) | `https_posix.cpp` (libcurl) |
| Desktop | `src/app/win_shell.h`, name kept | `win_shell.cpp` | `win_shell_posix.cpp` |

`process.cpp` keeps what is portable (`LineSplitter`, tail handling); `terminal.cpp` keeps
`TerminalScreen`; `workspace_files.cpp` keeps the editor logic.

```cpp
// src/core/platform.h
namespace nexus {
unsigned long process_id();
std::string program_name(std::string_view name);           // "codex" -> "codex.exe" or "codex"
inline constexpr char kPathListSeparator = /* ';' or ':' */;
bool is_program(const std::filesystem::path&);             // regular file that can be started
bool same_path_name(std::string_view, std::string_view);   // two names or paths in UTF-8
bool same_variable_name(std::string_view, std::string_view);
std::filesystem::path real_path(const std::filesystem::path&, std::error_code&);  // no links, true case
bool is_link(const std::filesystem::path&);                // link or junction; also if it cannot be read
bool write_new_file(const std::filesystem::path&, std::string_view text);   // fails if it exists
bool make_private_folder(const std::filesystem::path&);    // with parents; others cannot read it
bool start_detached(const std::filesystem::path& exe, const std::vector<std::string>& args);
}
```

| Function | Windows | macOS, Linux |
|---|---|---|
| `is_program` | regular file with extension `.exe` | regular file and `access(X_OK)`; a link to one is fine |
| `same_path_name` | as `equal_ignoring_case` | exact bytes |
| `same_variable_name` | as `equal_ignoring_case` | exact bytes |
| `real_path` | `fs::canonical` | Linux `fs::canonical`; macOS open and `F_GETPATH`, which gives the true case |
| `write_new_file` | `CREATE_NEW` | `O_CREAT\|O_EXCL\|O_NOFOLLOW`, mode 0600 |
| `make_private_folder` | `create_directories` | the last folder gets mode 0700 when it is created |

`equal_ignoring_case` stays for labels and folder names of a workspace. Off Windows it folds ASCII
letters only. `quote_arguments` is declared on Windows only.

### 3.3 Behaviour of the new adapters

**Child processes.** Same contract as today: returns when the child and its descendants are gone.

- `execve` with an argument array and the given environment. Never a shell, never a `PATH` search.
  A script with a `#!` line works, which the npm versions of the CLIs need.
- Everything for the child is prepared before `fork`; after it only async-signal-safe calls. The
  child calls `setsid`, resets signals, and keeps only descriptors 0, 1 and 2. A close-on-exec pipe
  reports a failed `execve`: `start_failed`, `Cannot start <path>: <strerror>`.
- One process-wide mutex covers making pipes and `fork`, here and in the terminal. Otherwise
  another child inherits a pipe on macOS and the reader never sees its end.
- `SIGPIPE` is ignored in the app and reset in the child.
- `code` is the exit status, or `128 + signal`.
- **Tree.** Killing the group is not enough, because CLIs start tools in sessions of their own.
  `ProcessTree` lists all processes when it starts, every 250 ms while the child runs, and at the
  end (`/proc/*/stat` on Linux, `sysctl KERN_PROC_ALL` on macOS). A process belongs to the tree if
  its parent, group or session does. It is remembered with its start time, and that is compared
  before every kill, because numbers are reused. At the end: `SIGKILL` to all, list again, until
  none is left or 5 s have passed.
- Known limit: a process that leaves its session and loses its parent within one interval escapes.
- Timeouts, `waiting`, idle time, drain time and the stderr tail are as on Windows.

**Terminal.** `posix_openpt`, `setsid`, `TIOCSCTTY`, `TIOCSWINSZ`; `stop()` uses `ProcessTree`.
New in `terminal.h`: `TerminalSpec user_shell(const std::filesystem::path& workspace);`. Windows:
what `terminal_view.cpp` builds today. Others: `$SHELL` if it is absolute and `is_program`, else
`/bin/bash`, else `/bin/sh`; argument `-l` on macOS only; `TERM=xterm-256color`. `native_key` in the
view is Windows only; the usual xterm keys are used elsewhere.

**Data folder.** `data_dir(host)` stays `<local_app_data>/Nexus`. `HostEnv::system()` sets:

| | `home` | `local_app_data` | `registry` |
|---|---|---|---|
| Linux | `$HOME`, else `getpwuid` | `$XDG_DATA_HOME` if absolute, else `~/.local/share` | empty |
| macOS | the same | `~/Library/Application Support` | empty |

Transcripts are private: the hub and `main` create the folder with `make_private_folder`.

**Finding programs.** `find_in_path` and `find_git` use `kPathListSeparator`, `program_name` and
`is_program`. A program started from the desktop gets a short `PATH`, so `HostEnv::system()` appends
those of these folders that exist and are missing: `~/.local/bin`, `/usr/local/bin`, and on macOS
`/opt/homebrew/bin`. In VS Code extensions the folder suffix is `-darwin-arm64`, `-darwin-x64` or
`-linux-x64`; the program is `resources/native-binary/claude`, or `bin/macos-aarch64/codex`,
`bin/macos-x86_64/codex`, `bin/linux-x86_64/codex`. These codex folders are **not verified**; a wrong
one only means "not found". The `%LOCALAPPDATA%` searches are Windows only. A configured path that
is no program gives `This file cannot be started: <path>`; Windows keeps its text.

**Path safety.** All comparisons of paths go through `same_path_name`: `within` and
`same_folder_path` and the `writableRoots` check in `cli_runner.cpp`, `git.cpp` `within`,
`session.cpp` `same_path_text` and the path parts compared near line 611, `workspace.cpp` (paths, not
folder names), `workspace_model.cpp`, `engine.cpp` (main folder, and the folder prefix of a file). Overlap of task
paths in `plan.cpp` goes on ignoring case everywhere; that is only stricter. Further:

- `within_scope` and `local_tool_path` accept `/...` as an absolute path off Windows. Today the
  missing drive letter would refuse every one.
- Off Windows a tool path with a backslash is refused: `normalize_path` would read it as a
  separator, so the checked file would not be the used one.
- Reparse point checks become `is_link`; anything that is neither file nor folder is refused.
- Names that Windows reserves stay refused everywhere, so that a workspace works on all systems.
- `workspace_handles_posix`: resolve, check that the result is within the root, then open every
  part from the descriptor of the root with `openat` and `O_NOFOLLOW`; replace with `renameat` in the
  opened folder. So a folder swapped for a link meanwhile cannot lead outside. Identity is device
  and inode. `delete_file` in `git_service.cpp` works the same way with `unlinkat`; there `\` and `:`
  are legal off Windows.
- `lock_file_for_reading`: POSIX has no lock that others must respect. Hold a shared `flock` and
  give the path of the open descriptor.
- `path_to_utf8` replaces broken UTF-8 by U+FFFD on every system, because the result goes into JSON.

**Atomic replace.** Temporary file beside the target with `O_EXCL`, write all, `fsync`, `rename`,
`fsync` of the folder. An existing target keeps its mode. `usage_store.cpp` and
`write_antigravity_settings` use `replace_file` instead of code of their own; `SchemaFile` uses
`write_new_file`.

**Balance request.** The rules of today: only the one address, `https` only, no redirect, no proxy
(`CURLOPT_PROXY ""`), certificate checks on, 10 s in all, 64 KiB, `CURLOPT_NOSIGNAL`, ends on the stop
token, never verbose. The key is in a header only, never in an argument or a message.

**Desktop.** Programs are started by the seams above with argument arrays; text of the user is
always an argument, never part of a script.

| | macOS | Linux |
|---|---|---|
| `open_link` | `/usr/bin/open` | `xdg-open` |
| dialogs | `/usr/bin/osascript`, fixed script, values through `on run argv` | `zenity`, else `kdialog` |
| clipboard image | `osascript`, `the clipboard as «class PNGf»`, hex | `wl-paste` if `WAYLAND_DISPLAY`, else `xclip`; types are asked first |
| `ask_attention` | `glfwRequestWindowAttention` | the same |
| `style_title_bar`, `LiveMoveLoop` | nothing | nothing |
| `program_folder` | `_NSGetExecutablePath`, resolved | `/proc/self/exe` |

- `open_link` accepts only `http://` and `https://` and uses `start_detached`: `run_process` would end
  the browser with it.
- A clipboard call has 2 s and 16 MiB at most. Without a tool the status is `none`, so text can still
  be pasted.
- `FolderDialog` gets `std::string take_error();`. Without a dialog program it gives
  `Install zenity or kdialog to choose folders.`, shown where errors of the workspace are shown.

**Assets.** New `src/app/asset_lookup.{h,cpp}` in `nexus_ui`:

```cpp
std::filesystem::path find_assets(const std::filesystem::path& program_folder);   // empty: none
```

First `../share/nexus/assets` (Linux) or `../Resources/assets` (macOS), then as today: `assets` in the
folder and up to five parents.

**Fonts.** `theme.cpp` and `floor_view.cpp` name `C:/Windows/Fonts`. New in `asset_lookup.h`:
`enum class FontRole { text, strong, mono, letters }; std::filesystem::path system_font(FontRole);`,
the first that exists. Windows: the four files of today. Linux: `DejaVuSans.ttf`,
`DejaVuSans-Bold.ttf`, `DejaVuSansMono.ttf`, bold again, in `/usr/share/fonts/truetype/dejavu`,
`/usr/share/fonts/dejavu-sans-fonts`, `/usr/share/fonts/dejavu-sans-mono-fonts`,
`/usr/share/fonts/TTF`. macOS: `Arial.ttf`, `Arial Bold.ttf` in `/System/Library/Fonts/Supplemental`,
`/System/Library/Fonts/Menlo.ttc`, bold again. Nothing found: the fallback of today.

**Text.** "Install Git for Windows, then restart The Nexus." becomes "Install git, then restart The
Nexus." off Windows.

### 3.4 Build

- Drop the `NOT MSVC` stop. `nexus_flags`: today's options for MSVC, else `-Wall -Wextra`. The options
  of `imgui` in `cmake/dependencies.cmake`: MSVC only.
- Libraries: `winhttp`, `dwmapi`, `windowscodecs`, `ole32` on Windows; else `CURL::libcurl` and
  `Threads::Threads`.
- `/ENTRY` and the manifest on Windows only; on macOS `MACOSX_BUNDLE` with output name `nexus`.
- `CMakePresets.json` gets `unix`: Unix Makefiles, Release, `build/unix`.
- Expected compilers: gcc 14 or newer, Apple clang 21. Replace a missing library feature in place,
  without `-fexperimental-library`.

### 3.5 Order of the work

Each step leaves Windows green: (1) split files, no change of behaviour; (2) `platform.h` and its
callers; (3) the POSIX adapters; (4) CMake.

### 3.6 Portable tests (t7)

New `tests/platform_support.h`, the only test header with system headers:

```cpp
std::filesystem::path fake_program(std::string_view name);  // in NEXUS_FAKES, ".exe" on Windows
std::string absolute_text(std::string_view tail);           // "C:/x" or "/x"
bool make_folder_link(const fs::path& link, const fs::path& target);   // junction or symlink
unsigned long test_process_id();
bool process_alive(unsigned long pid);
std::string variable(const char* name);
void set_variable(const char* name, const std::string& value);
[[noreturn]] void end_now(int code);                        // for the watchdogs
```

- `fakes/fake_util.h` keeps its functions, with `env(const char*)` in place of the wide name, and gets
  a second implementation. `fake_console` uses `termios`.
- Replace `windows.h`, `.exe` and `C:/` in the tests by these helpers. Cases about drives, UNC,
  streams, device names, `cmd.exe` or the registry go under `#ifdef _WIN32`. Do not delete any.
- For each of them that has a POSIX counterpart, add it: backslash in a name, `/etc/passwd`, a symlink
  out of the workspace, `Src` against `src`, XDG and Application Support folders.
- `tests/git_service_test_support.h` finds git with `find_git`.
- Tests pass as root and do not need a window, a clipboard or a network.

### 3.7 Done checks

Automated, on every platform unless noted:

| ID | Input | Expected |
|---|---|---|
| C1 | all existing suites on Windows after each step of 3.5 | green |
| C2 | a fake that starts a grandchild, which calls `setsid` and lives on after 1 s; then cancel | `run_process` returns `cancelled` within 7 s; the grandchild is not alive (POSIX) |
| C3 | arguments `a b`, `$(touch x)`, `;ls`, `"q"`, empty | the child gets exactly these five; no file `x` |
| C4 | two children started at once by two threads, the first ends | its reader gets the end of output within 2 s |
| C5 | a program that does not exist | `start_failed`, text begins `Cannot start ` |
| C6 | host with `XDG_DATA_HOME=/data`; with `XDG_DATA_HOME=rel`, `HOME=/home/a` | `/data/Nexus`; `/home/a/.local/share/Nexus` (Linux) |
| C7 | the data folder after the first start | mode 0700 (POSIX) |
| C8 | root `/w/proj`, write to `/w/Proj/a` | refused on Linux and macOS; allowed on Windows with `C:/w/...` |
| C9 | tool path `/etc/passwd`; `link/a` with `link` leading out; `a\b` | all refused (POSIX) |
| C10 | tool path `/w/proj/src/a` in root `/w/proj` | accepted (POSIX) |
| C11 | editor: the parent folder is replaced by a link between open and save | save fails, the file outside is unchanged |
| C12 | `replace_file` on a file with mode 0640 | new text, mode 0640, no temporary file left (POSIX) |
| C13 | `PATH=/a:/b` with a file without `x` right in `/a` and a program in `/b` | the one in `/b` (POSIX) |
| C14 | `find_assets("/t/bin")` with `/t/share/nexus/assets` and `/t/assets` | the first (Linux) |
| C15 | terminal: `user_shell`, then `echo hi` and `exit 3` | output has `hi`, exit code 3 |
| C16 | a key in the environment; a run with a fake CLI that prints it | `[redacted]` in the events, on every platform |

Inspect: C17 `grep -rl "windows.h" src` names only `_win32.cpp` and `win_shell.cpp`. C18 macOS and
Linux: window, fonts, floor, folder dialog, pasting a screenshot, a link, a real CLI turn, the
terminal, closing the app during a run leaves no process.

---

## 4. Part D: tags in Source Control (t3)

Behaviour: a tag button opens a popup with all tags. The user can create one on the current commit
and push a chosen one. Creating never pushes. Pushing always asks first. Nothing pushes all tags.

### 4.1 `nexus/git.h`

```cpp
struct GitTag {
  std::string name;
  std::string oid;                       // what the ref names: a commit, or a tag object
  std::string commit;                    // the commit behind it
  bool operator==(const GitTag&) const = default;
};
inline constexpr std::size_t kGitMaxTags = 1000;
bool parse_git_tags(std::string_view bytes, std::vector<GitTag>& out);  // false: malformed, out unchanged
bool valid_git_tag_name(std::string_view);        // the rules of valid_git_branch_name
bool is_version_tag(std::string_view);            // MAJOR.MINOR.PATCH, no leading zeros, no 'v'
std::string suggested_git_tag(const std::vector<GitTag>&);
```

- `GitOp`: append `create_tag, push_tag` at the end. The array of verbs in `explain_git_failure` is
  indexed by it: append `"create the tag"`, `"push the tag"`.
- `GitAction`: `text` is the tag name. New `std::string oid;`: for `create_tag` the commit the user
  saw, for `push_tag` `GitTag::oid`. `remote` is required for `push_tag`.
- `GitErrorKind`: append `exists`.
- `suggested_git_tag`: the highest version tag, compared by number, with its patch one higher; without
  one `0.0.1`. Parts of more than 9 digits are not versions.
- `GitSnapshot` gets `std::vector<GitTag> tags;`, in git's order, newest version first.

Exact arguments, after the global ones:

| Purpose | Arguments |
|---|---|
| list, with every full refresh | `for-each-ref --count=1000 --sort=-version:refname --format=%(refname:lstrip=2)%00%(objectname)%00%(*objectname)%00 refs/tags` |
| `create_tag` | `tag --no-sign -- <name> <oid>` |
| check before a push | `for-each-ref --format=%(refname)%00%(objectname)%00 refs/tags/<name>` |
| `push_tag` | `push --porcelain --no-progress --no-follow-tags -- <remote> refs/tags/<name>:refs/tags/<name>` |

The tag is a lightweight one: it needs no name, email or editor, and starts the build just the same.
`--no-sign` keeps `tag.gpgSign` from opening one. `--no-follow-tags` keeps `push.followTags` from
sending others. The third field of a list record is empty for a lightweight tag; `commit` is then `oid`.

### 4.2 Checks and errors

`check_git_action`: a bad name gives `That is not a valid tag name.`; `create_tag` without oid
`There is no commit yet.`; `push_tag` with an empty remote, or one with a leading `-` or a NUL,
`Choose a remote.`; `push_tag` without oid `Choose a tag.`

In the service, before the action: `create_tag` reads the status (`needs_status`). `push_tag` is a
network action, can be cancelled, and does not need the status.

| Case | Kind | Text |
|---|---|---|
| `create_tag`: HEAD is not `oid` any more | `changed` | `The current commit has changed. Check it and try again.` |
| `push_tag`: the tag is gone or names another object | `changed` | `The tag has changed. Check it and try again.` |
| `push_tag`: the remote is not in the list | `invalid` | `Choose a remote.` |
| `create_tag`, git says `already exists` | `exists` | `There is already a tag with this name.` |
| `push_tag`, output has `[rejected]` and `already exists` | `exists` | `The remote already has another tag with this name. Choose the next version.` |
| `push_tag`, exit 0, output has `[up to date]` | `exists` | `The remote already has this tag. Nothing was pushed, so no release build starts.` |
| `push_tag`, output has `[remote rejected]` | `rejected` | as for a branch |
| other failures | | the rows that exist, such as sign-in, time and cancel |

The row for `[rejected]` of a branch must stay `push` only: "Pull first" is wrong for a tag. These
outputs were checked with git 2.43 on Windows.

### 4.3 `source_control_model.h`

```cpp
// ActionBlocks gets: std::string create_tag, push_tag;
GitAction create_tag_action(const GitSnapshot&, std::string name);
GitAction push_tag_action(const GitTag&, std::string remote);
DiscardPrompt push_tag_prompt(const GitTag&, const std::string& remote);
```

- `create_tag` is blocked by a running command, or by `There is no commit yet.`; `push_tag` by a
  running command, or by `This repository has no remote.` A run of the agents, a detached HEAD or an
  unfinished merge blocks neither.
- Prompt: title `Push tag 0.0.1?`; button `Push tag`; text `This sends 0.0.1 (commit 1a2b3c4) to
  origin. It can start a release build that publishes files, and a published tag should not be
  changed.` For a name that is no version the second sentence is `A published tag should not be
  changed.`
- `busy_label`: `Creating tag...`, `Pushing tag...`. `done_label`: `Created tag 0.0.1. It is not
  pushed yet.`, `Pushed tag 0.0.1 to origin.` Names pass `git_display_text`.

### 4.4 View

A button `ICON_FA_TAG` in the top row before Fetch, tooltip `Tags`. The popup, like the branch popup:

1. A field with the suggestion in it and `Create`. The suggestion is set when the popup opens and
   after a tag was created. A bad name shows `That is not a valid tag name.`
2. With several remotes, a choice of the remote; at first `origin`, else the first one.
3. The list: name, short commit, `Push`. Empty: `No tags yet`.

The popup stays open after creating. `Push` closes it and opens the question, built like
`discard_question` with `Cancel` as default. The action is queued only by its button. Another
workspace closes the question.

### 4.5 Done checks

| ID | Kind | Input | Expected |
|---|---|---|---|
| D1 | automated | `parse_git_tags("0.0.1\0<a>\0\0\nann\0<b>\0<a>\0\n")` | two tags; `commit` is `<a>` in both; the second has `oid` `<b>` |
| D2 | automated | the same without the last NUL | false, `out` unchanged |
| D3 | automated | suggestion for none; `0.0.9, 0.0.10`; `0.2.0, 0.1.7`; `v1.0.0, 01.0.0, latest` | `0.0.1`; `0.0.11`; `0.2.1`; `0.0.1` |
| D4 | automated | names `0.0.1`, `rel/1`; `-x`, `a b`, `a..b`, `a.lock`, `` | valid; not valid |
| D5 | automated | `git_action_args` for both ops | exactly 4.1, one command each |
| D6 | automated | real git, one commit, create `0.0.1` | tag in the snapshot; the bare remote has no tag |
| D7 | automated | create it again | `exists`, first text of 4.2 |
| D8 | automated | tags `0.0.1`, `0.0.2`, push `0.0.1`, with `push.followTags=true` and an annotated tag | the remote has `0.0.1` only |
| D9 | automated | push again; then the remote has that name on another commit | the two `exists` texts; the remote is unchanged |
| D10 | automated | HEAD moves after the user looked, then create | `changed`, no tag |
| D11 | automated | no commit; no remote; running command | the blocks of 4.3 |
| D12 | automated | the prompt for `0.0.1` and for `test` | texts of 4.3 |
| D13 | inspect | the popup, the question, Escape, one and several remotes | as in 4.4; nothing is pushed without the button |

---

## 5. Part E: the Refresh button (t3)

### 5.1 Cause

Read from the code; the button was not watched in the running app.

1. **It cannot find what was installed since the start.** `HubState::host` is made once.
   `find_providers()` looks through the `PATH` of that moment, so a CLI installed later stays
   "not found". Keys are different: they are read live from the registry.
2. **The worker would not see a new environment either.** `account_runner` has its own copy of the host.
3. **It can wait silently.** `probe_loop` starts at most one reading per 10 s. A click shortly after a
   turn or another click waits for the rest of that time.
4. **It shows nothing.** `Panels::providers()` ignores the call. If the state stays the same, so does
   the screen. Claude has no usage that can be asked for, so for Claude nothing ever happens.

Number 4 is why it always looks dead, 1 and 2 are why it often is.

### 5.2 Fix

```cpp
// nexus/config.h, in HostEnv
std::function<HostEnv()> reload;           // empty: the environment never changes

// nexus/turn.h, in TurnRunner. The user asked: does not wait for the usual pause.
virtual void refresh_account_now(std::string_view provider) { refresh_account(provider); }

// nexus/session.h
struct ProviderRefresh {                   // of the last click, in any office
  bool running = false;
  std::int64_t finished_ms = 0;            // 0: never
  std::vector<std::string> ready, lost;    // provider ids that came or went
  std::vector<std::string> failed;         // usage could not be read
};
const ProviderRefresh& provider_refresh() const;

// app/agent_windows.h. clock: local time as "12:03:05"
std::string refresh_text(const ProviderRefresh&, const Config&, std::string_view clock);
```

- `HostEnv::system()` sets `reload`. On Windows the new host has the process variables, and `PATH`
  gets the folders of the machine's and the user's `Path` in the registry that it lacks, at the end
  and in that order. So what worked before still wins. Off Windows it is the same as at the start.
- `Session::refresh_providers()`: does nothing while `running`. Else: reload; if `vars`, `home` or
  `local_app_data` differ, take the new host and call `reset_account_runner()`, which also makes the
  offices build their runner anew for the next run. A run that is going on keeps its own. Then
  `find_providers()`, compare, `refresh_continuation()`, and `refresh_account_now` for each provider
  that is enabled, available and has a meter that can be read.
- `running` lasts until each of those has given an answer with `read_ms != 0` or a failure, or 60 s
  have passed; those without one are then `failed`. Without any of them it ends in the same call.
- `probe_loop`: a second flag of the job, `urgent`, ends the wait. It is cleared with `requested`.
- Discovery stays on the UI thread; it only looks at files.

Text beside the button, small:

| State | Text |
|---|---|
| never | nothing |
| running | `Refreshing...`, the button is disabled |
| done | `Checked 12:03:05.` and then, if any: ` Codex is ready now.` ` Gemini is not available any more.` ` Could not read the usage of DeepSeek.` |

Several names are joined as `Codex, Gemini are ready now.`, `... are not available any more.`, `...
usage of Codex, DeepSeek.` The seconds make two clicks differ. Tooltip of the button: `Looks for the
programs and keys again and reads the usage. Claude reports its usage only while it works.`

### 5.3 Done checks

| ID | Kind | Input | Expected |
|---|---|---|---|
| E1 | automated | host without codex; `reload` gives a `PATH` with a fake one; refresh | codex available; `ready == {"codex"}`; the next run gets the new `PATH` |
| E2 | automated | the opposite | `lost == {"codex"}` |
| E3 | automated | `reload` gives the same host | the runner is not made again |
| E4 | automated | a fake runner that has not answered; then answers; a second click meanwhile | `running` true, then false with `finished_ms` = now; one request per provider |
| E5 | automated | the runner never answers, clock +60 s | `running` false, `failed` has the provider |
| E6 | automated | only Claude is enabled | finished in the same call |
| E7 | automated | `CliTurnRunner` with a fake HTTP function: `refresh_account`, its answer, then `refresh_account_now` | second request within 2 s, not after 10 s |
| E8 | automated | `refresh_text` for each row and for two names | the exact texts |
| E9 | inspect | start the app, install or rename a CLI, press Refresh | the panel says so within a few seconds; no restart |

---

## 6. Part F: scores, next lead, fallback (t3)

### 6.1 Points

New `nexus/scores.h` and `src/core/scores.cpp`:

```cpp
struct ScoreRound {
  std::string run;                         // id of the run
  std::int64_t ended_ms = 0;
  std::map<std::string, int> points;       // provider id: 1 or more
};
struct Scores {
  std::string lead;                        // who led the ranking after the last round
  std::vector<ScoreRound> rounds;          // oldest first; the totals are their sum
};
struct ScoreRow { int rank = 0; std::string provider; int points = 0, last_round = 0; };

std::optional<std::map<std::string, int>> round_points(const RunState&);   // nullopt: no round
bool add_round(Scores&, ScoreRound, const Config&, std::string_view current_lead);  // false: known run
std::vector<ScoreRow> score_rows(const Scores&, const Config&);
std::string score_leader(const Scores&, const Config&, std::string_view current_lead);
Scores load_scores(const HostEnv&, std::string& error);
bool save_scores(const HostEnv&, const Scores&, std::string& error);
```

- A run is a **round** if its plan has a task whose role ends in `-implementer`. So an answer without
  tasks does not wipe the points of the last round. `general` is not an implementer role;
  `blender-implementer` is.
- Such a task gives its point to `AgentState::provider`, the one that worked on it last, if its status
  is `done` and every task that reviews it is clear.
- A review is **clear** for a task if the reviewer is `done`. If it ended otherwise, look at its last
  report with status `done`: clear if that has no blocker about the task. A blocker about a task that
  is not reviewed counts for the first reviewed one, as in the engine. No such report: not clear.
- The status of the run does not matter. A cancelled run counts the tasks that were done and clear.
- Closing the app ends its agents without an end of the run; that run is not counted.

Hook: in `SessionState::pull()`, after `save(events)` and `if (busy()) return;`, before `live` is reset:
`if (live && !hub().demo) hub().count_run(run, live->info.id);`. Opening a saved run never gets there.

`count_run` reads `scores.json` again, adds rounds it has only in memory, calls `add_round` with
`next_lead()`, and saves. So a second Nexus on the same data folder is taken into account too, except
if both write at the same moment. All offices share the hub, so all see the change at once.

`<data_dir>/scores.json`, written with `replace_file`:

```json
{"schema": 1, "lead": "codex",
 "rounds": [{"run": "20261227-101500-0a1b", "ended_ms": 1798366500000, "points": {"claude": 1, "codex": 2}}]}
```

| Case | Result |
|---|---|
| no file | no rounds, no error |
| not JSON, other schema, wrong types, negative points | no rounds; `The scores could not be read. A new file starts with the next round.`; before the next save the file is renamed to `scores.json.bad` |
| cannot be written | the points count in this session; `The scores are not saved: <reason>`; tried again with the next round |

### 6.2 Ranking and next lead

- `score_rows`: the enabled providers, and disabled ones that have points. By points, highest first;
  equal points have the same rank (1, 1, 3). Among equals: claude, codex, gemini, others in the order
  of the settings, deepseek.
- `score_leader`: of the providers that are enabled and not `deepseek`, the one with the most points.
  If `current_lead` is among the tied, it stays. Else the first in the order above. No candidate:
  `current_lead`.
- `add_round` sets `lead = score_leader(scores with the round, config, current_lead)`.
- `Config` gets `bool winner_leads = true;`, in `config.json` as `"winner_leads"`.

```cpp
// nexus/session.h
const Scores& scores() const;
const std::string& scores_error() const;
std::string next_lead() const;             // who leads the next new chat, if the user picks nobody
```

`next_lead()`: `config.lead` if `winner_leads` is off, in the demo, or without rounds. Else
`score_leader(scores, config, scores.lead)`. `config.lead` is never written by the scores, so the choice
in Settings is there again when the switch is turned off.

Uses: `submit()` takes `next_lead()` where it takes `shared.config.lead` for a new chat;
`Panels::composer_provider` the same for a new chat. A provider picked in the composer still wins. A
continued chat keeps its lead.

### 6.3 Fallback

New `nexus/provider_order.h` and `src/core/provider_order.cpp`:

```cpp
// Who takes over from `from`, best first: usable providers other than `from` and those in `out`.
// Order: codex, gemini, claude, others as given, deepseek. lead: never deepseek.
std::vector<std::string> fallback_providers(const std::vector<ProviderStatus>&,
                                            const std::set<std::string>& out,
                                            std::string_view from, bool lead);
std::string no_lead_text(const std::vector<ProviderStatus>&, const std::set<std::string>& out);
```

`no_lead_text`: if deepseek could work, `No provider is available to lead. DeepSeek does not take over on
its own; choose it as the lead to go on with it.`, else `No provider is available`.

| Where | Today | New |
|---|---|---|
| engine `assign_provider` (tasks and lead; callers `move`, `on_plan`) | the provider with the fewest tasks | the first of `fallback_providers(run.providers, run.out, agent.provider, agent.is_lead())` |
| engine `start` | lead moves to the first available one | the same function for the lead; none: `start` returns false with `no_lead_text`, no event is emitted |
| engine `start_turn`, `kNoProvider` | | for the lead `no_lead_text` |
| engine `on_provider_lost`, lead cannot move | the reason | the same; if deepseek could work, `<reason>. ` and `no_lead_text` |
| session `replay_provider` | picked, settings, first available | picked by the user if available; the chat's own lead if available; the first of `fallback_providers(..., lead = true)`; none: `no_lead_text` as reason |

- The rule of the user names codex, gemini, deepseek. Claude is put before deepseek, because otherwise
  a task that leaves codex could never reach claude.
- A DeepSeek that the user picked as lead stays lead. If it fails, codex is next.
- What may move does not change: the lead, and tasks at the start of their work. Not a repair, a fix, a
  review that goes on, or an answer that needs the old session.
- The notices, `run.out` and the moving of the prompt stay as they are.
- N12 and N13 in `test_engine.cpp` may expect the old choice; t2 changes them to this order.

### 6.4 Panel and settings

Window `Scores`, a tab beside `Providers`. In `dock_layout`: `DockBuilderDockWindow("Scores",
left_bottom)`. For a saved layout without it: `SetNextWindowDockID(<node of Providers>,
ImGuiCond_FirstUseEver)`. `Providers` stays the front tab.

Content, for a width of 236 px:

1. A row per provider: rank, mark and label, points, points of the last round as `+2` or `-`.
2. `Next lead: Codex`.
3. Switch `Winner leads next`. Tooltip: `On: the provider with the most points leads the next new chat.
   DeepSeek never does. Off: the lead chosen in Settings leads.` It saves at once with `save_config` on a
   copy of the current settings, as the theme does; an error is shown below it.
4. `scores_error()`, if any.

Without rounds, instead of the rows: `No points yet. A provider gets one for each implementation task it
finishes and that passes its review.` In the demo the switch is disabled.

In Settings, under LEAD, while the switch is on and there are rounds: `Codex leads new chats because of
the scores. Turn off Winner leads next to use this choice.` Saving the settings copies `winner_leads` from
the current config, as it does for the theme, or an old draft would undo the switch.

### 6.5 Done checks

Automated:

| ID | Input | Expected |
|---|---|---|
| F1 | t1 `designer` codex done; t2 `agent-implementer` claude done; t3 `frontend-implementer` codex done; t4 `backend-implementer` gemini failed; t5 `reviewer` gemini of t2, t3 done | `{claude: 1, codex: 1}` |
| F2 | as F1, t5 failed; its last done report has a blocker about t3 | `{claude: 1}` |
| F3 | as F1, t5 failed without a report; t5 cancelled | `{}` both times |
| F4 | blocker about `t9` | counts for t2, the first reviewed: `{codex: 1}` |
| F5 | t2 began on codex, moved to gemini, done, not reviewed | `{gemini: 1}` |
| F6 | an answer without tasks; only design and tests | `nullopt` |
| F7 | `add_round` twice with the same run | true, then false; totals once |
| F8 | session, fake runner, run ends; new hub on the same folder; open the run from History | the same totals each time |
| F9 | two sessions on one hub | both see the new totals |
| F10 | demo run ends | no `scores.json` |
| F11 | totals claude 2, codex 3, gemini 1, deepseek 9 | rank deepseek 1, codex 2, claude 3, gemini 4; leader codex |
| F12 | claude 3, codex 3; current codex; current gemini | codex; claude |
| F13 | leader codex disabled in the settings | the next one |
| F14 | rounds with leader codex, `config.lead` claude; new chat; switch off, new chat; continue the old chat | codex; claude; its own lead |
| F15 | `scores.json` = `{` | the error of 6.1; after the next round a good file and `scores.json.bad` with `{` |
| F16 | `config.json` without `winner_leads`; with `false` | true; false, also after saving |
| F17 | tasks of claude, all four available, claude reaches its limit | codex; codex out too: gemini; gemini too: deepseek |
| F18 | the lead on claude, only deepseek left, at the start of a run | `start` false, `no_lead_text`, no events |
| F19 | the lead on claude reaches its limit while planning; only deepseek left | the run fails; the text has the reason and `no_lead_text`; no turn on deepseek |
| F20 | the lead on codex is out; gemini and claude available | gemini |
| F21 | chat led by claude, claude gone, codex and deepseek there; only deepseek there; deepseek picked by the user | codex; not possible with `no_lead_text`; deepseek |

Inspect: F22 the panel at 236 px in the three themes, new and saved layout, several offices. F23 the text
in Settings, and that an unsaved draft does not undo the switch.

---

## 7. Ownership and order

| Task | Owns |
|---|---|
| t2 | `tests/release/`, the corrections of 1.1, tests for B11, D, E, F, changed cases in `test_engine.cpp` and `test_session.cpp` |
| t3 | `src/core/`: `git.cpp`, `git_service.cpp`, `scores.cpp`, `provider_order.cpp`, `engine.cpp`, `session.cpp`, `config.cpp`, only `probe_loop` and `refresh_account*` in `cli_runner.cpp`, and their headers. `src/app/`: `source_control_*`, `panels.*`, `agent_windows.*` |
| t4 | `.github/`, `scripts/package_release.py`, `packaging/`, `docs/RELEASING.md`, `.gitignore`, `cmake/packaging.cmake`, `src/app/version.*`, `src/app/app_args.*`, `--version` in `main.cpp`, and in `CMakeLists.txt` the version block, `version.cpp` and the include line |
| t6 | after t3 and t4: `src/` as in section 3, the rest of `CMakeLists.txt`, `cmake/dependencies.cmake`, `CMakePresets.json` |
| t7 | after t2: `tests/*.cpp`, `tests/*.h`, `tests/fakes/` |

- Order: t2, then t3 and t4 side by side, then t6 and t7, then the reviews. t3 and t6 must not work at
  the same time: they share `session.cpp`, `cli_runner.cpp`, `git_service.cpp`, `config.cpp`, `engine.cpp`.
- t3 adds no app source file, so it does not need `CMakeLists.txt`; core sources are found by a pattern.
- If t3 shows `app_version()` before t4 has made it, t3 leaves that line out and says so.
- `platform.h` and `platform_support.h` are the contracts between t6 and t7.
- Before the first release the user: commits everything of 1.2, pushes `master`, starts the workflow by
  hand (B13), and only when that is green pushes `0.0.1`.

Out of scope: code signing with a certificate, notarization, installers for Windows, ARM Linux, package
repositories, automatic updates, Wayland without XWayland, annotated or signed tags, deleting tags, tags of
the remote that were not fetched, resetting scores, points for past runs.

## 8. Open points

None stops the work; each has a default.

| # | Question | Default |
|---|---|---|
| 1 | Linux cannot be built here. Start Docker, or rely on manual runs of the workflow? | the user starts Docker for t6; else the first manual run shows the errors |
| 2 | The repository is private, so downloads need a sign-in, and macOS runners cost more minutes than Linux ones | make it public before the first release, or accept it |
| 3 | The old release and tag `latest` | the user deletes them after `0.0.1` |
| 4 | Claude's place in the fallback order | before deepseek, as in 6.3 |
| 5 | On macOS an app started from the Finder does not see variables of the shell, so it finds no `DEEPSEEK_API_KEY` | the readme says: start it from a terminal, or use `launchctl setenv` |

Not verified: that anything compiles with gcc or Apple clang; that the containers have every package
named in 2.3 and 2.5; the codex folders in 3.3; the behaviour of the Refresh button in the running app;
whether macOS shows processes of all kinds to `sysctl`.
