#!/usr/bin/env python3
"""Generate 3 theme-linked HD topographic standby fallback packs for ArkEPass RTOS:
  - assets/fallback/rhine/{intro.png, loop.mp4, epconfig.json}
  - assets/fallback/prts/{intro.png, loop.mp4, epconfig.json}
  - assets/fallback/endfield/{intro.png, loop.mp4, epconfig.json}

Each pack is supersampled 4x at 1440x2560 -> 360x640 via LANCZOS, with a seamless
3-second (90 frames @ 30fps) H.264 Constrained Baseline Level 3.1 yuv420p loop.mp4
compatible with Allwinner F1C100s/F1C200s Cedrus hardware decoding.
"""
import json
import math
import os
import shutil
import subprocess
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

REPO = Path(__file__).resolve().parent.parent
OUT_ROOT = REPO / "assets" / "fallback"

FONT_DISPLAY = str(REPO / "assets" / "fonts" / "BebasNeue.otf")
FONT_SANS = str(REPO / "assets" / "fonts" / "SourceHanSansSC-Regular-opt.otf")

THEMES = {
    "rhine": {
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a01",
        "op_name": "待机 · 莱茵生命",
        "op_desc": "莱茵生命主题高清待机空素材",
        "bg_hex": "#F3EDE2",
        "tag": "RHINE LAB // 01",
        "bg": (243, 237, 226),          # Warm Ivory Paper
        "map_bg": (235, 228, 214),
        "dot": (196, 186, 169),
        "contour_minor": (184, 173, 155),
        "contour_major": (138, 126, 108),
        "frame_line": (150, 138, 120),
        "accent": (232, 114, 42),       # Rhine Solar Orange
        "accent2": (58, 106, 140),      # Lab Steel Blue
        "title": (20, 19, 15),          # Deep Ink
        "sub": (96, 89, 78),
        "hatch": (188, 176, 158),
    },
    "prts": {
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a02",
        "op_name": "待机 · PRTS",
        "op_desc": "明日方舟 PRTS 主题高清待机空素材",
        "bg_hex": "#0A0D13",
        "tag": "PRTS // TERMINAL",
        "bg": (11, 15, 22),
        "map_bg": (14, 22, 30),
        "dot": (42, 62, 82),
        "contour_minor": (38, 66, 86),
        "contour_major": (68, 122, 152),
        "frame_line": (58, 92, 118),
        "accent": (35, 173, 229),       # Rhodes Cyan
        "accent2": (255, 161, 31),      # Arknights Amber
        "title": (236, 243, 250),
        "sub": (132, 156, 178),
        "hatch": (46, 66, 86),
    },
    "endfield": {
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a03",
        "op_name": "待机 · 终末地",
        "op_desc": "终末地主题高清待机空素材",
        "bg_hex": "#111215",
        "tag": "ENDFIELD // IND",
        "bg": (17, 18, 21),
        "map_bg": (23, 25, 30),
        "dot": (54, 58, 66),
        "contour_minor": (52, 56, 64),
        "contour_major": (92, 98, 110),
        "frame_line": (82, 88, 98),
        "accent": (255, 230, 0),        # Endfield Industrial Yellow
        "accent2": (242, 244, 248),     # Steel White
        "title": (244, 246, 249),
        "sub": (146, 152, 164),
        "hatch": (70, 74, 82),
    },
}


def field_val(nx: float, ny: float) -> float:
    """Smooth multi-peak topographic elevation field (deterministic, organic contours)."""
    v = 0.0
    peaks = [
        (0.74, 0.27, 0.24, 1.35),
        (0.24, 0.60, 0.22, 1.15),
        (0.68, 0.72, 0.26, 1.05),
        (0.18, 0.24, 0.19, 0.72),
        (0.86, 0.56, 0.17, 0.65),
        (0.45, 0.44, 0.20, -0.58),
    ]
    for px, py, sigma, amp in peaks:
        dx = (nx - px) * 0.92
        dy = (ny - py) * 1.45
        v += amp * math.exp(-(dx * dx + dy * dy) / (2.0 * sigma * sigma))
    v += 0.14 * math.sin(nx * 5.2 + ny * 3.1) * math.cos(ny * 4.4 - nx * 2.0)
    v += 0.06 * math.sin(nx * 11.0 - ny * 7.5)
    return v


