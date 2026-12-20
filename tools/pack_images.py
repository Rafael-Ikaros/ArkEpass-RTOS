#!/usr/bin/env python3
"""
ArkEPass FreeRTOS Milestone 6 Image Packager:
  1. Patches Allwinner eGON.BT0 SPL length & checksum -> epass-spl.bin
  2. Packs F1C100s BROM SPI-NAND SPL (1 KiB per 2 KiB page) -> epass-spl-nand.bin
  3. Wraps epass-rtos.bin with 64-byte EPFW header (CRC32) -> epass-fw.epfw
  4. Builds hybrid cold-boot TF card image -> epass-sdcard.img
"""

import argparse
import struct
import zlib
from pathlib import Path

from pack_universal import build_epu, SOC_SUNIV_F1C200S, ARCH_ARM926

SOC_SUNIV_ANY = 0x00166300

EGON_MAGIC = b"eGON.BT0"
EGON_CHECKSUM_SEED = 0x5F0A6C39
EGON_ALIGN = 4096
EGON_MAX_SIZE = 24576  # 24 KiB (fits cleanly in 32 KiB SRAM + 24 NAND pages)

NAND_BOOT0_CHUNK = 1024
NAND_PAGE_SIZE = 2048
NAND_BLOCK_SIZE = 128 * 1024

EPFW_MAGIC = 0x57465045  # "EPFW" LE
EPFW_VERSION = 2
EPFW_LOAD_ADDR = 0x80008000
EPBL_LOAD_ADDR = 0x81008000
EPFW_HEADER_SIZE = 64

SD_SPL_OFFSET = 16 * 512      # 8 KiB
SD_FW_OFFSET = 128 * 512      # 64 KiB
SD_BL_OFFSET = 20480 * 512    # 10 MiB (Stage-1.5 Bootloader on TF card)
SD_FAT_START_LBA = 24576      # 12 MiB


def patch_egon_spl(raw_spl: bytes) -> bytes:
    if len(raw_spl) < 96 or raw_spl[4:12] != EGON_MAGIC:
        raise ValueError("Input SPL does not begin with valid eGON.BT0 header")
    padded_len = (len(raw_spl) + EGON_ALIGN - 1) // EGON_ALIGN * EGON_ALIGN
    if padded_len > EGON_MAX_SIZE:
        raise ValueError(f"SPL too large ({padded_len} > {EGON_MAX_SIZE} bytes)")
    buf = bytearray(padded_len)
    buf[:len(raw_spl)] = raw_spl
    struct.pack_into("<I", buf, 0x10, padded_len)
    struct.pack_into("<I", buf, 0x0C, EGON_CHECKSUM_SEED)
    csum = sum(w for (w,) in struct.iter_unpack("<I", buf)) & 0xFFFFFFFF
    struct.pack_into("<I", buf, 0x0C, csum)
    return bytes(buf)


def verify_egon_spl(spl: bytes) -> bool:
    if len(spl) < 96 or spl[4:12] != EGON_MAGIC:
        return False
    csum, length = struct.unpack_from("<2I", spl, 0x0C)
    if length != len(spl) or (length % 1024) != 0:
        return False
    tmp = bytearray(spl)
    struct.pack_into("<I", tmp, 0x0C, EGON_CHECKSUM_SEED)
    calc = sum(w for (w,) in struct.iter_unpack("<I", tmp)) & 0xFFFFFFFF
    return calc == csum


def pack_spl_for_spinand(spl: bytes) -> bytes:
    if not verify_egon_spl(spl):
        raise ValueError("Invalid eGON.BT0 SPL")
    pages = len(spl) // NAND_BOOT0_CHUNK
    if pages * NAND_PAGE_SIZE > NAND_BLOCK_SIZE:
        raise ValueError("Packed SPI-NAND SPL exceeds Block 0 (128 KiB)")
    out = bytearray(b"\xff") * (pages * NAND_PAGE_SIZE)
    for p in range(pages):
        src_off = p * NAND_BOOT0_CHUNK
        dst_off = p * NAND_PAGE_SIZE
        out[dst_off:dst_off + NAND_BOOT0_CHUNK] = spl[src_off:src_off + NAND_BOOT0_CHUNK]
    return bytes(out)


