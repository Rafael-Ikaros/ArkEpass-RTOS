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

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_fallback_assets import (  # noqa: E402
    EVA_V4_AMBER,
    EVA_V4_BG,
    EVA_V4_COOL_WHT,
    EVA_V4_CYAN,
    EVA_V4_LIME,
    EVA_V4_ORANGE,
    _reg_hex_pts,
    apply_crt_phosphor_bloom,
    draw_eva_green_hex_wave_wipe,
    draw_eva_mincho,
    draw_eva_side_bars,
    draw_eva_v4_dashboard_2x,
    draw_eva_v4_edge_trim,
    draw_eva_v4_floating_hexes,
    eva_v4_spiral_hex_cells,
)

REPO = Path(__file__).resolve().parent.parent
OUT_DIR = REPO / "assets" / "theme_packs"
FALLBACK_PRTS_DIR = REPO / "assets" / "fallback" / "prts"
OUT_DIR.mkdir(parents=True, exist_ok=True)

W, H = 360, 640
SW, SH = 720, 1280  # 2x supersampled canvas for crisp AA lines & circles
FPS = 30
N_FRAMES = 288      # 9.60 seconds


def _pick_font(*candidates: str) -> str:
    for c in candidates:
        if Path(c).is_file():
            return c
    return candidates[0]


