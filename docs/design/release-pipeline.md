# Release pipeline: the Windows package

The release pipeline is specified in
[releases-ports-scores.md](releases-ports-scores.md), section 2: triggers, jobs,
runners, versions, packages of every platform, publishing and their done checks.
This file keeps the details of the Windows package that did not change. If the two
differ, that file wins.

## 1. Decisions at a glance

| Decision | Choice |
|---|---|
| Release | only by pushing a tag `vMAJOR.MINOR.PATCH` (lowercase `v`) on `master`; `v0.0.1` and `v0.0.2` have no release, so the first published one is `v0.0.3` |
| Triggers | push of tags `v[0-9]+.[0-9]+.[0-9]+` only; no manual run, no branch push, no pull request |
| Platforms | Windows x64, macOS arm64 and x64, Debian, Fedora, Arch |
| Windows runner | `windows-2022`, generator `Visual Studio 17 2022`, `-A x64` |
| Local preset | `CMakePresets.json` is **not** used by CI: it names `Visual Studio 18 2026` |
| MSVC runtime | Static (`/MT` Release, `/MTd` Debug) for every target, section 4 |
| Packaging | `scripts/package_release.py`, Python 3 standard library only |
| Offline tests | `tests/release/`, stdlib `unittest`, run before any build |
| C++ tests | built and run on every platform, but only reported (`continue-on-error`); the build of `nexus` and the packaging are the gate |
| Publishing | one job, after all platforms succeeded, `GITHUB_TOKEN` only |

There is no rolling `latest` release any more, and no run for a push to `master`, a
pull request, or a manual trigger.

## 2. Modules, interfaces and seams

| Module | Interface | What lives behind it |
|---|---|---|
| `scripts/package_release.py` | its command line | validation, cleaning, deterministic zips, checksums |
| `CMakeLists.txt` | `NEXUS_VERSION`, `CMAKE_MSVC_RUNTIME_LIBRARY` | version and static runtime of every target |
| `cmake/packaging.cmake` | `cmake --install`, `cpack` | install layout, Linux packages |
| `packaging/` | text files and `PKGBUILD` | what users read, and the Arch package |

The tests call the packager through its command line with temporary files and read what
it writes. Artifacts are the seam between the platform jobs and `publish`, the only job
that may write to GitHub.

## 3. Workflow contract

See `releases-ports-scores.md` section 2.3.

## 4. Static MSVC runtime

### 4.1 Exact change in `CMakeLists.txt`

Immediately after the `project(nexus ...)` line and before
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
python scripts/package_release.py windows --exe <path> --assets <dir> --themes <dir> --readme <path> --license <path> --notices <path> --out <dir>
```

- `--exe`: required path to the built `nexus.exe`.
- `--assets`: required path to the assets folder (the repo uses
  `assets/floor`).
- `--themes`: required path to the themes folder (the repo uses
  `assets/themes`).
- `--readme`: required path to the packaged README source
  (the repo uses `packaging/README.txt`).
- `--license`: required path to the licence text (the repo uses `LICENSE`).
- `--notices`: required path to the third-party licences (the repo uses
  `THIRD-PARTY-LICENSES.txt`).
- `--out`: required output directory (the workflow uses `dist`).
- `windows` is one of four commands; `check-version`, `macos` and `collect`
  are in `releases-ports-scores.md` section 2.4.
- `--help` prints usage and exits 0.
- Missing/unknown arguments are argparse errors and exit 2.
- Exit 0 on success; exit 1 on any validation or packaging error, with one
  line on stderr beginning `error: `.

### 5.2 Python interface (test seam)

The functions are listed in `releases-ports-scores.md` section 2.4. The one for
Windows is `package_windows(exe, assets_dir, themes_dir, readme, license_file, notices, out_dir)`.

`if __name__ == "__main__": raise SystemExit(main())`. Tests use the CLI via
`subprocess.run([sys.executable, "scripts/package_release.py", ...])`; they
may also import the module after putting the repo root on `sys.path`.

### 5.3 Validation rules and exact errors

Validation happens in this order and **before** `--out` is touched, so a
failed run never deletes existing files:

| Check | Condition | stderr line (exit 1) |
|---|---|---|
| exe missing | path does not exist or is not a regular file | `error: executable not found: <path>` |
| exe empty | file size is 0 | `error: executable is empty: <path>` |
| assets missing | path does not exist or is not a directory | `error: assets folder not found: <path>` |
| assets empty | no regular files under the folder, recursively | `error: assets folder has no files: <path>` |
| themes missing | path does not exist or is not a directory | `error: themes folder not found: <path>` |
| themes empty | no regular files under the folder, recursively | `error: themes folder has no files: <path>` |
| readme missing | path does not exist or is not a regular file | `error: readme not found: <path>` |
| readme empty | file size is 0 | `error: readme is empty: <path>` |
| license missing | path does not exist or is not a regular file | `error: license not found: <path>` |
| license empty | file size is 0 | `error: license is empty: <path>` |
| notices missing | path does not exist or is not a regular file | `error: notices not found: <path>` |
| notices empty | file size is 0 | `error: notices is empty: <path>` |
| out is a file | `--out` exists and is not a directory | `error: output path is not a directory: <path>` |
| out contains input | a resolved input path (exe, assets, themes, readme, license, notices) is equal to or inside resolved `--out` | `error: output directory contains an input: <path>` |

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
file remains. Exactly these two files are written:

1. `<out>/nexus.exe` — exact bytes of `--exe` (source filename is ignored;
   the output is always named `nexus.exe`).
2. `<out>/nexus-windows-x64.zip` — payload described in section 5.5.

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

- `LICENSE.txt` — exact bytes of `--license`
- `README.txt` — exact bytes of `--readme`
- `THIRD-PARTY-LICENSES.txt` — exact bytes of `--notices`
- `assets/floor/<relative path>` — every regular file under `--assets`,
  preserving the folder's relative hierarchy, with `/` separators
- `assets/themes/<relative path>` — the same for `--themes`
- `nexus.exe` — exact bytes of `--exe`

Entries are written in ascending lexicographic order of their archive path
(ASCII/Unicode code-point order). For the normal layout this is:

```
LICENSE.txt
README.txt
THIRD-PARTY-LICENSES.txt
assets/floor/... (recursively sorted)
assets/themes/... (recursively sorted)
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
`nexus-windows-x64.zip` files, independent of input file
creation order or mtimes (same Python/zlib version).