def draw_contours(draw: ImageDraw.ImageDraw, W: int, H: int, theme: dict):
    """Marching-squares contour renderer on a fine grid for razor-sharp anti-aliased contours."""
    cols, rows = 96, 170
    cw = W / cols
    ch = H / rows
    grid = [[field_val(c / cols, r / rows) for c in range(cols + 1)] for r in range(rows + 1)]

    levels = [i * 0.068 for i in range(-6, 22)]
    for li, lv in enumerate(levels):
        is_major = (li % 4 == 0)
        color = theme["contour_major"] if is_major else theme["contour_minor"]
        width = 3 if is_major else 2

        for r in range(rows):
            y0 = r * ch
            y1 = (r + 1) * ch
            row0 = grid[r]
            row1 = grid[r + 1]
            for c in range(cols):
                v00 = row0[c]
                v10 = row0[c + 1]
                v11 = row1[c + 1]
                v01 = row1[c]
                idx = (1 if v00 >= lv else 0) | (2 if v10 >= lv else 0) | (4 if v11 >= lv else 0) | (8 if v01 >= lv else 0)
                if idx == 0 or idx == 15:
                    continue
                x0 = c * cw
                x1 = (c + 1) * cw

                def interp(xa, ya, va, xb, yb, vb):
                    d = vb - va
                    t = 0.5 if abs(d) < 1e-9 else (lv - va) / d
                    t = max(0.0, min(1.0, t))
                    return (xa + t * (xb - xa), ya + t * (yb - ya))

                pts = []
                if (v00 >= lv) != (v10 >= lv):
                    pts.append(interp(x0, y0, v00, x1, y0, v10))
                if (v10 >= lv) != (v11 >= lv):
                    pts.append(interp(x1, y0, v10, x1, y1, v11))
                if (v11 >= lv) != (v01 >= lv):
                    pts.append(interp(x1, y1, v11, x0, y1, v01))
                if (v01 >= lv) != (v00 >= lv):
                    pts.append(interp(x0, y1, v01, x0, y0, v00))

                if len(pts) == 2:
                    draw.line([pts[0], pts[1]], fill=color, width=width)
                elif len(pts) == 4:
                    draw.line([pts[0], pts[1]], fill=color, width=width)
                    draw.line([pts[2], pts[3]], fill=color, width=width)


