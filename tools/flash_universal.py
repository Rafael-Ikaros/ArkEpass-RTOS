#!/usr/bin/env python3
"""
ArkEPass Universal Multi-SoC FEL Flasher

Automatically probes the connected Allwinner FEL device (`xfel version`),
identifies F1C100s/F1C200s (0x00166300) vs D1s/F133 (0x00185900), extracts
the matching SPL + EPFW from a universal `.epu` container, writes A/B SPL +
Slot A with SHA-256 readback verification, and resets the board.
"""

import argparse
import hashlib
import re
import subprocess
import tempfile
import zlib
from pathlib import Path

from pack_universal import parse_epu, SOC_SUNIV_F1C200S, SOC_SUN20I_D1S

BOOTCTRL_A_OFFSET = 0x040000
BOOTCTRL_B_OFFSET = 0x060000
BL_OFFSET = 0x080000
SLOT_A_OFFSET = 0x100000
DATA_START_OFFSET = 0x1100000


def run_xfel(xfel: Path, *args: str) -> str:
    res = subprocess.run([str(xfel), *args], capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"xfel {' '.join(args)} failed:\n{res.stdout}\n{res.stderr}")
    return res.stdout


def detect_fel_soc(xfel: Path) -> tuple[int, str]:
    out = run_xfel(xfel, "version")
    m = re.search(r"ID=0x([0-9a-fA-F]{8})", out)
    if not m:
        raise RuntimeError(f"Could not parse FEL ID from:\n{out}")
    chip_id = int(m.group(1), 16)
    if chip_id == 0x00166300:
        return SOC_SUNIV_F1C200S, f"Allwinner F1C100s/F1C200s (FEL 0x{chip_id:08x})"
    if chip_id == 0x00185900:
        return SOC_SUN20I_D1S, f"Allwinner D1s/F133 (FEL 0x{chip_id:08x})"
    raise RuntimeError(f"Unsupported Allwinner FEL ID: 0x{chip_id:08x}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--xfel", type=Path, required=True, help="Path to xfel binary")
    ap.add_argument("--epu", type=Path, required=True, help="Path to epass-universal.epu")
    ap.add_argument("--factory-clean", action="store_true",
                    help="Also erase bootctrl A/B and FAT header block (Block 132) for clean universal first-boot")
    ap.add_argument("--no-reset", action="store_true")
    args = ap.parse_args()

    raw = args.epu.read_bytes()
    meta = parse_epu(raw)
    soc_id, soc_desc = detect_fel_soc(args.xfel)
    print(f"[flash] Detected FEL target: {soc_desc}")

    ent = next((e for e in meta["entries"] if (e["soc_id"] & 0xFFFFFF00) == (soc_id & 0xFFFFFF00)), None)
    if not ent:
        raise SystemExit(f"[flash] ERROR: {args.epu.name} does not contain firmware for {soc_desc}")

    epfw = raw[ent["epfw_offset"]:ent["epfw_offset"] + ent["epfw_size"]]
    if (zlib.crc32(epfw) & 0xFFFFFFFF) != ent["epfw_crc32"]:
        raise SystemExit("[flash] ERROR: Embedded EPFW CRC32 mismatch")
    spl = raw[ent["spl_offset"]:ent["spl_offset"] + ent["spl_size"]] if ent["spl_size"] else b""
    if spl and (zlib.crc32(spl) & 0xFFFFFFFF) != ent["spl_crc32"]:
        raise SystemExit("[flash] ERROR: Embedded SPL CRC32 mismatch")
    bl = raw[meta["bl_offset"]:meta["bl_offset"] + meta["bl_size"]] if meta.get("bl_size") else b""
    if bl and (zlib.crc32(bl) & 0xFFFFFFFF) != meta["bl_crc32"]:
        raise SystemExit("[flash] ERROR: Embedded Bootloader CRC32 mismatch")

    print(run_xfel(args.xfel, "spinand").strip())

    with tempfile.TemporaryDirectory() as td:
        td_p = Path(td)
        if spl:
            spl_f = td_p / "spl.bin"
            spl_f.write_bytes(spl)
            print(f"[flash] Writing SPL A (0x000000) & SPL B (0x020000), {len(spl)} B...")
            run_xfel(args.xfel, "spinand", "write", "0x0", str(spl_f))
            run_xfel(args.xfel, "spinand", "write", "0x20000", str(spl_f))

        if args.factory_clean:
            print(f"[flash] Erasing bootctrl A/B (0x40000) & full DHARA data area ({hex(DATA_START_OFFSET)}, 0x6f00000)...")
            run_xfel(args.xfel, "spinand", "erase", hex(BOOTCTRL_A_OFFSET), "0x40000")
            run_xfel(args.xfel, "spinand", "erase", hex(DATA_START_OFFSET), "0x6f00000")

        if bl:
            bl_f = td_p / "bootloader.epfw"
            bl_rb = td_p / "bootloader.readback"
            bl_f.write_bytes(bl)
            print(f"[flash] Writing Standalone Bootloader ({hex(BL_OFFSET)}), {len(bl)} B...")
            run_xfel(args.xfel, "spinand", "write", hex(BL_OFFSET), str(bl_f))
            run_xfel(args.xfel, "spinand", "read", hex(BL_OFFSET), str(len(bl)), str(bl_rb))
            if hashlib.sha256(bl).hexdigest() != hashlib.sha256(bl_rb.read_bytes()).hexdigest():
                raise SystemExit("[flash] FATAL: Bootloader SHA-256 readback mismatch!")
            print("[flash] Bootloader SHA-256 VERIFIED OK!")

        fw_f = td_p / "fw.epfw"
        rb_f = td_p / "fw.readback"
        fw_f.write_bytes(epfw)
        print(f"[flash] Writing FW Slot A ({hex(SLOT_A_OFFSET)}), {len(epfw)} B...")
        run_xfel(args.xfel, "spinand", "write", hex(SLOT_A_OFFSET), str(fw_f))
        print("[flash] Reading back FW Slot A for SHA-256 verification...")
        run_xfel(args.xfel, "spinand", "read", hex(SLOT_A_OFFSET), str(len(epfw)), str(rb_f))

        h_src = hashlib.sha256(epfw).hexdigest()
        h_rb = hashlib.sha256(rb_f.read_bytes()).hexdigest()
        print(f"  SRC={h_src}\n  RB ={h_rb}")
        if h_src != h_rb:
            raise SystemExit("[flash] FATAL: SHA-256 readback mismatch!")
        print("[flash] SHA-256 VERIFIED OK!")

    if not args.no_reset:
        run_xfel(args.xfel, "reset")
        print("[flash] Board reset sent.")


if __name__ == "__main__":
    main()
