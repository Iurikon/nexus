# GitHub Actions release pipeline

Design for building the Windows x64 desktop app in Release, running every
CTest suite, packaging downloadable release assets, and publishing them from
GitHub Actions.

The repository has no `.github/` directory yet. The remote is
`https://github.com/Iurikon/nexus.git` and the default branch is `master`.

## 1. Decisions at a glance

| Decision | Choice |
|---|---|
| CI runner | `windows-2022` (GitHub-hosted, Windows Server 2022, x64) |
| CI generator | `Visual Studio 17 2022`, architecture `x64` |
| CMake requirement | `>= 3.30` as in `CMakeLists.txt`; the `windows-2022` image ships CMake 3.31+ |
| Local preset | `CMakePresets.json` is **not** used by CI: it names `Visual Studio 18 2026`, which the hosted runner does not have |
| MSVC runtime | Static (`/MT` Release, `/MTd` Debug) for every target, including raylib/GLFW and tests |
| Packaging | `scripts/package_release.py`, Python 3 standard library only |
| Offline tests | `tests/release/`, stdlib `unittest`, run before the build |
| Rolling release | tag `latest`, deleted and recreated from `master` with `--cleanup-tag` so it is always GitHub's latest release |
| Versioned releases | `v*` tags, created once (idempotent re-upload on rerun) |
| Publishing credentials | `GITHUB_TOKEN` only, top-level `contents: read`, publish job `contents: write` |
| Artifact between jobs | `release-dist` containing `dist/nexus.exe`, `dist/nexus-windows-x64.zip`, `dist/SHA256SUMS.txt` |
| Public downloads | The repository must be public for unauthenticated download URLs |

No user decision remains open. Section 11 lists the settled choices and the
assumption that the repository is public.

## 2. Modules, interfaces and seams

| Module | Path | Interface | What lives behind the seam |
|---|---|---|---|
| Release workflow | `.github/workflows/release.yml` | GitHub events -> job `build` -> artifact `release-dist` -> job `publish` -> `gh release` | Configure/build/test/package commands, static-runtime check, release commands, concurrency, permissions |
| Packager | `scripts/package_release.py` | CLI (section 5.1) and `main`/`package_release` functions | Input validation, output cleaning, deterministic zip, checksum file, error messages |
| Build configuration | `CMakeLists.txt` | `CMAKE_MSVC_RUNTIME_LIBRARY` set before dependencies are added | Static runtime for every target, including FetchContent projects and tests |
| Packaged readme | `packaging/README.txt` | Text file passed to `--readme` | User-facing run, assets, provider and SmartScreen instructions |
| Releasing guide | `docs/RELEASING.md` | Documentation | Activation, tags, links, local reproduction, token and public-repo notes |
| Offline tests | `tests/release/` | `python -m unittest discover -s tests/release -v` | Packaging CLI cases and static contract checks |
| Ignore list | `.gitignore` | `dist/` line | Keeps local packaging output out of git |

Two seams matter:

- **Packaging seam.** The test-writer calls the packager through its CLI
  (subprocess) with temporary files and reads the files it writes. The zip
  layout, checksum format, validation and determinism are all behind that
  seam; no test imports implementation details.
- **Build/publish seam.** The `build` job uploads one artifact named
  `release-dist`; the `publish` job downloads it into `dist/` and is the only
  job with `contents: write`. Everything about building and testing stays in
  `build`, and everything that touches GitHub Releases stays in `publish`.

The packager is one module rather than several: splitting validation, zipping
and checksum code into separate modules would only add pass-through
interfaces, while the whole behaviour is exercised by one CLI call.

## 3. Workflow contract

### 3.1 Triggers

`.github/workflows/release.yml` must have exactly these event sources:

- `push` to branch `master` (rolling `latest` release)
- `push` of tags matching `v*` (versioned release)
- `pull_request` targeting `master` (build/test/package only)
- `workflow_dispatch` (build/test/package only, even when dispatched on `master`)

It must **not** use `pull_request_target` or a `release` trigger.

For a `push`, either the branch filter or the tag filter matches; a tag push
does not match `branches`, and a branch push does not match `tags`.

### 3.2 Jobs and exact commands

Job `build` runs on `windows-2022` and executes these steps in this order:

1. `actions/checkout@v4`
2. `actions/setup-python@v5` with `python-version: '3.x'`
3. Offline tests (before the C++ build):
   `python -m unittest discover -s tests/release -v`
4. Configure:
   `cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release`
5. Build every target:
   `cmake --build build --config Release --parallel`
6. Static runtime check on `build\Release\nexus.exe` (section 4.3), which
   fails the job on a dynamic MSVC runtime dependency.
7. Every CTest suite in Release:
   `ctest --test-dir build -C Release --output-on-failure --no-tests=error`
8. Package:
   `python scripts/package_release.py --exe build/Release/nexus.exe --assets assets/floor --readme packaging/README.txt --out dist`
9. Upload artifact `release-dist` from `path: dist/` with
   `if-no-files-found: error`.