def render_base_4x(name: str, theme: dict) -> Image.Image:
    """Render 1440x2560 (4x SSAA for 360x640) static base image."""
    W, H = 1440, 2560
    img = Image.new("RGB", (W, H), theme["map_bg"])
    draw = ImageDraw.Draw(img)

    # 1. Tactical fine dot grid
    step = 28
    dot_c = theme["dot"]
    for y in range(step, H, step):
        for x in range(step, W, step):
            draw.rectangle([x - 1, y - 1, x + 1, y + 1], fill=dot_c)

    # Subtle technical crosshair coordinates
    for cy in (int(H * 0.36), int(H * 0.68)):
        for cx in (int(W * 0.25), int(W * 0.75)):
            draw.line([(cx - 14, cy), (cx + 14, cy)], fill=theme["frame_line"], width=2)
            draw.line([(cx, cy - 14), (cx, cy + 14)], fill=theme["frame_line"], width=2)

    # 2. Razor-sharp marching-squares topographic contour lines
    draw_contours(draw, W, H, theme)

    # 3. Chamfered Top & Bottom HUD Frame Mask
    top_poly = [
        (0, 0), (W, 0),
        (W, 148), (int(W * 0.56), 148),
        (int(W * 0.44), 296), (0, 296),
    ]
    draw.polygon(top_poly, fill=theme["bg"])
    draw.line([(0, 296), (int(W * 0.44), 296), (int(W * 0.56), 148), (W, 148)], fill=theme["frame_line"], width=4)
    draw.line([(int(W * 0.43), 278), (int(W * 0.50), 192)], fill=theme["accent"], width=5)

    bot_poly = [
        (0, H), (W, H),
        (W, H - 320), (int(W * 0.64), H - 320),
        (int(W * 0.52), H - 156), (0, H - 156),
    ]
    draw.polygon(bot_poly, fill=theme["bg"])
    draw.line([(0, H - 156), (int(W * 0.52), H - 156), (int(W * 0.64), H - 320), (W, H - 320)], fill=theme["frame_line"], width=4)
    draw.line([(int(W * 0.58), H - 270), (int(W * 0.65), H - 336), (int(W * 0.96), H - 336)], fill=theme["accent"], width=5)

    # 4. Waypoint A -> 45-deg tactical route -> Target Reticle B
    wp_a = (int(W * 0.21), int(H * 0.29))
    wp_b = (int(W * 0.78), int(H * 0.52))
    route = [
        (wp_a[0] + 46, wp_a[1]),
        (int(W * 0.36), wp_a[1]),
        (int(W * 0.62), wp_b[1]),
        (wp_b[0] - 46, wp_b[1]),
    ]
    draw.line(route, fill=theme["contour_major"], width=4)

    r_a = 38
    draw.ellipse([wp_a[0] - r_a, wp_a[1] - r_a, wp_a[0] + r_a, wp_a[1] + r_a], outline=theme["accent2"], width=4)
    draw.line([(wp_a[0], wp_a[1] - 18), (wp_a[0], wp_a[1] + 10)], fill=theme["accent2"], width=4)
    draw.polygon([(wp_a[0], wp_a[1] + 2), (wp_a[0] - 14, wp_a[1] + 20), (wp_a[0] + 14, wp_a[1] + 20)], outline=theme["accent2"], width=3)

    bx, by = wp_b
    br, bl = 30, 14
    for sx, sy in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
        cx, cy = bx + sx * br, by + sy * br
        draw.line([(cx, cy), (cx - sx * bl, cy)], fill=theme["accent"], width=5)
        draw.line([(cx, cy), (cx, cy - sy * bl)], fill=theme["accent"], width=5)
    draw.rectangle([bx - 8, by - 8, bx + 8, by + 8], fill=theme["accent"])

    # North pointer top-right of map
    nx, ny = int(W * 0.89), int(H * 0.175)
    draw.polygon([(nx, ny - 36), (nx + 24, ny + 26), (nx, ny + 10), (nx - 24, ny + 26)], outline=theme["title"], width=4)

    # 5. Top-left Logo: ARKEPASS + RTOS badge + circuit trace
    f_brand_big = ImageFont.truetype(FONT_DISPLAY, 122)
    f_brand_sub = ImageFont.truetype(FONT_DISPLAY, 50)
    f_micro = ImageFont.truetype(FONT_DISPLAY, 38)
    f_map_lbl = ImageFont.truetype(FONT_DISPLAY, 30)
    f_standby = ImageFont.truetype(FONT_DISPLAY, 54)
    f_cn_wait = ImageFont.truetype(FONT_SANS, 96)

    draw.text((wp_a[0] + 50, wp_a[1] - 46), "WP-01 // EL.640M", font=f_map_lbl, fill=theme["sub"])
    draw.text((wp_b[0] - 246, wp_b[1] + 42), "TGT-02 // SEC-04", font=f_map_lbl, fill=theme["sub"])

    draw.rectangle([60, 82, 74, 206], fill=theme["accent"])
    tx0, ty0 = 96, 86
    draw.text((tx0, ty0), "ARKEPASS", font=f_brand_big, fill=theme["title"])
    bbox = draw.textbbox((tx0, ty0), "ARKEPASS", font=f_brand_big)
    badge_x0 = bbox[2] + 18
    badge_y0 = bbox[1] + 4
    rb = draw.textbbox((0, 0), "RTOS", font=f_brand_sub)
    bw = (rb[2] - rb[0]) + 28
    bh = (rb[3] - rb[1]) + 18
    draw.rectangle([badge_x0, badge_y0, badge_x0 + bw, badge_y0 + bh], fill=theme["accent"])
    rtos_fg = theme["bg"] if name != "rhine" else (255, 255, 255)
    draw.text((badge_x0 + 14 - rb[0], badge_y0 + 9 - rb[1]), "RTOS", font=f_brand_sub, fill=rtos_fg)
    draw.line([(96, 226), (bbox[2] - 20, 226), (bbox[2] + 6, 202), (badge_x0 + bw - 14, 202)], fill=theme["accent"], width=4)
    draw.ellipse([badge_x0 + bw - 14, 194, badge_x0 + bw + 2, 210], outline=theme["accent"], width=4)

    # Top-right micro circuit & tag
    draw.line([(int(W * 0.68), 64), (int(W * 0.77), 64), (int(W * 0.79), 44), (int(W * 0.94), 44)], fill=theme["frame_line"], width=3)
    draw.text((int(W * 0.68), 76), theme["tag"], font=f_micro, fill=theme["sub"])
    for k in range(3):
        x0 = W - 180 + k * 34
        c = theme["accent"] if k == 2 else theme["hatch"]
        draw.polygon([(x0, 118), (x0 + 18, 118), (x0 + 30, 86), (x0 + 12, 86)], fill=c)

    # 6. Bottom-right STANDBY // NO ASSET + 等待素材
    draw.text((int(W * 0.64), H - 284), "STANDBY // NO ASSET", font=f_standby, fill=theme["accent"])
    draw.text((int(W * 0.64), H - 210), "等待素材", font=f_cn_wait, fill=theme["title"])

    # Bottom-left diagonal tactical stripes + micro hint
    for k in range(4):
        x0 = 64 + k * 42
        c = theme["accent"] if k == 0 else theme["hatch"]
        draw.polygon([(x0, H - 70), (x0 + 22, H - 70), (x0 + 40, H - 114), (x0 + 18, H - 114)], fill=c)
    draw.line([(64, H - 42), (W - 64, H - 42)], fill=theme["frame_line"], width=2)
    draw.text((260, H - 106), "CONNECT EPM / WEBUSB", font=f_micro, fill=theme["sub"])

    return img


