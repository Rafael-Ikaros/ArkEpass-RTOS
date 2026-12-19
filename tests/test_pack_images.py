#!/usr/bin/env python3
"""Host verification test for Milestone 6 eGON.BT0 SPL & EPFW/SD packager."""

import struct
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import pack_images as pi


def main():
    # 1. Synthetic SPL with valid eGON.BT0 magic
    raw_spl = bytearray(5120)
    struct.pack_into("<I", raw_spl, 0x00, 0xEA000016)
    raw_spl[4:12] = b"eGON.BT0"
    for i in range(96, len(raw_spl)):
        raw_spl[i] = (i * 31 + 7) & 0xFF

    spl = pi.patch_egon_spl(bytes(raw_spl))
    assert len(spl) == 8192, f"Expected 8192, got {len(spl)}"
    assert pi.verify_egon_spl(spl), "eGON checksum verification failed"

    # Corrupt 1 byte -> verify must fail
    bad = bytearray(spl)
    bad[200] ^= 0x01
    assert not pi.verify_egon_spl(bytes(bad))

    # 2. SPI-NAND 1 KiB / 2 KiB page packing
    spl_nand = pi.pack_spl_for_spinand(spl)
    assert len(spl_nand) == 8 * 2048
    for p in range(8):
        assert spl_nand[p * 2048:p * 2048 + 1024] == spl[p * 1024:(p + 1) * 1024]
        assert spl_nand[p * 2048 + 1024:(p + 1) * 2048] == b"\xff" * 1024

    # 3. EPFW wrapper & header CRC32
    payload = bytes((i * 19 + 3) & 0xFF for i in range(12345))
    epfw = pi.wrap_epfw(payload, "Test-M6")
    assert len(epfw) == 64 + len(payload)
    magic, ver, plen, laddr, eaddr, pcrc, hcrc, flags, tag = struct.unpack_from("<8I32s", epfw, 0)
    assert magic == pi.EPFW_MAGIC
    assert ver == pi.EPFW_VERSION
    assert plen == len(payload)
    assert laddr == pi.EPFW_LOAD_ADDR and eaddr == pi.EPFW_LOAD_ADDR
    assert pcrc == (zlib.crc32(payload) & 0xFFFFFFFF)
    hdr_zero = bytearray(epfw[:64])
    struct.pack_into("<I", hdr_zero, 24, 0)
    assert hcrc == (zlib.crc32(hdr_zero) & 0xFFFFFFFF)
    assert tag.rstrip(b"\x00") == b"Test-M6"

    # 4. Hybrid SD card image
    with tempfile.TemporaryDirectory() as td:
        sd = Path(td) / "test-sd.img"
        pi.build_sd_image(spl, epfw, sd, data_mib=16)
        raw = sd.read_bytes()
        assert raw[510:512] == b"\x55\xAA"
        assert raw[pi.SD_SPL_OFFSET:pi.SD_SPL_OFFSET + len(spl)] == spl
        assert raw[pi.SD_FW_OFFSET:pi.SD_FW_OFFSET + len(epfw)] == epfw
        vbr_off = pi.SD_FAT_START_LBA * 512
        assert raw[vbr_off + 510:vbr_off + 512] == b"\x55\xAA"
        assert raw[vbr_off + 82:vbr_off + 90] == b"FAT32   "

    print("test_pack_images: ALL PASSED")


if __name__ == "__main__":
    main()
