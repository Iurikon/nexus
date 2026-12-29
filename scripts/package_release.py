"""Package Nexus builds and collect release assets.

Python 3 standard library only. No network, no subprocesses, no environment
reads. See docs/design/releases-ports-scores.md section 2.4 and
docs/design/release-pipeline.md section 5.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import shutil
import sys
import zipfile
from pathlib import Path

WIN_ZIP_NAME = "nexus-windows-x64.zip"
EXE_NAME = "nexus.exe"
NOTICES_NAME = "THIRD-PARTY-LICENSES.txt"
SUMS_NAME = "SHA256SUMS.txt"
ZIP_EPOCH = (1980, 1, 1, 0, 0, 0)
WIN_ZIP_ATTR = 0o644 << 16
MAC_FILE_ATTR = 0o100644 << 16
MAC_EXEC_ATTR = 0o100755 << 16
VERSION_RE = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)")
MAC_ARCHES = ("arm64", "x64")


class PackageError(Exception):
    """Raised for a user-facing validation or packaging error."""


def _validate_version(text: str, *, allow_zero: bool = False) -> str:
    if not VERSION_RE.fullmatch(text):
        raise PackageError(f"not a release version: {text}")
    if not allow_zero and text == "0.0.0":
        raise PackageError(f"not a release version: {text}")
    return text


def check_version(text: str) -> str:
    """Return text if it is a valid MAJOR.MINOR.PATCH release version."""
    return _validate_version(text, allow_zero=False)


def expected_assets(version: str) -> list[str]:
    """Return the sorted list of the seven release package filenames."""
    return sorted(
        [
            EXE_NAME,
            WIN_ZIP_NAME,
            "nexus-macos-arm64.zip",
            "nexus-macos-x64.zip",
            f"nexus_{version}-1_amd64.deb",
            f"nexus-{version}-1.fc44.x86_64.rpm",
            f"nexus-{version}-1-x86_64.pkg.tar.zst",
        ]
    )


def _collect_assets(assets_dir: Path, category: str) -> list[tuple[str, Path]]:
    """Return (archive name, source path) for every regular file under assets_dir."""
    files: list[tuple[str, Path]] = []
    for path in assets_dir.rglob("*"):
        if path.is_file():
            relative = path.relative_to(assets_dir).as_posix()
            files.append((f"assets/{category}/{relative}", path))
    files.sort(key=lambda item: item[0])
    return files


def _validate_out_dir(out_dir: Path, inputs: list[Path]) -> None:
    if out_dir.exists() and not out_dir.is_dir():
        raise PackageError(f"output path is not a directory: {out_dir.resolve()}")
    resolved_out = out_dir.resolve()
    for input_path in inputs:
        resolved_input = input_path.resolve()
        if resolved_input == resolved_out or resolved_out in resolved_input.parents:
            raise PackageError(
                f"output directory contains an input: {resolved_out}"
            )


def _clean_output_dir(out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    for child in out_dir.iterdir():
        if child.is_dir() and not child.is_symlink():
            shutil.rmtree(child)
        else:
            child.unlink()


def _write_zip(
    out_path: Path,
    entries: list[tuple[str, bytes, int]],
    *,
    create_system: int,
) -> None:
    with zipfile.ZipFile(
        out_path,
        mode="w",
        compression=zipfile.ZIP_DEFLATED,
        compresslevel=9,
    ) as archive:
        for name, data, external_attr in entries:
            info = zipfile.ZipInfo(name, date_time=ZIP_EPOCH)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = create_system
            info.external_attr = external_attr
            info.extra = b""
            archive.writestr(
                info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9
            )


def package_windows(
    exe: Path | str,
    assets_dir: Path | str,
    themes_dir: Path | str,
    readme: Path | str,
    license_file: Path | str,
    notices: Path | str,
    out_dir: Path | str,
) -> None:
    """Validate inputs, clean out_dir, and write nexus.exe and nexus-windows-x64.zip."""
    exe_path = Path(exe)
    assets_path = Path(assets_dir)
    themes_path = Path(themes_dir)
    readme_path = Path(readme)
    license_path = Path(license_file)
    notices_path = Path(notices)
    out_path = Path(out_dir)

    if not exe_path.is_file():
        raise PackageError(f"executable not found: {exe_path}")
    if exe_path.stat().st_size == 0:
        raise PackageError(f"executable is empty: {exe_path}")
    if not assets_path.is_dir():
        raise PackageError(f"assets folder not found: {assets_path}")
    floor_files = _collect_assets(assets_path, "floor")
    if not floor_files:
        raise PackageError(f"assets folder has no files: {assets_path}")
    if not themes_path.is_dir():
        raise PackageError(f"themes folder not found: {themes_path}")
    theme_files = _collect_assets(themes_path, "themes")
    if not theme_files:
        raise PackageError(f"themes folder has no files: {themes_path}")
    if not readme_path.is_file():
        raise PackageError(f"readme not found: {readme_path}")
    if readme_path.stat().st_size == 0:
        raise PackageError(f"readme is empty: {readme_path}")
    if not license_path.is_file():
        raise PackageError(f"license not found: {license_path}")
    if license_path.stat().st_size == 0:
        raise PackageError(f"license is empty: {license_path}")
    if not notices_path.is_file():
        raise PackageError(f"notices not found: {notices_path}")
    if notices_path.stat().st_size == 0:
        raise PackageError(f"notices is empty: {notices_path}")
    _validate_out_dir(
        out_path,
        [
            exe_path,
            assets_path,
            themes_path,
            readme_path,
            license_path,
            notices_path,
        ],
    )

    exe_bytes = exe_path.read_bytes()
    entries: list[tuple[str, bytes, int]] = [
        ("LICENSE.txt", license_path.read_bytes(), WIN_ZIP_ATTR),
        ("README.txt", readme_path.read_bytes(), WIN_ZIP_ATTR),
        (NOTICES_NAME, notices_path.read_bytes(), WIN_ZIP_ATTR),
        *((name, path.read_bytes(), WIN_ZIP_ATTR) for name, path in floor_files),
        *((name, path.read_bytes(), WIN_ZIP_ATTR) for name, path in theme_files),
        (EXE_NAME, exe_bytes, WIN_ZIP_ATTR),
    ]
    entries.sort(key=lambda item: item[0])

    _clean_output_dir(out_path)
    (out_path / EXE_NAME).write_bytes(exe_bytes)
    _write_zip(out_path / WIN_ZIP_NAME, entries, create_system=0)


def package_macos(
    app: Path | str,
    arch: str,
    readme: Path | str,
    license_file: Path | str,
    notices: Path | str,
    out_dir: Path | str,
) -> None:
    """Validate a macOS .app bundle, clean out_dir, and write nexus-macos-<arch>.zip."""
    if arch not in MAC_ARCHES:
        raise PackageError(f"unsupported macOS architecture: {arch}")
    app_path = Path(app)
    readme_path = Path(readme)
    license_path = Path(license_file)
    notices_path = Path(notices)
    out_path = Path(out_dir)

    if app_path.is_symlink():
        raise PackageError(f"app bundle contains a link: {app_path}")
    if not app_path.is_dir():
        raise PackageError(f"app bundle not found: {app_path}")

    bundle_files: list[tuple[str, Path]] = []
    for entry in sorted(app_path.rglob("*"), key=lambda p: p.relative_to(app_path).as_posix()):
        if entry.is_symlink():
            raise PackageError(f"app bundle contains a link: {entry}")
        if entry.is_file():
            rel = entry.relative_to(app_path).as_posix()
            bundle_files.append((f"Nexus.app/{rel}", entry))

    main_binary = app_path / "Contents" / "MacOS" / "nexus"
    if not main_binary.is_file():
        raise PackageError(f"app bundle not found: {app_path}")

    if not readme_path.is_file():
        raise PackageError(f"readme not found: {readme_path}")
    if readme_path.stat().st_size == 0:
        raise PackageError(f"readme is empty: {readme_path}")
    if not license_path.is_file():
        raise PackageError(f"license not found: {license_path}")
    if license_path.stat().st_size == 0:
        raise PackageError(f"license is empty: {license_path}")
    if not notices_path.is_file():
        raise PackageError(f"notices not found: {notices_path}")
    if notices_path.stat().st_size == 0:
        raise PackageError(f"notices is empty: {notices_path}")
    _validate_out_dir(out_path, [app_path, readme_path, license_path, notices_path])

    entries: list[tuple[str, bytes, int]] = [
        ("LICENSE.txt", license_path.read_bytes(), MAC_FILE_ATTR),
        ("README.txt", readme_path.read_bytes(), MAC_FILE_ATTR),
        (NOTICES_NAME, notices_path.read_bytes(), MAC_FILE_ATTR),
    ]
    for archive_name, src in bundle_files:
        attr = (
            MAC_EXEC_ATTR
            if archive_name.startswith("Nexus.app/Contents/MacOS/")
            else MAC_FILE_ATTR
        )
        entries.append((archive_name, src.read_bytes(), attr))
    entries.sort(key=lambda item: item[0])

    _clean_output_dir(out_path)
    zip_name = f"nexus-macos-{arch}.zip"
    _write_zip(out_path / zip_name, entries, create_system=3)


def collect(
    in_dir: Path | str,
    version: str,
    out_dir: Path | str,
) -> None:
    """Validate all seven platform packages, copy to out_dir, and write SHA256SUMS.txt."""
    _validate_version(version, allow_zero=True)
    in_path = Path(in_dir)
    out_path = Path(out_dir)

    if not in_path.is_dir():
        raise PackageError(f"input folder not found: {in_path}")
    _validate_out_dir(out_path, [in_path])

    names = expected_assets(version)
    expected_set = set(names)

    for name in names:
        candidate = in_path / name
        if not candidate.is_file():
            raise PackageError(f"missing package: {name}")

    for child in sorted(in_path.iterdir(), key=lambda p: p.name):
        if child.name not in expected_set:
            raise PackageError(f"unexpected package: {child.name}")

    payloads: list[tuple[str, bytes]] = []
    for name in names:
        src = in_path / name
        if src.stat().st_size == 0:
            raise PackageError(f"package is empty: {name}")
        payloads.append((name, src.read_bytes()))

    _clean_output_dir(out_path)
    sum_lines: list[str] = []
    for name, data in payloads:
        (out_path / name).write_bytes(data)
        digest = hashlib.sha256(data).hexdigest()
        sum_lines.append(f"{digest}  {name}\n")

    (out_path / SUMS_NAME).write_bytes("".join(sum_lines).encode("ascii"))


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Package Nexus release builds and collect release assets."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_ver = sub.add_parser(
        "check-version", help="validate a MAJOR.MINOR.PATCH release version"
    )
    p_ver.add_argument("version", help="version string to validate")

    p_win = sub.add_parser("windows", help="package the Windows x64 build")
    p_win.add_argument("--exe", required=True, help="path to the built nexus.exe")
    p_win.add_argument(
        "--assets", required=True, help="path to the floor assets folder (assets/floor)"
    )
    p_win.add_argument(
        "--themes", required=True, help="path to the themes folder (assets/themes)"
    )
    p_win.add_argument(
        "--readme", required=True, help="path to the packaged README source"
    )
    p_win.add_argument("--license", required=True, help="path to the LICENSE file")
    p_win.add_argument(
        "--notices", required=True, help="path to THIRD-PARTY-LICENSES.txt"
    )
    p_win.add_argument("--out", required=True, help="output directory")

    p_mac = sub.add_parser("macos", help="package a macOS Nexus.app bundle")
    p_mac.add_argument("--app", required=True, help="path to staged Nexus.app")
    p_mac.add_argument(
        "--arch",
        required=True,
        choices=MAC_ARCHES,
        help="target architecture (arm64 or x64)",
    )
    p_mac.add_argument(
        "--readme", required=True, help="path to the packaged README source"
    )
    p_mac.add_argument("--license", required=True, help="path to the LICENSE file")
    p_mac.add_argument(
        "--notices", required=True, help="path to THIRD-PARTY-LICENSES.txt"
    )
    p_mac.add_argument("--out", required=True, help="output directory")

    p_col = sub.add_parser(
        "collect", help="collect all platform packages and write SHA256SUMS.txt"
    )
    p_col.add_argument(
        "--in", dest="in_dir", required=True, help="directory with downloaded packages"
    )
    p_col.add_argument("--version", required=True, help="release version")
    p_col.add_argument("--out", required=True, help="output directory")

    return parser


def main(argv: list[str] | None = None) -> int:
    """Parse subcommand flags, run the requested operation, return 0 or 1."""
    parser = _build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "check-version":
            check_version(args.version)
            return 0
        if args.command == "windows":
            package_windows(
                args.exe,
                args.assets,
                args.themes,
                args.readme,
                args.license,
                args.notices,
                args.out,
            )
            print(f"packaged {args.out}/{WIN_ZIP_NAME}")
            return 0
        if args.command == "macos":
            package_macos(
                args.app,
                args.arch,
                args.readme,
                args.license,
                args.notices,
                args.out,
            )
            print(f"packaged {args.out}/nexus-macos-{args.arch}.zip")
            return 0
        if args.command == "collect":
            collect(args.in_dir, args.version, args.out)
            print(f"collected {args.out}/{SUMS_NAME}")
            return 0
    except (PackageError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