The workflow must use the explicit generator command above. It must not run
`cmake --preset` or otherwise depend on `CMakePresets.json`.

Job `publish` has `needs: build` and runs on `windows-2022`.

### 3.3 Publishing conditions and exact release commands

`publish` runs only when the event is a `push` and the ref is either
`refs/heads/master` or starts with `refs/tags/v`:

```
github.event_name == 'push' && (github.ref == 'refs/heads/master' || startsWith(github.ref, 'refs/tags/v'))
```

Therefore `pull_request` and `workflow_dispatch` never enter `publish`, and
only job `publish` receives `contents: write`.

`publish` downloads artifact `release-dist` into `dist`, then has two
conditionally executed steps, both with `shell: bash` (so `|| true` and
`set -euo pipefail` work), `GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}` and
`GH_REPO: ${{ github.repository }}` in the job environment:

**Rolling `latest` release** (`if` is `github.ref == 'refs/heads/master'`):

```bash
set -euo pipefail
gh release delete latest --yes --cleanup-tag || true
gh api --method DELETE "repos/${GITHUB_REPOSITORY}/git/refs/tags/latest" >/dev/null 2>&1 || true
gh release create latest dist/nexus.exe dist/nexus-windows-x64.zip dist/SHA256SUMS.txt \
  --target "${GITHUB_SHA}" \
  --title "Nexus latest build" \
  --notes "Rolling build of master at ${GITHUB_SHA}."
```

Why delete/recreate: GitHub's `releases/latest` endpoint resolves to the
most recently published non-draft, non-prerelease release. Editing an old
`latest` release or uploading assets to it would not refresh its creation
time, so after any `v*` release it would stop being selected. Deleting the
release and its tag with `--cleanup-tag`, then recreating it at the current
commit, makes the rolling release latest again on every `master` push. The
`gh api` tag deletion covers the case where the tag exists without a release;
its 404/422 is ignored. The rolling release is a normal release, not a draft
or prerelease, because `releases/latest` skips drafts and prereleases.

**Versioned release** (`if` is `startsWith(github.ref, 'refs/tags/v')`):

```bash
set -euo pipefail
tag="${GITHUB_REF_NAME}"
if gh release view "$tag" >/dev/null 2>&1; then
  gh release upload "$tag" dist/nexus.exe dist/nexus-windows-x64.zip dist/SHA256SUMS.txt --clobber
else
  gh release create "$tag" dist/nexus.exe dist/nexus-windows-x64.zip dist/SHA256SUMS.txt \
    --verify-tag \
    --title "Nexus ${tag}" \
    --notes "Release ${tag} from ${GITHUB_SHA}."
fi
```

The versioned path never deletes the pushed tag (no `--cleanup-tag`) and
uses `--verify-tag`, so a tag push always has the tag present. A rerun of the
same tag uploads with `--clobber` instead of failing.

Asset names come from the basenames of the three files in `dist/`:
`nexus.exe`, `nexus-windows-x64.zip`, `SHA256SUMS.txt`.

A versioned release is published normally, so it becomes GitHub's "latest"
release until the next `master` push recreates the rolling `latest` release.
While that is true, the `/releases/latest/download/...` URLs serve the
versioned release's assets (which have the same three asset names); this is
expected and documented in `docs/RELEASING.md`.

### 3.4 Concurrency and races

- Workflow-level:

  ```yaml
  concurrency:
    group: nexus-release-${{ github.ref }}
    cancel-in-progress: false
  ```

- Job `publish` additionally has:

  ```yaml
  concurrency:
    group: nexus-publish
    cancel-in-progress: false
  ```

`cancel-in-progress: false` everywhere ensures an in-flight delete/recreate is
never cancelled halfway. Workflow-level grouping serializes pushes to the
same ref and never cancels a queued or running release. The global
`nexus-publish` job group serializes versioned and rolling publishes across
different refs, so two `gh release` steps cannot interleave. GitHub keeps at
most one running and one pending job per group; a third pending publish
replaces the pending one while the running publish completes.

### 3.5 Permissions, tokens and retriggering

- Top-level workflow permission: `contents: read` only.
- Job `build` inherits `contents: read`; it has no write permission.
- Job `publish` sets `permissions: contents: write` and nothing else.
- The only credential is `GITHUB_TOKEN` (`${{ secrets.GITHUB_TOKEN }}`). No
  PAT, no custom secret, no `GH_PAT`, no repository secret is referenced.
- Fork pull requests receive a read-only token and no secrets; the `publish`
  condition excludes all `pull_request` events regardless.
- Tags, releases and release assets created with `GITHUB_TOKEN` do not
  trigger new workflow runs. Deleting and recreating tag `latest` therefore
  cannot cause a loop, and the workflow has no `release` trigger.
- Repository setting note (also in `docs/RELEASING.md`): the repository's
  Settings -> Actions -> General -> Workflow permissions should allow write
  access (the "Read and write permissions" option), or the organization
  policy must allow the job-level `contents: write` request. A fork PR still
  cannot write.

