#!/usr/bin/env python3
"""
Generate compact 4-bit anti-aliased C bitmap font tables for ArkEPass Stage-1.5 Bootloader.
Scans bootloader C sources for all UTF-8 string characters (+ printable ASCII), rasterizes
body (14px) and title (19px) faces from SourceHanSansSC using Pillow, and fails if any
glyph is missing from the font.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageFont
except ModuleNotFoundError:
    # WSL fallback when Linux python3-pil is absent but host Windows python.exe has Pillow
    win_py = shutil.which("python.exe")
    if win_py and os.environ.get("BL_FONT_NO_WIN_FALLBACK") != "1":
        def _to_win(p: str) -> str:
            if p.startswith("/mnt/") and len(p) > 6 and p[6] == "/":
                return f"{p[5].upper()}:\\" + p[7:].replace("/", "\\")
            return p
        out_idx = sys.argv.index("--out-c") + 1 if "--out-c" in sys.argv else -1
        out_path = Path(sys.argv[out_idx]) if out_idx > 0 else None
        fwd = [_to_win(a) for a in sys.argv[1:]]
        if out_idx > 0:
            fwd[out_idx - 1] = "-"
        env = dict(os.environ, BL_FONT_NO_WIN_FALLBACK="1", PYTHONIOENCODING="utf-8")
        proc = subprocess.run([win_py, _to_win(str(Path(__file__).resolve())), *fwd],
                              capture_output=True, text=True, encoding="utf-8", env=env)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        if proc.returncode != 0:
            sys.exit(proc.returncode)
        if out_path is not None:
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(proc.stdout, encoding="utf-8")
        sys.exit(0)
    raise


def strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def collect_codepoints(sources: list[Path]) -> list[int]:
    cps = set(range(0x20, 0x7F))
    for src in sources:
        raw = strip_c_comments(src.read_text(encoding="utf-8"))
        for ch in raw:
            cp = ord(ch)
            if cp >= 0x80:
                cps.add(cp)
    return sorted(cps)


def encode_alpha4_rle(alphas: list[int]) -> bytes:
    """
    Lossless 1-byte token RLE for 4-bit anti-aliased glyph bitmaps (0..15):
      0x00..0x7F : (b + 1) transparent pixels (alpha=0, run 1..128)
      0x80..0xE8 : v = b - 0x80 -> run = (v // 15) + 1 (1..7), alpha = (v % 15) + 1 (1..15)
      0xE9..0xFF : (b - 0xE9 + 8) solid interior pixels (alpha=15, run 8..30)
    """
    out = bytearray()
    i, n = 0, len(alphas)
    while i < n:
        a = alphas[i]
        run = 1
        max_run = 128 if a == 0 else (30 if a == 15 else 7)
        while i + run < n and run < max_run and alphas[i + run] == a:
            run += 1
        if a == 0:
            out.append(run - 1)
            i += run
        elif a == 15 and run >= 8:
            out.append(0xE9 + (run - 8))
            i += run
        else:
            take = min(run, 7)
            out.append(0x80 + (take - 1) * 15 + (a - 1))
            i += take

    # Build-time lossless verification
    dec = []
    for b in out:
        if b < 0x80:
            dec.extend([0] * (b + 1))
        elif b < 0xE9:
            v = b - 0x80
            dec.extend([(v % 15) + 1] * ((v // 15) + 1))
        else:
            dec.extend([15] * (b - 0xE9 + 8))
    if dec != alphas:
        raise RuntimeError("RLE roundtrip mismatch")
    return bytes(out)


def render_face(font_path: Path, px_size: int, codepoints: list[int], c_name: str) -> str:
    font = ImageFont.truetype(str(font_path), px_size)
    ascent, descent = font.getmetrics()
    line_h = max(px_size + 3, ascent + descent)

    # Render replacement character to detect missing glyphs
    notdef_mask = bytes(font.getmask("\uFFFD", mode="L"))

    glyphs = []
    blob = bytearray()
    missing = []

    for cp in codepoints:
        ch = chr(cp)
        adv_f = font.getlength(ch)
        adv = max(1, int(round(adv_f)))

        if cp == 0x20 or ch.isspace():
            glyphs.append((cp, 0, 0, 0, 0, 0, adv))
            continue

        mask = font.getmask(ch, mode="L")
        mw, mh = mask.size
        if cp >= 0x80 and bytes(mask) == notdef_mask and cp != 0xFFFD:
            missing.append((cp, ch))

        bbox = font.getbbox(ch)
        if bbox is None or mw == 0 or mh == 0:
            glyphs.append((cp, 0, 0, 0, 0, 0, adv))
            continue

        x0, y0, x1, y1 = bbox
        w = max(1, x1 - x0)
        h = max(1, y1 - y0)

        # Render onto an exact-sized L canvas anchored at (-x0, -y0)
        img = Image.new("L", (w, h), 0)
        draw = ImageDraw.Draw(img)
        draw.text((-x0, -y0), ch, fill=255, font=font)
        alphas = [min(15, (p + 8) >> 4) for p in img.tobytes()]

        data_off = len(blob)
        blob.extend(encode_alpha4_rle(alphas))

        # Clamp offsets to int8_t range
        xoff = max(-128, min(127, x0))
        yoff = max(-128, min(127, y0))
        glyphs.append((cp, data_off, w, h, xoff, yoff, min(255, adv)))

    if missing:
        bad = ", ".join(f"U+{cp:04X} '{ch}'" for cp, ch in missing[:16])
        raise SystemExit(f"ERROR: Missing {len(missing)} glyph(s) in {font_path.name}: {bad}")

    lines = []
    lines.append(f"static const uint8_t s_{c_name}_bitmap[{len(blob)}] = {{")
    for i in range(0, len(blob), 16):
        chunk = ", ".join(f"0x{b:02X}" for b in blob[i:i + 16])
        lines.append(f"    {chunk},")
    lines.append("};\n")

    lines.append(f"static const bl_glyph_t s_{c_name}_glyphs[{len(glyphs)}] = {{")
    for cp, off, w, h, xo, yo, adv in glyphs:
        lines.append(f"    {{ 0x{cp:04X}UL, {off}UL, {w}U, {h}U, {xo}, {yo}, {adv}U, 0U }},")
    lines.append("};\n")

    lines.append(f"const bl_font_t {c_name} = {{")
    lines.append(f"    .px_size = {px_size}U,")
    lines.append(f"    .line_h = {line_h}U,")
    lines.append(f"    .ascent = {ascent}U,")
    lines.append(f"    .glyph_count = {len(glyphs)}U,")
    lines.append(f"    .bitmap_len = {len(blob)}UL,")
    lines.append(f"    .glyphs = s_{c_name}_glyphs,")
    lines.append(f"    .bitmap = s_{c_name}_bitmap,")
    lines.append("};\n")
    return "\n".join(lines), len(glyphs), len(blob)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--font", type=Path, required=True)
    ap.add_argument("--sources", type=Path, nargs="+", required=True)
    ap.add_argument("--out-c", type=Path, required=True)
    ap.add_argument("--body-px", type=int, default=14)
    ap.add_argument("--title-px", type=int, default=19)
    ap.add_argument("--body-2x-px", type=int, default=28)
    ap.add_argument("--title-2x-px", type=int, default=38)
    args = ap.parse_args()

    cps = collect_codepoints(args.sources)
    b1_c, n_gl, b1_sz = render_face(args.font, args.body_px, cps, "g_bl_font_body")
    t1_c, _, t1_sz = render_face(args.font, args.title_px, cps, "g_bl_font_title")
    b2_c, _, b2_sz = render_face(args.font, args.body_2x_px, cps, "g_bl_font_body_2x")
    t2_c, _, t2_sz = render_face(args.font, args.title_2x_px, cps, "g_bl_font_title_2x")

    out = (
        "/* Auto-generated by tools/gen_bl_font.py - DO NOT EDIT */\n"
        "#include \"bl_font.h\"\n\n"
        + b1_c + "\n" + t1_c + "\n" + b2_c + "\n" + t2_c
    )
    if str(args.out_c) == "-":
        sys.stdout.write(out)
    else:
        args.out_c.parent.mkdir(parents=True, exist_ok=True)
        args.out_c.write_text(out, encoding="utf-8")
    tot = b1_sz + t1_sz + b2_sz + t2_sz
    print(
        f"[gen_bl_font] {args.font.name}: {n_gl} glyphs | "
        f"1x({args.body_px}/{args.title_px}px)={(b1_sz+t1_sz)/1024:.1f} KiB, "
        f"2x({args.body_2x_px}/{args.title_2x_px}px)={(b2_sz+t2_sz)/1024:.1f} KiB, "
        f"total={tot/1024:.1f} KiB -> {args.out_c}",
        file=sys.stderr if str(args.out_c) == "-" else sys.stdout,
    )


if __name__ == "__main__":
    main()