def render_anim_frame(base_rgba: Image.Image, theme: dict, frame_idx: int, total_frames: int) -> bytes:
    """Overlay subtle seamless radar waypoint pulse + horizontal scan beam + signal bar motion at 360x640."""
    W, H = 360, 640
    t = frame_idx / float(total_frames)
    overlay = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    od = ImageDraw.Draw(overlay)

    acc = theme["accent"]
    acc2 = theme["accent2"]
    hatch = theme["hatch"]

    # 1. Horizontal subtle scan beam sweeping through the middle map zone (seamless fade-in/out)
    scan_y0 = int(H * 0.14)
    scan_y1 = int(H * 0.80)
    sy = scan_y0 + (scan_y1 - scan_y0) * t
    edge_fade = math.sin(math.pi * t)
    beam_a = int(28 * edge_fade)
    if beam_a > 1:
        for dy in range(-10, 11):
            yy = int(sy) + dy
            if scan_y0 <= yy <= scan_y1:
                a = int(beam_a * max(0.0, 1.0 - abs(dy) / 11.0))
                if a > 0:
                    od.line([(0, yy), (W, yy)], fill=(acc[0], acc[1], acc[2], a), width=1)
        od.line([(0, int(sy)), (W, int(sy))], fill=(acc[0], acc[1], acc[2], min(64, beam_a * 2)), width=1)

    # 2. Waypoint A (top-left) & Target Reticle B (lower-right) breathing radar rings
    wp_a = (int(W * 0.21), int(H * 0.29))
    wp_b = (int(W * 0.78), int(H * 0.52))

    # Expanding ring on Waypoint B (target)
    r_b = 10.0 + 26.0 * t
    a_b = int(170 * (1.0 - t) * math.sin(math.pi * min(1.0, t * 1.4)))
    if a_b > 2:
        od.ellipse([wp_b[0] - r_b, wp_b[1] - r_b, wp_b[0] + r_b, wp_b[1] + r_b],
                   outline=(acc[0], acc[1], acc[2], a_b), width=2)

    # Offset-phase expanding ring on Waypoint A
    t2 = (t + 0.5) % 1.0
    r_a = 10.0 + 20.0 * t2
    a_a = int(140 * (1.0 - t2) * math.sin(math.pi * min(1.0, t2 * 1.4)))
    if a_a > 2:
        od.ellipse([wp_a[0] - r_a, wp_a[1] - r_a, wp_a[0] + r_a, wp_a[1] + r_a],
                   outline=(acc2[0], acc2[1], acc2[2], a_a), width=1)

    # Core breathing glow on Waypoint B
    core_a = int(45 + 75 * (0.5 + 0.5 * math.sin(2.0 * math.pi * t)))
    od.rectangle([wp_b[0] - 3, wp_b[1] - 3, wp_b[0] + 3, wp_b[1] + 3],
                 fill=(acc[0], acc[1], acc[2], core_a))

    # 3. Signal bars micro-animation (top-right 3 bars + bottom-left 4 bars)
    active_tr = int(t * 3.0) % 3
    for k in range(3):
        x0 = (1440 - 180 + k * 34) / 4.0
        col = acc if k == active_tr else hatch
        od.polygon([(x0, 118 / 4.0), (x0 + 18 / 4.0, 118 / 4.0),
                    (x0 + 30 / 4.0, 86 / 4.0), (x0 + 12 / 4.0, 86 / 4.0)],
                   fill=(col[0], col[1], col[2], 255))

    active_bl = int(t * 4.0) % 4
    for k in range(4):
        x0 = (64 + k * 42) / 4.0
        col = acc if k == active_bl else hatch
        od.polygon([(x0, (2560 - 70) / 4.0), (x0 + 22 / 4.0, (2560 - 70) / 4.0),
                    (x0 + 40 / 4.0, (2560 - 114) / 4.0), (x0 + 18 / 4.0, (2560 - 114) / 4.0)],
                   fill=(col[0], col[1], col[2], 255))

    comp = Image.alpha_composite(base_rgba, overlay).convert("RGB")
    return comp.tobytes()