### 3.6 Reference workflow

The implementer may format this YAML but must keep the triggers, conditions,
permissions, action names, commands, artifact name, concurrency groups and
release commands:

```yaml
name: Release

on:
  push:
    branches: [master]
    tags: ['v*']
  pull_request:
    branches: [master]
  workflow_dispatch:

permissions:
  contents: read

concurrency:
  group: nexus-release-${{ github.ref }}
  cancel-in-progress: false

jobs:
  build:
    runs-on: windows-2022
    steps:
      - uses: actions/checkout@v4
      - uses: actions/setup-python@v5
        with:
          python-version: '3.x'
      - name: Run offline release tests
        run: python -m unittest discover -s tests/release -v
      - name: Configure (Release x64, MSVC)
        run: cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
      - name: Build all targets (Release)
        run: cmake --build build --config Release --parallel
      - name: Verify static MSVC runtime
        shell: pwsh
        run: |
          $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
          $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
          if (-not $vs) { throw "Visual Studio with MSVC not found" }
          $deps = cmd /c "`"$vs\Common7\Tools\VsDevCmd.bat`" -arch=x64 -no_logo >nul && dumpbin /dependents build\Release\nexus.exe"
          if ($LASTEXITCODE -ne 0) { throw "dumpbin failed" }
          $deps | Write-Output
          if ($deps | Select-String -Pattern 'VCRUNTIME|MSVCP|ucrtbase|api-ms-win-crt' -CaseSensitive:$false) {
            throw "nexus.exe depends on the dynamic MSVC runtime"
          }
      - name: Run CTest suites (Release)
        run: ctest --test-dir build -C Release --output-on-failure --no-tests=error
      - name: Package release
        run: python scripts/package_release.py --exe build/Release/nexus.exe --assets assets/floor --readme packaging/README.txt --out dist
      - name: Upload release artifact
        uses: actions/upload-artifact@v4
        with:
          name: release-dist
          path: dist/
          if-no-files-found: error

  publish:
    needs: build
    if: ${{ github.event_name == 'push' && (github.ref == 'refs/heads/master' || startsWith(github.ref, 'refs/tags/v')) }}
    runs-on: windows-2022
    permissions:
      contents: write
    concurrency:
      group: nexus-publish
      cancel-in-progress: false
    env:
      GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
      GH_REPO: ${{ github.repository }}
    steps:
      - uses: actions/download-artifact@v4
        with:
          name: release-dist
          path: dist
      - name: Update rolling latest release
        if: ${{ github.ref == 'refs/heads/master' }}
        shell: bash
        run: |
          set -euo pipefail
          gh release delete latest --yes --cleanup-tag || true
          gh api --method DELETE "repos/${GITHUB_REPOSITORY}/git/refs/tags/latest" >/dev/null 2>&1 || true
          gh release create latest dist/nexus.exe dist/nexus-windows-x64.zip dist/SHA256SUMS.txt \
            --target "${GITHUB_SHA}" \
            --title "Nexus latest build" \
            --notes "Rolling build of master at ${GITHUB_SHA}."
      - name: Publish versioned release
        if: ${{ startsWith(github.ref, 'refs/tags/v') }}
        shell: bash
        run: |
          set -euo pipefail
          tag="${GITHUB_REF_NAME}"
          if gh release view "$tag" >/dev/null 2>&1; then
            gh release upload "$tag" dist/nexus.exe dist/nexus-windows-x64.zip dist/SHA256SUMS.txt --clobber
          else
            gh release create "$tag" dist/nexus.exe dist/nexus-windows-x64.zip dist/SHA256SUMS.txt \
              --verify-tag \
              --title "Nexus ${tag}" \
              --notes "Release ${tag} from ${GITHUB_SHA}."
          fi
