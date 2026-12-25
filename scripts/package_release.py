"""Package the Windows x64 Nexus build for release.

Python 3 standard library only. No network, no subprocesses, no environment
reads. See docs/design/release-pipeline.md section 5.
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import sys
import zipfile
from pathlib import Path

ZIP_NAME = "nexus-windows-x64.zip"
EXE_NAME = "nexus.exe"
SUMS_NAME = "SHA256SUMS.txt"
ZIP_EPOCH = (1980, 1, 1, 0, 0, 0)
ZIP_EXTERNAL_ATTR = 0o644 << 16


class PackageError(Exception):
    """Raised for a user-facing validation or packaging error."""


def _collect_assets(assets_dir: Path) -> list[tuple[str, Path]]:
    """Return (archive name, source path) for every regular file under assets_dir."""
    files: list[tuple[str, Path]] = []
    for path in assets_dir.rglob("*"):
        if path.is_file():
            relative = path.relative_to(assets_dir).as_posix()
            files.append((f"assets/floor/{relative}", path))
    files.sort(key=lambda item: item[0])
    return files


def _validate(
    exe: Path,
    assets_dir: Path,
    readme: Path,
    out_dir: Path,
) -> list[tuple[str, Path]]:
    if not exe.is_file():
        raise PackageError(f"executable not found: {exe}")
    if exe.stat().st_size == 0:
        raise PackageError(f"executable is empty: {exe}")
    if not assets_dir.is_dir():
        raise PackageError(f"assets folder not found: {assets_dir}")
    asset_files = _collect_assets(assets_dir)
    if not asset_files:
        raise PackageError(f"assets folder has no files: {assets_dir}")
    if not readme.is_file():
        raise PackageError(f"readme not found: {readme}")
    if readme.stat().st_size == 0:
        raise PackageError(f"readme is empty: {readme}")
    if out_dir.exists() and not out_dir.is_dir():
        raise PackageError(f"output path is not a directory: {out_dir.resolve()}")
    resolved_out = out_dir.resolve()
    for input_path in (exe, assets_dir, readme):
        resolved_input = input_path.resolve()
        if resolved_input == resolved_out or resolved_out in resolved_input.parents:
            raise PackageError(
                f"output directory contains an input: {resolved_out}"
            )
    return asset_files


def _clean_output_dir(out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    for child in out_dir.iterdir():
        if child.is_dir() and not child.is_symlink():
            shutil.rmtree(child)
        else:
            child.unlink()


def _write_zip(out_path: Path, entries: list[tuple[str, bytes]]) -> None:
    with zipfile.ZipFile(
        out_path,
        mode="w",
        compression=zipfile.ZIP_DEFLATED,
        compresslevel=9,
    ) as archive:
        for name, data in entries:
            info = zipfile.ZipInfo(name, date_time=ZIP_EPOCH)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 0
            info.external_attr = ZIP_EXTERNAL_ATTR
            info.extra = b""
            archive.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)


def package_release(exe: Path, assets_dir: Path, readme: Path, out_dir: Path) -> None:
    """Validate inputs, clean out_dir, write nexus.exe, zip and SHA256SUMS."""
    exe = Path(exe)
    assets_dir = Path(assets_dir)
    readme = Path(readme)
    out_dir = Path(out_dir)

    asset_files = _validate(exe, assets_dir, readme, out_dir)

    entries: list[tuple[str, bytes]] = [
        ("README.txt", readme.read_bytes()),
        *((name, path.read_bytes()) for name, path in asset_files),
        (EXE_NAME, exe.read_bytes()),
    ]
    entries.sort(key=lambda item: item[0])

    _clean_output_dir(out_dir)

    exe_out = out_dir / EXE_NAME
    exe_out.write_bytes(exe.read_bytes())

    zip_out = out_dir / ZIP_NAME
    _write_zip(zip_out, entries)

    zip_digest = hashlib.sha256(zip_out.read_bytes()).hexdigest()
    exe_digest = hashlib.sha256(exe_out.read_bytes()).hexdigest()
    sums = (
        f"{zip_digest}  {ZIP_NAME}\n"
        f"{exe_digest}  {EXE_NAME}\n"
    ).encode("ascii")
    (out_dir / SUMS_NAME).write_bytes(sums)


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Package the Nexus Windows x64 release."
    )
    parser.add_argument("--exe", required=True, help="path to the built nexus.exe")
    parser.add_argument(
        "--assets", required=True, help="path to the assets folder (assets/floor)"
    )
    parser.add_argument(
        "--readme", required=True, help="path to the packaged README source"
    )
    parser.add_argument("--out", required=True, help="output directory")
    return parser


def main(argv: list[str] | None = None) -> int:
    """Parse flags, call package_release, return 0 or 1."""
    parser = _build_parser()
    args = parser.parse_args(argv)
    out_str = args.out
    try:
        package_release(
            Path(args.exe),
            Path(args.assets),
            Path(args.readme),
            Path(out_str),
        )
    except PackageError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"packaged {out_str}/{ZIP_NAME}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
