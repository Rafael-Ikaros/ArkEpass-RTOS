#!/usr/bin/env python3
"""
ArkEPass Universal Multi-SoC Container (.epu) Packager

Bundles one or more architecture-specific EPFW (and optional SPI-NAND SPL)
payloads into a single self-verifying Fat Container ('EPU1', 192-byte header):
  - Allwinner F1C200s / F1C100s (ARM926EJ-S, soc_id=0x00166302, arch_flags=0)
  - Allwinner D1s / F133         (RV64GC C906, soc_id=0x00185901, arch_flags=1)

Both PC FEL flashers (flash_universal.py) and on-device A/B OTA updaters
inspect the EPU1 table by hardware SoC ID and strictly reject mismatched chips.
"""

import argparse
import struct
import zlib
from pathlib import Path

EPU_MAGIC = 0x31555045  # "EPU1" LE
EPU_VERSION = 1
EPU_MAX_ENTRIES = 4
EPU_HEADER_SIZE = 192
EPU_ENTRY_SIZE = 32

SOC_SUNIV_F1C200S = 0x00166302
SOC_SUN20I_D1S = 0x00185901

ARCH_ARM926 = 0
ARCH_RV64_C906 = 1


def build_epu(entries_spec: list, release_tag: str = "ArkEPass-Next-Universal", bl_epfw: bytes = b"") -> bytes:
    """
    entries_spec: list of dicts:
      {
        "soc_id": int,
        "arch_flags": int,
        "epfw": bytes,
        "spl": bytes (optional, default b""),
      }
    """
    if not entries_spec or len(entries_spec) > EPU_MAX_ENTRIES:
        raise ValueError(f"entries_spec must have 1..{EPU_MAX_ENTRIES} entries")

    def align64(n: int) -> int:
        return (n + 63) & ~63

    cursor = align64(EPU_HEADER_SIZE)
    payload_blobs = bytearray()
    entry_structs = []

    for spec in entries_spec:
        epfw = spec["epfw"]
        spl = spec.get("spl", b"") or b""
        if not epfw:
            raise ValueError("EPFW payload cannot be empty")

        epfw_off = cursor
        epfw_crc = zlib.crc32(epfw) & 0xFFFFFFFF
        payload_blobs.extend(epfw)
        pad = align64(len(epfw)) - len(epfw)
        if pad:
            payload_blobs.extend(b"\x00" * pad)
        cursor += align64(len(epfw))

        spl_off = 0
        spl_crc = 0
        if spl:
            spl_off = cursor
            spl_crc = zlib.crc32(spl) & 0xFFFFFFFF
            payload_blobs.extend(spl)
            pad2 = align64(len(spl)) - len(spl)
            if pad2:
                payload_blobs.extend(b"\x00" * pad2)
            cursor += align64(len(spl))

        entry_structs.append(
            struct.pack(
                "<8I",
                spec["soc_id"],
                spec["arch_flags"],
                epfw_off,
                len(epfw),
                epfw_crc,
                spl_off,
                len(spl),
                spl_crc,
            )
        )

    while len(entry_structs) < EPU_MAX_ENTRIES:
        entry_structs.append(b"\x00" * EPU_ENTRY_SIZE)

    bl_off = 0
    bl_size = 0
    bl_crc = 0
    if bl_epfw:
        bl_off = cursor
        bl_size = len(bl_epfw)
        bl_crc = zlib.crc32(bl_epfw) & 0xFFFFFFFF
        payload_blobs.extend(bl_epfw)
        pad_bl = align64(bl_size) - bl_size
        if pad_bl:
            payload_blobs.extend(b"\x00" * pad_bl)
        cursor += align64(bl_size)

    tag_bytes = release_tag.encode("ascii", errors="ignore")[:31].ljust(32, b"\x00")
    entries_raw = b"".join(entry_structs)
    hdr_wo_crc = struct.pack("<4I32s4I", EPU_MAGIC, EPU_VERSION, len(entries_spec), 0,
                             tag_bytes, bl_off, bl_size, bl_crc, 0) + entries_raw
    assert len(hdr_wo_crc) == EPU_HEADER_SIZE
    hcrc = zlib.crc32(hdr_wo_crc) & 0xFFFFFFFF
    hdr = struct.pack("<4I32s4I", EPU_MAGIC, EPU_VERSION, len(entries_spec), hcrc,
                      tag_bytes, bl_off, bl_size, bl_crc, 0) + entries_raw
    return hdr + bytes(payload_blobs)


def parse_epu(data: bytes) -> dict:
    if len(data) < EPU_HEADER_SIZE:
        raise ValueError("EPU file too small")
    magic, ver, count, hcrc, tag_raw, bl_off, bl_size, bl_crc, _ = struct.unpack_from("<4I32s4I", data, 0)
    if magic != EPU_MAGIC or ver != EPU_VERSION:
        raise ValueError(f"Invalid EPU header magic=0x{magic:08x} ver={ver}")
    if count == 0 or count > EPU_MAX_ENTRIES:
        raise ValueError(f"Invalid entry_count={count}")
    hdr_zero = bytearray(data[:EPU_HEADER_SIZE])
    struct.pack_into("<I", hdr_zero, 12, 0)
    calc = zlib.crc32(hdr_zero) & 0xFFFFFFFF
    if calc != hcrc:
        raise ValueError(f"EPU header CRC mismatch: calc=0x{calc:08x} exp=0x{hcrc:08x}")

    entries = []
    for i in range(count):
        off = 64 + i * EPU_ENTRY_SIZE
        soc_id, arch_flags, epfw_off, epfw_sz, epfw_crc, spl_off, spl_sz, spl_crc = struct.unpack_from("<8I", data, off)
        entries.append({
            "soc_id": soc_id,
            "arch_flags": arch_flags,
            "epfw_offset": epfw_off,
            "epfw_size": epfw_sz,
            "epfw_crc32": epfw_crc,
            "spl_offset": spl_off,
            "spl_size": spl_sz,
            "spl_crc32": spl_crc,
        })
    return {
        "release_tag": tag_raw.split(b"\x00", 1)[0].decode("ascii", errors="ignore"),
        "bl_offset": bl_off,
        "bl_size": bl_size,
        "bl_crc32": bl_crc,
        "entries": entries,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--f1c200s-epfw", type=Path)
    ap.add_argument("--f1c200s-spl", type=Path)
    ap.add_argument("--d1s-epfw", type=Path)
    ap.add_argument("--d1s-spl", type=Path)
    ap.add_argument("--tag", default="ArkEPass-Next-Universal")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()

    specs = []
    if args.f1c200s_epfw:
        specs.append({
            "soc_id": SOC_SUNIV_F1C200S,
            "arch_flags": ARCH_ARM926,
            "epfw": args.f1c200s_epfw.read_bytes(),
            "spl": args.f1c200s_spl.read_bytes() if args.f1c200s_spl else b"",
        })
    if args.d1s_epfw:
        specs.append({
            "soc_id": SOC_SUN20I_D1S,
            "arch_flags": ARCH_RV64_C906,
            "epfw": args.d1s_epfw.read_bytes(),
            "spl": args.d1s_spl.read_bytes() if args.d1s_spl else b"",
        })
    if not specs:
        raise SystemExit("At least one SoC --*-epfw input is required")

    blob = build_epu(specs, args.tag)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(blob)
    print(f"EPU (universal): {args.out} ({len(blob)} B, entries={len(specs)}, tag={args.tag})")


if __name__ == "__main__":
    main()