```

## 4. Static MSVC runtime

### 4.1 Exact change in `CMakeLists.txt`

Immediately after `project(nexus LANGUAGES C CXX)` and before
`include(cmake/dependencies.cmake)`, add exactly:

```cmake
# Static MSVC runtime (/MT /MTd) for every target, including FetchContent
# projects and tests, so nexus.exe runs without the VC++ Redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
```

`cmake_minimum_required(VERSION 3.30)` already makes CMP0091 NEW, so the
variable initializes the `MSVC_RUNTIME_LIBRARY` target property for every
target created afterwards. Because it is set before
`include(cmake/dependencies.cmake)`, this covers `nexus_core`, `nexus_ui`,
`nexus`, every `test_*` and fake executable, `imgui`, and the targets created
by `FetchContent_MakeAvailable` for raylib and its bundled GLFW.

GLFW's own `CMakeLists.txt` only sets `CMAKE_MSVC_RUNTIME_LIBRARY` when
`USE_MSVC_RUNTIME_LIBRARY_DLL` is OFF; that option defaults to ON on MSVC, so
GLFW does not override the parent setting. raylib sets no runtime option.
`cmake/dependencies.cmake` is unchanged.

No change to `/ENTRY:mainCRTStartup` is needed; the static CRT provides it.

### 4.2 Verification criterion

From a Visual Studio x64 developer environment:

```
dumpbin /dependents build\Release\nexus.exe
```

The dependency list must contain no name matching
`VCRUNTIME`, `MSVCP`, `ucrtbase`, or `api-ms-win-crt` (case-insensitive).
Only Windows system DLLs (for example `KERNEL32.dll`, `USER32.dll`,
`GDI32.dll`, `SHELL32.dll`, `dwmapi.dll`, `windowscodecs.dll`, `ole32.dll`)
may appear. The workflow enforces this in step "Verify static MSVC runtime"
using `vswhere` to locate `VsDevCmd.bat` and `dumpbin.exe`.

On a clean Windows 10/11 x64 machine that has no Visual C++ Redistributable
installed, extracting the zip and running `nexus.exe` must start the app
(or show the documented OpenGL 3.3 message on a machine without OpenGL 3.3)
without a missing-DLL dialog. This is an **inspect** check, backed by the
`dumpbin` output.

## 5. Packager: `scripts/package_release.py`

Python 3 standard library only. No network, no `gh`, no GitHub API, no
provider keys, no subprocess calls, no environment-variable reads. Imports
limited to standard modules such as `argparse`, `hashlib`, `pathlib`,
`shutil`, `sys`, `zipfile` and `os`. Executable both as a script and through
an importable `main`.

### 5.1 CLI

```
python scripts/package_release.py --exe <path> --assets <dir> --readme <path> --out <dir>
```

- `--exe`: required path to the built `nexus.exe`.
- `--assets`: required path to the assets folder (the repo uses
  `assets/floor`).
- `--readme`: required path to the packaged README source
  (the repo uses `packaging/README.txt`).
- `--out`: required output directory (the workflow uses `dist`).
- No positional arguments.
- `--help` prints usage and exits 0.
- Missing/unknown arguments are argparse errors and exit 2.
- Exit 0 on success; exit 1 on any validation or packaging error, with one
  line on stderr beginning `error: `.

### 5.2 Python interface (test seam)

```python
class PackageError(Exception):
    """Raised for a user-facing validation or packaging error."""

def package_release(exe: Path, assets_dir: Path, readme: Path, out_dir: Path) -> None:
    """Validate inputs, clean out_dir, write nexus.exe, zip and SHA256SUMS."""

def main(argv: list[str] | None = None) -> int:
    """Parse flags, call package_release, return 0 or 1."""
