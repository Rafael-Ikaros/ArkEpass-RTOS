#!/usr/bin/env python3
"""
Generate 6 cinema-grade 360x640 @ 30fps (9.6s = 288 frames) first-boot OS startup
ceremonies for ArkEPass RTOS (rendered at 2x supersampling 720x1280 -> Lanczos 360x640):
  0. rhine    - Rhine Lab Harness OS (6-stage tribute to dsh-startup-screen)
  1. prts     - Rhodes Island PRTS Boot (tribute to BV1Gx4y1V747 PRTS开机动画)
  2. endfield - Endfield Industries Talos-II Protocol Link
  3. starrail - Astral Express Warp & Boarding Pass Ceremony
  4. zzz      - H.D.D. / Inter-Knot CRT Street-Tech Boot
  5. genshin  - Celestia Seven-Elements Loading Ceremony
  6. eva      - NERV Central Dogma / MAGI-01 Supercomputer Boot Ceremony

Each sequence ends with a crisp 200ms official character lore glitch flash and
dissolves smoothly into the theme's exact standby frame.
Also outputs a 6-frame contact sheet per theme for immediate visual inspection.
"""
import argparse
import math
import os
import shutil
import subprocess
import sys
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

REPO = Path(__file__).resolve().parent.parent
OUT_DIR = REPO / "assets" / "theme_packs"
FALLBACK_PRTS_DIR = REPO / "assets" / "fallback" / "prts"
OUT_DIR.mkdir(parents=True, exist_ok=True)

W, H = 360, 640
SW, SH = 720, 1280  # 2x supersampled canvas for crisp AA lines & circles
FPS = 30
N_FRAMES = 288      # 9.60 seconds

# Fonts
F_BEBAS = str(REPO / "assets" / "fonts" / "BebasNeue.otf")
F_SANS_CN = r"C:\Windows\Fonts\msyh.ttc"
F_SANS_CN_BD = r"C:\Windows\Fonts\msyhbd.ttc"
F_SERIF_EN = r"C:\Windows\Fonts\georgia.ttf"
F_SERIF_EN_BD = r"C:\Windows\Fonts\georgiab.ttf"
F_MONO = r"C:\Windows\Fonts\consola.ttf"
F_MONO_BD = r"C:\Windows\Fonts\consolab.ttf"
F_BAHN = r"C:\Windows\Fonts\bahnschrift.ttf"
F_SERIF_CN = str(REPO / "assets" / "fonts" / "SourceHanSerifSC-Heavy-sub.otf")

_FONT_CACHE = {}

def font(path: str, size: int) -> ImageFont.FreeTypeFont:
    key = (path, size)
    if key not in _FONT_CACHE:
        try:
            _FONT_CACHE[key] = ImageFont.truetype(path, size)
        except Exception:
            _FONT_CACHE[key] = ImageFont.truetype(F_SANS_CN, size)
    return _FONT_CACHE[key]

def clamp01(x: float) -> float:
    return 0.0 if x < 0.0 else (1.0 if x > 1.0 else x)

def ease_out(x: float) -> float:
    x = clamp01(x)
    return 1.0 - (1.0 - x) ** 3

def ease_in_out(x: float) -> float:
    x = clamp01(x)
    return 0.5 - 0.5 * math.cos(math.pi * x)

def lerp(a: float, b: float, t: float) -> float:
    return a + (b - a) * clamp01(t)

def lerp_rgb(c1, c2, t: float):
    t = clamp01(t)
    return (
        int(c1[0] + (c2[0] - c1[0]) * t),
        int(c1[1] + (c2[1] - c1[1]) * t),
        int(c1[2] + (c2[2] - c1[2]) * t),
    )

def draw_centered_text(draw: ImageDraw.ImageDraw, cx: float, cy: float, text: str, font, fill, spacing: int = 0):
    fnt = font
    if spacing <= 0:
        bbox = draw.textbbox((0, 0), text, font=fnt)
        tw = bbox[2] - bbox[0]
        th = bbox[3] - bbox[1]
        draw.text((cx - tw / 2 - bbox[0], cy - th / 2 - bbox[1]), text, font=fnt, fill=fill)
    else:
        widths = [draw.textbbox((0, 0), ch, font=fnt)[2] - draw.textbbox((0, 0), ch, font=fnt)[0] for ch in text]
        total_w = sum(widths) + spacing * max(0, len(text) - 1)
        bbox0 = draw.textbbox((0, 0), text or "A", font=fnt)
        th = bbox0[3] - bbox0[1]
        x = cx - total_w / 2
        y = cy - th / 2 - bbox0[1]
        for ch, cw in zip(text, widths):
            draw.text((x, y), ch, font=fnt, fill=fill)
            x += cw + spacing

def load_img_scaled(path: Path, size=(SW, SH)) -> Image.Image:
    im = Image.open(path).convert("RGB")
    if im.size != size:
        im = im.resize(size, Image.Resampling.LANCZOS)
    return im

def load_standby_prts() -> Image.Image:
    p = REPO / "assets" / "theme_packs" / "prts" / "intro.jpg"
    if not p.exists():
        p = REPO / "third_party" / "drm_app_neo" / "assets" / "fallback" / "intro.png"
    return load_img_scaled(p)

def make_glitch_frame(egg_img: Image.Image, sub_idx: int, tint=None) -> Image.Image:
    """Crisp 6-frame (200ms) subtle scanline + light RGB edge flash keeping face 100% recognizable."""
    r, g, b = egg_img.split()
    shift = [6, -4, 8, -3, 5, 0][sub_idx % 6]
    r = ImageChops.offset(r, shift, 0)
    b = ImageChops.offset(b, -shift, 0)
    out = Image.merge("RGB", (r, g, b))
    # Subtle peripheral horizontal slice only (avoid slicing face band y=280..680)
    slices = [(120, 175, 10), (940, 1010, -12)]
    if sub_idx % 2 == 1:
        slices = [(190, 235, -10), (1040, 1100, 12)]
    for y0, y1, dx in slices:
        strip = out.crop((0, y0, SW, y1))
        strip = ImageChops.offset(strip, dx, 0)
        out.paste(strip, (0, y0))
    draw = ImageDraw.Draw(out, "RGBA")
    for y in range(0, SH, 8):
        draw.line([(0, y), (SW, y)], fill=(0, 0, 0, 32), width=2)
    if tint is not None and sub_idx in (0, 5):
        draw.rectangle([0, 0, SW, SH], fill=(tint[0], tint[1], tint[2], 36))
    return out

def apply_ending_egg_and_dissolve(base_img: Image.Image, frame_idx: int, egg_img: Image.Image,
                                  standby_img: Image.Image, egg_start: int = 244, egg_len: int = 6,
                                  tint=None) -> Image.Image:
    """200ms (6 frames) lore easter egg glitch flash -> smooth dissolve to standby_img."""
    if egg_start <= frame_idx < egg_start + egg_len:
        return make_glitch_frame(egg_img, frame_idx - egg_start, tint=tint)
    if frame_idx >= egg_start + egg_len:
        t = ease_in_out((frame_idx - (egg_start + egg_len)) / float(N_FRAMES - 1 - (egg_start + egg_len)))
        return Image.blend(base_img, standby_img, t)
    return base_img

