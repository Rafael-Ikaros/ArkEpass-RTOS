#!/usr/bin/env python3
"""Generate zlib-compressed boot logo and default ESPL boot animation blobs."""
import argparse
import pathlib
import struct
import zlib


def bmp24_to_static_splash(bmp_bytes: bytes) -> bytes:
    if len(bmp_bytes) < 54 or bmp_bytes[:2] != b"BM":
        raise ValueError("Not a valid BMP file")
    pix_off = struct.unpack_from("<I", bmp_bytes, 10)[0]
    w, h = struct.unpack_from("<ii", bmp_bytes, 18)
    bpp = struct.unpack_from("<H", bmp_bytes, 28)[0]
    comp = struct.unpack_from("<I", bmp_bytes, 30)[0]
    if bpp != 24 or comp != 0 or w <= 0 or h == 0:
        raise ValueError(f"Unsupported BMP format: {w}x{h} bpp={bpp} comp={comp}")

    top_down = h < 0
    abs_h = abs(h)
    row_stride = (w * 3 + 3) & ~3
    if pix_off + row_stride * abs_h > len(bmp_bytes):
        raise ValueError("Truncated BMP pixel data")

    out = bytearray(4 + w * abs_h * 2)
    struct.pack_into("<HH", out, 0, w, abs_h)
    dst = 4
    for y in range(abs_h):
        src_y = y if top_down else (abs_h - 1 - y)
        row_off = pix_off + src_y * row_stride
        for x in range(w):
            p = row_off + x * 3
            b = bmp_bytes[p]
            g = bmp_bytes[p + 1]
            r = bmp_bytes[p + 2]
            c565 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            out[dst] = c565 & 0xFF
            out[dst + 1] = (c565 >> 8) & 0xFF
            dst += 2
    return bytes(out)


def validate_espl_or_static(data: bytes) -> None:
    if len(data) < 4:
        raise ValueError("Splash file too short")
    if data[:4] == b"ESPL":
        if len(data) < 12:
            raise ValueError("ESPL header truncated")
        w, h, nframes, delay_ms = struct.unpack_from("<HHHH", data, 4)
        expected = 12 + w * h * 2 * nframes
        if not (0 < w <= 4096 and 0 < h <= 4096 and 0 < nframes <= 1000 and delay_ms > 0):
            raise ValueError(f"Invalid ESPL params: {w}x{h} frames={nframes} delay={delay_ms}")
        if expected != len(data):
            raise ValueError(f"ESPL size mismatch: expected={expected} actual={len(data)}")
    else:
        w, h = struct.unpack_from("<HH", data, 0)
        expected = 4 + w * h * 2
        if expected != len(data):
            raise ValueError(f"Static splash size mismatch: expected={expected} actual={len(data)}")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--logo-bmp", required=True)
    ap.add_argument("--splash-txt", required=True)
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    out_dir = pathlib.Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    logo_raw = bmp24_to_static_splash(pathlib.Path(args.logo_bmp).read_bytes())
    validate_espl_or_static(logo_raw)
    logo_zlib = zlib.compress(logo_raw, 9)

    txt_line = ""
    txt_p = pathlib.Path(args.splash_txt)
    if txt_p.exists():
        lines = txt_p.read_text(encoding="utf-8", errors="ignore").splitlines()
        if lines:
            txt_line = lines[0].strip()
    if not txt_line:
        txt_line = "Power By Ikaros Momo"
    txt_escaped = txt_line.replace("\\", "\\\\").replace('"', '\\"')

    logo_out = out_dir / "boot_logo.zlib"
    hdr_out = out_dir / "boot_splash_defaults.h"

    if not logo_out.exists() or logo_out.read_bytes() != logo_zlib:
        logo_out.write_bytes(logo_zlib)

    hdr_content = (
        "#pragma once\n"
        f"#define BOOT_LOGO_RAW_SIZE       {len(logo_raw)}U\n"
        f'#define BOOT_SPLASH_DEFAULT_TEXT "{txt_escaped}"\n'
    )
    if not hdr_out.exists() or hdr_out.read_text(encoding="utf-8") != hdr_content:
        hdr_out.write_text(hdr_content, encoding="utf-8")

    print(
        f"Boot logo blob: logo={len(logo_raw)}->{len(logo_zlib)} B, "
        f"default_text={txt_line!r}"
    )


if __name__ == "__main__":
    main()