```

`if __name__ == "__main__": raise SystemExit(main())`. Tests use the CLI via
`subprocess.run([sys.executable, "scripts/package_release.py", ...])`; they
may also import `package_release` after putting the repo root on `sys.path`.

### 5.3 Validation rules and exact errors

Validation happens in this order and **before** `--out` is touched, so a
failed run never deletes existing files:

| Check | Condition | stderr line (exit 1) |
|---|---|---|
| exe missing | path does not exist or is not a regular file | `error: executable not found: <path>` |
| exe empty | file size is 0 | `error: executable is empty: <path>` |
| assets missing | path does not exist or is not a directory | `error: assets folder not found: <path>` |
| assets empty | no regular files under the folder, recursively | `error: assets folder has no files: <path>` |
| readme missing | path does not exist or is not a regular file | `error: readme not found: <path>` |
| readme empty | file size is 0 | `error: readme is empty: <path>` |
| out is a file | `--out` exists and is not a directory | `error: output path is not a directory: <path>` |
| out contains input | a resolved input path (exe, assets, readme) is equal to or inside resolved `--out` | `error: output directory contains an input: <path>` |

`<path>` is the path as the user passed it (for errors about inputs) or the
resolved output path (for the output errors). Asset files of zero bytes are
allowed and copied as-is; the assets folder is "empty" only when it contains
no regular files at all. Nested folders and hidden files are included.
Symlinked/directory entries are not required to be handled specially; collect
regular files with their relative paths.

All validation errors print exactly one `error: ...` line to stderr and write
nothing to stdout. Exit code 1.

### 5.4 Output directory and files

After validation succeeds, `--out` is created if missing and every existing
entry inside it (files, directories, hidden files) is removed so no stale
file remains. Exactly these three files are written:

1. `<out>/nexus.exe` — exact bytes of `--exe` (source filename is ignored;
   the output is always named `nexus.exe`).
2. `<out>/nexus-windows-x64.zip` — payload described in section 5.5.
3. `<out>/SHA256SUMS.txt` — checksums described in section 5.6.

`--out` itself is not removed, only its contents. If the output directory is
the repository root, the "contains an input" guard fails because `assets/`
and `packaging/README.txt` are inside it, so a mistyped `--out .` cannot
delete the repository.

On success the script prints one informational line to stdout:

```
packaged <out>/nexus-windows-x64.zip
```

(`<out>` is the value of `--out` as given.) Tests assert the exit code and
files, not that line.

### 5.5 Zip layout and determinism

The archive root has no wrapping directory. Entries are files only (no
explicit directory entries), with forward-slash paths:

- `README.txt` — exact bytes of `--readme`
- `assets/floor/<relative path>` — every regular file under `--assets`,
  preserving the folder's relative hierarchy, with `/` separators
- `nexus.exe` — exact bytes of `--exe`

Entries are written in ascending lexicographic order of their archive path
(ASCII/Unicode code-point order). For the normal layout this is:

```
README.txt
assets/floor/... (recursively sorted)
nexus.exe
```

Determinism rules:

- Every `ZipInfo` has `date_time = (1980, 1, 1, 0, 0, 0)` (the ZIP epoch),
  regardless of input file mtimes or the clock.
- `create_system = 0` and `external_attr = 0o644 << 16` are set explicitly so
  Windows and POSIX produce the same archive bytes.
- Compression is `zipfile.ZIP_DEFLATED` with `compresslevel=9`.
- No archive comment, no extra fields, no data descriptors.

Consequently, two runs with identical input bytes produce byte-identical
`nexus-windows-x64.zip` and `SHA256SUMS.txt` files, independent of input file
creation order or mtimes (same Python/zlib version).

### 5.6 Checksum file

`SHA256SUMS.txt` is UTF-8/ASCII with LF (`\n`) line endings, trailing LF, no
CR, no BOM. It lists the two downloadable files, sorted by filename, each as
64 lowercase hexadecimal characters, two spaces, the filename:

```
<sha256 of nexus-windows-x64.zip>  nexus-windows-x64.zip
<sha256 of nexus.exe>  nexus.exe
```

`nexus-windows-x64.zip` sorts before `nexus.exe` (`-` 0x2D < `.` 0x2E).
`SHA256SUMS.txt` does not list itself or the embedded `README.txt`. Use
`hashlib.sha256(...).hexdigest()`, never uppercase.

## 6. `packaging/README.txt`

A UTF-8 text file (LF line endings) copied into the zip unchanged as
`README.txt`. It is the user-facing readme for the downloadable build. It
must explain:

- **Requirements and run:** Windows 10 or Windows 11, 64-bit, OpenGL 3.3;
  no installer and no admin rights; no Visual C++ Redistributable needed
  because `nexus.exe` uses the static MSVC runtime. Extract the zip, keep the
  layout, run `nexus.exe`.
- **Assets:** keep the bundled `assets/floor` folder next to `nexus.exe`; the
  app looks for `assets/floor` in the executable's folder and up to five
  parent folders; without the assets the floor is empty but the app still
  starts.
- **Provider CLIs and keys:** the app drives external provider CLIs and does
  not bundle them.
  - Claude: install Claude Code so `claude.exe` is on `PATH` (or configure
    `exe` in settings); sign in through the Claude CLI; it uses the user's
    Claude login.
  - Codex: install Codex CLI so `codex.exe` is on `PATH` (or configure
    `exe`); the app also finds it under the VS Code extension folder or
    `%LOCALAPPDATA%\OpenAI\Codex\bin`.
  - DeepSeek: uses the Claude CLI with the DeepSeek base URL and model
    `deepseek-flash`; set the `DEEPSEEK_API_KEY` environment variable (User or
    Machine variable, or process environment).
  - Keys are read from the environment and never stored in `config.json`;
    settings live in `%LOCALAPPDATA%\Nexus\config.json`.
- **Unsigned executable / SmartScreen:** `nexus.exe` is not code-signed.
  Windows SmartScreen may show "Windows protected your PC"; choose
  "More info" then "Run anyway". Verify downloads against `SHA256SUMS.txt`
  (`Get-FileHash -Algorithm SHA256 nexus-windows-x64.zip` or `certutil
  -hashfile nexus-windows-x64.zip SHA256`).

Static tests require these tokens (case-sensitive unless noted):
`Windows 10`, `Windows 11`, `nexus.exe`, `assets/floor`, `Claude`, `Codex`,
`DeepSeek`, `claude.exe`, `codex.exe`, `DEEPSEEK_API_KEY`, `config.json`,
`SmartScreen`, `More info`, `SHA256SUMS.txt`, `static`. The implementer may
add more detail; these tokens must remain.

## 7. `docs/RELEASING.md`

A maintainer guide covering, with these exact links and commands:

1. **What is published.**
   - Rolling release tag `latest` on every push to `master`, with stable
     unauthenticated download URLs:
     - `https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip`
     - `https://github.com/Iurikon/nexus/releases/latest/download/nexus.exe`
     - `https://github.com/Iurikon/nexus/releases/latest/download/SHA256SUMS.txt`
   - Versioned releases on `v*` tags, e.g. tag `v0.1.0` with assets at
     `https://github.com/Iurikon/nexus/releases/download/v0.1.0/nexus-windows-x64.zip`
     and `.../nexus.exe` (and `SHA256SUMS.txt`).
   - `pull_request` and `workflow_dispatch` runs build, test and package but
     never publish.
   - Note that a published versioned release can become GitHub's latest until
     the next `master` push recreates `latest`; asset names are identical, so
     the `/releases/latest/download/...` URLs stay valid.