# =============================================================================
# 0. RHINE LAB - HARNESS OS (Faithful 6-Stage Tribute to dsh-startup-screen)
# =============================================================================
def gen_rhine_frames(standby: Image.Image, egg: Image.Image):
    BG = (244, 241, 234)       # Warm Rhine archival off-white
    COL_L = (237, 233, 224)    # Subtle vertical architectural panel
    GRID = (224, 219, 208)
    INK = (26, 28, 32)
    MUTED = (122, 125, 130)
    ORANGE = (255, 85, 0)
    STEEL = (44, 88, 128)

    # Pre-baked architectural background
    bg_plate = Image.new("RGB", (SW, SH), BG)
    bd = ImageDraw.Draw(bg_plate)
    bd.rectangle([0, 0, 150, SH], fill=COL_L)
    bd.rectangle([575, 0, SW, SH], fill=(240, 237, 230))
    for x in (150, 360, 575):
        bd.line([(x, 0), (x, SH)], fill=GRID, width=2)
    for y in range(160, SH, 160):
        bd.line([(0, y), (SW, y)], fill=(234, 230, 222), width=1)

    # Calligraphic signature control points (smooth multi-loop cursive curve)
    sig_pts = []
    for k in range(180):
        u = k / 179.0
        sx = 210 + 300 * u + 18 * math.sin(u * 13.0)
        sy = 680 - 42 * math.sin(u * math.pi * 2.8) * math.exp(-0.9 * abs(u - 0.35)) + 26 * math.cos(u * 17.0) * (1.0 - 0.5 * u)
        sig_pts.append((sx, sy))

    def draw_chrome(d, step_num: int, step_tag: str, bottom_hint: str):
        # Top-left Harness OS identity card
        d.rectangle([28, 36, 36, 126], fill=ORANGE)
        d.text((50, 34), "ARKEPASS", font=font(F_BEBAS, 36), fill=INK)
        d.text((50, 74), "RHINE LAB HARNESS OS", font=font(F_BAHN, 18), fill=MUTED)
        d.text((50, 98), "VER 1.4.2  //  ID PROFILE: STANDBY", font=font(F_MONO, 14), fill=MUTED)
        # Top-right subtle badge
        d.text((SW - 160, 42), "SKIP: ANY KEY", font=font(F_MONO, 14), fill=(175, 172, 164))
        # Bottom-left step pill
        d.rectangle([32, SH - 94, 72, SH - 58], fill=ORANGE)
        draw_centered_text(d, 52, SH - 76, f"{step_num:02d}", font=font(F_BEBAS, 26), fill=(255, 255, 255))
        d.text((84, SH - 88), f"{step_num:02d} / 06  |  {step_tag}", font=font(F_MONO_BD, 18), fill=INK)
        # Bottom-right credit
        d.text((SW - 210, SH - 86), "POWERED BY IKAROS", font=font(F_MONO, 15), fill=MUTED)
        # Bottom-center status
        if bottom_hint:
            draw_centered_text(d, SW / 2, SH - 146, bottom_hint, font=font(F_SANS_CN, 20), fill=MUTED)

    for f in range(N_FRAMES):
        t_sec = f / FPS
        if f < 24:
            # Act 0: Black splash -> overexposure wash into Harness OS
            im = Image.new("RGB", (SW, SH), (10, 12, 16))
            d = ImageDraw.Draw(im)
            a = ease_out(f / 14.0)
            c = lerp_rgb((10, 12, 16), (245, 245, 245), a)
            # Minimal Rhine diamond-prism mark
            cx, cy = SW // 2, SH // 2 - 30
            d.polygon([(cx, cy - 56), (cx + 48, cy + 28), (cx - 48, cy + 28)], outline=c, width=5)
            d.polygon([(cx, cy - 22), (cx + 22, cy + 16), (cx - 22, cy + 16)], fill=lerp_rgb((10, 12, 16), ORANGE, a))
            draw_centered_text(d, cx, cy + 78, "RHINE LAB", font=font(F_BEBAS, 42), fill=c, spacing=6)
            draw_centered_text(d, cx, cy + 116, "ARKEPASS HARNESS", font=font(F_MONO, 18), fill=lerp_rgb((10, 12, 16), MUTED, a))
            if f >= 16:
                wash = ease_in_out((f - 16) / 8.0)
                im = Image.blend(im, bg_plate, wash)
        elif f < 66:
            # Act 1: 01 / 06 AUTHENTICATION - Access Permission Required + auto press
            im = bg_plate.copy()
            d = ImageDraw.Draw(im)
            local = (f - 24) / 42.0
            draw_chrome(d, 1, "AUTHENTICATION", "等待用户授权...")
            draw_centered_text(d, SW / 2, 500, "需要访问许可 -", font=font(F_SANS_CN_BD, 46), fill=INK)
            draw_centered_text(d, SW / 2, 558, "ACCESS PERMISSION REQUIRED", font=font(F_MONO, 18), fill=MUTED, spacing=3)
            # Interactive button + hover/click highlight at local >= 0.62
            pressed = local >= 0.62
            bx0, by0, bx1, by1 = 180, 650, 540, 728
            d.rectangle([bx0, by0, bx1, by1], fill=INK if pressed else (255, 255, 255), outline=INK, width=3)
            draw_centered_text(d, SW / 2, (by0 + by1) / 2, "授予访问权限  GRANT ACCESS",
                               font=font(F_SANS_CN_BD, 22), fill=(255, 255, 255) if pressed else INK)
            d.ellipse([215, 756, 227, 768], fill=ORANGE)
            d.text((238, 750), "按 KEY3 确认授权或自动继续", font=font(F_SANS_CN, 18), fill=MUTED)
            # Subtle [ID CONFIRMED] pulse on press
            if pressed:
                draw_centered_text(d, SW / 2, 600, "[ ACCESS GRANTED ]", font=font(F_MONO_BD, 18), fill=ORANGE)
        elif f < 108:
            # Act 2: 02 / 06 IDENTITY - Identity Verification
            im = bg_plate.copy()
            d = ImageDraw.Draw(im)
            local = (f - 66) / 42.0
            draw_chrome(d, 2, "IDENTITY", "等待身份确认...")
            draw_centered_text(d, SW / 2, 430, "身份资料确认", font=font(F_SANS_CN_BD, 46), fill=INK)
            draw_centered_text(d, SW / 2, 488, "IDENTITY VERIFICATION", font=font(F_MONO, 18), fill=MUTED, spacing=4)
            # Profile card
            d.rectangle([130, 540, 590, 710], fill=(252, 250, 246), outline=GRID, width=2)
            d.rectangle([130, 540, 138, 710], fill=ORANGE)
            rows = [
                ("终端节点", "ArkEPass RTOS"),
                ("当前状态", "ONLINE // VERIFIED"),
                ("安全等级", "CLEARANCE LV.8"),
            ]
            for idx, (k, v) in enumerate(rows):
                ry = 562 + idx * 48
                d.text((160, ry), k, font=font(F_SANS_CN, 20), fill=MUTED)
                d.text((310, ry), v, font=font(F_MONO_BD, 21), fill=ORANGE if idx == 1 else INK)
            pressed = local >= 0.62
            bx0, by0, bx1, by1 = 180, 754, 540, 828
            d.rectangle([bx0, by0, bx1, by1], fill=INK if pressed else (255, 255, 255), outline=INK, width=3)
            draw_centered_text(d, SW / 2, (by0 + by1) / 2, "确认身份  CONFIRM IDENTITY",
                               font=font(F_SANS_CN_BD, 22), fill=(255, 255, 255) if pressed else INK)
        elif f < 148:
            # Act 3: 03 / 06 REQUEST - Handwritten Signature draws itself!
            im = bg_plate.copy()
            d = ImageDraw.Draw(im)
            local = ease_out((f - 108) / 30.0)
            draw_chrome(d, 3, "REQUEST", "正在录入访问签章...")
            draw_centered_text(d, SW / 2, 490, "接收访问需求", font=font(F_SANS_CN_BD, 46), fill=INK)
            draw_centered_text(d, SW / 2, 548, "ACCESS REQUEST RECEIVED", font=font(F_MONO, 18), fill=MUTED, spacing=4)
            n_draw = max(2, int(len(sig_pts) * local))
            d.line(sig_pts[:n_draw], fill=INK, width=5, joint="curve")
            d.line([(200, 738), (520, 738)], fill=GRID, width=2)
            draw_centered_text(d, SW / 2, 762, "S I G N A T U R E", font=font(F_MONO, 16), fill=MUTED)
            if local > 0.7:
                draw_centered_text(d, SW / 2, 816, "[ ID CONFIRMED ]", font=font(F_MONO_BD, 18), fill=ORANGE)
        elif f < 182:
            # Act 4: 04 / 06 PROCESSING - Start Processing + Right telemetry column
            im = bg_plate.copy()
            d = ImageDraw.Draw(im)
            local = (f - 148) / 34.0
            draw_chrome(d, 4, "PROCESSING", "正在校验内核权限矩阵...")
            draw_centered_text(d, SW / 2, 470, "开始读取权限", font=font(F_SANS_CN_BD, 46), fill=INK)
            draw_centered_text(d, SW / 2, 528, "PERMISSION READ STARTED", font=font(F_MONO, 18), fill=MUTED, spacing=4)
            # Center Rhine Lab rotating hexagonal/prism emblem + progress bar
            cx, cy = SW // 2, 650
            ang = local * math.pi * 1.2
            pts = [(cx + 58 * math.cos(ang + i * 2 * math.pi / 3 - math.pi / 2),
                    cy + 58 * math.sin(ang + i * 2 * math.pi / 3 - math.pi / 2)) for i in range(3)]
            d.polygon(pts, outline=INK, width=5)
            d.ellipse([cx - 10, cy - 10, cx + 10, cy + 10], fill=ORANGE)
            d.rectangle([200, 750, 520, 760], fill=GRID)
            d.rectangle([200, 750, int(200 + 320 * ease_out(local)), 760], fill=ORANGE)
            # Right edge scrolling telemetry stream (just like Video 0!)
            for k in range(14):
                yy = 280 + k * 28
                val = ((f * 37 + k * 91) & 0xFFFF)
                d.text((592, yy), f"0x{val:04X} OK", font=font(F_MONO, 14), fill=(165, 162, 154))
        elif f < 228:
            # Act 5: 05 / 06 VERIFIED - Iconic dual concentric broken arcs + orbiting orange dots!
            im = bg_plate.copy()
            d = ImageDraw.Draw(im)
            local = (f - 182) / 46.0
            draw_chrome(d, 5, "VERIFIED", "核验完成，准备进入桌面...")
            cx, cy = SW // 2, 610
            # Outer broken arc (gap stays near bottom, gentle rotation)
            r1 = 232
            rot1 = local * 52.0
            d.arc([cx - r1, cy - r1, cx + r1, cy + r1], start=120 + rot1, end=412 + rot1, fill=INK, width=8)
            # Terminal solid black dot at arc end
            end_rad = math.radians(412 + rot1)
            ex, ey = cx + r1 * math.cos(end_rad), cy + r1 * math.sin(end_rad)
            d.ellipse([ex - 11, ey - 11, ex + 11, ey + 11], fill=INK)
            # Inner thin broken arc counter-rotating
            r2 = 158
            rot2 = -local * 75.0
            d.arc([cx - r2, cy - r2, cx + r2, cy + r2], start=140 + rot2, end=390 + rot2, fill=(130, 132, 136), width=3)
            # 3 glowing Rhine orange orbiting dots
            for oi, (rr, spd, ph) in enumerate([(192, 110, 30), (125, -140, 210), (254, 70, 315)]):
                a = math.radians(ph + local * spd)
                ox, oy = cx + rr * math.cos(a), cy + rr * math.sin(a)
                d.ellipse([ox - 7, oy - 7, ox + 7, oy + 7], fill=ORANGE)
            draw_centered_text(d, cx, cy - 16, "读取完毕 · 核验通过", font=font(F_SANS_CN_BD, 38), fill=INK)
            draw_centered_text(d, cx, cy + 32, "READ COMPLETE · VERIFIED", font=font(F_MONO, 17), fill=MUTED, spacing=3)
        else:
            # Act 6: 06 / 06 WELCOME -> Rings expand & fade -> Kristen glitch -> Rhine standby!
            im = bg_plate.copy()
            d = ImageDraw.Draw(im)
            local = clamp01((f - 228) / 18.0)
            draw_chrome(d, 6, "WELCOME", "欢迎信息已确认，即将进入接口...")
            cx, cy = SW // 2, 610
            # Expanding dissolving rings
            r_exp = int(232 + 160 * ease_out(local))
            rc = lerp_rgb(INK, BG, ease_out(local))
            d.arc([cx - r_exp, cy - r_exp, cx + r_exp, cy + r_exp], start=140, end=400, fill=rc, width=5)
            draw_centered_text(d, cx, cy - 48, "WELCOME TO", font=font(F_MONO_BD, 22), fill=MUTED, spacing=5)
            d.rectangle([156, cy - 18, 564, cy + 32], fill=INK)
            draw_centered_text(d, cx, cy + 7, "RHINE LAB HARNESS", font=font(F_BEBAS, 38), fill=(255, 255, 255), spacing=4)
            draw_centered_text(d, cx, cy + 74, "欢迎，唤醒于未竟之境", font=font(F_SANS_CN, 24), fill=STEEL)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=ORANGE)
        yield im


