#!/usr/bin/env python3
"""
Package ArkEPass FreeRTOS Next release deliverables (streamlined 4-asset layout):
  1. ArkEPass-Desktop-Win64-<ver>.zip           (Lightweight Windows GUI + xfel + libusb + Zadig + guide)
  2. ArkEPass-RTOS-Firmware-Standard-<ver>.zip  (Standard edition firmware bundle: .epu + epass-sdcard.img)
  3. ArkEPass-RTOS-Firmware-Lite-<ver>.zip      (BigScreen Lite firmware bundle: .epu + epass-sdcard.img)
  4. SHA256SUMS                                 (Top-level checksum manifest; Android APK merged by android CI)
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
    ap.add_argument("--images-dir", type=Path, default=None, help="Path to build-arm/images (packages Firmware-<variant> ZIP)")
    ap.add_argument("--tools-dir", type=Path, required=True, help="Path to repo tools/ directory")
    ap.add_argument("--out-dir", type=Path, required=True, help="Output directory for release artifacts")
    ap.add_argument("--version", default="dev", help="Version label for artifact filenames")
    ap.add_argument("--variant", default="Standard", help="Firmware variant label (e.g. Standard or Lite)")
    ap.add_argument("--append-sha256sums", action="store_true", help="Append to existing SHA256SUMS instead of overwriting")
    ap.add_argument("--xfel-win", type=Path, default=None, help="Optional Windows xfel.exe (legacy single-file flag)")
    ap.add_argument("--xfel-dir", type=Path, default=None, help="Directory with extracted Windows xfel (xfel.exe, libusb-1.0.dll, Drivers/zadig-*.exe)")
    ap.add_argument("--gui-exe", type=Path, default=None, help="Standalone ArkEPass-Flasher.exe Windows GUI (packages Desktop-Win64 ZIP)")
    ap.add_argument("--themes-dir", type=Path, default=None, help="Path to assets/theme_packs (packages standalone ArkEPass-Themes-<ver>.zip)")
    args = ap.parse_args()

    if args.images_dir is None and args.gui_exe is None and args.themes_dir is None:
        raise SystemExit("Must provide at least one of --images-dir, --gui-exe, or --themes-dir")

    args.out_dir.mkdir(parents=True, exist_ok=True)
    kit_dir = args.tools_dir / "flash_kit"
    deliverables: list[Path] = []

    # 1. Unified Firmware Bundle ZIP (.epu + epass-sdcard.img + guide + inner SHA256SUMS)
    if args.images_dir is not None:
        img = args.images_dir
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

        variant_name = args.variant.strip() or "Standard"
        bundle_zip = args.out_dir / f"ArkEPass-RTOS-Firmware-{variant_name}-{args.version}.zip"
        bundle_sums = (
            f"{sha256_file(img / 'epass-universal.epu')}  epass-universal.epu\n"
            f"{sha256_file(img / 'epass-sdcard.img')}  epass-sdcard.img\n"
        )
        with zipfile.ZipFile(bundle_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
            zf.write(img / "epass-universal.epu", arcname="epass-universal.epu")
            zf.write(img / "epass-sdcard.img", arcname="epass-sdcard.img")
            if (kit_dir / "FLASH_GUIDE.md").is_file():
                zf.write(kit_dir / "FLASH_GUIDE.md", arcname="FLASH_GUIDE.md")
            zf.writestr("SHA256SUMS", bundle_sums)
        deliverables.append(bundle_zip)

    # 2. Lightweight Windows Desktop Toolbox ZIP (GUI + xfel + libusb + Zadig + guide; no bundled firmware)
    if args.gui_exe is not None:
        if not args.gui_exe.is_file():
            raise SystemExit(f"Missing required GUI executable: {args.gui_exe}")

        desktop_zip = args.out_dir / f"ArkEPass-Desktop-Win64-{args.version}.zip"
        desktop_files: list[tuple[Path, str]] = [
            (args.gui_exe, "ArkEPass-Flasher.exe"),
        ]
        if (kit_dir / "FLASH_GUIDE.md").is_file():
            desktop_files.append((kit_dir / "FLASH_GUIDE.md", "FLASH_GUIDE.md"))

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
                desktop_files.append((xfel_exe, "xfel.exe"))
                desktop_files.append((libusb_dll, "libusb-1.0.dll"))
                for p in sorted(xfel_search_root.rglob("zadig*.exe")):
                    desktop_files.append((p, f"Drivers/{p.name}"))
                    break
                zadig_png = find_first(xfel_search_root, "zadig.png")
                if zadig_png is not None:
                    desktop_files.append((zadig_png, "Drivers/zadig.png"))

        inner_sums = "\n".join(
            f"{sha256_file(src)}  {arc}" for src, arc in desktop_files
        ) + "\n"

        with zipfile.ZipFile(desktop_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
            for src, arc in desktop_files:
                zf.write(src, arcname=arc, compress_type=zipfile.ZIP_DEFLATED)
            zf.writestr("SHA256SUMS", inner_sums)
        deliverables.append(desktop_zip)

    # 2b. Standalone Official Theme Packs ZIP (never bundled into firmware or desktop zip)
    if args.themes_dir is not None:
        troot = args.themes_dir
        if not troot.is_dir():
            raise SystemExit(f"Missing required themes directory: {troot}")
        themes_zip = args.out_dir / f"ArkEPass-Themes-{args.version}.zip"
        theme_readme = (
            "ArkEPass RTOS Official & Custom Theme Packs\n"
            "===========================================\n\n"
            "Firmware only embeds the built-in PRTS default theme to keep SPI-NAND images lean.\n"
            "All 6 official theme packs are provided under assets/theme_packs/<id>/:\n"
            "  - prts / rhine / endfield / starrail / zzz / genshin\n\n"
            "How to use:\n"
            "  1. Desktop Toolbox / WebUSB Console -> '主题外观' -> '导入自定义主题包 (.zip)'\n"
            "     (compress a single theme folder such as rhine/ into rhine.zip).\n"
            "  2. Or copy assets/theme_packs/<id>/ directly onto device 1:/themes/<id>/ or 0:/themes/<id>/,\n"
            "     then switch via device menu or CLI `ui theme <id>`.\n"
            "  3. Desktop Toolbox also downloads official packs on demand during FEL 8s RAM flash or EPM push.\n"
        )
        theme_files: list[tuple[Path, str]] = []
        for sub in sorted(troot.iterdir()):
            if not sub.is_dir():
                continue
            for fp in sorted(sub.iterdir()):
                if fp.is_file():
                    theme_files.append((fp, f"assets/theme_packs/{sub.name}/{fp.name}"))
        if not theme_files:
            raise SystemExit(f"No theme pack files found under {troot}")
        inner_sums = "\n".join(f"{sha256_file(src)}  {arc}" for src, arc in theme_files) + "\n"
        with zipfile.ZipFile(themes_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
            zf.writestr("README.txt", theme_readme)
            for src, arc in theme_files:
                zf.write(src, arcname=arc, compress_type=zipfile.ZIP_DEFLATED)
            zf.writestr("SHA256SUMS", inner_sums)
        deliverables.append(themes_zip)

    # 3. Top-level SHA256SUMS
    write_sha256sums(deliverables, args.out_dir / "SHA256SUMS", append=args.append_sha256sums)

    print("Packaged release deliverables:")
    for p in deliverables + [args.out_dir / "SHA256SUMS"]:
        print(f"  {p.name:48s} {p.stat().st_size / (1024*1024):6.2f} MiB")


if __name__ == "__main__":
    main()