2. **Activation.**
   - Commit the pipeline files and push `master`; that first push runs the
     workflow and creates/updates the `latest` release. Show the activation
     commands, e.g.:

     ```
     git add .github/workflows/release.yml scripts/package_release.py packaging/README.txt tests/release docs/RELEASING.md CMakeLists.txt .gitignore
     git commit -m "Add GitHub Actions release pipeline"
     git push origin master
     ```

     Include the wording that committing and pushing to `master` activates
     latest publishing and that the repository must be public
     (Settings -> General -> Visibility) for unauthenticated downloads.
   - Repository/workflow token permission note: set Settings -> Actions ->
     General -> Workflow permissions to "Read and write permissions" (or make
     sure the organization allows the job-level `contents: write`); the
     workflow declares top-level `contents: read` and job `publish`
     `contents: write`, uses only `GITHUB_TOKEN`, and needs no PAT or custom
     secret. Fork PRs get a read-only token and never publish. Tags/releases
     created with `GITHUB_TOKEN` do not trigger further workflow runs.
   - Public-repository note: if the repository is private, the download URLs
     require authentication; make the repository public for anonymous
     downloads.
3. **Tag procedure.**

   ```
   git switch master
   git pull --ff-only
   git tag v0.1.0
   git push origin v0.1.0
   ```

   Every `v*` tag push builds, tests and creates a versioned GitHub Release
   (`v0.1.0` is the example). Pushing a tag created by GitHub Actions would
   not retrigger workflows, but tags pushed by a user do.
4. **Local reproduction.** CI-equivalent commands from the repository root
   (Windows, MSVC, CMake >= 3.30, Python 3):

   ```
   python -m unittest discover -s tests/release -v
   cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
   cmake --build build --config Release --parallel
   ctest --test-dir build -C Release --output-on-failure --no-tests=error
   python scripts/package_release.py --exe build/Release/nexus.exe --assets assets/floor --readme packaging/README.txt --out dist
   ```

   Note the local preset uses `Visual Studio 18 2026` (`cmake --preset msvc`,
   `cmake --build --preset release`, `ctest --preset release`), while CI uses
   `Visual Studio 17 2022`; both produce `build/Release/nexus.exe`. Note that
   `python -m unittest discover -s tests/release -v` and packaging are
   offline. Verify the static runtime with `dumpbin /dependents
   build\Release\nexus.exe` from a Visual Studio x64 prompt (no VCRUNTIME or
   MSVCP DLLs). Verify checksums with `Get-FileHash -Algorithm SHA256` or
   `certutil -hashfile dist\nexus-windows-x64.zip SHA256`.
5. **Rolling release update detail.** Explain that `master` pushes delete and
   recreate tag `latest` using `gh release delete latest --yes
   --cleanup-tag` and `gh release create latest ... --target <sha>`, that
   publishing jobs are serialized, and that `dist/` is ignored by git.

Static tests require these tokens in `docs/RELEASING.md`: `git tag v0.1.0`,
`git push origin v0.1.0`, `git push origin master`,
`https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip`,
`https://github.com/Iurikon/nexus/releases/latest/download/nexus.exe`,
`Visual Studio 17 2022`, `Visual Studio 18 2026`,
`python -m unittest discover -s tests/release -v`,
`python scripts/package_release.py`, `--cleanup-tag`, `Workflow permissions`,
`GITHUB_TOKEN`, `public`, `SHA256SUMS.txt`, `dumpbin /dependents`.

## 8. Offline test suite: `tests/release/`

- Location: `tests/release/`.
- Python 3 standard library only (`unittest`, `tempfile`, `subprocess`,
  `pathlib`, `zipfile`, `hashlib`, `re`, `ast`, `sys`, `os`, `shutil`).
- Runnable from the repository root exactly as:

  ```
  python -m unittest discover -s tests/release -v
  ```

- No network, no `gh`, no GitHub API, no real provider, no provider keys,
  no reading of user registry/app data. Tests use temporary directories.
- Tests may invoke `scripts/package_release.py` with
  `subprocess.run([sys.executable, ...], capture_output=True, text=True, timeout=30)`.
- They do not call CMake, MSVC, `dumpbin`, or GitHub; those are workflow
  steps or inspect checks.
- Repo root is `Path(__file__).resolve().parents[2]`. Do not rely on the
  current working directory.
- No `__init__.py` is required; `unittest discover` loads files matching
  `test*.py`. CMake's globs only pick up `tests/test_*.cpp` and
  `tests/fakes/*.cpp`, so `tests/release` does not change CTest.

Suggested files:

- `tests/release/test_package_release.py` — packaging CLI cases P1-P13.
- `tests/release/test_workflow_contract.py` — static cases W1-W12.

`test_workflow_contract.py` must parse the workflow/CMake/docs as text
(stdlib only, no PyYAML). Prefer regular expressions that tolerate spacing
and quoting variations, and assert the exact tokens/commands listed in the
done checks.

## 9. Done checks

