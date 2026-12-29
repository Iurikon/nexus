"""Offline CLI tests for scripts/package_release.py (design cases B5-B9, P1, P3-P14).

All expected values come from docs/design/releases-ports-scores.md section 2.4 and 2.6
and docs/design/release-pipeline.md sections 5 and 9.
"""

import ast
import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "scripts" / "package_release.py"
LICENSE = REPO_ROOT / "LICENSE"
NOTICES = REPO_ROOT / "THIRD-PARTY-LICENSES.txt"
ZIP_EPOCH = (1980, 1, 1, 0, 0, 0)
EXPECTED_WIN_ZIP_ATTR = 0o644 << 16
EXPECTED_MAC_FILE_ATTR = 0o100644 << 16
EXPECTED_MAC_EXEC_ATTR = 0o100755 << 16


def write_bytes(path: Path, data: bytes) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


def win_args(
    exe=None,
    assets=None,
    themes=None,
    readme=None,
    out=None,
    license=LICENSE,
    notices=NOTICES,
):
    args = ["windows"]
    for flag, value in (
        ("--exe", exe),
        ("--assets", assets),
        ("--themes", themes),
        ("--readme", readme),
        ("--license", license),
        ("--notices", notices),
        ("--out", out),
    ):
        if value is not None:
            args.extend([flag, str(value)])
    return args


def expected_release_names(version: str) -> list:
    return sorted(
        [
            "nexus.exe",
            "nexus-windows-x64.zip",
            "nexus-macos-arm64.zip",
            "nexus-macos-x64.zip",
            f"nexus_{version}-1_amd64.deb",
            f"nexus-{version}-1.fc44.x86_64.rpm",
            f"nexus-{version}-1-x86_64.pkg.tar.zst",
        ]
    )