# =============================================================================
# 1. PRTS - RHODES ISLAND ANALYSIS OS (Faithful Tribute to BV1Gx4y1V747)
# =============================================================================
def gen_prts_frames(standby: Image.Image, egg: Image.Image):
    BLACK = (5, 7, 11)
    WHITE = (248, 249, 251)
    INK = (16, 18, 22)
    MUTED = (118, 124, 134)
    CYAN = (32, 168, 220)

    # Pre-render the crisp white rotating PRTS square frame once on transparent RGBA
    def render_rotating_prts_emblem(angle_deg: float) -> Image.Image:
        sq = Image.new("RGBA", (320, 320), (0, 0, 0, 0))
        d = ImageDraw.Draw(sq)
        d.rectangle([58, 58, 262, 262], outline=(255, 255, 255, 255), width=7)
        # 2x2 PR / TS letters inside
        f_big = font(F_BEBAS, 86)
        draw_centered_text(d, 114, 114, "P", f_big, (255, 255, 255, 245))
        draw_centered_text(d, 206, 114, "R", f_big, (255, 255, 255, 245))
        draw_centered_text(d, 114, 206, "T", f_big, (255, 255, 255, 245))
        draw_centered_text(d, 206, 206, "S", f_big, (255, 255, 255, 245))
        rot = sq.rotate(angle_deg, resample=Image.Resampling.BICUBIC, expand=False)
        # Central small tilted white-outlined RHODES ISLAND plaque (stays readable, slight counter-tilt)
        tag = Image.new("RGBA", (220, 80), (0, 0, 0, 0))
        td = ImageDraw.Draw(tag)
        td.rectangle([16, 16, 204, 64], fill=(5, 7, 11, 235), outline=(255, 255, 255, 255), width=4)
        draw_centered_text(td, 110, 40, "RHODES ISLAND", font=font(F_BEBAS, 28), fill=(255, 255, 255, 255), spacing=2)
        tag_rot = tag.rotate(-12, resample=Image.Resampling.BICUBIC, expand=True)
        rot.alpha_composite(tag_rot, ((320 - tag_rot.width) // 2, (320 - tag_rot.height) // 2))
        return rot

    login_full = "PLEASE LOGIN"

    for f in range(N_FRAMES):
        if f < 130:
            # Act 1 (0.0-4.3s): Black screen + smoothly rotating white PRTS diamond + status lines
            im = Image.new("RGB", (SW, SH), BLACK)
            ang = 45.0 + f * 1.8
            emb = render_rotating_prts_emblem(ang)
            im.paste(emb, ((SW - emb.width) // 2, (SH - emb.height) // 2 - 40), emb)
            d = ImageDraw.Draw(im)
            if f >= 24:
                a1 = ease_out((f - 24) / 14.0)
                draw_centered_text(d, SW / 2, 860, "INITIALIZING ... OK",
                                   font=font(F_MONO, 22), fill=lerp_rgb(BLACK, (210, 215, 224), a1), spacing=2)
            if f >= 74:
                a2 = ease_out((f - 74) / 14.0)
                draw_centered_text(d, SW / 2, 908, "PERMISSION : LEVEL 8",
                                   font=font(F_MONO_BD, 24), fill=lerp_rgb(BLACK, CYAN, a2), spacing=2)
            draw_centered_text(d, SW / 2, SH - 70, "ARKEPASS RTOS  //  RHODES ISLAND",
                               font=font(F_MONO, 15), fill=(72, 78, 88))
        else:
            # Act 2-3 (4.3-8.3s): Smooth grey -> crisp white card emergence + PRTS Analysis OS + typewriter PLEASE LOGIN
            lift = ease_in_out((f - 130) / 24.0)
            card_bg = lerp_rgb((46, 50, 56), WHITE, lift)
            im = Image.new("RGB", (SW, SH), BLACK)
            d = ImageDraw.Draw(im)
            pad = int(lerp(42, 0, ease_out((f - 140) / 18.0)))
            d.rectangle([pad, pad, SW - pad, SH - pad], fill=card_bg)

            cx, cy = SW // 2, SH // 2 - 30
            # Horizontal rules expand outward from center
            rule_t = ease_out((f - 136) / 22.0)
            half_w = int(225 * rule_t)
            if half_w > 2:
                d.line([(cx - half_w, cy - 118), (cx + half_w, cy - 118)], fill=INK, width=5)
                d.line([(cx - half_w, cy + 92), (cx + half_w, cy + 92)], fill=INK, width=5)

            # PRTS / SYNTHESIS INFORMATION / ANALYSIS OS
            if f >= 140:
                ta = ease_out((f - 140) / 16.0)
                c_ink = lerp_rgb(card_bg, INK, ta)
                draw_centered_text(d, cx, cy - 52, "PRTS", font=font(F_BAHN, 96), fill=c_ink, spacing=8)
                draw_centered_text(d, cx, cy + 18, "SYNTHESIS INFORMATION", font=font(F_BEBAS, 32), fill=c_ink, spacing=4)
                draw_centered_text(d, cx, cy + 56, "ANALYSIS OS", font=font(F_BAHN, 40), fill=c_ink, spacing=6)

            # Letter-by-letter serif typewriter: P L E A S E   L O G I N
            if f >= 166:
                chars = min(len(login_full), int((f - 166) / 3.2) + 1)
                shown = login_full[:chars]
                draw_centered_text(d, cx, cy + 144, shown, font=font(F_SERIF_EN, 34), fill=INK, spacing=10)
            if f >= 210:
                wa = ease_out((f - 210) / 14.0)
                draw_centered_text(d, cx, cy + 206, "WELCOME BACK, DOCTOR.",
                                   font=font(F_MONO_BD, 22), fill=lerp_rgb(card_bg, MUTED, wa), spacing=3)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=CYAN)
        yield im


# =============================================================================
# 2. ENDFIELD - TALOS-II PROTOCOL LINK (Matte White + Industrial Yellow)
# =============================================================================
def gen_endfield_frames(standby: Image.Image, egg: Image.Image):
    BG = (242, 244, 247)
    GRID = (220, 225, 232)
    INK = (22, 25, 30)
    MUTED = (112, 118, 128)
    YELLOW = (245, 196, 0)

    plate = Image.new("RGB", (SW, SH), BG)
    pd = ImageDraw.Draw(plate)
    for x in range(0, SW, 48):
        pd.line([(x, 0), (x, SH)], fill=GRID, width=1)
    for y in range(0, SH, 48):
        pd.line([(0, y), (SW, y)], fill=GRID, width=1)

    def draw_hazard_bar(d, y0: int, h: int, offset: int = 0):
        d.rectangle([0, y0, SW, y0 + h], fill=YELLOW)
        for sx in range(-60 + (offset % 40), SW + 60, 40):
            d.polygon([(sx, y0), (sx + 18, y0), (sx + 6, y0 + h), (sx - 12, y0 + h)], fill=INK)

    for f in range(N_FRAMES):
        if f < 34:
            # Diagonal industrial wipe from obsidian to matte white blueprint
            im = Image.new("RGB", (SW, SH), (18, 20, 24))
            t = ease_in_out(f / 30.0)
            cut_y = int(SH * (1.0 - t))
            im.paste(plate.crop((0, cut_y, SW, SH)), (0, cut_y))
            d = ImageDraw.Draw(im)
            if 0 < cut_y < SH:
                d.rectangle([0, cut_y - 6, SW, cut_y + 6], fill=YELLOW)
        else:
            im = plate.copy()
            d = ImageDraw.Draw(im)
            # Top & bottom industrial header/footer
            draw_hazard_bar(d, 0, 16, offset=f * 2)
            d.rectangle([0, 16, SW, 96], fill=INK)
            d.text((32, 34), "ENDFIELD INDUSTRIES", font=font(F_BEBAS, 38), fill=YELLOW)
            d.text((SW - 230, 44), "AIC-OS // PROTOCOL", font=font(F_MONO_BD, 18), fill=(220, 224, 230))
            d.rectangle([0, SH - 64, SW, SH], fill=INK)
            d.text((32, SH - 44), "TALOS-II RELAY  //  ARKEPASS", font=font(F_MONO, 17), fill=(195, 200, 210))
            d.rectangle([SW - 140, SH - 48, SW - 28, SH - 18], fill=YELLOW)
            draw_centered_text(d, SW - 84, SH - 33, "ONLINE", font=font(F_BEBAS, 22), fill=INK)

            cx, cy = SW // 2, 570
            if f < 118:
                # Act 2: Orbital triangulation wireframe rotating
                local = (f - 34) / 84.0
                d.text((36, 126), "01 // ORBITAL HANDSHAKE", font=font(F_MONO_BD, 22), fill=INK)
                r = 175
                d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=INK, width=4)
                for k in range(3):
                    ew = max(12, int(abs(math.cos(local * math.pi + k * math.pi / 3.0)) * r))
                    d.ellipse([cx - ew, cy - r, cx + ew, cy + r], outline=(140, 148, 160), width=2)
                for lat in (-95, 0, 95):
                    lw = int(math.sqrt(max(0, r * r - lat * lat)))
                    d.line([(cx - lw, cy + lat), (cx + lw, cy + lat)], fill=(165, 172, 182), width=2)
                # Horizontal yellow laser scanner
                ly = int(cy - r + (local * 2.2 % 1.0) * (2 * r))
                d.line([(cx - r - 20, ly), (cx + r + 20, ly)], fill=YELLOW, width=5)
                draw_centered_text(d, cx, cy + 230, "TALOS-II RELAY // SIGNAL LOCKED", font=font(F_MONO_BD, 22), fill=INK)
                draw_centered_text(d, cx, cy + 266, f"SYNC FREQ: 142.{int(local*89):02d} MHz  |  LAT 34.09N", font=font(F_MONO, 17), fill=MUTED)
            elif f < 186:
                # Act 3: Four industrial corner clamp brackets snap inward + progress bar
                local = ease_out((f - 118) / 36.0)
                d.text((36, 126), "02 // ENDMINISTRATOR CLEARANCE", font=font(F_MONO_BD, 22), fill=INK)
                span = int(lerp(240, 148, local))
                arm = 44
                for sx in (-1, 1):
                    for sy in (-1, 1):
                        px, py = cx + sx * span, cy + sy * span
                        d.line([(px, py), (px - sx * arm, py)], fill=INK, width=8)
                        d.line([(px, py), (px, py - sy * arm)], fill=INK, width=8)
                d.ellipse([cx - 88, cy - 88, cx + 88, cy + 88], outline=YELLOW, width=6)
                draw_centered_text(d, cx, cy - 12, "核验通过", font=font(F_SANS_CN_BD, 40), fill=INK)
                draw_centered_text(d, cx, cy + 32, "AUTHORIZED", font=font(F_BEBAS, 30), fill=MUTED, spacing=4)
                pct = int(clamp01((f - 118) / 56.0) * 100)
                d.rectangle([140, 820, 580, 848], fill=(224, 228, 234), outline=INK, width=3)
                d.rectangle([143, 823, int(143 + 434 * pct / 100.0), 845], fill=YELLOW)
                draw_centered_text(d, cx, 882, f"AIC-OS KERNEL LOADING ... {pct}%", font=font(F_MONO_BD, 20), fill=INK)
            else:
                # Act 4: Bold ENDFIELD wordmark + Welcome Back Endministrator
                local = ease_out((f - 186) / 22.0)
                d.text((36, 126), "03 // LINK ESTABLISHED", font=font(F_MONO_BD, 22), fill=INK)
                d.rectangle([80, cy - 92, 640, cy + 62], fill=INK)
                d.rectangle([80, cy + 52, int(80 + 560 * local), cy + 66], fill=YELLOW)
                draw_centered_text(d, cx, cy - 18, "ENDFIELD", font=font(F_BEBAS, 108), fill=(255, 255, 255), spacing=10)
                draw_centered_text(d, cx, cy + 126, "欢迎回来，管理员", font=font(F_SANS_CN_BD, 38), fill=INK)
                draw_centered_text(d, cx, cy + 174, "WELCOME BACK, ENDMINISTRATOR", font=font(F_MONO_BD, 20), fill=MUTED, spacing=2)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=YELLOW)
        yield im


# =============================================================================
# 3. STAR RAIL - ASTRAL EXPRESS WARP & BOARDING CEREMONY
# =============================================================================
def gen_starrail_frames(standby: Image.Image, egg: Image.Image):
    COSMOS = (8, 12, 24)
    GOLD = (232, 198, 128)
    GOLD_DIM = (128, 108, 68)
    ICE = (130, 196, 255)
    WHITE = (244, 246, 252)

    # Deterministic starfield
    stars = []
    for i in range(95):
        ang = (i * 2.39996) % (2 * math.pi)
        dist = 40 + ((i * 73) % 520)
        spd = 0.6 + ((i * 29) % 100) / 70.0
        col = GOLD if i % 4 == 0 else (ICE if i % 3 == 0 else WHITE)
        stars.append((ang, dist, spd, col))

    def draw_star8(d, cx, cy, r_out, r_in, fill):
        pts = []
        for i in range(16):
            a = i * math.pi / 8.0 - math.pi / 2
            rr = r_out if i % 2 == 0 else (r_in * (1.45 if i % 4 == 2 else 0.7))
            pts.append((cx + rr * math.cos(a), cy + rr * math.sin(a)))
        d.polygon(pts, fill=fill)

    for f in range(N_FRAMES):
        im = Image.new("RGB", (SW, SH), COSMOS)
        d = ImageDraw.Draw(im)
        cx, cy = SW // 2, SH // 2 - 20

        # Background stars / warp streaks
        warp = 1.0 if f < 60 else max(0.0, 1.0 - (f - 60) / 30.0)
        for ang, dist, spd, col in stars:
            r_now = ((dist + f * 12 * spd * (0.25 + 1.8 * warp)) % 680) + 18
            x1 = cx + r_now * math.cos(ang)
            y1 = cy + r_now * math.sin(ang)
            if warp > 0.12:
                tail = max(4, r_now * 0.22 * warp)
                x0 = cx + max(8, r_now - tail) * math.cos(ang)
                y0 = cy + max(8, r_now - tail) * math.sin(ang)
                d.line([(x0, y0), (x1, y1)], fill=col, width=3)
            else:
                d.ellipse([x1 - 2, y1 - 2, x1 + 2, y1 + 2], fill=col)

        # Subtle gold header/footer frame
        d.line([(48, 64), (SW - 48, 64)], fill=GOLD_DIM, width=2)
        draw_centered_text(d, cx, 42, "ASTRAL EXPRESS  //  STAR RAIL OS", font=font(F_MONO, 16), fill=GOLD, spacing=3)
        d.line([(48, SH - 64), (SW - 48, SH - 64)], fill=GOLD_DIM, width=2)
        draw_centered_text(d, cx, SH - 40, "ARKEPASS NAVIGATION TERMINAL", font=font(F_MONO, 15), fill=GOLD_DIM, spacing=2)

        if f < 60:
            a = ease_out(f / 20.0)
            draw_centered_text(d, cx, cy + 280, "HYPERJUMP COMPLETE", font=font(F_BEBAS, 40),
                               fill=lerp_rgb(COSMOS, GOLD, a), spacing=6)
            draw_centered_text(d, cx, cy + 324, "星穹列车跃迁抵达", font=font(F_SANS_CN, 24),
                               fill=lerp_rgb(COSMOS, WHITE, a))
        elif f < 142:
            # Act 2: Golden celestial astrolabe rings counter-rotating around 8-pt star
            local = (f - 60) / 82.0
            rot1 = local * 110.0
            rot2 = -local * 150.0
            for rr, start, span, w, col in [
                (235, rot1, 290, 4, GOLD),
                (198, rot2 + 40, 260, 2, ICE),
                (152, rot1 * 1.4 + 120, 310, 3, GOLD_DIM),
            ]:
                d.arc([cx - rr, cy - rr, cx + rr, cy + rr], start=start, end=start + span, fill=col, width=w)
            s_sz = int(lerp(18, 64, ease_out(local * 1.5)))
            draw_star8(d, cx, cy, s_sz, s_sz * 0.28, GOLD)
            draw_centered_text(d, cx, cy + 290, "星轨导航矩阵同步完成", font=font(F_SANS_CN_BD, 30), fill=WHITE)
            draw_centered_text(d, cx, cy + 334, "NAVIGATION MATRIX // ALIGNED", font=font(F_MONO, 18), fill=GOLD, spacing=3)
        elif f < 200:
            # Act 3: Boarding Pass Ticket verification sweep
            local = ease_out((f - 142) / 36.0)
            tx0, ty0, tx1, ty1 = 96, cy - 120, 624, cy + 120
            d.rectangle([tx0, ty0, tx1, ty1], fill=(16, 22, 42), outline=GOLD, width=4)
            d.rectangle([tx0 + 12, ty0 + 12, tx1 - 12, ty1 - 12], outline=GOLD_DIM, width=2)
            # Ticket notches
            d.ellipse([tx0 - 18, cy - 18, tx0 + 18, cy + 18], fill=COSMOS, outline=GOLD, width=3)
            d.ellipse([tx1 - 18, cy - 18, tx1 + 18, cy + 18], fill=COSMOS, outline=GOLD, width=3)
            draw_centered_text(d, cx, cy - 64, "ASTRAL EXPRESS PASS", font=font(F_BEBAS, 44), fill=GOLD, spacing=5)
            d.line([(tx0 + 50, cy - 26), (tx1 - 50, cy - 26)], fill=GOLD_DIM, width=2)
            draw_centered_text(d, cx, cy + 14, "PASSENGER : TRAILBLAZER", font=font(F_MONO_BD, 22), fill=WHITE, spacing=2)
            draw_centered_text(d, cx, cy + 60, "STATUS : BOARDING AUTHORIZED", font=font(F_MONO_BD, 20), fill=ICE, spacing=2)
            # Sweeping golden scanner beam
            bx = int(lerp(tx0, tx1, local))
            d.line([(bx, ty0), (bx, ty1)], fill=(255, 240, 195), width=6)
        else:
            # Act 4: Expanding golden ring + iconic motto
            local = ease_out((f - 200) / 34.0)
            r_exp = int(120 + 210 * local)
            d.ellipse([cx - r_exp, cy - r_exp, cx + r_exp, cy + r_exp], outline=lerp_rgb(GOLD, COSMOS, local * 0.7), width=3)
            draw_star8(d, cx, cy - 110, 48, 14, GOLD)
            draw_centered_text(d, cx, cy + 10, "愿此行，终抵群星", font=font(F_SERIF_CN, 48), fill=WHITE)
            draw_centered_text(d, cx, cy + 74, "MAY THIS JOURNEY LEAD US STARWARD", font=font(F_SERIF_EN, 22), fill=GOLD, spacing=2)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=GOLD)
        yield im