Every check below is a test in `tests/release/` unless marked **inspect**.

### 9.1 Packaging (`test_package_release.py`)

| ID | Input | Expected |
|---|---|---|
| P1 | valid exe `b"MZ-exe"`, assets `floor/manifest.json` = `b"{}"`, `floor/sub/tile.png` = `b"PNG"`, readme `b"The Nexus\n"`, empty out dir | exit 0; out contains exactly `nexus.exe`, `nexus-windows-x64.zip`, `SHA256SUMS.txt`; `nexus.exe` bytes equal; zip `namelist()` exactly `["README.txt", "assets/floor/manifest.json", "assets/floor/sub/tile.png", "nexus.exe"]`; each entry's bytes match; `README.txt` in zip equals readme bytes |
| P2 | result of P1 | `SHA256SUMS.txt` equals `<sha256(zip)>  nexus-windows-x64.zip\n<sha256(exe)>  nexus.exe\n`; every line matches `^[0-9a-f]{64}  (nexus-windows-x64\.zip|nexus\.exe)$`; no CR, trailing LF, no self/README entry |
| P3 | `--exe` path does not exist | exit 1; stderr has `error: executable not found: <path>`; out dir not created |
| P4 | `--assets` path does not exist (or is a file) | exit 1; stderr has `error: assets folder not found: <path>`; no outputs |
| P5 | `--readme` path does not exist | exit 1; stderr has `error: readme not found: <path>`; no outputs |
| P6 | assets folder exists but contains no files (including only empty subdirectories) | exit 1; stderr has `error: assets folder has no files: <path>`; no outputs |
| P7 | exe file is 0 bytes; separately readme file is 0 bytes | exit 1; `error: executable is empty: <path>` / `error: readme is empty: <path>` |
| P8 | out dir pre-populated with `stale.txt`, `old/keep.bin`, and an old `nexus.exe`; then valid P1 run | exit 0; out contains only the three outputs; `stale.txt` and `old/` gone; `nexus.exe` is the new input |
| P9 | run P1 twice into two different empty out dirs, reversing file creation order and setting different mtimes | both exit 0; `nexus-windows-x64.zip` bytes identical; `SHA256SUMS.txt` bytes identical; every zip entry has `date_time == (1980, 1, 1, 0, 0, 0)`; `namelist()` is sorted |
| P10 | out path is an existing regular file; separately out contains the exe or assets or readme | exit 1; `error: output path is not a directory: <path>` / `error: output directory contains an input: <path>`; inputs unchanged |
| P11 | a zero-byte file `assets/floor/empty.dat` | exit 0; zip contains `assets/floor/empty.dat` with 0 bytes |
| P12 | missing required flag, e.g. omit `--out` | exit 2 (argparse usage error); no outputs |
| P13 | static source check of `scripts/package_release.py` | imports only stdlib; AST import set contains none of `urllib`, `http`, `socket`, `subprocess`, `requests`, `ssl`, `ftplib`, `smtplib`; source contains no `gh` invocation; module exposes `PackageError`, `package_release`, `main` |
| P14 | `--out` is `repo_root` (or an ancestor containing inputs) with inputs under it | exit 1; `error: output directory contains an input: <path>`; no existing repo files deleted |

### 9.2 Workflow and repository contracts (`test_workflow_contract.py`)

| ID | Input | Expected |
|---|---|---|
| W1 | read `.github/workflows/release.yml` | file exists; has `push` with `branches` including `master` and `tags` including `v*`; has `pull_request` with `branches` including `master`; has `workflow_dispatch`; contains no `pull_request_target` |
| W2 | workflow permissions and credentials | top-level `permissions` sets `contents: read`; job `publish` sets `contents: write`; no other `contents: write`; only secret reference is `secrets.GITHUB_TOKEN` (or `github.token`); no `PAT`, `GH_PAT`, or other `secrets.*` |
| W3 | workflow build job | `runs-on: windows-2022`; contains `python -m unittest discover -s tests/release -v` before the `cmake -S . -B build` configure; configure contains `-G "Visual Studio 17 2022"` and `-A x64`; build contains `--config Release`; CTest contains `ctest --test-dir build -C Release` and `--output-on-failure`; package contains the exact flags `--exe build/Release/nexus.exe --assets assets/floor --readme packaging/README.txt --out dist`; does not invoke `cmake --preset` |
| W4 | artifact seam | upload step uses `actions/upload-artifact` with `name: release-dist`, `path: dist/`, `if-no-files-found: error`; download step uses `actions/download-artifact` with `name: release-dist`, `path: dist` |
| W5 | publish gating | publish job has `needs: build`, an `if` containing both `github.event_name == 'push'` and `github.ref == 'refs/heads/master'` and `startsWith(github.ref, 'refs/tags/v')`; therefore no publish for `pull_request` or `workflow_dispatch`; publish has `permissions` block with `contents: write` only |
| W6 | publish commands | latest step contains `gh release delete latest --yes --cleanup-tag` and `gh release create latest` with `dist/nexus.exe`, `dist/nexus-windows-x64.zip`, `dist/SHA256SUMS.txt` and `--target`; version step contains `gh release create "$tag"` and `--verify-tag` and no `--cleanup-tag`; both steps use `shell: bash`; job env has `GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}` and `GH_REPO: ${{ github.repository }}` |
| W7 | concurrency | workflow has `concurrency` with a group containing `${{ github.ref }}` and `cancel-in-progress: false`; publish job has `concurrency` group `nexus-publish` and `cancel-in-progress: false` |
| W8 | static runtime | `CMakeLists.txt` contains a `set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")` line and it appears before `include(cmake/dependencies.cmake)`; workflow contains `dumpbin /dependents`, `VCRUNTIME`, and `MSVCP` in its verification step |
| W9 | `.gitignore` | contains a line `dist/`; still contains `build/` and `.deps/` |
| W10 | `packaging/README.txt` | exists and contains the tokens listed in section 6 |
| W11 | `docs/RELEASING.md` | exists and contains the tokens listed in section 7 |
| W12 | offline tests themselves | tests contain no HTTP/network client usage and no `gh` invocation; no reference to real provider keys; test run does not require the network or any environment secret |

