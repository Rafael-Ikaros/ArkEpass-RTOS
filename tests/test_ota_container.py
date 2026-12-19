#!/usr/bin/env python3
"""Host unit test for Universal Multi-SoC .epu container packaging & validation."""

import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import pack_images as pi
import pack_universal as pu


def main():
    f1c_bin = bytes((i * 17 + 5) & 0xFF for i in range(4096))
    d1s_bin = bytes((i * 29 + 11) & 0xFF for i in range(5120))
    f1c_epfw = pi.wrap_epfw(f1c_bin, "F1C200s-vNext", pu.SOC_SUNIV_F1C200S)
    d1s_epfw = pi.wrap_epfw(d1s_bin, "D1s-vNext", pu.SOC_SUN20I_D1S)
    fake_spl = b"\x55" * 4096
    fake_bl = pi.wrap_epfw(b"\xAA" * 2048, "Bootloader-Test", pu.SOC_SUNIV_F1C200S, load_addr=pi.EPBL_LOAD_ADDR)

    epu = pu.build_epu([
        {
            "soc_id": pu.SOC_SUNIV_F1C200S,
            "arch_flags": pu.ARCH_ARM926,
            "epfw": f1c_epfw,
            "spl": fake_spl,
        },
        {
            "soc_id": pu.SOC_SUN20I_D1S,
            "arch_flags": pu.ARCH_RV64_C906,
            "epfw": d1s_epfw,
        },
    ], "ArkEPass-Universal-Test", bl_epfw=fake_bl)

    parsed = pu.parse_epu(epu)
    assert parsed["release_tag"] == "ArkEPass-Universal-Test"
    assert parsed["bl_size"] == len(fake_bl)
    assert epu[parsed["bl_offset"]:parsed["bl_offset"] + parsed["bl_size"]] == fake_bl
    assert (zlib.crc32(fake_bl) & 0xFFFFFFFF) == parsed["bl_crc32"]
    assert len(parsed["entries"]) == 2

    e0, e1 = parsed["entries"]
    assert e0["soc_id"] == pu.SOC_SUNIV_F1C200S and e0["arch_flags"] == pu.ARCH_ARM926
    assert epu[e0["epfw_offset"]:e0["epfw_offset"] + e0["epfw_size"]] == f1c_epfw
    assert epu[e0["spl_offset"]:e0["spl_offset"] + e0["spl_size"]] == fake_spl
    assert (zlib.crc32(f1c_epfw) & 0xFFFFFFFF) == e0["epfw_crc32"]

    assert e1["soc_id"] == pu.SOC_SUN20I_D1S and e1["arch_flags"] == pu.ARCH_RV64_C906
    assert epu[e1["epfw_offset"]:e1["epfw_offset"] + e1["epfw_size"]] == d1s_epfw
    assert e1["spl_size"] == 0

    # Corrupt 1 byte in EPU header -> must reject
    bad = bytearray(epu)
    bad[24] ^= 0x80
    try:
        pu.parse_epu(bytes(bad))
        raise AssertionError("Corrupted EPU header was not rejected")
    except ValueError:
        pass

    print("test_ota_container: ALL PASSED")


if __name__ == "__main__":
    main()