def generate_pack(name: str, theme: dict):
    out_dir = OUT_ROOT / name
    out_dir.mkdir(parents=True, exist_ok=True)

    img_4x = render_base_4x(name, theme)
    img_1x = img_4x.resize((360, 640), Image.Resampling.LANCZOS)

    # 1. intro.png (24-bit truecolor RGB PNG, lossless colors & crisp vector edges)
    intro_path = out_dir / "intro.png"
    img_1x.save(intro_path, "PNG", optimize=True, compress_level=9)

    # 2. loop.mp4 (3s, 90 frames @ 30fps, 360x640, H.264 Constrained Baseline L3.1 yuv420p)
    loop_path = out_dir / "loop.mp4"
    total_frames = 90
    base_rgba = img_1x.convert("RGBA")

    ffmpeg_bin = shutil.which("ffmpeg") or shutil.which("ffmpeg.exe")
    if not ffmpeg_bin:
        raise FileNotFoundError("ffmpeg / ffmpeg.exe not found in PATH")
    rel_loop = os.path.relpath(loop_path, REPO).replace("\\", "/")

    cmd = [
        ffmpeg_bin, "-y", "-loglevel", "error",
        "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "360x640", "-r", "30", "-i", "-",
        "-c:v", "libx264",
        "-profile:v", "baseline", "-level:v", "3.1",
        "-pix_fmt", "yuv420p",
        "-crf", "24",
        "-preset", "slow",
        "-g", "90", "-bf", "0",
        "-movflags", "+faststart",
        rel_loop,
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, cwd=str(REPO))
    assert proc.stdin is not None
    for f in range(total_frames):
        proc.stdin.write(render_anim_frame(base_rgba, theme, f, total_frames))
    proc.stdin.close()
    rc = proc.wait()
    if rc != 0:
        raise RuntimeError(f"ffmpeg failed for {name} (rc={rc})")

    # 3. epconfig.json (v1 schema, fade 180ms with intro.png, no pr_glitch.jpg or intro.mp4)
    cfg = {
        "version": 1,
        "uuid": theme["uuid"],
        "name": theme["op_name"],
        "description": theme["op_desc"],
        "screen": "360x640",
        "intro": {
            "enabled": False,
        },
        "loop": {
            "file": "loop.mp4",
        },
        "transition_in": {
            "type": "fade",
            "options": {
                "duration": 180000,
                "background_color": theme["bg_hex"],
                "image": "intro.png",
            },
        },
    }
    cfg_path = out_dir / "epconfig.json"
    cfg_path.write_text(json.dumps(cfg, ensure_ascii=False, indent=4) + "\n", encoding="utf-8")

    print(
        f"[fallback/{name}] intro.png={intro_path.stat().st_size} B, "
        f"loop.mp4={loop_path.stat().st_size} B, "
        f"epconfig.json={cfg_path.stat().st_size} B"
    )


def main():
    for name, theme in THEMES.items():
        generate_pack(name, theme)


if __name__ == "__main__":
    main()