# =============================================================================
# 4. ZZZ - H.D.D. / INTER-KNOT CRT STREET-TECH BOOT
# =============================================================================
def gen_zzz_frames(standby: Image.Image, egg: Image.Image):
    BG = (16, 18, 22)
    CARD = (26, 29, 36)
    LIME = (212, 255, 0)
    ORANGE = (255, 77, 0)
    WHITE = (244, 246, 248)
    MUTED = (138, 144, 156)

    def draw_tape(d, y0: int, h: int, col, off: int):
        d.rectangle([0, y0, SW, y0 + h], fill=col)
        for sx in range(-60 + (off % 48), SW + 60, 48):
            d.polygon([(sx, y0), (sx + 22, y0), (sx + 8, y0 + h), (sx - 14, y0 + h)], fill=BG)

    for f in range(N_FRAMES):
        im = Image.new("RGB", (SW, SH), BG)
        d = ImageDraw.Draw(im)
        cx, cy = SW // 2, SH // 2

        if f < 28:
            # Act 1: Authentic CRT power-on snap!
            if f < 10:
                hw = int(lerp(20, SW // 2, ease_out(f / 9.0)))
                d.rectangle([cx - hw, cy - 4, cx + hw, cy + 4], fill=WHITE)
            else:
                hh = int(lerp(6, SH // 2, ease_out((f - 10) / 14.0)))
                d.rectangle([0, cy - hh, SW, cy + hh], fill=lerp_rgb(WHITE, BG, ease_out((f - 10) / 16.0)))
        else:
            # Subtle CRT scanlines
            for y in range(0, SH, 6):
                d.line([(0, y), (SW, y)], fill=(12, 14, 17), width=2)
            # Bold street hazard tape top & bottom
            draw_tape(d, 0, 26, LIME, f * 3)
            draw_tape(d, SH - 26, 26, ORANGE, -f * 3)
            d.text((32, 46), "H.D.D. SYSTEM // v2.4", font=font(F_BEBAS, 38), fill=LIME)
            d.text((SW - 190, 54), "REC ● 30FPS", font=font(F_MONO_BD, 20), fill=ORANGE)

            if f < 118:
                # Act 2: High-energy kinetic terminal boot cards
                local = f - 28
                lines = [
                    (0,  "BOOT > HOLLOW DEEP DIVE KERNEL", WHITE),
                    (14, "SYNC > BANGBOO MODULE [ OK ]", LIME),
                    (28, "DATA > CARROT ROUTE VERIFIED", WHITE),
                    (42, "NET  > INTER-KNOT TUNNEL OPEN", ORANGE),
                    (56, "AUTH > PROXY ID: PHAETHON", LIME),
                ]
                d.rectangle([42, 240, SW - 42, 680], fill=CARD, outline=LIME, width=4)
                for idx, (start_f, txt, col) in enumerate(lines):
                    if local >= start_f:
                        d.text((70, 286 + idx * 72), txt, font=font(F_MONO_BD, 24), fill=col)
                pct = int(clamp01(local / 76.0) * 100)
                d.rectangle([42, 740, SW - 42, 788], fill=CARD, outline=WHITE, width=3)
                d.rectangle([48, 746, int(48 + (SW - 96) * pct / 100.0), 782], fill=LIME)
                draw_centered_text(d, cx, 830, f"LOADING INTER-KNOT ... {pct}%", font=font(F_BEBAS, 38), fill=WHITE, spacing=3)
            elif f < 194:
                # Act 3: Dual-reel tape / proxy signal spinning + equalizer bars
                local = (f - 118) / 76.0
                # Cassette housing
                d.rectangle([100, 390, SW - 100, 690], fill=CARD, outline=WHITE, width=5)
                d.rectangle([100, 390, SW - 100, 446], fill=ORANGE)
                draw_centered_text(d, cx, 418, "INTER-KNOT // CONNECTED", font=font(F_BEBAS, 36), fill=BG, spacing=3)
                # Two spinning tape reels
                for rx in (cx - 120, cx + 120):
                    ry = 566
                    d.ellipse([rx - 64, ry - 64, rx + 64, ry + 64], outline=LIME, width=6)
                    for sp in range(3):
                        a = local * 2 * math.pi * 2.5 + sp * 2 * math.pi / 3
                        d.line([(rx, ry), (rx + 56 * math.cos(a), ry + 56 * math.sin(a))], fill=WHITE, width=5)
                    d.ellipse([rx - 18, ry - 18, rx + 18, ry + 18], fill=ORANGE)
                # Dynamic equalizer bars
                for bi in range(14):
                    bx = 110 + bi * 36
                    bh = int(28 + 62 * abs(math.sin(local * 12.0 + bi * 0.7)))
                    d.rectangle([bx, 820 - bh, bx + 22, 820], fill=LIME if bi % 2 == 0 else ORANGE)
                draw_centered_text(d, cx, 872, "PROXY LINK ESTABLISHED", font=font(F_MONO_BD, 24), fill=WHITE, spacing=2)
            else:
                # Act 4: Bold tilted Acid-Lime street banner WELCOME BACK PROXY
                d.polygon([(0, 490), (SW, 440), (SW, 620), (0, 670)], fill=LIME)
                draw_centered_text(d, cx, 550, "WELCOME BACK, PROXY", font=font(F_BEBAS, 68), fill=BG, spacing=3)
                d.rectangle([140, 710, SW - 140, 774], fill=ORANGE)
                draw_centered_text(d, cx, 742, "绳网连接已建立", font=font(F_SANS_CN_BD, 32), fill=WHITE)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=LIME)
        yield im


# =============================================================================
# 5. GENSHIN - CELESTIA SEVEN-ELEMENTS LOADING CEREMONY
# =============================================================================
def gen_genshin_frames(standby: Image.Image, egg: Image.Image):
    IVORY = (247, 243, 234)
    STONE = (212, 206, 192)
    GOLD = (196, 154, 72)
    GOLD_LT = (232, 204, 134)
    INK = (68, 62, 54)
    MUTED = (146, 138, 124)

    def draw_primogem(d, cx, cy, r, fill, outline=None):
        pts = []
        for i in range(8):
            a = i * math.pi / 4.0 - math.pi / 2
            rr = r if i % 2 == 0 else r * 0.34
            pts.append((cx + rr * math.cos(a), cy + rr * math.sin(a)))
        d.polygon(pts, fill=fill, outline=outline)

    def draw_element_icon(d, idx: int, cx: int, cy: int, col):
        r = 28
        if idx == 0:   # Anemo - triple wind wings
            d.arc([cx - r, cy - r, cx + r, cy + r], 200, 350, fill=col, width=5)
            d.arc([cx - r + 8, cy - r + 10, cx + r - 4, cy + r], 190, 360, fill=col, width=4)
            d.ellipse([cx - 6, cy + 4, cx + 6, cy + 16], fill=col)
        elif idx == 1: # Geo - faceted diamond lozenge
            d.polygon([(cx, cy - r), (cx + r - 4, cy), (cx, cy + r), (cx - r + 4, cy)], outline=col, width=5)
            d.polygon([(cx, cy - 12), (cx + 10, cy), (cx, cy + 12), (cx - 10, cy)], fill=col)
        elif idx == 2: # Electro - triple-comma crest ring
            d.ellipse([cx - r + 4, cy - r + 4, cx + r - 4, cy + r - 4], outline=col, width=4)
            d.polygon([(cx + 4, cy - 18), (cx - 10, cy + 2), (cx + 2, cy + 2), (cx - 4, cy + 18), (cx + 10, cy - 2), (cx - 2, cy - 2)], fill=col)
        elif idx == 3: # Dendro - botanical leaf-heart
            d.polygon([(cx, cy - r + 2), (cx + r - 6, cy + 4), (cx, cy + r - 2), (cx - r + 6, cy + 4)], outline=col, width=5)
            d.line([(cx, cy - 14), (cx, cy + 16)], fill=col, width=4)
        elif idx == 4: # Hydro - droplet + wave arcs
            d.polygon([(cx, cy - r), (cx + 18, cy + 6), (cx, cy + r - 2), (cx - 18, cy + 6)], fill=col)
            d.ellipse([cx - 16, cy - 4, cx + 16, cy + 24], fill=col)
            d.ellipse([cx - 7, cy + 4, cx + 7, cy + 16], fill=IVORY)
        elif idx == 5: # Pyro - flame crest
            d.polygon([(cx, cy - r), (cx + 16, cy - 2), (cx + 22, cy + 14), (cx, cy + r), (cx - 22, cy + 14), (cx - 16, cy - 2)], outline=col, width=5)
            d.polygon([(cx, cy - 10), (cx + 9, cy + 10), (cx, cy + 18), (cx - 9, cy + 10)], fill=col)
        else:          # Cryo - 6-point snowflake star
            for k in range(3):
                a = k * math.pi / 3.0
                d.line([(cx - r * math.cos(a), cy - r * math.sin(a)),
                        (cx + r * math.cos(a), cy + r * math.sin(a))], fill=col, width=4)
            d.ellipse([cx - 8, cy - 8, cx + 8, cy + 8], fill=col)

    for f in range(N_FRAMES):
        im = Image.new("RGB", (SW, SH), IVORY)
        d = ImageDraw.Draw(im)
        cx, cy = SW // 2, SH // 2 - 20

        # Delicate celestial constellation arcs + drifting golden motes
        d.ellipse([cx - 290, cy - 290, cx + 290, cy + 290], outline=(235, 228, 214), width=2)
        d.ellipse([cx - 210, cy - 210, cx + 210, cy + 210], outline=(232, 224, 208), width=2)
        for mi in range(18):
            mx = (mi * 97 + 40) % SW
            my = (SH - ((mi * 131 + f * 3) % SH))
            d.ellipse([mx - 3, my - 3, mx + 3, my + 3], fill=GOLD_LT)

        # Top/bottom delicate gold border hairlines
        d.line([(60, 72), (SW - 60, 72)], fill=GOLD_LT, width=2)
        draw_primogem(d, cx, 72, 12, GOLD)
        d.line([(60, SH - 72), (SW - 60, SH - 72)], fill=GOLD_LT, width=2)
        draw_primogem(d, cx, SH - 72, 12, GOLD)

        if f < 48:
            # Act 1: Soft ivory-gold wash-in + Celestia star awakening
            a = ease_out(f / 40.0)
            r_star = int(lerp(18, 72, a))
            draw_primogem(d, cx, cy, r_star, lerp_rgb(IVORY, GOLD, a))
            draw_centered_text(d, cx, cy + 120, "TEYVAT  //  CELESTIA LINK",
                               font=font(F_SERIF_EN, 24), fill=lerp_rgb(IVORY, MUTED, a), spacing=4)
        elif f < 172:
            # Act 2: Iconic 7-Element sequential fill bar!
            prog = clamp01((f - 48) / 112.0)  # 0.0 -> 1.0 across all 7 elements
            exact_el = prog * 7.0
            start_x = 102
            step_x = 86
            for ei in range(7):
                ex = start_x + ei * step_x
                lit = clamp01(exact_el - ei)
                col = lerp_rgb(STONE, GOLD, lit)
                draw_element_icon(d, ei, ex, cy - 24, col)
            # Thin golden hairline progress bar underneath
            d.rectangle([86, cy + 56, SW - 86, cy + 62], fill=STONE)
            d.rectangle([86, cy + 56, int(86 + (SW - 172) * prog), cy + 62], fill=GOLD)
            draw_centered_text(d, cx, cy + 112, "正在连接提瓦特世界...", font=font(F_SANS_CN, 26), fill=INK)
            draw_centered_text(d, cx, cy + 150, f"CONNECTING TO TEYVAT  ·  {int(prog * 100)}%",
                               font=font(F_SERIF_EN, 18), fill=MUTED, spacing=2)
        else:
            # Act 3: Radiant golden Primogem blooms + Welcome Traveler
            local = ease_out((f - 172) / 36.0)
            # Rotating subtle gold light rays
            for ri in range(8):
                a = ri * math.pi / 4.0 + local * 0.4
                rlen = int(145 * local)
                d.line([(cx, cy - 70), (cx + rlen * math.cos(a), cy - 70 + rlen * math.sin(a))],
                       fill=GOLD_LT, width=3)
            draw_primogem(d, cx, cy - 70, int(lerp(36, 76, local)), GOLD)
            draw_centered_text(d, cx, cy + 72, "欢迎回到提瓦特", font=font(F_SERIF_CN, 46), fill=INK)
            draw_centered_text(d, cx, cy + 132, "WELCOME, TRAVELER", font=font(F_SERIF_EN, 26), fill=GOLD, spacing=5)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=(210, 42, 42))
        yield im


# =============================================================================
# 6. EVA - NERV CENTRAL DOGMA / MAGI-01 SUPERCOMPUTER BOOT CEREMONY
# =============================================================================
def gen_eva_frames(standby: Image.Image, egg: Image.Image):
    VOID = (10, 11, 14)
    PANEL = (20, 22, 29)
    AMBER = (255, 122, 0)
    AMBER_DIM = (118, 62, 16)
    CRIMSON = (229, 25, 45)
    GREEN = (74, 246, 38)
    WHITE = (244, 239, 230)
    GRID = (58, 42, 28)

    def draw_hazard(d: ImageDraw.ImageDraw, x0: int, y0: int, x1: int, y1: int, pitch: int = 44, col=AMBER):
        d.rectangle([x0, y0, x1, y1], fill=VOID)
        h = y1 - y0
        for sx in range(x0 - h, x1 + pitch, pitch):
            d.polygon([(sx, y1), (sx + pitch // 2, y1), (sx + pitch // 2 + h, y0), (sx + h, y0)], fill=col)

    def draw_eva_chrome(d: ImageDraw.ImageDraw, f_idx: int, status_txt: str, alert_red: bool = False):
        # Background subtle telemetry grid
        for gx in range(60, SW, 60):
            d.line([(gx, 64), (gx, SH - 64)], fill=(24, 18, 14), width=1)
        for gy in range(80, SH - 64, 80):
            d.line([(24, gy), (SW - 24, gy)], fill=(24, 18, 14), width=1)
        # Top & bottom NERV hazard bars
        bar_col = CRIMSON if alert_red else AMBER
        draw_hazard(d, 0, 0, SW, 32, 48, bar_col)
        draw_hazard(d, 0, SH - 32, SW, SH, 48, bar_col)
        # Top status telemetry strip
        d.rectangle([28, 46, SW - 28, 96], fill=PANEL, outline=bar_col, width=2)
        d.rectangle([28, 46, 40, 96], fill=bar_col)
        d.text((54, 56), "NERV // MAGI-01 CENTRAL DOGMA", font=font(F_MONO_BD, 20), fill=WHITE)
        led_col = CRIMSON if (alert_red and (f_idx // 4) % 2 == 0) else GREEN
        d.ellipse([SW - 64, 62, SW - 46, 80], fill=led_col)
        # Bottom status bar
        d.rectangle([28, SH - 94, SW - 28, SH - 46], fill=PANEL, outline=GRID, width=2)
        d.text((46, SH - 80), status_txt, font=font(F_MONO_BD, 18), fill=AMBER)
        d.text((SW - 170, SH - 80), f"FRM {f_idx:03d}/288", font=font(F_MONO, 17), fill=WHITE)

    def draw_octagon(d: ImageDraw.ImageDraw, cx: float, cy: float, r: float, col, width: int = 5):
        pts = []
        for i in range(8):
            a = math.radians(22.5 + i * 45.0)
            pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
        d.polygon(pts, outline=col, width=width)

    for f in range(N_FRAMES):
        im = Image.new("RGB", (SW, SH), VOID)
        d = ImageDraw.Draw(im)
        cx, cy = SW // 2, SH // 2

        if f < 36:
            # Act 1: CRT scanline ignition + high-voltage amber horizontal beam expanding
            p = ease_out(f / 30.0)
            beam_w = int(lerp(24, SW - 48, p))
            beam_h = int(lerp(3, 180, clamp01((f - 10) / 22.0)))
            d.rectangle([cx - beam_w // 2, cy - beam_h // 2, cx + beam_w // 2, cy + beam_h // 2],
                        fill=PANEL, outline=AMBER, width=3)
            d.line([(cx - beam_w // 2, cy), (cx + beam_w // 2, cy)], fill=WHITE if f < 14 else AMBER, width=3)
            if f >= 14:
                a = clamp01((f - 14) / 18.0)
                draw_centered_text(d, cx, cy - 26, "MAGI SYSTEM BOOT", font=font(F_BEBAS, 54), fill=lerp_rgb(VOID, AMBER, a), spacing=5)
                draw_centered_text(d, cx, cy + 36, "INITIALIZING NERV TERMINAL...", font=font(F_MONO, 20), fill=lerp_rgb(VOID, WHITE, a))
            draw_hazard(d, 0, 0, SW, int(32 * p), 48, AMBER)
            draw_hazard(d, 0, SH - int(32 * p), SW, SH, 48, AMBER)

        elif f < 102:
            # Act 2: MELCHIOR-1 / BALTHASAR-2 / CASPER-3 sequential ACCEPT lock
            draw_eva_chrome(d, f, "MAGI CONSENSUS // 3-CORE VOTING")
            local = f - 36
            draw_centered_text(d, cx, 170, "MAGI SUPERCOMPUTER", font=font(F_BEBAS, 56), fill=AMBER, spacing=6)
            draw_centered_text(d, cx, 222, "SUPERCOMPUTER CONSENSUS CHECK", font=font(F_MONO, 20), fill=WHITE, spacing=2)

            # Bus lines linking the 3 cores
            d.line([(cx, 390), (cx, 560)], fill=AMBER_DIM, width=5)
            d.line([(185, 560), (535, 560)], fill=AMBER_DIM, width=5)

            cores = [
                (cx, 360, "BALTHASAR-2", "CORE 02", local >= 18),
                (185, 620, "MELCHIOR-1", "CORE 01", local >= 36),
                (535, 620, "CASPER-3", "CORE 03", local >= 52),
            ]
            for bx, by, name, sub, accepted in cores:
                w2, h2 = 148, 92
                bcol = GREEN if accepted else AMBER
                d.rectangle([bx - w2, by - h2, bx + w2, by + h2], fill=PANEL, outline=bcol, width=4)
                d.rectangle([bx - w2, by - h2, bx + w2, by - h2 + 30], fill=bcol)
                draw_centered_text(d, bx, by - h2 + 15, sub, font=font(F_MONO_BD, 18), fill=VOID)
                draw_centered_text(d, bx, by - 12, name, font=font(F_BEBAS, 34), fill=WHITE, spacing=2)
                st_txt = "ACCEPT" if accepted else "VOTING..."
                st_col = GREEN if accepted else AMBER
                d.rectangle([bx - 82, by + 24, bx + 82, by + 64], fill=VOID, outline=st_col, width=2)
                draw_centered_text(d, bx, by + 44, st_txt, font=font(F_MONO_BD, 22), fill=st_col)

            accepted_cnt = sum(1 for _, _, _, _, ok in cores if ok)
            draw_centered_text(d, cx, 860, f"CONSENSUS: {accepted_cnt} / 3 CORES ONLINE",
                               font=font(F_MONO_BD, 24), fill=GREEN if accepted_cnt == 3 else AMBER)

        elif f < 166:
            # Act 3: Dual-harmonic sync curve 00.0% -> 400.0% + PATTERN BLUE / NORMAL
            local = f - 102
            prog = ease_in_out(local / 58.0)
            sync_val = prog * 400.0
            is_blue = 18 <= local < 42
            draw_eva_chrome(d, f, "SYNC RATIO TELEMETRY // LCL ACTIVE", alert_red=is_blue)

            # Oscilloscope frame
            sx0, sy0, sx1, sy1 = 44, 210, SW - 44, 610
            d.rectangle([sx0, sy0, sx1, sy1], fill=(8, 12, 10), outline=AMBER, width=4)
            for gx in range(sx0 + 56, sx1, 56):
                d.line([(gx, sy0), (gx, sy1)], fill=GRID, width=1)
            for gy in range(sy0 + 50, sy1, 50):
                d.line([(sx0, gy), (sx1, gy)], fill=GRID, width=1)
            mid_y = (sy0 + sy1) // 2
            d.line([(sx0, mid_y), (sx1, mid_y)], fill=AMBER_DIM, width=2)

            # Dual harmonic neon-green & amber curves
            amp = 32.0 + 115.0 * prog
            pts_g = []
            pts_a = []
            for x in range(sx0 + 8, sx1 - 8, 6):
                u = (x - sx0) * 0.032 + f * 0.24
                yg = mid_y - int(amp * math.sin(u) + (amp * 0.25) * math.sin(u * 2.0 - f * 0.18))
                ya = mid_y - int((amp * 0.72) * math.sin(u * 1.4 - f * 0.30))
                yg = max(sy0 + 8, min(sy1 - 8, yg))
                ya = max(sy0 + 8, min(sy1 - 8, ya))
                pts_g.append((x, yg))
                pts_a.append((x, ya))
            d.line(pts_a, fill=AMBER, width=3)
            d.line(pts_g, fill=GREEN, width=5)

            draw_centered_text(d, cx, 710, "SYNCHRONIZATION RATIO", font=font(F_MONO_BD, 24), fill=AMBER, spacing=3)
            draw_centered_text(d, cx, 795, f"{sync_val:05.1f}%", font=font(F_BEBAS, 108), fill=GREEN if sync_val >= 100.0 else WHITE, spacing=4)

            badge_col = (30, 144, 255) if is_blue else GREEN
            badge_txt = "PATTERN BLUE // DETECTED" if is_blue else "PATTERN: NORMAL"
            d.rectangle([110, 880, SW - 110, 944], fill=badge_col)
            draw_centered_text(d, cx, 912, badge_txt, font=font(F_MONO_BD, 24), fill=VOID)

        elif f < 212:
            # Act 4: Expanding octagonal amber/crimson A.T. Field halo + ENTRY PLUG INSERTED
            local = f - 166
            p = ease_out(local / 40.0)
            draw_eva_chrome(d, f, "A.T. FIELD DEPLOYMENT // PLUG DEPTH +42", alert_red=(local < 22))
            acy = cy - 60
            for k in range(5):
                rr = (55 + k * 54) * (0.45 + 0.65 * p)
                col = CRIMSON if (k % 2 == 0) else AMBER
                draw_octagon(d, cx, acy, rr, col, width=6 - min(4, k))
            # Center crosshair reticle
            d.line([(cx - 46, acy), (cx + 46, acy)], fill=WHITE, width=3)
            d.line([(cx, acy - 46), (cx, acy + 46)], fill=WHITE, width=3)
            d.rectangle([90, 820, SW - 90, 896], fill=CRIMSON)
            draw_centered_text(d, cx, 858, "ENTRY PLUG INSERTED", font=font(F_BEBAS, 50), fill=WHITE, spacing=4)
            draw_centered_text(d, cx, 946, "A.T. FIELD NEUTRALIZED  //  LCL PRESSURIZED",
                               font=font(F_MONO_BD, 20), fill=AMBER)

        else:
            # Act 5: NERV TERMINAL READY (and Act 6 egg flash + dissolve)
            local = ease_out((f - 212) / 28.0)
            draw_eva_chrome(d, f, "NERV TERMINAL READY // ALL SYSTEMS NOMINAL")
            draw_octagon(d, cx, cy - 110, 128 * (0.85 + 0.15 * local), AMBER, width=5)
            draw_octagon(d, cx, cy - 110, 96 * (0.85 + 0.15 * local), CRIMSON, width=3)
            draw_centered_text(d, cx, cy - 110, "NERV", font=font(F_BEBAS, 76), fill=CRIMSON, spacing=8)
            draw_centered_text(d, cx, cy + 72, "NERV TERMINAL READY", font=font(F_BEBAS, 56), fill=WHITE, spacing=5)
            draw_centered_text(d, cx, cy + 132, "新世纪福音战士 · 适格者端末已就绪",
                               font=font(F_SANS_CN_BD, 28), fill=AMBER)
            draw_centered_text(d, cx, cy + 186, "GOD'S IN HIS HEAVEN. ALL'S RIGHT WITH THE WORLD.",
                               font=font(F_MONO, 16), fill=(180, 152, 120))

        # Subtle CRT horizontal scanline overlay across the ceremony
        for sy in range(0, SH, 10):
            d.line([(0, sy), (SW, sy)], fill=(0, 0, 0), width=1)

        im = apply_ending_egg_and_dissolve(im, f, egg, standby, egg_start=248, egg_len=6, tint=(229, 25, 45))
        yield im


def encode_ceremony(theme_id: str, frame_gen, sheet_out: Path | None = None):
    ff = shutil.which("ffmpeg") or shutil.which("ffmpeg.exe")
    assert ff, "ffmpeg not found"
    theme_dir = OUT_DIR / theme_id
    theme_dir.mkdir(parents=True, exist_ok=True)
    out_mp4 = theme_dir / "intro.mp4"
    cmd = [
        ff, "-y", "-loglevel", "error",
        "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
        "-c:v", "libx264",
        "-profile:v", "baseline", "-level:v", "3.1",
        "-pix_fmt", "yuv420p",
        "-crf", "22",
        "-preset", "medium",
        "-g", "60", "-bf", "0",
        "-movflags", "+faststart",
        str(out_mp4),
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    assert proc.stdin is not None

    # Save 6 keyframes for visual inspection contact sheet (covers all 6 acts + egg flash)
    key_indices = [18, 76, 134, 188, 230, 250]
    sheet_imgs = {}

    for idx, img_2x in enumerate(frame_gen):
        small = img_2x.resize((W, H), Image.Resampling.LANCZOS)
        if idx in key_indices:
            sheet_imgs[idx] = small.copy()
        proc.stdin.write(small.tobytes())

    proc.stdin.close()
    rc = proc.wait()
    if rc != 0:
        raise RuntimeError(f"ffmpeg failed for {theme_id} (rc={rc})")

    if sheet_out is not None and len(sheet_imgs) == len(key_indices):
        pad = 12
        cols, rows = 3, 2
        sheet = Image.new("RGB", (cols * W + (cols + 1) * pad, rows * H + (rows + 1) * pad), (10, 11, 14))
        for i, kidx in enumerate(key_indices):
            r, c = divmod(i, cols)
            sheet.paste(sheet_imgs[kidx], (pad + c * (W + pad), pad + r * (H + pad)))
        sheet_out.parent.mkdir(parents=True, exist_ok=True)
        sheet.save(sheet_out, "PNG", optimize=True)
        print(f"[OK] {theme_id:10s} contact sheet -> {sheet_out}")

    if theme_id == "prts":
        FALLBACK_PRTS_DIR.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(out_mp4, FALLBACK_PRTS_DIR / "intro.mp4")
    sz = out_mp4.stat().st_size
    print(f"[OK] {theme_id:10s} -> {out_mp4.name} ({sz:,} B, {sz/1024:.1f} KiB)")


def main():
    ap = argparse.ArgumentParser(description="Generate ArkEPass startup ceremony videos")
    ap.add_argument("--only", default="", help="Only generate one theme id (e.g. eva)")
    ap.add_argument("--sheet-out", default="", help="Optional path to save 6-frame contact sheet PNG")
    args = ap.parse_args()
    only = args.only.strip().lower()
    sheet_out = Path(args.sheet_out) if args.sheet_out else None

    src = REPO / "assets" / "fallback_src"
    prts_egg = REPO / "third_party" / "drm_app_neo" / "assets" / "fallback" / "pr_glitch.jpg"

    jobs = [
        ("rhine",    gen_rhine_frames,    lambda: load_img_scaled(src / "rhine.jpg"),    lambda: load_img_scaled(src / "rhine_egg.jpg")),
        ("prts",     gen_prts_frames,     load_standby_prts,                             lambda: load_img_scaled(prts_egg)),
        ("endfield", gen_endfield_frames, lambda: load_img_scaled(src / "endfield.jpg"), lambda: load_img_scaled(src / "endfield_egg.jpg")),
        ("starrail", gen_starrail_frames, lambda: load_img_scaled(src / "starrail.jpg"), lambda: load_img_scaled(src / "starrail_egg.jpg")),
        ("zzz",      gen_zzz_frames,      lambda: load_img_scaled(src / "zzz.jpg"),      lambda: load_img_scaled(src / "zzz_egg.jpg")),
        ("genshin",  gen_genshin_frames,  lambda: load_img_scaled(src / "genshin.jpg"),  lambda: load_img_scaled(src / "genshin_egg.jpg")),
        ("eva",      gen_eva_frames,      lambda: load_img_scaled(src / "eva.jpg"),      lambda: load_img_scaled(src / "eva_egg.jpg")),
    ]
    for tid, fn, standby_fn, egg_fn in jobs:
        if only and tid != only:
            continue
        encode_ceremony(tid, fn(standby_fn(), egg_fn()), sheet_out=sheet_out if (only and tid == only) else None)

    print("[DONE] Synced startup ceremonies to", OUT_DIR)


if __name__ == "__main__":
    main()
