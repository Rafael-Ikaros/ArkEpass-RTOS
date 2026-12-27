#!/usr/bin/env python3
"""
Pack a relocatable ARM32 ELF (ET_REL) into an ArkEPass .epapp package folder:
  <out_dir>/app.epapp       (64-byte EPAP header + IEEE CRC32 + ET_REL payload)
  <out_dir>/manifest.json   (metadata read by device app launcher & desktop toolbox)
  <out_dir>/icon.png        (app icon copied alongside)
"""

import argparse
import json
import os
import shutil
import struct
import zlib

EPAPP_MAGIC = 0x50415045  # "EPAP" LE
EPAPP_VERSION = 1
EPAPP_ABI_VER = 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True, help="Input ET_REL .elf/.o")
    ap.add_argument("--slug", required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--desc", required=True)
    ap.add_argument("--version", default="1.1.0")
    ap.add_argument("--entry", required=True)
    ap.add_argument("--icon", required=True)
    ap.add_argument("--argv", action="store_true", help="Entry expects (int argc, char **argv)")
    ap.add_argument("--needs-dma", action="store_true", help="App uses Cedrus/DEFE DMA pool (release background mediaplayer DMA)")
    ap.add_argument("--exts", default="", help="Comma-separated file extensions (e.g. .mp4)")
    ap.add_argument("--default-file", default="", help="Default file when launched without arg")
    ap.add_argument("--extra-manifest", default="", help="Optional JSON file with extra store metadata (storage_hint, data_packs, etc.)")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    with open(args.elf, "rb") as f:
        elf_bytes = f.read()

    if len(elf_bytes) < 52 or elf_bytes[:4] != b"\x7fELF":
        raise SystemExit(f"Not an ELF file: {args.elf}")

    flags = 1 if args.argv else 0
    crc = zlib.crc32(elf_bytes) & 0xFFFFFFFF

    entry_b = args.entry.encode("ascii")[:23]
    entry_b = entry_b + b"\x00" * (24 - len(entry_b))
    slug_b = args.slug.encode("ascii")[:19]
    slug_b = slug_b + b"\x00" * (20 - len(slug_b))

    hdr = struct.pack(
        "<IHHIII24s20s",
        EPAPP_MAGIC,
        EPAPP_VERSION,
        EPAPP_ABI_VER,
        flags,
        len(elf_bytes),
        crc,
        entry_b,
        slug_b,
    )
    assert len(hdr) == 64

    os.makedirs(args.out_dir, exist_ok=True)
    epapp_path = os.path.join(args.out_dir, "app.epapp")
    with open(epapp_path, "wb") as f:
        f.write(hdr)
        f.write(elf_bytes)

    icon_dst = os.path.join(args.out_dir, "icon.png")
    shutil.copyfile(args.icon, icon_dst)

    exts = [e.strip() for e in args.exts.split(",") if e.strip()]
    manifest = {
        "slug": args.slug,
        "name": args.name,
        "desc": args.desc,
        "version": args.version,
        "entry": args.entry,
        "needs_file": bool(args.argv),
        "needs_dma": bool(args.needs_dma),
        "exts": exts,
        "default_file": args.default_file,
        "size": len(hdr) + len(elf_bytes),
        "crc32": f"0x{crc:08x}",
    }
    if args.extra_manifest:
        with open(args.extra_manifest, "r", encoding="utf-8") as ef:
            extra = json.load(ef)
        if not isinstance(extra, dict):
            raise SystemExit(f"--extra-manifest root must be a JSON object: {args.extra_manifest}")
        protected = {"slug", "entry", "size", "crc32"}
        for k, v in extra.items():
            if k not in protected:
                manifest[k] = v
    with open(os.path.join(args.out_dir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)

    print(f"[mk_epapp] {args.slug}: app.epapp={len(hdr)+len(elf_bytes)} B crc=0x{crc:08x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
