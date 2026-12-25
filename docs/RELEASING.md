# Releasing Nexus

This guide covers what the GitHub Actions release pipeline publishes, how to
activate it, how to cut a versioned release, how to reproduce the CI build
locally, and how the rolling `latest` release is maintained.

## 1. What is published

Two kinds of GitHub Releases are produced:

- **Rolling release `latest`** on every push to `master`. It is deleted and
  recreated at the pushed commit, with these stable unauthenticated download
  URLs:
  - `https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip`
  - `https://github.com/Iurikon/nexus/releases/latest/download/nexus.exe`
  - `https://github.com/Iurikon/nexus/releases/latest/download/SHA256SUMS.txt`
- **Versioned releases** on `v*` tags. For example, tag `v0.1.0` publishes
  assets at
  `https://github.com/Iurikon/nexus/releases/download/v0.1.0/nexus-windows-x64.zip`
  and
  `https://github.com/Iurikon/nexus/releases/download/v0.1.0/nexus.exe` (and
  `SHA256SUMS.txt`).

`pull_request` and `workflow_dispatch` runs build, test and package, but never
publish.

A published versioned release can become GitHub's "latest" release until the
next `master` push recreates the rolling `latest` release. The asset names are
identical on both kinds of release, so the
`/releases/latest/download/...` URLs stay valid in the meantime.

## 2. Activation

Commit the pipeline files and push `master`. Committing and pushing to `master`
activates latest publishing: the first push runs the workflow and creates or
updates the `latest` release.

```
git add .github/workflows/release.yml scripts/package_release.py packaging/README.txt tests/release docs/RELEASING.md CMakeLists.txt .gitignore
git commit -m "Add GitHub Actions release pipeline"
git push origin master
```

### Repository visibility

The repository must be public (Settings -> General -> Visibility) for
unauthenticated downloads. If the repository is private, the download URLs
require authentication; make the repository public for anonymous downloads.

### Workflow token permissions

Set Settings -> Actions -> General -> Workflow permissions to "Read and write
permissions", or make sure the organization policy allows the job-level
`contents: write` request. The workflow declares top-level `contents: read` and
job `publish` `contents: write`, uses only `GITHUB_TOKEN`, and needs no PAT or
custom secret. Fork pull requests get a read-only token and never publish.
Tags and releases created with `GITHUB_TOKEN` do not trigger further workflow
runs.

## 3. Tag procedure

Cut a versioned release by pushing a `v*` tag:

```
git switch master
git pull --ff-only
git tag v0.1.0
git push origin v0.1.0
```

Every `v*` tag push builds, tests and creates a versioned GitHub Release
(`v0.1.0` is the example). Pushing a tag created by GitHub Actions would not
retrigger workflows, but tags pushed by a user do.

## 4. Local reproduction

These CI-equivalent commands run from the repository root on Windows with
MSVC, CMake >= 3.30 and Python 3:

```
python -m unittest discover -s tests/release -v
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure --no-tests=error
python scripts/package_release.py --exe build/Release/nexus.exe --assets assets/floor --readme packaging/README.txt --out dist
```

CI uses the `Visual Studio 17 2022` generator explicitly. The local preset
uses the `Visual Studio 18 2026` generator (`cmake --preset msvc`,
`cmake --build --preset release`, `ctest --preset release`); both produce
`build/Release/nexus.exe`. The offline tests
(`python -m unittest discover -s tests/release -v`) and packaging are offline.

Verify the static runtime with `dumpbin /dependents build\Release\nexus.exe`
from a Visual Studio x64 prompt: the dependency list must contain no VCRUNTIME
or MSVCP DLLs (and no ucrtbase or api-ms-win-crt entries).

Verify checksums with `Get-FileHash -Algorithm SHA256` or
`certutil -hashfile dist\nexus-windows-x64.zip SHA256`.

## 5. Rolling release update detail

Every push to `master` deletes and recreates tag `latest`:

- `gh release delete latest --yes --cleanup-tag` removes the old release and
  its tag.
- `gh release create latest ... --target <sha>` creates the new release at the
  pushed commit.

Publishing jobs are serialized (workflow concurrency for the ref and a global
`nexus-publish` job group on `publish`), so two releases are never updated at
the same time. Local packaging output in `dist/` is ignored by git.
