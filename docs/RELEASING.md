# Releasing Nexus

This guide explains how the multi-platform GitHub Actions release pipeline
works, how to cut a release, what to do if a job fails, and how to reproduce
the Windows build locally.

## 1. Tag naming and triggers

A release run starts **only** when a tag matching `vMAJOR.MINOR.PATCH`
(for example `v0.0.3`) is pushed. Nothing else starts the workflow: no branch
pushes, no pull requests, and no manual runs.

- **Why `v`:** GitHub enforces no tag naming policy. `vMAJOR.MINOR.PATCH` is
  the usual semantic versioning convention, and this workflow requires a
  lowercase `v` (`v[0-9]+.[0-9]+.[0-9]+`).
- **On `master` only:** The `version` job checks that the tagged commit is an
  ancestor of `origin/master` and fails otherwise. Always push `master` first.
- **Version without `v` inside packages:** The `version` job strips the leading
  `v` and validates the plain version (`0.0.3`). `NEXUS_VERSION`,
  `nexus --version` (`nexus 0.0.3`), and Linux package filenames stay without
  `v`. The GitHub Release and its download URLs use the tag with `v`.
- **First published release:** Tags `v0.0.1` and `v0.0.2` already exist without
  a GitHub Release, so the first published release is `v0.0.3`.

## 2. What is published

Every published release contains eight assets, created only after all platform
jobs succeed:

| Platform | Asset |
|---|---|
| Windows x64 (standalone exe) | `nexus.exe` |
| Windows x64 (zip with assets, README and licence) | `nexus-windows-x64.zip` |
| macOS Apple silicon | `nexus-macos-arm64.zip` |
| macOS Intel | `nexus-macos-x64.zip` |
| Debian 13 (amd64) | `nexus_<version>-1_amd64.deb` |
| Fedora 44 (x86_64) | `nexus-<version>-1.fc44.x86_64.rpm` |
| Arch Linux (x86_64) | `nexus-<version>-1-x86_64.pkg.tar.zst` |
| Checksums for all seven packages | `SHA256SUMS.txt` |

The zips contain the licence as `LICENSE.txt`. The Linux packages install it as
`/usr/share/licenses/nexus/LICENSE` and `/usr/share/doc/nexus/copyright`. Every
package also has `THIRD-PARTY-LICENSES.txt` (Linux: in `/usr/share/licenses/nexus`).
Update that file whenever `cmake/dependencies.cmake` changes; a release test checks
the library versions.

Versioned download URLs use the tag with `v`:

- `https://github.com/Iurikon/nexus/releases/download/v0.0.3/<asset>`

Because the Windows and macOS filenames omit the version number, their stable
latest-release URLs stay fixed across releases:

- `https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip`
- `https://github.com/Iurikon/nexus/releases/latest/download/nexus.exe`
- `https://github.com/Iurikon/nexus/releases/latest/download/nexus-macos-arm64.zip`
- `https://github.com/Iurikon/nexus/releases/latest/download/nexus-macos-x64.zip`
- `https://github.com/Iurikon/nexus/releases/latest/download/SHA256SUMS.txt`

The app must build and package on every platform. The C++ tests run too, but a
failure there does not stop the release (`continue-on-error`): inspect the
`Build the tests` and `Test` steps of each job in the run.

## 3. Repository visibility and permissions

- **Visibility:** If the repository is private, release download URLs require
  GitHub authentication and macOS runner minutes cost more. Consider making the
  repository public (Settings -> General -> Visibility) before publishing.
- **Permissions:** The workflow sets `contents: read` at the top level and
  requests `contents: write` only in the `publish` job. It uses only
  `GITHUB_TOKEN` (no PAT or custom secret). Make sure Settings -> Actions ->
  General -> Workflow permissions allows job-level `contents: write`.

## 4. How to release (for example `v0.0.3`)

1. **Commit and push `master` first.** Make sure all source, asset, theme,
   packaging and test changes are on `master` and pushed to `origin`:
   ```
   git switch master
   git pull --ff-only
   git push origin master
   ```
2. **Create and push the tag `v0.0.3`.** You can do this either in The Nexus or
   with git:
   - **From The Nexus:** open the **Source Control** panel, click **Tags**,
     create `v0.0.3` on the pushed commit, then click **Push** and confirm.
   - **With git:**
     ```
     git tag v0.0.3
     git push origin v0.0.3
     ```
3. **Verify the release.** Wait for every platform job and `publish` to finish,
   then check that `Nexus 0.0.3` (tag `v0.0.3`) has all eight assets and that
   `sha256sum -c SHA256SUMS.txt` passes on the downloaded files.

## 5. If a job fails

- **Flaky or transient failure** (runner glitch, network hiccup): re-run the
  failed job in the GitHub Actions UI. If `publish` runs again on the same tag,
  `gh release upload --clobber` replaces the release assets in place.
- **Code or packaging fix:** fix the problem on `master`, push `master`, and
  tag the **next** version (for example `v0.0.4`). **Never delete, move, or
  force-push a tag that has already been pushed.**

## 6. Unsigned builds (Windows and macOS)

Neither the Windows nor the macOS build is signed with a paid certificate:

- **Windows (SmartScreen):** `nexus.exe` is unsigned. Windows SmartScreen may
  show "Windows protected your PC". Choose **More info**, then **Run anyway**.
- **macOS (Gatekeeper):** `Nexus.app` is signed ad hoc and not notarized. macOS
  blocks the first launch. Open **System Settings > Privacy & Security** and
  choose **Open Anyway**.

Users can verify every download against `SHA256SUMS.txt`:

- Windows PowerShell: `Get-FileHash -Algorithm SHA256 nexus-windows-x64.zip`
- macOS: `shasum -a 256 nexus-macos-arm64.zip`
- Linux: `sha256sum -c --ignore-missing SHA256SUMS.txt`

## 7. Local reproduction (Windows)

Run the offline release contract tests and package a local build from the
repository root:

```
python -m unittest discover -s tests/release -v
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DNEXUS_VERSION=0.0.0
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure --no-tests=error
python scripts/package_release.py windows --exe build/Release/nexus.exe --assets assets/floor --themes assets/themes --readme packaging/README.txt --license LICENSE --notices THIRD-PARTY-LICENSES.txt --out dist
```

CI uses `Visual Studio 17 2022` on `windows-2022`. Local development on this
machine uses `Visual Studio 18 2026` (via `build/t1-core` or the `msvc`
preset).

Verify the static MSVC runtime from a Visual Studio x64 developer prompt:

```
dumpbin /dependents build\Release\nexus.exe
```

The output must contain no `VCRUNTIME`, `MSVCP`, `ucrtbase` or `api-ms-win-crt`
entries.
