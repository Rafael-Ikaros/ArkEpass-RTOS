#!/usr/bin/env python3
import math
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REF_ICON = ROOT / "assets" / "icons" / "bilibili.png"
OUT_ICON = ROOT / "assets" / "icons" / "bambu_panel.png"

raw = REF_ICON.read_bytes()
W, H = struct.unpack(">II", raw[16:24])
img = bytearray(W * H * 4)


def put_px(x: int, y: int, r: int, g: int, b: int, a: int = 255) -> None:
    if 0 <= x < W and 0 <= y < H:
        i = (y * W + x) * 4
        if a == 255:
            img[i : i + 4] = bytes((r, g, b, 255))
        else:
            oa = img[i + 3]
            if oa == 0:
                img[i : i + 4] = bytes((r, g, b, a))
            else:
                inv = 255 - a
                img[i] = (r * a + img[i] * inv) // 255
                img[i + 1] = (g * a + img[i + 1] * inv) // 255
                img[i + 2] = (b * a + img[i + 2] * inv) // 255
                img[i + 3] = min(255, a + (oa * inv) // 255)


rad = W * 0.22
for y in range(H):
    for x in range(W):
        dx = max(0.0, abs(x + 0.5 - W / 2) - (W / 2 - rad))
        dy = max(0.0, abs(y + 0.5 - H / 2) - (H / 2 - rad))
        d = math.hypot(dx, dy) - rad
        if d <= 0.5:
            cov = max(0.0, min(1.0, 0.5 - d))
            t = y / float(H)
            r = int(10 + 10 * t)
            g = int(26 + 22 * (1.0 - t))
            b = int(22 + 16 * t)
            if d > -2.5:
                r, g, b = 34, 197, 94
            put_px(x, y, r, g, b, int(255 * cov))


def fill_rect(x0: float, y0: float, x1: float, y1: float, col: tuple[int, int, int, int]) -> None:
    for y in range(int(y0 * H), int(y1 * H)):
        for x in range(int(x0 * W), int(x1 * W)):
            put_px(x, y, *col)


mint = (34, 197, 94, 255)
mint_hi = (74, 222, 128, 255)
mint_dk = (16, 120, 62, 255)
cyan = (56, 189, 248, 255)
white = (241, 245, 249, 255)

# Bambu-style 3D printer gantry + toolhead + printed cube
fill_rect(0.20, 0.18, 0.80, 0.25, mint_hi)
fill_rect(0.20, 0.18, 0.27, 0.78, mint)
fill_rect(0.73, 0.18, 0.80, 0.78, mint)
fill_rect(0.15, 0.74, 0.85, 0.82, mint_dk)

fill_rect(0.27, 0.36, 0.73, 0.41, (148, 163, 184, 255))
fill_rect(0.42, 0.30, 0.58, 0.47, white)
fill_rect(0.46, 0.47, 0.54, 0.53, cyan)

fill_rect(0.35, 0.56, 0.65, 0.74, mint)
fill_rect(0.38, 0.59, 0.62, 0.63, mint_hi)
fill_rect(0.38, 0.66, 0.62, 0.70, mint_hi)


def make_png(w: int, h: int, rgba: bytearray) -> bytes:
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    rows = b"".join(b"\x00" + bytes(rgba[y * w * 4 : (y + 1) * w * 4]) for y in range(h))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")


OUT_ICON.write_bytes(make_png(W, H, img))
print(f"Wrote {OUT_ICON} ({W}x{H}, {OUT_ICON.stat().st_size} bytes)")