# Fonts (cross-platform Windows + WSL)
F_BEBAS = str(REPO / "assets" / "fonts" / "BebasNeue.otf")
F_SANS_CN = _pick_font(r"C:\Windows\Fonts\msyh.ttc", "/mnt/c/Windows/Fonts/msyh.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc")
F_SANS_CN_BD = _pick_font(r"C:\Windows\Fonts\msyhbd.ttc", "/mnt/c/Windows/Fonts/msyhbd.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc")
F_SERIF_EN = _pick_font(r"C:\Windows\Fonts\georgia.ttf", "/mnt/c/Windows/Fonts/georgia.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSerif.ttf")
F_SERIF_EN_BD = _pick_font(r"C:\Windows\Fonts\georgiab.ttf", "/mnt/c/Windows/Fonts/georgiab.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSerif-Bold.ttf")
F_MONO = _pick_font("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/mnt/c/Windows/Fonts/consola.ttf", r"C:\Windows\Fonts\consola.ttf")
F_MONO_BD = _pick_font("/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf", "/mnt/c/Windows/Fonts/consolab.ttf", r"C:\Windows\Fonts\consolab.ttf")
F_BAHN = _pick_font(r"C:\Windows\Fonts\bahnschrift.ttf", "/mnt/c/Windows/Fonts/bahnschrift.ttf", F_MONO_BD)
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
# 6. EVA v4 - NINEBOT PRECISION INSTRUMENT × MAGI TERMINAL 6-ACT CEREMONY
# =============================================================================
def gen_eva_frames(standby: Image.Image, egg: Image.Image):
    AMBER = EVA_V4_AMBER
    ORANGE = EVA_V4_ORANGE
    LIME = EVA_V4_LIME
    WHITE = EVA_V4_COOL_WHT
    BG = EVA_V4_BG

    hex_cells_37 = eva_v4_spiral_hex_cells(SW * 0.5, SH * 0.50, hex_r=44.0, gap=6.0, rings=3)
    selftest_labels = (
        "電源回路", "光学同期", "神経接続", "冷却循環", "暗号鍵",
        "通信網", "記憶領域", "描画核", "監視系",
    )
    magi_green_hexes = (
        (SW // 2,       790, "B-02", "正常 · 承認", 16),
        (SW // 2 - 144, 988, "M-01", "正常 · 承認", 28),
        (SW // 2 + 144, 988, "C-03", "正常 · 承認", 40),
    )

    f_micro = font(F_MONO_BD, 16)
    f_code = font(F_MONO_BD, 22)
    f_hex_id = font(F_BEBAS, 42)

    for f in range(N_FRAMES):
        if f < 48:
            # Act 1 (f=0..47, 0.0-1.6s): 37-cell solid amber-orange honeycomb assembling in spiral wave
            im = Image.new("RGBA", (SW, SH), BG)
            d = ImageDraw.Draw(im, "RGBA")
            p = f / 47.0
            draw_eva_v4_edge_trim(im, d, accent_col=AMBER)
            draw_eva_side_bars(im, AMBER, AMBER, intensity=ease_out(min(1.0, p * 1.45)))

            # Top-left 4 faint micro telemetry lines
            for idx, txt in enumerate(("MAGI_OS // INIT", "SYS_CHK // 0x01", "NERV_IO // READY", "PWR_INT // 100%")):
                if f >= idx * 4:
                    a_txt = int(min(155, 65 + 90 * clamp01((f - idx * 4) / 14.0)))
                    d.text((52, 92 + idx * 24), txt, font=f_micro, fill=(138, 152, 174, a_txt))

            # 37 honeycomb cells lighting up one-by-one in spiral order with soft glow
            lit_exact = ease_in_out(p) * len(hex_cells_37)
            lit_cnt = min(len(hex_cells_37), int(lit_exact) + 1)
            for idx, (hx, hy) in enumerate(hex_cells_37[:lit_cnt]):
                cell_p = clamp01(lit_exact - idx)
                sc = 0.72 + 0.28 * ease_out(cell_p)
                pts = _reg_hex_pts(hx, hy, 41.0 * sc, pointy=True)
                # Subtle bright pop when each cell ignites
                pop = max(0.0, 1.0 - cell_p * 2.2)
                c_fill = (
                    255,
                    min(255, int(152 + 82 * pop)),
                    min(255, int(24 + 140 * pop)),
                    int(255 * max(0.35, cell_p)),
                )
                d.polygon(pts, fill=c_fill, outline=(255, 210, 120, int(210 * cell_p)), width=2)
            out_rgb = apply_crt_phosphor_bloom(im, bloom_weight=0.36, chroma_px=0, scan_alpha=8)

        elif f < 100:
            # Act 2 (f=48..99, 1.6-3.3s): 9 thin horizontal amber self-test bars + 3 lime-green MAGI hexagons
            local = f - 48
            im = Image.new("RGBA", (SW, SH), BG)
            d = ImageDraw.Draw(im, "RGBA")
            draw_eva_v4_edge_trim(im, d, accent_col=AMBER)
            draw_eva_v4_floating_hexes(im, d, phase=local / 52.0, opacity=0.50)
            draw_eva_side_bars(im, AMBER, AMBER, intensity=1.0)

            # Upper half: 9 ultra-thin horizontal amber self-test bars
            y0 = 136
            bar_x0, bar_x1 = 204, 646
            bar_span = bar_x1 - bar_x0
            for idx, lbl in enumerate(selftest_labels):
                ry = y0 + idx * 46
                prog = ease_out(clamp01((local - idx * 2.5) / 20.0))
                draw_eva_mincho(im, 186, ry + 4, lbl, 22, (206, 178, 144, 255) if prog > 0.05 else (76, 82, 94, 255), scale_x=0.76, stroke_width=0, align="right")
                d.rectangle([bar_x0, ry, bar_x1, ry + 6], fill=(24, 28, 36, 255))
                if prog > 0.0:
                    fill_x = bar_x0 + int(bar_span * prog)
                    b_col = LIME if prog >= 0.999 else ORANGE
                    d.rectangle([bar_x0, ry, fill_x, ry + 6], fill=b_col)
                st_str = "OK" if prog >= 0.999 else f"{int(prog * 99):02d}%"
                d.text((bar_x1 + 12, ry - 6), st_str, font=f_micro, fill=LIME if prog >= 0.999 else AMBER)

            # Thin horizontal divider separating self-test & MAGI triad
            d.line([(60, 610), (SW - 60, 610)], fill=(42, 50, 64, 255), width=1)
            d.text((64, 624), "MAGI-01 CONSENSUS VERIFICATION", font=f_micro, fill=(116, 132, 152, 255))

            # Lower half: 3 lime-green (#8EE845) solid regular hexagons lighting up in triangular topology
            d.line([(SW // 2, 858), (SW // 2, 932)], fill=(64, 86, 52, 255), width=2)
            d.line([(SW // 2 - 144, 932), (SW // 2 + 144, 932)], fill=(64, 86, 52, 255), width=2)
            for hx, hy, cid, verdict, on_f in magi_green_hexes:
                pts = _reg_hex_pts(hx, hy, 88.0, pointy=True)
                if local >= on_f:
                    appear = ease_out(clamp01((local - on_f) / 8.0))
                    c_fill = (
                        int(18 + (LIME[0] - 18) * appear),
                        int(30 + (LIME[1] - 30) * appear),
                        int(14 + (LIME[2] - 14) * appear),
                        255,
                    )
                    d.polygon(pts, fill=c_fill, outline=(218, 255, 172, 255), width=3)
                    bb = d.textbbox((0, 0), cid, font=f_hex_id)
                    d.text((hx - (bb[2] - bb[0]) / 2 - bb[0], hy - 44), cid, font=f_hex_id, fill=BG)
                    d.line([(hx - 54, hy + 4), (hx + 54, hy + 4)], fill=BG, width=2)
                    draw_eva_mincho(im, hx, hy + 30, verdict, 26, BG, scale_x=0.76, stroke_width=1, align="center")
                else:
                    d.polygon(pts, fill=(10, 12, 15, 255), outline=(92, 62, 24, 255), width=2)
                    bb = d.textbbox((0, 0), cid, font=f_hex_id)
                    d.text((hx - (bb[2] - bb[0]) / 2 - bb[0], hy - 22), cid, font=f_hex_id, fill=(122, 92, 52, 255))
            out_rgb = apply_crt_phosphor_bloom(im, bloom_weight=0.34, chroma_px=0, scan_alpha=8)

        elif f < 136:
            # Act 3 (f=100..135, 3.3-4.5s): Minimalist pure black + giant pure-white Mincho '起動'
            local = f - 100
            fade = ease_out(clamp01(local / 10.0)) * (1.0 if local < 28 else clamp01((35 - local) / 7.0))
            im = Image.new("RGBA", (SW, SH), BG)
            d = ImageDraw.Draw(im, "RGBA")
            draw_eva_v4_edge_trim(im, d, accent_col=AMBER)
            draw_eva_side_bars(im, AMBER, AMBER, intensity=0.85 + 0.15 * fade)

            c_w = (
                int(5 + (WHITE[0] - 5) * fade),
                int(6 + (WHITE[1] - 6) * fade),
                int(8 + (WHITE[2] - 8) * fade),
                255,
            )
            draw_eva_mincho(im, SW // 2, 578, "起動", 156, c_w, scale_x=0.72, stroke_width=2, align="center", glow=(238, 245, 252, int(130 * fade)))

            if fade > 0.15:
                draw_eva_mincho(im, 336, 728, "特務機関 NERV", 28, (206, 216, 230, int(255 * fade)), scale_x=0.76, stroke_width=0, align="right")
                bx0, by0, bx1, by1 = 356, 710, 506, 746
                d.rectangle([bx0, by0, bx1, by1], fill=(ORANGE[0], ORANGE[1], ORANGE[2], int(255 * fade)))
                mb = d.textbbox((0, 0), "MAGI-01", font=f_code)
                d.text(((bx0 + bx1) / 2 - (mb[2] - mb[0]) / 2 - mb[0], (by0 + by1) / 2 - (mb[3] - mb[1]) / 2 - mb[1]),
                       "MAGI-01", font=f_code, fill=BG)
            out_rgb = apply_crt_phosphor_bloom(im, bloom_weight=0.30, chroma_px=0, scan_alpha=8)

        elif f < 196:
            # Act 4 (f=136..195, 4.5-6.5s): Precision dashboard fades in + full-width diagonal hazard '待機中' banner
            local = f - 136
            dash_p = ease_out(clamp01(local / 16.0))
            ban_p = ease_out(clamp01((local - 8) / 14.0))
            im = draw_eva_v4_dashboard_2x(
                mode="standby_locked",
                mm_ss="04:59",
                cs_str="99",
                wave_phase=local * 0.12,
                hex_phase=local / 60.0,
                side_intensity=0.92 + 0.08 * math.sin(local * 0.22),
                digits_alpha=0.26 * dash_p,
                banner_alpha=ban_p,
            )
            out_rgb = apply_crt_phosphor_bloom(im, bloom_weight=0.30, chroma_px=0, scan_alpha=8)

        elif f < 252:
            # Act 5 (f=196..251, 6.5-8.4s): Bright green honeycomb wave wipe -> Electric ice-cyan side bars + cool-white 04:59:99
            local = f - 196
            cs = max(72, 99 - max(0, local - 18))
            sync_v = 98.4 + 0.25 * math.sin(local * 0.22)
            after_im = draw_eva_v4_dashboard_2x(
                mode="active",
                mm_ss="04:59",
                cs_str=f"{cs:02d}",
                sync_val=sync_v,
                wave_phase=local * 0.18,
                hex_phase=local / 56.0,
                side_intensity=1.0,
            )
            if local <= 24:
                before_im = draw_eva_v4_dashboard_2x(
                    mode="standby_locked",
                    mm_ss="04:59",
                    cs_str="99",
                    wave_phase=local * 0.12,
                    hex_phase=local / 56.0,
                    side_intensity=1.0,
                    digits_alpha=0.26,
                    banner_alpha=1.0,
                )
                im = draw_eva_green_hex_wave_wipe(before_im, after_im, local / 24.0, band_w=172.0)
                out_rgb = apply_crt_phosphor_bloom(im, bloom_weight=0.34, chroma_px=0, scan_alpha=8)
            else:
                out_rgb = apply_crt_phosphor_bloom(after_im, bloom_weight=0.28, chroma_px=0, scan_alpha=8)

        else:
            # Act 6 (f=252..287, 8.4-9.6s): 200ms crimson honeycomb 緊急事態 egg flash -> smooth dissolve to v4 standby
            active_tail = draw_eva_v4_dashboard_2x(
                mode="active", mm_ss="04:59", cs_str="99", sync_val=98.4,
                wave_phase=(f - 196) * 0.18, hex_phase=(f - 196) / 56.0, side_intensity=1.0,
            )
            out_rgb = apply_crt_phosphor_bloom(active_tail, bloom_weight=0.28, chroma_px=0, scan_alpha=8)
            out_rgb = apply_ending_egg_and_dissolve(out_rgb, f, egg, standby, egg_start=252, egg_len=6, tint=(232, 25, 40))

        yield out_rgb


def encode_ceremony(theme_id: str, frame_gen, sheet_out: Path | None = None):
    ff = shutil.which("ffmpeg") or shutil.which("ffmpeg.exe")
    assert ff, "ffmpeg not found"
    theme_dir = OUT_DIR / theme_id
    theme_dir.mkdir(parents=True, exist_ok=True)
    out_mp4 = theme_dir / "intro.mp4"
    rel_out = os.path.relpath(out_mp4, REPO).replace("\\", "/")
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
        rel_out,
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, cwd=str(REPO))
    assert proc.stdin is not None

    # Save 6 keyframes for visual inspection contact sheet (EVA v4 showcases all 6 precision acts)
    key_indices = [28, 82, 118, 166, 208, 236] if theme_id == "eva" else [18, 76, 134, 188, 230, 250]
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