### 5.6 Checksum file

The `windows` command writes none. The `collect` command writes the one
`SHA256SUMS.txt` of a release, over the packages of all platforms.

## 6. `packaging/README.txt`

A UTF-8 text file (LF line endings) copied into the Windows zip unchanged as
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

A short guide for maintainers. It covers: tag naming (`vMAJOR.MINOR.PATCH` with a
required lowercase `v`, stripped for packages and kept for the GitHub Release;
`v0.0.1` and `v0.0.2` have no release, so the first published one is `v0.0.3`); the
eight assets of a release and their addresses; pushing `master` before creating and
pushing the tag (`git push origin master`, `git tag v0.0.3`, `git push origin v0.0.3`,
or the Source Control window); what to do if a job fails (re-run a flaky job; make the
next tag for a code fix, never move a pushed tag); the local build and packaging
commands; the token permission; that a private repository needs a sign-in for
downloads; the warnings of SmartScreen and macOS.

Static tests require these tokens: `vMAJOR.MINOR.PATCH`, `git push origin master`,
`git tag v0.0.3`, `git push origin v0.0.3`, `NEXUS_VERSION`, `Visual Studio 17 2022`,
`Visual Studio 18 2026`, `python -m unittest discover -s tests/release -v`,
`python scripts/package_release.py windows`, `GITHUB_TOKEN`, `SHA256SUMS.txt`,
`dumpbin /dependents`. They also verify that `docs/RELEASING.md` has no manual
trigger instructions and no `git tag 0.` commands.

## 8. Offline test suite: `tests/release/`

- Python 3 standard library only. Run from the repository root:
  `python -m unittest discover -s tests/release -v`
- No network, no `gh`, no GitHub API, no provider, no keys. Temporary folders only.
- Tests may start `scripts/package_release.py` with
  `subprocess.run([sys.executable, ...], capture_output=True, text=True, timeout=30)`.
  They do not call CMake, a compiler or `dumpbin`.
- The repository root is `Path(__file__).resolve().parents[2]`.
- `test_workflow_contract.py` reads the workflow, CMake and documents as text, without
  PyYAML, and tolerates differences in spacing and quoting.
- They run on Windows and on Linux.

## 9. Done checks

Checks B1 to B15 of `releases-ports-scores.md` replace the old W and I checks. B9 refers
to these cases of the `windows` command. Every call also has a themes folder with
`nerazim/a.png`.

| ID | Input | Expected |
|---|---|---|
| P1 | exe `b"MZ-exe"`, assets `manifest.json` = `b"{}"` and `sub/tile.png` = `b"PNG"`, readme `b"The Nexus\n"`, empty out | exit 0; out has exactly `nexus.exe` and `nexus-windows-x64.zip`; names in the zip exactly `README.txt`, `assets/floor/manifest.json`, `assets/floor/sub/tile.png`, `assets/themes/nerazim/a.png`, `nexus.exe`; all bytes match |
| P3 | exe does not exist | exit 1; `error: executable not found: <path>`; out is not made |
| P4 | assets, then themes, does not exist or is a file | exit 1; `error: assets folder not found: <path>`, `error: themes folder not found: <path>` |
| P5 | readme does not exist | exit 1; `error: readme not found: <path>` |
| P6 | assets, then themes, has only empty folders | exit 1; `error: assets folder has no files: <path>`, `error: themes folder has no files: <path>` |
| P7 | exe, then readme, has 0 bytes | exit 1; `error: executable is empty: <path>`, `error: readme is empty: <path>` |
| P8 | out has `stale.txt`, `old/keep.bin` and an old `nexus.exe` | exit 0; only the two outputs are left |
| P9 | P1 twice, other order of creation and other times | the zips are byte for byte the same; every date is 1980-01-01 |
| P10 | out is a file; out contains an input | exit 1; the texts of 5.3; inputs unchanged |
| P11 | an asset with 0 bytes | exit 0; it is in the zip with 0 bytes |
| P12 | `--out` or `--themes` is left out | exit 2; nothing is written |
| P13 | the source of the packager | only stdlib imports; none of `urllib`, `http`, `socket`, `subprocess`, `requests`, `ssl`, `ftplib`, `smtplib`; no call of `gh` |
| P14 | `--out` is a folder above the inputs | exit 1; nothing is deleted |

Further static checks: the runtime line of section 4.1 stands before
`include(cmake/dependencies.cmake)`, and the workflow has `dumpbin /dependents`, `VCRUNTIME`
and `MSVCP`; `.gitignore` has `dist/`, `build/`, `.deps/` and `__pycache__/`;
`packaging/README.txt` has the tokens of section 6 and no CR.

Inspect: on a clean Windows 10 or 11 without the VC++ Redistributable the extracted app
starts, shows the floor, and SmartScreen can be passed as the readme says.

## 10. Ownership

See `releases-ports-scores.md` section 7.
