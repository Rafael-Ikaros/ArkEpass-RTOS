#!/usr/bin/env python3
"""
Package ArkEPass FreeRTOS Next release deliverables from a CMake ARM build:
  1. ArkEPass-RTOS-Flash-Toolkit-<ver>.zip    (All-in-one GUI + xfel + Drivers + .epu + Firmware/epass-sdcard.img.zip)
  2. ArkEPass-RTOS-Firmware-Bundle-<ver>.zip  (Unified firmware bundle: .epu + epass-sdcard.img for 1-click GUI import)
  3. ArkEPass-RTOS-SDCard-<ver>.img.zip       (Standalone bootable TF/SD card cold-boot image + SHA256SUMS)
  4. ArkEPass-RTOS-OTA-<ver>.epu              (Zero-FEL A/B universal OTA update package)
  5. SHA256SUMS                               (Top-level checksum manifest)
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


def write_sha256sums(files: list[Path], out_file: Path, append: bool = False) -> None:
    new_names = {p.name for p in files}
    lines: list[str] = []
    if append and out_file.is_file():
        for raw in out_file.read_text(encoding="utf-8").splitlines():
            s = raw.strip()
            if not s:
                continue
            parts = s.split(None, 1)
            if len(parts) == 2 and parts[1].strip() in new_names:
                continue
            lines.append(s)
    lines.extend(f"{sha256_file(p)}  {p.name}" for p in files)
    out_file.write_text("\n".join(lines) + "\n", encoding="utf-8")


def find_first(root: Path, filename: str) -> Path | None:
    target = filename.lower()
    for p in sorted(root.rglob("*")):
        if p.is_file() and p.name.lower() == target:
            return p
    return None


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--images-dir", type=Path, required=True, help="Path to build-arm/images")
    ap.add_argument("--tools-dir", type=Path, required=True, help="Path to repo tools/ directory")
    ap.add_argument("--out-dir", type=Path, required=True, help="Output directory for release artifacts")
    ap.add_argument("--version", default="dev", help="Version label for artifact filenames")
    ap.add_argument("--variant", default="", help="Optional firmware variant suffix (e.g. Lite)")
    ap.add_argument("--append-sha256sums", action="store_true", help="Append to existing SHA256SUMS instead of overwriting")
    ap.add_argument("--xfel-win", type=Path, default=None, help="Optional Windows xfel.exe (legacy single-file flag)")
    ap.add_argument("--xfel-dir", type=Path, default=None, help="Directory with extracted Windows xfel (xfel.exe, libusb-1.0.dll, Drivers/zadig-*.exe)")
    ap.add_argument("--gui-exe", type=Path, default=None, help="Optional standalone ArkEPass-Flasher.exe Windows GUI")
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

    prefix = f"ArkEPass-RTOS-{args.variant}" if args.variant else "ArkEPass-RTOS"

    # 1. Standalone OTA .epu
    ota_out = args.out_dir / f"{prefix}-OTA-{args.version}.epu"
    shutil.copy2(img / "epass-universal.epu", ota_out)

    # 2. Bootable SD/TF Card Image ZIP (also embedded into the All-in-One Toolkit)
    sd_zip = args.out_dir / f"{prefix}-SDCard-{args.version}.img.zip"
    sd_sum = f"{sha256_file(img / 'epass-sdcard.img')}  epass-sdcard.img\n"
    with zipfile.ZipFile(sd_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zf.write(img / "epass-sdcard.img", arcname="epass-sdcard.img")
        zf.write(kit_dir / "FLASH_GUIDE.md", arcname="FLASH_GUIDE.md")
        zf.writestr("SHA256SUMS", sd_sum)

    # 3. Unified Firmware Bundle ZIP (.epu + epass-sdcard.img in one file for GUI 1-click import)
    bundle_zip = args.out_dir / f"{prefix}-Firmware-Bundle-{args.version}.zip"
    bundle_sums = (
        f"{sha256_file(img / 'epass-universal.epu')}  epass-universal.epu\n"
        f"{sha256_file(img / 'epass-sdcard.img')}  epass-sdcard.img\n"
    )
    with zipfile.ZipFile(bundle_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zf.write(img / "epass-universal.epu", arcname="epass-universal.epu")
        zf.write(img / "epass-sdcard.img", arcname="epass-sdcard.img")
        zf.writestr("SHA256SUMS", bundle_sums)

    # 4. All-in-One Flash Toolkit ZIP (GUI + xfel + Drivers + .epu + embedded SD .img.zip)
    toolkit_zip = args.out_dir / f"{prefix}-Flash-Toolkit-{args.version}.zip"
    toolkit_files: list[tuple[Path, str]] = []
    if args.gui_exe and args.gui_exe.is_file():
        toolkit_files.append((args.gui_exe, "ArkEPass-Flasher.exe"))

    toolkit_files.extend([
        (img / "epass-universal.epu", "epass-universal.epu"),
        (sd_zip, "Firmware/epass-sdcard.img.zip"),
        (img / "epass-spl-nand.bin", "epass-spl-nand.bin"),
        (img / "epass-fw.epfw", "epass-fw.epfw"),
        (args.tools_dir / "flash_universal.py", "flash_universal.py"),
        (args.tools_dir / "pack_universal.py", "pack_universal.py"),
        (kit_dir / "flash-windows.bat", "flash-windows.bat"),
        (kit_dir / "flash-linux.sh", "flash-linux.sh"),
        (kit_dir / "FLASH_GUIDE.md", "FLASH_GUIDE.md"),
    ])
    if (img / "epass-bootloader.epfw").is_file():
        # Keep Bootloader right beside SPL/FW
        idx = next(i for i, (_, arc) in enumerate(toolkit_files) if arc == "epass-fw.epfw")
        toolkit_files.insert(idx, (img / "epass-bootloader.epfw", "epass-bootloader.epfw"))

    xfel_search_root = args.xfel_dir if (args.xfel_dir and args.xfel_dir.is_dir()) else (
        args.xfel_win.parent if (args.xfel_win and args.xfel_win.is_file()) else None
    )
    if xfel_search_root is not None:
        xfel_exe = args.xfel_win if (args.xfel_win and args.xfel_win.is_file()) else find_first(xfel_search_root, "xfel.exe")
        libusb_dll = find_first(xfel_search_root, "libusb-1.0.dll")
        if xfel_exe is not None:
            if libusb_dll is None:
                raise SystemExit(
                    f"FATAL: Found {xfel_exe} but missing required libusb-1.0.dll under {xfel_search_root}!"
                )
            toolkit_files.append((xfel_exe, "xfel.exe"))
            toolkit_files.append((libusb_dll, "libusb-1.0.dll"))
            for p in sorted(xfel_search_root.rglob("zadig*.exe")):
                toolkit_files.append((p, f"Drivers/{p.name}"))
                break
            zadig_png = find_first(xfel_search_root, "zadig.png")
            if zadig_png is not None:
                toolkit_files.append((zadig_png, "Drivers/zadig.png"))

    inner_sums = "\n".join(
        f"{sha256_file(src)}  {arc}" for src, arc in toolkit_files
    ) + "\n"

    with zipfile.ZipFile(toolkit_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for src, arc in toolkit_files:
            # Already-compressed .img.zip is stored directly to avoid double-deflate overhead
            comp = zipfile.ZIP_STORED if arc.lower().endswith(".zip") else zipfile.ZIP_DEFLATED
            zf.write(src, arcname=arc, compress_type=comp)
        zf.writestr("SHA256SUMS", inner_sums)

    # 5. Top-level SHA256SUMS
    deliverables = [toolkit_zip, bundle_zip, sd_zip, ota_out]
    write_sha256sums(deliverables, args.out_dir / "SHA256SUMS", append=args.append_sha256sums)

    print("Packaged release deliverables:")
    for p in deliverables + [args.out_dir / "SHA256SUMS"]:
        print(f"  {p.name:48s} {p.stat().st_size / (1024*1024):6.2f} MiB")


if __name__ == "__main__":
    main()
