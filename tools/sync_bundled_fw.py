#!/usr/bin/env python3
"""Sync Standard + Lite firmware builds into tools/flasher_gui/bundled_fw/ for Go embed.

Usage:
    python tools/sync_bundled_fw.py [--std build-arm/images] [--lite build-arm-lite/images]
"""

import argparse
import shutil
import zipfile
from pathlib import Path


def sync_variant(src_dir: Path, dst_dir: Path, label: str) -> None:
    if not src_dir.is_dir():
        print(f"[skip] {label}: {src_dir} not found")
        return

    dst_dir.mkdir(parents=True, exist_ok=True)
    epu_src = src_dir / "epass-universal.epu"
    if epu_src.is_file():
        epu_dst = dst_dir / "epass-universal.epu"
        shutil.copy2(epu_src, epu_dst)
        print(f"[ok]   {label} EPU: {epu_dst.stat().st_size / (1024 * 1024):.2f} MB -> {epu_dst}")
    else:
        print(f"[warn] {label}: missing {epu_src}")

    sd_img = src_dir / "epass-sdcard.img"
    sd_zip_src = src_dir / "epass-sdcard.img.zip"
    sd_zip_dst = dst_dir / "epass-sdcard.img.zip"
    if sd_zip_src.is_file():
        shutil.copy2(sd_zip_src, sd_zip_dst)
        print(f"[ok]   {label} SD : {sd_zip_dst.stat().st_size / (1024 * 1024):.2f} MB (copied) -> {sd_zip_dst}")
    elif sd_img.is_file():
        with zipfile.ZipFile(sd_zip_dst, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
            zf.write(sd_img, arcname="epass-sdcard.img")
        print(f"[ok]   {label} SD : {sd_zip_dst.stat().st_size / (1024 * 1024):.2f} MB (zipped from {sd_img.stat().st_size / (1024 * 1024):.1f} MB) -> {sd_zip_dst}")
    else:
        print(f"[warn] {label}: missing {sd_img}")


def main() -> int:
    repo = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description="Sync Standard + Lite firmware into tools/flasher_gui/bundled_fw")
    ap.add_argument("--std", type=Path, default=repo / "build-arm" / "images")
    ap.add_argument("--lite", type=Path, default=repo / "build-arm-lite" / "images")
    ap.add_argument("--out", type=Path, default=repo / "tools" / "flasher_gui" / "bundled_fw")
    args = ap.parse_args()

    sync_variant(args.std, args.out / "standard", "Standard")
    sync_variant(args.lite, args.out / "lite", "Lite")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