### 9.3 Inspect checks (need a real GitHub run or a clean machine)

| ID | Evidence to look at | Expected |
|---|---|---|
| I1 | First push to `master`; Actions run log and release page | `build` runs offline tests, configures with VS 17 2022 x64, builds, passes `dumpbin`, passes every CTest suite in Release, packages, uploads artifact; `publish` runs; release `latest` exists with `nexus.exe`, `nexus-windows-x64.zip`, `SHA256SUMS.txt`; tag `latest` points at the pushed commit |
| I2 | Anonymous fetch of the two stable URLs | `curl -L -I https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip` and `.../nexus.exe` return 200 without credentials (repository is public) |
| I3 | Push `git tag v0.1.0 && git push origin v0.1.0`; Actions run and release page | `build` passes; a versioned release `v0.1.0` is created with the three assets; pushing the tag creates exactly one workflow run (no extra run from the release/tag created by `GITHUB_TOKEN`) |
| I4 | Open a PR and run `workflow_dispatch` on `master` | `build` runs and succeeds; `publish` is skipped; no release or tag changes |
| I5 | Fork PR | workflow runs read-only; no secrets; `publish` skipped; no write attempted |
| I6 | Clean Windows 10/11 x64 VM without VC++ Redistributable | extracted zip; `nexus.exe` opens the app window (or reports missing OpenGL 3.3) with no missing-DLL dialog; `assets/floor` sprites render; SmartScreen warning can be bypassed via More info -> Run anyway |
| I7 | `gh release view latest` after a `v*` release and after the next `master` push | after the `v*` release, latest points to the versioned release; after the next `master` push, `latest` is recreated and is again the latest release |
| I8 | Two rapid `master` pushes | publish steps run one at a time; the first is not cancelled mid-delete; the final `latest` contains assets from the newer commit |

## 10. Work split and order

- **test-writer (`t2`)** owns `tests/release/` only. Write
  `tests/release/test_package_release.py` and
  `tests/release/test_workflow_contract.py` from sections 5, 6, 7, 8 and 9.
  Tests may start immediately; they will fail until the implementer creates
  the files. Do not create or edit implementation files.
- **implementer (`t3`)** owns:
  - `scripts/package_release.py`
  - `packaging/README.txt`
  - `docs/RELEASING.md`
  - `CMakeLists.txt` (only the static-runtime insertion)
  - `.gitignore` (add `dist/`)
  - `.github/workflows/release.yml`
  Build the packager, README, docs, CMake line and gitignore first, then the
  workflow, then run `python -m unittest discover -s tests/release -v` from
  the repo root until it passes. Do not edit `tests/release/`; if a test
  appears wrong, report it rather than changing it.
- **designer** owns `docs/design/release-pipeline.md` only.
- Build and test can run in parallel; the implementer's acceptance gate is
  the offline test command, since no one may publish during this task.
- **Out of scope:** code signing, installers, ARM64, non-Windows builds,
  dependency caching, build matrices, auto-generated version tags, changing
  application code or existing C++ tests, and committing/pushing/tagging
  release artifacts from this task.

## 11. Settled choices and open questions

No open questions remain. The settled choices are:

- `windows-2022` + `Visual Studio 17 2022` x64 because the hosted runner
  ships CMake >= 3.30 and MSVC without needing local VS 2026.
- Static `/MT`+`/MTd` runtime in the root `CMakeLists.txt` before
  `FetchContent`, verified by `dumpbin`.
- Rolling `latest` is updated by deleting and recreating the release (and tag)
  on every `master` push; versioned releases are idempotent creates/uploads.
- `GITHUB_TOKEN` only, top-level `contents: read`, `publish` `contents: write`.
- The offline tests run before compilation on every trigger.
- The repository must be public for the documented anonymous download URLs;
  this is an activation prerequisite, not a workflow option.
