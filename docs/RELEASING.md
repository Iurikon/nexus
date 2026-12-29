# Releasing Nexus

This guide explains how the multi-platform GitHub Actions release pipeline
works, how to cut a release such as `0.0.1`, how to run a build without
publishing, and how to reproduce the Windows build locally.

## 1. What is published

A release is created **only** when a version tag `MAJOR.MINOR.PATCH` (without a
leading `v`, for example `0.0.1`) is pushed. There is no rolling `latest`
release and no build on branch pushes or pull requests.

Every published release contains eight assets, created only after all platform
jobs succeed:

| Platform | Asset |
|---|---|
| Windows x64 (standalone exe) | `nexus.exe` |
| Windows x64 (zip with assets and README) | `nexus-windows-x64.zip` |
| macOS Apple silicon | `nexus-macos-arm64.zip` |
| macOS Intel | `nexus-macos-x64.zip` |
| Debian 13 (amd64) | `nexus_<version>-1_amd64.deb` |
| Fedora 44 (x86_64) | `nexus-<version>-1.fc44.x86_64.rpm` |
| Arch Linux (x86_64) | `nexus-<version>-1-x86_64.pkg.tar.zst` |
| Checksums for all seven packages | `SHA256SUMS.txt` |

Versioned download URLs have the form:

- `https://github.com/Iurikon/nexus/releases/download/0.0.1/<asset>`

Because the Windows and macOS filenames omit the version number, their stable
latest-release URLs stay fixed across releases:

- `https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip`
- `https://github.com/Iurikon/nexus/releases/latest/download/nexus.exe`
- `https://github.com/Iurikon/nexus/releases/latest/download/nexus-macos-arm64.zip`
- `https://github.com/Iurikon/nexus/releases/latest/download/nexus-macos-x64.zip`
- `https://github.com/Iurikon/nexus/releases/latest/download/SHA256SUMS.txt`

Running the workflow manually via `workflow_dispatch` builds, tests and
packages every platform (with `NEXUS_VERSION=0.0.0`), but **never** publishes a
GitHub Release, even if started on a tag.

The app must build and package on every platform. The C++ tests run too, but a failure
there does not stop the release: look at the `Build the tests` and `Test` steps of each
job before you push a tag.

## 2. Repository visibility and permissions

- **Visibility:** If the repository is private, release download URLs require
  GitHub authentication and macOS runner minutes cost more. Consider making the
  repository public (Settings -> General -> Visibility) before the first
  release.
- **Permissions:** The workflow sets `contents: read` at the top level and
  requests `contents: write` only in the `publish` job. It uses only
  `GITHUB_TOKEN` (no PAT or custom secret). Make sure Settings -> Actions ->
  General -> Workflow permissions allows job-level `contents: write`.
- **Reruns:** Re-running a release workflow for the same tag updates the
  existing release assets in place (`gh release upload --clobber`).

## 3. How to release 0.0.1

1. **Commit and push `master`.** Make sure all required source, asset, theme,
   packaging and test files are committed on `master` and pushed to `origin`.
2. **Run the workflow by hand (`workflow_dispatch`). This must pass before the
   first tag is pushed**, because the macOS and Linux builds have never run
   anywhere else. Open the **Actions** tab on GitHub, select the **Release**
   workflow, and click **Run workflow** on `master`. Confirm that `version`,
   `windows`, `macos` (arm64 and x64), `debian`, `fedora` and `arch` all
   succeed, and that `publish` is skipped. If a job fails, fix it, push
   `master` and run the workflow again; do not push the tag yet.
3. **Create and push the tag `0.0.1`.** You can do this either in The Nexus or
   with git:
   - **From The Nexus:** open the **Source Control** panel, click the **Tags**
     button, create `0.0.1` on the current commit, then click **Push** and
     confirm the prompt.
   - **With git:**
     ```
     git switch master
     git pull --ff-only
     git tag 0.0.1
     git push origin 0.0.1
     ```
4. **Verify the release.** Wait for all jobs including `publish` to finish,
   then check that `Nexus 0.0.1` has all eight assets and that
   `sha256sum -c SHA256SUMS.txt` passes on the downloaded files.
5. **Remove the old rolling `latest` release once.** The workflow never touches
   the legacy `latest` release or tag. Delete them once by hand after `0.0.1`
   is live:
   ```
   gh release delete latest --cleanup-tag
   ```

## 4. Unsigned builds (Windows and macOS)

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

## 5. Local reproduction (Windows)

Run the offline release contract tests and package a local build from the
repository root:

```
python -m unittest discover -s tests/release -v
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DNEXUS_VERSION=0.0.0
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure --no-tests=error
python scripts/package_release.py windows --exe build/Release/nexus.exe --assets assets/floor --themes assets/themes --readme packaging/README.txt --out dist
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
