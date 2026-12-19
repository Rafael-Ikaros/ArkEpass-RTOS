#!/usr/bin/env python3
"""
Package ArkEPass FreeRTOS Next release deliverables from a CMake ARM build:
  1. ArkEPass-RTOS-Flash-Toolkit-<ver>.zip  (SPI-NAND first-time FEL flasher + firmware + guide + optional xfel)
  2. ArkEPass-RTOS-SDCard-<ver>.img.zip     (Bootable TF/SD card cold-boot image + SHA256SUMS)
  3. ArkEPass-RTOS-OTA-<ver>.epu            (Zero-FEL A/B universal OTA update package)
  4. SHA256SUMS                             (Top-level checksum manifest)
"""

import argparse
import hashlib
import shutil
import zipfile
from pathlib import Path


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def write_sha256sums(files: list[Path], out_file: Path) -> None:
    lines = [f"{sha256_file(p)}  {p.name}" for p in files]
    out_file.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--images-dir", type=Path, required=True, help="Path to build-arm/images")
    ap.add_argument("--tools-dir", type=Path, required=True, help="Path to repo tools/ directory")
    ap.add_argument("--out-dir", type=Path, required=True, help="Output directory for release artifacts")
    ap.add_argument("--version", default="dev", help="Version label for artifact filenames")
    ap.add_argument("--xfel-win", type=Path, default=None, help="Optional Windows xfel.exe to bundle into flash toolkit")
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    img = args.images_dir
    kit_dir = args.tools_dir / "flash_kit"

    req_imgs = [
        img / "epass-spl-nand.bin",
        img / "epass-spl.bin",
        img / "epass-fw.epfw",
        img / "epass-universal.epu",
        img / "epass-sdcard.img",
    ]
    for p in req_imgs:
        if not p.is_file():
            raise SystemExit(f"Missing required build output: {p}")

    # 1. Standalone OTA .epu
    ota_out = args.out_dir / f"ArkEPass-RTOS-OTA-{args.version}.epu"
    shutil.copy2(img / "epass-universal.epu", ota_out)

    # 2. SPI-NAND Flash Toolkit ZIP
    toolkit_zip = args.out_dir / f"ArkEPass-RTOS-Flash-Toolkit-{args.version}.zip"
    toolkit_files = [
        (img / "epass-universal.epu", "epass-universal.epu"),
        (img / "epass-spl-nand.bin", "epass-spl-nand.bin"),
        (img / "epass-fw.epfw", "epass-fw.epfw"),
        (args.tools_dir / "flash_universal.py", "flash_universal.py"),
        (args.tools_dir / "pack_universal.py", "pack_universal.py"),
        (kit_dir / "flash-windows.bat", "flash-windows.bat"),
        (kit_dir / "flash-linux.sh", "flash-linux.sh"),
        (kit_dir / "FLASH_GUIDE.md", "FLASH_GUIDE.md"),
    ]
    if (img / "epass-bootloader.epfw").is_file():
        toolkit_files.insert(2, (img / "epass-bootloader.epfw", "epass-bootloader.epfw"))
    if args.xfel_win and args.xfel_win.is_file():
        toolkit_files.append((args.xfel_win, "xfel.exe"))

    inner_sums = "\n".join(
        f"{sha256_file(src)}  {arc}" for src, arc in toolkit_files
    ) + "\n"

    with zipfile.ZipFile(toolkit_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for src, arc in toolkit_files:
            zf.write(src, arcname=arc)
        zf.writestr("SHA256SUMS", inner_sums)

    # 3. Bootable SD/TF Card Image ZIP
    sd_zip = args.out_dir / f"ArkEPass-RTOS-SDCard-{args.version}.img.zip"
    sd_sum = f"{sha256_file(img / 'epass-sdcard.img')}  epass-sdcard.img\n"
    with zipfile.ZipFile(sd_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zf.write(img / "epass-sdcard.img", arcname="epass-sdcard.img")
        zf.write(kit_dir / "FLASH_GUIDE.md", arcname="FLASH_GUIDE.md")
        zf.writestr("SHA256SUMS", sd_sum)

    # 4. Top-level SHA256SUMS
    deliverables = [toolkit_zip, sd_zip, ota_out]
    write_sha256sums(deliverables, args.out_dir / "SHA256SUMS")

    print("Packaged release deliverables:")
    for p in deliverables + [args.out_dir / "SHA256SUMS"]:
        print(f"  {p.name:48s} {p.stat().st_size / (1024*1024):6.2f} MiB")


if __name__ == "__main__":
    main()
