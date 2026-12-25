"""Offline CLI tests for scripts/package_release.py (design cases P1-P14).

All values come from docs/design/release-pipeline.md sections 5 and 9.1.
The tests invoke the script only through its documented CLI (and, for P13,
inspect and import the module) using temporary directories only.
"""

import ast
import hashlib
import importlib.util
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
ZIP_EPOCH = (1980, 1, 1, 0, 0, 0)
EXPECTED_ZIP_ATTR = 0o644 << 16


def write_bytes(path: Path, data: bytes) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


def cli_args(exe=None, assets=None, readme=None, out=None):
    args = []
    for flag, value in (
        ("--exe", exe),
        ("--assets", assets),
        ("--readme", readme),
        ("--out", out),
    ):
        if value is not None:
            args.extend([flag, str(value)])
    return args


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

    def make_valid_readme(self, root: Path, data: bytes = b"The Nexus\n") -> Path:
        return write_bytes(root / "packaging" / "README.txt", data)

    def make_valid_inputs(self, root: Path, create_out: bool = True):
        exe = self.make_valid_exe(root)
        assets = self.make_valid_assets(root)
        readme = self.make_valid_readme(root)
        out = root / "dist"
        if create_out:
            out.mkdir(parents=True, exist_ok=True)
        return exe, assets, readme, out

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

    # -- P1-P2: valid package, layout, checksums ---------------------------

    def test_p1_packages_expected_layout_and_bytes(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, readme, out = self.make_valid_inputs(root)
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            self.assertEqual(
                sorted(p.name for p in out.iterdir()),
                ["SHA256SUMS.txt", "nexus-windows-x64.zip", "nexus.exe"],
            )
            self.assertEqual((out / "nexus.exe").read_bytes(), b"MZ-exe")

            with zipfile.ZipFile(out / "nexus-windows-x64.zip") as zf:
                self.assertEqual(
                    zf.namelist(),
                    [
                        "README.txt",
                        "assets/floor/manifest.json",
                        "assets/floor/sub/tile.png",
                        "nexus.exe",
                    ],
                )
                self.assertEqual(zf.read("README.txt"), b"The Nexus\n")
                self.assertEqual(zf.read("assets/floor/manifest.json"), b"{}")
                self.assertEqual(zf.read("assets/floor/sub/tile.png"), b"PNG")
                self.assertEqual(zf.read("nexus.exe"), b"MZ-exe")

    def test_p2_sha256sums_format_and_values(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, readme, out = self.make_valid_inputs(root)
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            sums = (out / "SHA256SUMS.txt").read_bytes()
            zip_bytes = (out / "nexus-windows-x64.zip").read_bytes()
            exe_bytes = (out / "nexus.exe").read_bytes()
            expected = (
                hashlib.sha256(zip_bytes).hexdigest()
                + "  nexus-windows-x64.zip\n"
                + hashlib.sha256(exe_bytes).hexdigest()
                + "  nexus.exe\n"
            ).encode("ascii")
            self.assertEqual(sums, expected)
            self.assertNotIn(b"\r", sums, "SHA256SUMS.txt must use LF only")
            self.assertTrue(sums.endswith(b"\n"), "SHA256SUMS.txt needs trailing LF")
            lines = sums.decode("ascii").splitlines()
            self.assertEqual(len(lines), 2)
            for line in lines:
                self.assertRegex(
                    line,
                    r"^[0-9a-f]{64}  (nexus-windows-x64\.zip|nexus\.exe)$",
                )
            self.assertNotIn("SHA256SUMS.txt", sums.decode("ascii"))
            self.assertNotIn("README.txt", sums.decode("ascii"))

    # -- P3-P7: validation errors, no outputs ------------------------------

    def test_p3_missing_exe_is_rejected_without_creating_out(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = root / "missing" / "nexus.exe"
            assets = self.make_valid_assets(root)
            readme = self.make_valid_readme(root)
            out = root / "dist"
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc, f"error: executable not found: {exe}"
            )
            self.assertFalse(out.exists(), "out must not be created on validation failure")

    def test_p4_missing_assets_folder_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = root / "missing-assets"
            readme = self.make_valid_readme(root)
            out = root / "dist"
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc, f"error: assets folder not found: {assets}"
            )
            self.assertFalse(out.exists())

    def test_p4_assets_path_that_is_a_file_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = write_bytes(root / "assets-is-file", b"not a folder")
            readme = self.make_valid_readme(root)
            out = root / "dist"
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc, f"error: assets folder not found: {assets}"
            )
            self.assertFalse(out.exists())

    def test_p5_missing_readme_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = self.make_valid_assets(root)
            readme = root / "missing-readme.txt"
            out = root / "dist"
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc, f"error: readme not found: {readme}"
            )
            self.assertFalse(out.exists())

    def test_p6_assets_folder_without_files_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            readme = self.make_valid_readme(root)
            for label, make_empty in (
                ("empty folder", lambda assets: assets.mkdir(parents=True)),
                (
                    "only empty subdirectories",
                    lambda assets: (assets / "empty" / "nested").mkdir(parents=True),
                ),
            ):
                with self.subTest(case=label):
                    assets = root / label.replace(" ", "-")
                    make_empty(assets)
                    out = root / f"dist-{label.replace(' ', '-')}"
                    proc = self.run_packager(
                        *cli_args(exe, assets, readme, out)
                    )
                    self.assert_validation_failure(
                        proc, f"error: assets folder has no files: {assets}"
                    )
                    self.assertFalse(out.exists())

    def test_p7_empty_exe_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root, b"")
            assets = self.make_valid_assets(root)
            readme = self.make_valid_readme(root)
            out = root / "dist"
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc, f"error: executable is empty: {exe}"
            )
            self.assertFalse(out.exists())

    def test_p7_empty_readme_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = self.make_valid_assets(root)
            readme = self.make_valid_readme(root, b"")
            out = root / "dist"
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc, f"error: readme is empty: {readme}"
            )
            self.assertFalse(out.exists())

    # -- P8: stale output cleanup ------------------------------------------

    def test_p8_existing_out_contents_are_removed(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, readme, out = self.make_valid_inputs(root)
            write_bytes(out / "stale.txt", b"stale")
            write_bytes(out / "old" / "keep.bin", b"keep")
            write_bytes(out / ".hidden-stale", b"hidden")
            write_bytes(out / "nexus.exe", b"old-exe")

            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            entries = sorted(
                p.relative_to(out).as_posix() for p in out.rglob("*")
            )
            self.assertEqual(
                entries,
                ["SHA256SUMS.txt", "nexus-windows-x64.zip", "nexus.exe"],
            )
            self.assertFalse((out / "stale.txt").exists())
            self.assertFalse((out / "old").exists())
            self.assertFalse((out / ".hidden-stale").exists())
            self.assertEqual((out / "nexus.exe").read_bytes(), b"MZ-exe")

    # -- P9: deterministic zip ---------------------------------------------

    def test_p9_identical_inputs_produce_identical_zip_entries(self):
        order_a = ["manifest.json", "sub/tile.png"]
        order_b = ["sub/tile.png", "manifest.json"]
        times_a = {
            "exe": 1_000_000_000,
            "readme": 1_100_000_000,
            "manifest.json": 1_200_000_000,
            "sub/tile.png": 1_300_000_000,
        }
        times_b = {
            "exe": 1_600_000_000,
            "readme": 1_700_000_000,
            "manifest.json": 1_800_000_000,
            "sub/tile.png": 1_900_000_000,
        }
        data = {"manifest.json": b"{}", "sub/tile.png": b"PNG"}

        def build_tree(base: Path, order, times):
            exe = write_bytes(base / "src" / "nexus.exe", b"MZ-exe")
            assets = base / "assets" / "floor"
            assets.mkdir(parents=True, exist_ok=True)
            created = {}
            for rel in order:
                created[rel] = write_bytes(assets / rel, data[rel])
            readme = write_bytes(
                base / "packaging" / "README.txt", b"The Nexus\n"
            )
            os.utime(exe, (times["exe"], times["exe"]))
            os.utime(readme, (times["readme"], times["readme"]))
            for rel, path in created.items():
                os.utime(path, (times[rel], times[rel]))
            out = base / "dist"
            out.mkdir()
            return exe, assets, readme, out

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe_a, assets_a, readme_a, out_a = build_tree(
                root / "a", order_a, times_a
            )
            exe_b, assets_b, readme_b, out_b = build_tree(
                root / "b", order_b, times_b
            )
            proc_a = self.run_packager(
                *cli_args(exe_a, assets_a, readme_a, out_a)
            )
            proc_b = self.run_packager(
                *cli_args(exe_b, assets_b, readme_b, out_b)
            )
            self.assertEqual(
                proc_a.returncode,
                0,
                f"stdout={proc_a.stdout!r} stderr={proc_a.stderr!r}",
            )
            self.assertEqual(
                proc_b.returncode,
                0,
                f"stdout={proc_b.stdout!r} stderr={proc_b.stderr!r}",
            )
            zip_a = (out_a / "nexus-windows-x64.zip").read_bytes()
            zip_b = (out_b / "nexus-windows-x64.zip").read_bytes()
            self.assertEqual(zip_a, zip_b, "zips must be byte-identical")
            self.assertEqual(
                (out_a / "SHA256SUMS.txt").read_bytes(),
                (out_b / "SHA256SUMS.txt").read_bytes(),
                "checksum files must be byte-identical",
            )
            for out in (out_a, out_b):
                with zipfile.ZipFile(out / "nexus-windows-x64.zip") as zf:
                    names = zf.namelist()
                    self.assertEqual(names, sorted(names))
                    self.assertEqual(zf.comment, b"")
                    for info in zf.infolist():
                        self.assertEqual(
                            info.date_time,
                            ZIP_EPOCH,
                            f"{info.filename} date_time must be the ZIP epoch",
                        )
                        self.assertEqual(
                            info.create_system,
                            0,
                            f"{info.filename} create_system must be 0",
                        )
                        self.assertEqual(
                            info.external_attr,
                            EXPECTED_ZIP_ATTR,
                            f"{info.filename} external_attr must be 0o644 << 16",
                        )
                        self.assertEqual(
                            info.compress_type,
                            zipfile.ZIP_DEFLATED,
                            f"{info.filename} must be deflated",
                        )
                        self.assertEqual(
                            info.extra,
                            b"",
                            f"{info.filename} must have no extra fields",
                        )
                        self.assertEqual(
                            info.flag_bits & 0x08,
                            0,
                            f"{info.filename} must not use a data descriptor",
                        )

    # -- P10-P11: out/input rules, zero-byte asset -------------------------

    def test_p10_out_path_that_is_a_file_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, readme, _ = self.make_valid_inputs(
                root, create_out=False
            )
            out = write_bytes(root / "dist-is-file", b"not a directory")
            before = self.snapshot(root)
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assert_validation_failure(
                proc,
                f"error: output path is not a directory: {out.resolve()}",
            )
            self.assertEqual(self.snapshot(root), before)

    def test_p10_out_containing_an_input_is_rejected(self):
        cases = ("exe", "assets", "readme")
        for kind in cases:
            with self.subTest(input=kind):
                with tempfile.TemporaryDirectory() as td:
                    root = Path(td)
                    out = root / "dist"
                    out.mkdir(parents=True, exist_ok=True)
                    write_bytes(out / "keep.txt", b"keep")
                    if kind == "exe":
                        exe = write_bytes(out / "nexus.exe", b"MZ-exe")
                        assets = self.make_valid_assets(root)
                        readme = self.make_valid_readme(root)
                    elif kind == "assets":
                        exe = self.make_valid_exe(root)
                        assets = out / "assets" / "floor"
                        write_bytes(assets / "manifest.json", b"{}")
                        readme = self.make_valid_readme(root)
                    else:
                        exe = self.make_valid_exe(root)
                        assets = self.make_valid_assets(root)
                        readme = write_bytes(out / "README.txt", b"The Nexus\n")
                    before = self.snapshot(root)
                    proc = self.run_packager(
                        *cli_args(exe, assets, readme, out)
                    )
                    self.assert_validation_failure(
                        proc,
                        f"error: output directory contains an input: {out.resolve()}",
                    )
                    self.assertEqual(
                        self.snapshot(root),
                        before,
                        "inputs and existing out contents must be unchanged",
                    )

    def test_p11_zero_byte_asset_is_included(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = root / "assets" / "floor"
            write_bytes(assets / "manifest.json", b"{}")
            write_bytes(assets / "sub" / "tile.png", b"PNG")
            write_bytes(assets / "empty.dat", b"")
            readme = self.make_valid_readme(root)
            out = root / "dist"
            out.mkdir()
            proc = self.run_packager(*cli_args(exe, assets, readme, out))
            self.assertEqual(
                proc.returncode,
                0,
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            with zipfile.ZipFile(out / "nexus-windows-x64.zip") as zf:
                self.assertIn("assets/floor/empty.dat", zf.namelist())
                self.assertEqual(zf.read("assets/floor/empty.dat"), b"")
                self.assertEqual(
                    zf.getinfo("assets/floor/empty.dat").file_size, 0
                )

    # -- P12: argparse errors and help -------------------------------------

    def test_p12_missing_required_flag_exits_2_without_outputs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe = self.make_valid_exe(root)
            assets = self.make_valid_assets(root)
            readme = self.make_valid_readme(root)
            before = self.snapshot(root)
            proc = self.run_packager(
                "--exe",
                exe,
                "--assets",
                assets,
                "--readme",
                readme,
            )
            self.assertEqual(
                proc.returncode,
                2,
                f"argparse must exit 2; stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            self.assertEqual(proc.stdout, "")
            self.assertIn("--out", proc.stderr)
            self.assertEqual(self.snapshot(root), before)

    def test_p12_unknown_argument_exits_2_without_outputs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exe, assets, readme, out = self.make_valid_inputs(
                root, create_out=False
            )
            proc = self.run_packager(
                *cli_args(exe, assets, readme, out), "--unknown-flag"
            )
            self.assertEqual(
                proc.returncode,
                2,
                f"argparse must exit 2; stdout={proc.stdout!r} stderr={proc.stderr!r}",
            )
            self.assertFalse(out.exists())

    def test_help_prints_usage_and_exits_0(self):
        proc = self.run_packager("--help")
        self.assertEqual(proc.returncode, 0, f"stderr={proc.stderr!r}")
        self.assertIn("usage", proc.stdout.lower())

    # -- P13: static checks of the packager source -------------------------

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
                self.assertEqual(
                    node.level, 0, "standalone script must not use relative imports"
                )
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
        self.assertEqual(
            imported & forbidden,
            set(),
            f"packager must not import network/process modules: {sorted(imported & forbidden)}",
        )

        # No gh invocation: no execution helpers and no command string starting with gh.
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
            hasattr(module, "PackageError"),
            "module must expose PackageError",
        )
        self.assertTrue(
            issubclass(module.PackageError, Exception),
            "PackageError must be an Exception subclass",
        )
        self.assertTrue(
            callable(getattr(module, "package_release", None)),
            "module must expose callable package_release",
        )
        self.assertTrue(
            callable(getattr(module, "main", None)),
            "module must expose callable main",
        )

    # -- P14: out is repo root or an ancestor containing inputs -----------

    def test_p14_out_at_or_above_repo_root_is_rejected_without_deleting(self):
        for label, out_relative in (("repo root", "repo"), ("ancestor", ".")):
            with self.subTest(out=label):
                with tempfile.TemporaryDirectory() as td:
                    root = Path(td)
                    repo = root / "repo"
                    exe = write_bytes(repo / "build" / "Release" / "nexus.exe", b"MZ-exe")
                    assets = repo / "assets" / "floor"
                    write_bytes(assets / "manifest.json", b"{}")
                    readme = write_bytes(
                        repo / "packaging" / "README.txt", b"The Nexus\n"
                    )
                    write_bytes(repo / "README.md", b"# keep\n")
                    write_bytes(repo / "src" / "main.cpp", b"int main() { return 0; }\n")
                    out = (root / out_relative).resolve()
                    before = self.snapshot(root)
                    proc = self.run_packager(
                        *cli_args(exe, assets, readme, out)
                    )
                    self.assert_validation_failure(
                        proc,
                        f"error: output directory contains an input: {out}",
                    )
                    self.assertEqual(
                        self.snapshot(root),
                        before,
                        "existing repository files must not be deleted or changed",
                    )


if __name__ == "__main__":
    unittest.main()