def wrap_epfw(rtos_bin: bytes, tag: str = "ArkEPass-Next-AB", soc_id: int = SOC_SUNIV_ANY,
              load_addr: int = EPFW_LOAD_ADDR) -> bytes:
    payload_crc = zlib.crc32(rtos_bin) & 0xFFFFFFFF
    tag_bytes = tag.encode("ascii", errors="ignore")[:31].ljust(32, b"\x00")
    hdr_wo_crc = struct.pack(
        "<8I32s",
        EPFW_MAGIC,
        EPFW_VERSION,
        len(rtos_bin),
        load_addr,
        load_addr,
        payload_crc,
        0,       # header_crc placeholder
        soc_id,  # v2 target SoC ID
        tag_bytes,
    )
    assert len(hdr_wo_crc) == EPFW_HEADER_SIZE
    hdr_crc = zlib.crc32(hdr_wo_crc) & 0xFFFFFFFF
    hdr = struct.pack(
        "<8I32s",
        EPFW_MAGIC,
        EPFW_VERSION,
        len(rtos_bin),
        load_addr,
        load_addr,
        payload_crc,
        hdr_crc,
        soc_id,
        tag_bytes,
    )
    return hdr + rtos_bin


def build_sd_image(spl: bytes, epfw: bytes, sd_out: Path, data_mib: int = 40, bl_epfw: bytes = b"") -> None:
    if SD_FW_OFFSET + len(epfw) > SD_BL_OFFSET:
        raise ValueError("EPFW image overlaps SD Bootloader region at 10 MiB")
    if bl_epfw and SD_BL_OFFSET + len(bl_epfw) > SD_FAT_START_LBA * 512:
        raise ValueError("Bootloader EPFW overlaps FAT32 partition start at 12 MiB")
    if data_mib < 36:
        data_mib = 36

    total_sectors = SD_FAT_START_LBA + (data_mib * 1024 * 1024) // 512
    part_sectors = total_sectors - SD_FAT_START_LBA

    mbr = bytearray(512)
    # Partition 1: FAT32 LBA (0x0C) starting at SD_FAT_START_LBA
    struct.pack_into(
        "<BBBBBBBBII",
        mbr,
        446,
        0x00, 0xFE, 0xFF, 0xFF,  # status + CHS start
        0x0C,                     # FAT32 LBA
        0xFE, 0xFF, 0xFF,         # CHS end
        SD_FAT_START_LBA,
        part_sectors,
    )
    mbr[510] = 0x55
    mbr[511] = 0xAA

    # Strict Microsoft/FatFs FAT32 geometry: >= 65525 clusters required so FatFs & Windows
    # never misclassify the volume as FAT16 (which rejects BPB_RootEntCnt=0 with FR_NO_FILESYSTEM).
    # For < 260 MiB volumes, spc=1 (512 B clusters) satisfies >= 65525 clusters cleanly.
    spc = 8 if data_mib >= 264 else 1
    reserved = 32
    num_fats = 2
    fat_secs = 0
    for _ in range(4):
        sysect = reserved + num_fats * fat_secs
        clusters = (part_sectors - sysect) // spc
        fat_secs = ((clusters + 2) * 4 + 511) // 512
    sysect = reserved + num_fats * fat_secs
    clusters = (part_sectors - sysect) // spc
    if clusters < 65525:
        raise ValueError(f"FAT32 cluster count {clusters} < 65525 (increase data_mib)")

    vbr = bytearray(512)
    vbr[0:3] = b"\xEB\x58\x90"
    vbr[3:11] = b"MSDOS5.0"
    struct.pack_into("<HBHBHHBHHHII", vbr, 11,
                     512, spc, reserved, num_fats, 0, 0, 0xF8, 0, 63, 255, SD_FAT_START_LBA, part_sectors)
    struct.pack_into("<IHHIHH", vbr, 36, fat_secs, 0, 0, 2, 1, 6)
    vbr[64] = 0x80
    vbr[66] = 0x29
    struct.pack_into("<I", vbr, 67, 0x20261220)
    vbr[71:82] = b"EPASS-SD   "
    vbr[82:90] = b"FAT32   "
    vbr[510:512] = b"\x55\xAA"

    fsinfo = bytearray(512)
    struct.pack_into("<I", fsinfo, 0, 0x41615252)
    struct.pack_into("<I", fsinfo, 484, 0x61417272)
    struct.pack_into("<II", fsinfo, 488, clusters - 1, 3)
    fsinfo[510:512] = b"\x55\xAA"

    fat0 = bytearray(512)
    struct.pack_into("<III", fat0, 0, 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF)

    # Root directory cluster (cluster 2): volume label entry "EPASS-SD   "
    root_dir = bytearray(512)
    root_dir[0:11] = b"EPASS-SD   "
    root_dir[11] = 0x08  # ATTR_VOLUME_ID

    with open(sd_out, "wb") as f:
        f.truncate(total_sectors * 512)
        f.seek(0)
        f.write(mbr)
        f.seek(SD_SPL_OFFSET)
        f.write(spl)
        f.seek(SD_FW_OFFSET)
        f.write(epfw)
        if bl_epfw:
            f.seek(SD_BL_OFFSET)
            f.write(bl_epfw)
        base = SD_FAT_START_LBA * 512
        f.seek(base)
        f.write(vbr)
        f.seek(base + 512)
        f.write(fsinfo)
        f.seek(base + 6 * 512)
        f.write(vbr)
        f.seek(base + 7 * 512)
        f.write(fsinfo)
        f.seek(base + reserved * 512)
        f.write(fat0)
        f.seek(base + (reserved + fat_secs) * 512)
        f.write(fat0)
        f.seek(base + sysect * 512)
        f.write(root_dir)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--spl-raw", type=Path, required=True)
    ap.add_argument("--bl-bin", type=Path, default=None, help="Optional Standalone Bootloader binary (load @ 0x81008000)")
    ap.add_argument("--rtos-bin", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--tag", default="ArkEPass-Next-AB")
    ap.add_argument("--sd-data-mib", type=int, default=40)
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    spl = patch_egon_spl(args.spl_raw.read_bytes())
    assert verify_egon_spl(spl)
    spl_nand = pack_spl_for_spinand(spl)
    epfw = wrap_epfw(args.rtos_bin.read_bytes(), args.tag)

    bl_epfw = b""
    bl_path = args.out_dir / "epass-bootloader.epfw"
    if args.bl_bin and args.bl_bin.is_file():
        bl_raw = args.bl_bin.read_bytes()
        bl_epfw = wrap_epfw(bl_raw, f"Bootloader-{args.tag}"[:31], load_addr=EPBL_LOAD_ADDR)
        bl_path.write_bytes(bl_epfw)

    spl_path = args.out_dir / "epass-spl.bin"
    spl_nand_path = args.out_dir / "epass-spl-nand.bin"
    epfw_path = args.out_dir / "epass-fw.epfw"
    epu_path = args.out_dir / "epass-universal.epu"
    sd_path = args.out_dir / "epass-sdcard.img"

    epu = build_epu([{
        "soc_id": SOC_SUNIV_F1C200S,
        "arch_flags": ARCH_ARM926,
        "epfw": epfw,
        "spl": spl_nand,
    }], args.tag, bl_epfw=bl_epfw)

    spl_path.write_bytes(spl)
    spl_nand_path.write_bytes(spl_nand)
    epfw_path.write_bytes(epfw)
    epu_path.write_bytes(epu)
    build_sd_image(spl, epfw, sd_path, args.sd_data_mib, bl_epfw=bl_epfw)

    print(f"SPL (eGON.BT0): {spl_path} ({len(spl)} B)")
    print(f"SPL (SPI-NAND): {spl_nand_path} ({len(spl_nand)} B, {len(spl_nand)//2048} pages)")
    if bl_epfw:
        print(f"BL  (Stage1.5): {bl_path} ({len(bl_epfw)} B, load=0x{EPBL_LOAD_ADDR:08x})")
    print(f"FW  (EPFW v2):  {epfw_path} ({len(epfw)} B, crc=0x{zlib.crc32(args.rtos_bin.read_bytes())&0xFFFFFFFF:08x})")
    print(f"EPU (Universal):{epu_path} ({len(epu)} B, soc=F1C100s/F1C200s)")
    print(f"SD  (hybrid):   {sd_path} ({sd_path.stat().st_size // (1024*1024)} MiB)")


if __name__ == "__main__":
    main()