class PackageReleaseTests(unittest.TestCase):
    maxDiff = None

    # -- helpers -----------------------------------------------------------

    def run_packager(self, *args):
        if not SCRIPT.is_file():
            self.fail(f"packager script is missing: {SCRIPT}")
        return subprocess.run(
            [sys.executable, str(SCRIPT), *(str(a) for a in args)],
            capture_output=True,
            text=True,
            timeout=30,
        )

    def make_valid_exe(self, root: Path, data: bytes = b"MZ-exe") -> Path:
        return write_bytes(root / "src" / "build" / "nexus.exe", data)

    def make_valid_assets(self, root: Path) -> Path:
        assets = root / "assets" / "floor"
        write_bytes(assets / "manifest.json", b"{}")
        write_bytes(assets / "sub" / "tile.png", b"PNG")
        return assets

    def make_valid_themes(self, root: Path) -> Path:
        themes = root / "assets" / "themes"
        write_bytes(themes / "nerazim" / "a.png", b"PNG-N")
        return themes

    def make_valid_readme(self, root: Path, data: bytes = b"The Nexus\n") -> Path:
        return write_bytes(root / "packaging" / "README.txt", data)

    def make_valid_win_inputs(self, root: Path, create_out: bool = True):
        exe = self.make_valid_exe(root)
        assets = self.make_valid_assets(root)
        themes = self.make_valid_themes(root)
        readme = self.make_valid_readme(root)
        out = root / "dist"
        if create_out:
            out.mkdir(parents=True, exist_ok=True)
        return exe, assets, themes, readme, out

    def make_valid_mac_bundle(self, root: Path) -> Path:
        app = root / "stage" / "Nexus.app"
        write_bytes(app / "Contents" / "MacOS" / "nexus", b"MACHO-BIN")
        write_bytes(
            app / "Contents" / "Resources" / "assets" / "floor" / "manifest.json",
            b"{}",
        )
        return app

    def make_collect_inputs(self, root: Path, version: str = "0.0.1") -> Path:
        in_dir = root / "packages"
        for name in expected_release_names(version):
            write_bytes(in_dir / name, b"x")
        return in_dir

    def assert_validation_failure(self, proc, expected_line: str):
        self.assertEqual(
            proc.returncode,
            1,
            f"expected exit 1; stdout={proc.stdout!r} stderr={proc.stderr!r}",
        )
        self.assertEqual(
            proc.stdout,
            "",
            "a validation failure must write nothing to stdout",
        )
        self.assertEqual(
            proc.stderr.splitlines(),
            [expected_line],
            f"expected exactly one error line, got stderr={proc.stderr!r}",
        )

    def snapshot(self, root: Path):
        return {
            p.relative_to(root).as_posix(): p.read_bytes()
            for p in root.rglob("*")
            if p.is_file()
        }

    # -- B5: check-version -------------------------------------------------

    def test_b5_check_version_accepts_release_and_rejects_bad(self):
        for good in ("0.0.1", "1.2.3", "10.0.25"):
            with self.subTest(version=good):
                proc = self.run_packager("check-version", good)
                self.assertEqual(
                    proc.returncode,
                    0,
                    f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
                )
                self.assertEqual(proc.stderr, "")

        for bad in ("v0.0.1", "0.0.0", "01.0.0", "1.2", "1.2.3-rc1", ""):
            with self.subTest(version=bad):
                proc = self.run_packager("check-version", bad)
                self.assert_validation_failure(
                    proc, f"error: not a release version: {bad}"
                )

        # "$" in a pattern also matches before a trailing newline.
        proc = self.run_packager("check-version", "0.0.1\n")
        self.assertEqual(proc.returncode, 1)
        self.assertTrue(
            proc.stderr.startswith("error: not a release version: 0.0.1"), proc.stderr
        )

    # -- B6-B7: collect ----------------------------------------------------

    def test_b6_collect_writes_seven_packages_and_sha256sums(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            in_dir = self.make_collect_inputs(root, "0.0.1")
            out = root / "dist"
            proc = self.run_packager(
                "collect", "--in", in_dir, "--version", "0.0.1", "--out", out
            )
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            names = expected_release_names("0.0.1")
            self.assertEqual(names[0], "nexus-0.0.1-1-x86_64.pkg.tar.zst")
            self.assertEqual(
                sorted(p.name for p in out.iterdir()),
                sorted(names + ["SHA256SUMS.txt"]),
            )
            digest_x = hashlib.sha256(b"x").hexdigest()
            sums = (out / "SHA256SUMS.txt").read_bytes()
            self.assertNotIn(b"\r", sums, "SHA256SUMS.txt must use LF only")
            self.assertTrue(sums.endswith(b"\n"))
            lines = sums.decode("ascii").splitlines()
            self.assertEqual(len(lines), 7)
            self.assertEqual(
                lines, [f"{digest_x}  {name}" for name in names]
            )

        # collect also accepts 0.0.0 for manual builds.
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            in_dir = self.make_collect_inputs(root, "0.0.0")
            out = root / "dist"
            proc = self.run_packager(
                "collect", "--in", in_dir, "--version", "0.0.0", "--out", out
            )
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            self.assertTrue((out / "SHA256SUMS.txt").is_file())

    def test_b7_collect_errors_leave_existing_out_untouched(self):
        cases = (
            (
                "missing rpm",
                lambda in_dir: (in_dir / "nexus-0.0.1-1.fc44.x86_64.rpm").unlink(),
                "error: missing package: nexus-0.0.1-1.fc44.x86_64.rpm",
            ),
            (
                "unexpected extra file",
                lambda in_dir: write_bytes(in_dir / "notes.txt", b"extra"),
                "error: unexpected package: notes.txt",
            ),
            (
                "empty deb",
                lambda in_dir: write_bytes(in_dir / "nexus_0.0.1-1_amd64.deb", b""),
                "error: package is empty: nexus_0.0.1-1_amd64.deb",
            ),
        )
        for label, mutate, expected_err in cases:
            with self.subTest(case=label):
                with tempfile.TemporaryDirectory() as td:
                    root = Path(td)
                    in_dir = self.make_collect_inputs(root, "0.0.1")
                    mutate(in_dir)
                    out = root / "dist"
                    keep = write_bytes(out / "keep.txt", b"stay")
                    proc = self.run_packager(
                        "collect",
                        "--in",
                        in_dir,
                        "--version",
                        "0.0.1",
                        "--out",
                        out,
                    )
                    self.assert_validation_failure(proc, expected_err)
                    self.assertEqual(keep.read_bytes(), b"stay")
                    self.assertEqual(
                        [p.name for p in out.iterdir()], ["keep.txt"]
                    )

    # -- B8: macos ---------------------------------------------------------

    def test_b8_macos_zip_layout_modes_and_determinism(self):
        def build_mac(base: Path, order, times):
            app = base / "stage" / "Nexus.app"
            files = {
                "Contents/MacOS/nexus": b"MACHO-BIN",
                "Contents/Resources/assets/floor/manifest.json": b"{}",
            }
            created = {}
            for rel in order:
                created[rel] = write_bytes(app / rel, files[rel])
            readme = write_bytes(base / "README-macos.txt", b"macOS README\n")
            os.utime(readme, (times["readme"], times["readme"]))
            for rel, path in created.items():
                os.utime(path, (times[rel], times[rel]))
            out = base / "dist"
            return app, readme, out

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            app_a, readme_a, out_a = build_mac(
                root / "a",
                [
                    "Contents/MacOS/nexus",
                    "Contents/Resources/assets/floor/manifest.json",
                ],
                {
                    "readme": 1_000_000_000,
                    "Contents/MacOS/nexus": 1_100_000_000,
                    "Contents/Resources/assets/floor/manifest.json": 1_200_000_000,
                },
            )
            app_b, readme_b, out_b = build_mac(
                root / "b",
                [
                    "Contents/Resources/assets/floor/manifest.json",
                    "Contents/MacOS/nexus",
                ],
                {
                    "readme": 1_600_000_000,
                    "Contents/MacOS/nexus": 1_700_000_000,
                    "Contents/Resources/assets/floor/manifest.json": 1_800_000_000,
                },
            )
            proc_a = self.run_packager(
                "macos",
                "--app",
                app_a,
                "--arch",
                "arm64",
                "--license",
                LICENSE,
                "--notices",
                NOTICES,
                "--readme",
                readme_a,
                "--out",
                out_a,
            )
            proc_b = self.run_packager(
                "macos",
                "--app",
                app_b,
                "--arch",
                "arm64",
                "--license",
                LICENSE,
                "--notices",
                NOTICES,
                "--readme",
                readme_b,
                "--out",
                out_b,
            )
            self.assertEqual(proc_a.returncode, 0, proc_a.stderr)
            self.assertEqual(proc_b.returncode, 0, proc_b.stderr)
            self.assertEqual(
                [p.name for p in out_a.iterdir()], ["nexus-macos-arm64.zip"]
            )
            zip_a = (out_a / "nexus-macos-arm64.zip").read_bytes()
            zip_b = (out_b / "nexus-macos-arm64.zip").read_bytes()
            self.assertEqual(zip_a, zip_b, "macos zips must be byte-identical")

            with zipfile.ZipFile(out_a / "nexus-macos-arm64.zip") as zf:
                self.assertEqual(
                    zf.namelist(),
                    [
                        "LICENSE.txt",
                        "Nexus.app/Contents/MacOS/nexus",
                        "Nexus.app/Contents/Resources/assets/floor/manifest.json",
                        "README.txt",
                        "THIRD-PARTY-LICENSES.txt",
                    ],
                )
                self.assertEqual(zf.read("LICENSE.txt"), LICENSE.read_bytes())
                self.assertEqual(zf.read(NOTICES.name), NOTICES.read_bytes())
                for info in zf.infolist():
                    self.assertEqual(info.date_time, ZIP_EPOCH)
                    self.assertEqual(info.create_system, 3)
                    expected_attr = (
                        EXPECTED_MAC_EXEC_ATTR
                        if info.filename == "Nexus.app/Contents/MacOS/nexus"
                        else EXPECTED_MAC_FILE_ATTR
                    )
                    self.assertEqual(
                        info.external_attr,
                        expected_attr,
                        f"wrong mode for {info.filename}",
                    )

            # x64 arch writes nexus-macos-x64.zip
            out_x64 = root / "dist-x64"
            proc_x64 = self.run_packager(
                "macos",
                "--app",
                app_a,
                "--arch",
                "x64",
                "--license",
                LICENSE,
                "--notices",
                NOTICES,
                "--readme",
                readme_a,
                "--out",
                out_x64,
            )
            self.assertEqual(proc_x64.returncode, 0, proc_x64.stderr)
            self.assertEqual(
                [p.name for p in out_x64.iterdir()], ["nexus-macos-x64.zip"]
            )

    def test_b8_macos_validation_errors(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            readme = self.make_valid_readme(root)
            out = root / "dist"

            missing_app = root / "missing.app"
            proc = self.run_packager(
                "macos",
                "--app",
                missing_app,
                "--arch",
                "arm64",
                "--license",
                LICENSE,
                "--notices",
                NOTICES,
                "--readme",
                readme,
                "--out",
                out,
            )
            self.assert_validation_failure(
                proc, f"error: app bundle not found: {missing_app}"
            )
            self.assertFalse(out.exists())

            incomplete_app = root / "incomplete.app"
            write_bytes(
                incomplete_app / "Contents" / "Info.plist", b"<plist/>"
            )
            proc = self.run_packager(
                "macos",
                "--app",
                incomplete_app,
                "--arch",
                "arm64",
                "--license",
                LICENSE,
                "--notices",
                NOTICES,
                "--readme",
                readme,
                "--out",
                out,
            )
            self.assert_validation_failure(
                proc, f"error: app bundle not found: {incomplete_app}"
            )
            self.assertFalse(out.exists())

            linked_app = self.make_valid_mac_bundle(root / "linked")
            link_path = linked_app / "Contents" / "Resources" / "badlink"
            target = write_bytes(root / "outside.txt", b"secret")
            try:
                os.symlink(target, link_path)
            except OSError:
                return
            proc = self.run_packager(
                "macos",
                "--app",
                linked_app,
                "--arch",
                "arm64",
                "--license",
                LICENSE,
                "--notices",
                NOTICES,
                "--readme",
                readme,
                "--out",
                out,
            )
            self.assert_validation_failure(
                proc, f"error: app bundle contains a link: {link_path}"
            )
            self.assertFalse(out.exists())

    # -- B9 / P1: windows layout (no SHA256SUMS.txt) -----------------------

    def test_p1_windows_packages_expected_layout_and_bytes(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, themes, readme, out = self.make_valid_win_inputs(root)
            proc = self.run_packager(*win_args(exe, assets, themes, readme, out))
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            self.assertEqual(
                sorted(p.name for p in out.iterdir()),
                ["nexus-windows-x64.zip", "nexus.exe"],
            )
            self.assertEqual((out / "nexus.exe").read_bytes(), b"MZ-exe")

            with zipfile.ZipFile(out / "nexus-windows-x64.zip") as zf:
                self.assertEqual(
                    zf.namelist(),
                    [
                        "LICENSE.txt",
                        "README.txt",
                        "THIRD-PARTY-LICENSES.txt",
                        "assets/floor/manifest.json",
                        "assets/floor/sub/tile.png",
                        "assets/themes/nerazim/a.png",
                        "nexus.exe",
                    ],
                )
                self.assertEqual(zf.read("LICENSE.txt"), LICENSE.read_bytes())
                self.assertEqual(zf.read(NOTICES.name), NOTICES.read_bytes())
                self.assertEqual(zf.read("README.txt"), b"The Nexus\n")
                self.assertEqual(zf.read("assets/floor/manifest.json"), b"{}")
                self.assertEqual(zf.read("assets/floor/sub/tile.png"), b"PNG")
                self.assertEqual(zf.read("assets/themes/nerazim/a.png"), b"PNG-N")
                self.assertEqual(zf.read("nexus.exe"), b"MZ-exe")

    # -- P3-P7: windows validation errors ----------------------------------

    def test_p3_missing_exe_is_rejected_without_creating_out(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = root / "missing" / "nexus.exe"
            assets = self.make_valid_assets(root)
            themes = self.make_valid_themes(root)
            readme = self.make_valid_readme(root)
            out = root / "dist"
            proc = self.run_packager(*win_args(exe, assets, themes, readme, out))
            self.assert_validation_failure(
                proc, f"error: executable not found: {exe}"
            )
            self.assertFalse(out.exists())

    def test_p4_missing_or_file_assets_and_themes_are_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            valid_assets = self.make_valid_assets(root)
            valid_themes = self.make_valid_themes(root)
            readme = self.make_valid_readme(root)
            file_assets = write_bytes(root / "assets-file", b"x")
            file_themes = write_bytes(root / "themes-file", b"x")
            for label, assets, themes, err in (
                (
                    "missing assets",
                    root / "no-assets",
                    valid_themes,
                    f"error: assets folder not found: {root / 'no-assets'}",
                ),
                (
                    "file assets",
                    file_assets,
                    valid_themes,
                    f"error: assets folder not found: {file_assets}",
                ),
                (
                    "missing themes",
                    valid_assets,
                    root / "no-themes",
                    f"error: themes folder not found: {root / 'no-themes'}",
                ),
                (
                    "file themes",
                    valid_assets,
                    file_themes,
                    f"error: themes folder not found: {file_themes}",
                ),
            ):
                with self.subTest(case=label):
                    out = root / f"dist-{label.replace(' ', '-')}"
                    proc = self.run_packager(
                        *win_args(exe, assets, themes, readme, out)
                    )
                    self.assert_validation_failure(proc, err)
                    self.assertFalse(out.exists())

    def test_p5_missing_readme_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = self.make_valid_assets(root)
            themes = self.make_valid_themes(root)
            readme = root / "missing-readme.txt"
            out = root / "dist"
            proc = self.run_packager(*win_args(exe, assets, themes, readme, out))
            self.assert_validation_failure(
                proc, f"error: readme not found: {readme}"
            )
            self.assertFalse(out.exists())

    def test_p6_empty_assets_or_themes_folder_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            valid_assets = self.make_valid_assets(root)
            valid_themes = self.make_valid_themes(root)
            readme = self.make_valid_readme(root)
            empty_assets = root / "empty-assets"
            (empty_assets / "sub").mkdir(parents=True)
            empty_themes = root / "empty-themes"
            (empty_themes / "nerazim").mkdir(parents=True)

            out_a = root / "dist-a"
            proc_a = self.run_packager(
                *win_args(exe, empty_assets, valid_themes, readme, out_a)
            )
            self.assert_validation_failure(
                proc_a, f"error: assets folder has no files: {empty_assets}"
            )
            self.assertFalse(out_a.exists())

            out_t = root / "dist-t"
            proc_t = self.run_packager(
                *win_args(exe, valid_assets, empty_themes, readme, out_t)
            )
            self.assert_validation_failure(
                proc_t, f"error: themes folder has no files: {empty_themes}"
            )
            self.assertFalse(out_t.exists())

    def test_p7_empty_exe_and_empty_readme_are_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            assets = self.make_valid_assets(root)
            themes = self.make_valid_themes(root)
            readme = self.make_valid_readme(root)

            empty_exe = self.make_valid_exe(root / "e", b"")
            out_e = root / "dist-e"
            proc_e = self.run_packager(
                *win_args(empty_exe, assets, themes, readme, out_e)
            )
            self.assert_validation_failure(
                proc_e, f"error: executable is empty: {empty_exe}"
            )
            self.assertFalse(out_e.exists())

            exe = self.make_valid_exe(root)
            empty_readme = self.make_valid_readme(root / "r", b"")
            out_r = root / "dist-r"
            proc_r = self.run_packager(
                *win_args(exe, assets, themes, empty_readme, out_r)
            )
            self.assert_validation_failure(
                proc_r, f"error: readme is empty: {empty_readme}"
            )
            self.assertFalse(out_r.exists())

    def test_missing_or_empty_license_or_notices_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, themes, readme, out = self.make_valid_win_inputs(
                root, create_out=False
            )
            app = self.make_valid_mac_bundle(root)
            missing = root / "missing.txt"
            empty = write_bytes(root / "empty.txt", b"")
            for what, license_path, notices, problem in (
                ("license", missing, NOTICES, f"not found: {missing}"),
                ("license", empty, NOTICES, f"is empty: {empty}"),
                ("notices", LICENSE, missing, f"not found: {missing}"),
                ("notices", LICENSE, empty, f"is empty: {empty}"),
            ):
                for args in (
                    win_args(exe, assets, themes, readme, out, license_path, notices),
                    ["macos", "--app", app, "--arch", "arm64", "--readme", readme,
                     "--license", license_path, "--notices", notices, "--out", out],
                ):
                    with self.subTest(command=args[0], what=what, problem=problem):
                        proc = self.run_packager(*args)
                        self.assert_validation_failure(
                            proc, f"error: {what} {problem}"
                        )
                        self.assertFalse(out.exists())

    # -- P8: stale output cleanup ------------------------------------------

    def test_p8_existing_out_contents_are_removed(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, themes, readme, out = self.make_valid_win_inputs(root)
            write_bytes(out / "stale.txt", b"stale")
            write_bytes(out / "old" / "keep.bin", b"keep")
            write_bytes(out / "nexus.exe", b"old-exe")

            proc = self.run_packager(*win_args(exe, assets, themes, readme, out))
            self.assertEqual(proc.returncode, 0, proc.stderr)
            entries = sorted(
                p.relative_to(out).as_posix() for p in out.rglob("*")
            )
            self.assertEqual(entries, ["nexus-windows-x64.zip", "nexus.exe"])
            self.assertEqual((out / "nexus.exe").read_bytes(), b"MZ-exe")

    # -- P9: deterministic zip ---------------------------------------------

    def test_p9_identical_inputs_produce_identical_zip_bytes(self):
        def build_tree(base: Path, order, times):
            exe = write_bytes(base / "src" / "nexus.exe", b"MZ-exe")
            assets = base / "assets" / "floor"
            assets.mkdir(parents=True, exist_ok=True)
            data = {"manifest.json": b"{}", "sub/tile.png": b"PNG"}
            for rel in order:
                p = write_bytes(assets / rel, data[rel])
                os.utime(p, (times[rel], times[rel]))
            themes = base / "assets" / "themes"
            tp = write_bytes(themes / "nerazim" / "a.png", b"PNG-N")
            os.utime(tp, (times["theme"], times["theme"]))
            readme = write_bytes(
                base / "packaging" / "README.txt", b"The Nexus\n"
            )
            os.utime(exe, (times["exe"], times["exe"]))
            os.utime(readme, (times["readme"], times["readme"]))
            out = base / "dist"
            out.mkdir()
            return exe, assets, themes, readme, out

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            args_a = build_tree(
                root / "a",
                ["manifest.json", "sub/tile.png"],
                {
                    "exe": 1_000_000_000,
                    "readme": 1_100_000_000,
                    "manifest.json": 1_200_000_000,
                    "sub/tile.png": 1_300_000_000,
                    "theme": 1_400_000_000,
                },
            )
            args_b = build_tree(
                root / "b",
                ["sub/tile.png", "manifest.json"],
                {
                    "exe": 1_600_000_000,
                    "readme": 1_700_000_000,
                    "manifest.json": 1_800_000_000,
                    "sub/tile.png": 1_900_000_000,
                    "theme": 1_950_000_000,
                },
            )
            proc_a = self.run_packager(*win_args(*args_a))
            proc_b = self.run_packager(*win_args(*args_b))
            self.assertEqual(proc_a.returncode, 0, proc_a.stderr)
            self.assertEqual(proc_b.returncode, 0, proc_b.stderr)
            zip_a = (args_a[4] / "nexus-windows-x64.zip").read_bytes()
            zip_b = (args_b[4] / "nexus-windows-x64.zip").read_bytes()
            self.assertEqual(zip_a, zip_b)
            with zipfile.ZipFile(args_a[4] / "nexus-windows-x64.zip") as zf:
                names = zf.namelist()
                self.assertEqual(names, sorted(names))
                self.assertEqual(zf.comment, b"")
                for info in zf.infolist():
                    self.assertEqual(info.date_time, ZIP_EPOCH)
                    self.assertEqual(info.create_system, 0)
                    self.assertEqual(info.external_attr, EXPECTED_WIN_ZIP_ATTR)
                    self.assertEqual(info.compress_type, zipfile.ZIP_DEFLATED)
                    self.assertEqual(info.extra, b"")
                    self.assertEqual(info.flag_bits & 0x08, 0)

    # -- P10-P11: out/input guards, zero-byte asset ------------------------

    def test_p10_out_is_file_or_contains_input(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, themes, readme, _ = self.make_valid_win_inputs(
                root, create_out=False
            )
            out = write_bytes(root / "dist-is-file", b"not a directory")
            before = self.snapshot(root)
            proc = self.run_packager(*win_args(exe, assets, themes, readme, out))
            self.assert_validation_failure(
                proc, f"error: output path is not a directory: {out.resolve()}"
            )
            self.assertEqual(self.snapshot(root), before)

        for kind in ("exe", "assets", "themes", "readme"):
            with self.subTest(input=kind):
                with tempfile.TemporaryDirectory() as td:
                    root = Path(td)
                    out = root / "dist"
                    write_bytes(out / "keep.txt", b"keep")
                    exe = (
                        write_bytes(out / "nexus.exe", b"MZ-exe")
                        if kind == "exe"
                        else self.make_valid_exe(root)
                    )
                    assets = (
                        write_bytes(out / "assets" / "floor" / "m.json", b"{}").parent
                        if kind == "assets"
                        else self.make_valid_assets(root)
                    )
                    themes = (
                        write_bytes(out / "themes" / "nerazim" / "a.png", b"x").parents[1]
                        if kind == "themes"
                        else self.make_valid_themes(root)
                    )
                    readme = (
                        write_bytes(out / "README.txt", b"The Nexus\n")
                        if kind == "readme"
                        else self.make_valid_readme(root)
                    )
                    before = self.snapshot(root)
                    proc = self.run_packager(
                        *win_args(exe, assets, themes, readme, out)
                    )
                    self.assert_validation_failure(
                        proc,
                        f"error: output directory contains an input: {out.resolve()}",
                    )
                    self.assertEqual(self.snapshot(root), before)

    def test_p11_zero_byte_asset_is_included(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, themes, readme, out = self.make_valid_win_inputs(root)
            write_bytes(assets / "empty.dat", b"")
            proc = self.run_packager(*win_args(exe, assets, themes, readme, out))
            self.assertEqual(proc.returncode, 0, proc.stderr)
            with zipfile.ZipFile(out / "nexus-windows-x64.zip") as zf:
                self.assertIn("assets/floor/empty.dat", zf.namelist())
                self.assertEqual(zf.read("assets/floor/empty.dat"), b"")

    # -- P12: argparse errors and help -------------------------------------

    def test_p12_missing_required_flags_exit_2_without_outputs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, themes, readme, out = self.make_valid_win_inputs(
                root, create_out=False
            )
            before = self.snapshot(root)
            for label, args in (
                ("missing --out", win_args(exe, assets, themes, readme, None)),
                ("missing --themes", win_args(exe, assets, None, readme, out)),
                (
                    "missing --license",
                    win_args(exe, assets, themes, readme, out, None),
                ),
                (
                    "missing --notices",
                    win_args(exe, assets, themes, readme, out, notices=None),
                ),
            ):
                with self.subTest(case=label):
                    proc = self.run_packager(*args)
                    self.assertEqual(
                        proc.returncode,
                        2,
                        f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
                    )
                    self.assertEqual(proc.stdout, "")
                    self.assertFalse(out.exists())
                    self.assertEqual(self.snapshot(root), before)

    def test_help_prints_usage_and_exits_0(self):
        proc = self.run_packager("--help")
        self.assertEqual(proc.returncode, 0, f"stderr={proc.stderr!r}")
        self.assertIn("usage", proc.stdout.lower())

    # -- P13: static checks & Python API -----------------------------------

    def test_p13_source_is_offline_stdlib_only_and_exposes_interface(self):
        if not SCRIPT.is_file():
            self.fail(f"packager script is missing: {SCRIPT}")
        source = SCRIPT.read_text(encoding="utf-8")
        tree = ast.parse(source, filename=str(SCRIPT))

        imported = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    imported.add(alias.name.split(".")[0])
            elif isinstance(node, ast.ImportFrom):
                self.assertEqual(node.level, 0)
                if node.module:
                    imported.add(node.module.split(".")[0])

        for module in sorted(imported):
            self.assertIn(
                module,
                sys.stdlib_module_names,
                f"packager imports non-stdlib module: {module}",
            )
        forbidden = {
            "urllib",
            "http",
            "socket",
            "subprocess",
            "requests",
            "ssl",
            "ftplib",
            "smtplib",
        }
        self.assertEqual(imported & forbidden, set())

        execution_attrs = {
            "system",
            "popen",
            "execl",
            "execle",
            "execlp",
            "execv",
            "execve",
            "execvp",
            "spawnl",
            "spawnv",
            "spawnvp",
        }
        gh_command = re.compile(r"^\s*gh(?:\.exe)?(?:\s|$)")
        for node in ast.walk(tree):
            if isinstance(node, ast.Attribute) and node.attr in execution_attrs:
                self.fail(f"packager must not call process helper {node.attr}")
            if isinstance(node, ast.Constant) and isinstance(node.value, str):
                self.assertIsNone(
                    gh_command.match(node.value),
                    f"packager must not invoke gh: {node.value!r}",
                )

        spec = importlib.util.spec_from_file_location(
            "_nexus_package_release_under_test", SCRIPT
        )
        self.assertIsNotNone(spec)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertTrue(
            hasattr(module, "PackageError")
            and issubclass(module.PackageError, Exception)
        )
        for fn in (
            "check_version",
            "package_windows",
            "package_macos",
            "collect",
            "expected_assets",
            "main",
        ):
            self.assertTrue(
                callable(getattr(module, fn, None)),
                f"module must expose callable {fn}",
            )
        self.assertEqual(
            module.expected_assets("0.0.1"), expected_release_names("0.0.1")
        )

    # -- P14: out at or above repo root ------------------------------------

    def test_p14_out_at_or_above_repo_root_is_rejected_without_deleting(self):
        for label, out_relative in (("repo root", "repo"), ("ancestor", ".")):
            with self.subTest(out=label):
                with tempfile.TemporaryDirectory() as td:
                    root = Path(td)
                    repo = root / "repo"
                    exe = write_bytes(
                        repo / "build" / "Release" / "nexus.exe", b"MZ-exe"
                    )
                    assets = repo / "assets" / "floor"
                    write_bytes(assets / "manifest.json", b"{}")
                    themes = repo / "assets" / "themes"
                    write_bytes(themes / "nerazim" / "a.png", b"PNG")
                    readme = write_bytes(
                        repo / "packaging" / "README.txt", b"The Nexus\n"
                    )
                    write_bytes(repo / "README.md", b"# keep\n")
                    out = (root / out_relative).resolve()
                    before = self.snapshot(root)
                    proc = self.run_packager(
                        *win_args(exe, assets, themes, readme, out)
                    )
                    self.assert_validation_failure(
                        proc,
                        f"error: output directory contains an input: {out}",
                    )
                    self.assertEqual(self.snapshot(root), before)

    # -- Real theme art packaged -------------------------------------------

    def test_real_theme_art_is_in_the_windows_package(self):
        themes = REPO_ROOT / "assets" / "themes"
        for theme in ("nerazim", "taldarim"):
            self.assertTrue(
                (themes / theme / "manifest.json").is_file(),
                f"theme art is missing: {themes / theme}",
            )
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            readme = self.make_valid_readme(root)
            out = root / "dist"
            floor = REPO_ROOT / "assets" / "floor"
            proc = self.run_packager(*win_args(exe, floor, themes, readme, out))
            self.assertEqual(proc.returncode, 0, proc.stderr)
            with zipfile.ZipFile(out / "nexus-windows-x64.zip") as zf:
                names = set(zf.namelist())
                for theme in ("nerazim", "taldarim"):
                    folder = f"assets/themes/{theme}"
                    manifest = json.loads(zf.read(f"{folder}/manifest.json"))
                    self.assertEqual(len(manifest["sprites"]), 40)
                    missing = [
                        sprite["file"]
                        for sprite in manifest["sprites"].values()
                        if f"{folder}/{sprite['file']}" not in names
                    ]
                    self.assertEqual(missing, [], f"{theme}: strips not packaged")


if __name__ == "__main__":
    unittest.main()
