#!/usr/bin/env python3
"""Generate 6 canon external theme packs under assets/theme_packs/<id>/ AND
the lightweight built-in default PRTS fallback pack under assets/fallback/prts/.

Each external theme pack under assets/theme_packs/{rhine,prts,endfield,starrail,zzz,genshin}/ contains:
  - intro.jpg        (360x640, JPEG Q90)
  - easter_egg.jpg   (360x640, JPEG Q88 character flash easter egg; PRTS also keeps pr_glitch.jpg)
  - intro.mp4        (one-time theme launch animation, H.264 Constrained Baseline L3.1 yuv420p 30fps)
  - loop.mp4         (seamless standby loop, H.264 Constrained Baseline L3.1 yuv420p 30fps)
  - epconfig.json    (v1 config with intro.enabled=false and transition_in -> easter_egg.jpg)
  - theme.json       (full visual spec: id, name, code_tag, colors, splash, nested qs)

Only assets/fallback/prts/{epconfig.json, intro.jpg, pr_glitch.jpg, intro.mp4, loop.mp4} is kept
for built-in firmware ROMFS to save > 1.0 MiB of SPI-NAND slot space.
"""
import argparse
import json
import math
import os
import shutil
import subprocess
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

REPO = Path(__file__).resolve().parent.parent
SRC_ROOT = REPO / "assets" / "fallback_src"
PACKS_ROOT = REPO / "assets" / "theme_packs"
FALLBACK_ROOT = REPO / "assets" / "fallback"

FONT_DISPLAY = str(REPO / "assets" / "fonts" / "BebasNeue.otf")

ORIG_DIR = REPO / "third_party" / "drm_app_neo" / "assets" / "fallback"
ORIG_INTRO_PNG = ORIG_DIR / "intro.png"
ORIG_INTRO_MP4 = ORIG_DIR / "intro.mp4"
ORIG_LOOP_MP4 = ORIG_DIR / "loop_1.mp4"
ORIG_PR_GLITCH = ORIG_DIR / "pr_glitch.jpg"

W, H = 360, 640


def find_ffmpeg() -> str:
    ff = shutil.which("ffmpeg") or shutil.which("ffmpeg.exe")
    if not ff:
        raise FileNotFoundError("ffmpeg / ffmpeg.exe not found in PATH")
    return ff


def ease_out_cubic(x: float) -> float:
    x = max(0.0, min(1.0, x))
    return 1.0 - (1.0 - x) ** 3


def ease_in_out(x: float) -> float:
    x = max(0.0, min(1.0, x))
    return 0.5 - 0.5 * math.cos(math.pi * x)


def encode_raw_frames(out_mp4: Path, frame_iter, crf: int = 24, gop: int = 90) -> None:
    ff = find_ffmpeg()
    rel_out = os.path.relpath(out_mp4, REPO).replace("\\", "/")
    cmd = [
        ff, "-y", "-loglevel", "error",
        "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", "30", "-i", "-",
        "-c:v", "libx264",
        "-profile:v", "baseline", "-level:v", "3.1",
        "-pix_fmt", "yuv420p",
        "-crf", str(crf),
        "-preset", "slow",
        "-g", str(gop), "-bf", "0",
        "-movflags", "+faststart",
        rel_out,
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, cwd=str(REPO))
    assert proc.stdin is not None
    for raw in frame_iter:
        proc.stdin.write(raw)
    proc.stdin.close()
    rc = proc.wait()
    if rc != 0:
        raise RuntimeError(f"ffmpeg failed for {out_mp4} (rc={rc})")


def write_epconfig(
    out_dir: Path,
    uuid: str,
    name: str,
    desc: str,
    bg_hex: str = "#000000",
    trans_img: str = "easter_egg.jpg",
    trans_dur: int = 200000,
) -> Path:
    cfg = {
        "version": 1,
        "uuid": uuid,
        "name": name,
        "description": desc,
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
                "duration": trans_dur,
                "background_color": bg_hex,
                "image": trans_img,
            },
        },
    }
    p = out_dir / "epconfig.json"
    p.write_text(json.dumps(cfg, ensure_ascii=False, indent=4) + "\n", encoding="utf-8", newline="\n")
    return p


THEME_VISUAL_SPECS = {
    "rhine": {
        "code_tag": "RHINE LAB // 01", "is_dark": False, "glass_opa": 245, "border_opa": 255, "tile_style": "light",
        "primary": "#E8722A", "primary_focus": "#F38943", "warning": "#D18D31", "danger": "#BE5044",
        "danger_focus": "#D45F53", "success": "#367756", "accent": "#E8722A", "accent_secondary": "#3A6A8C",
        "neutral": "#D4C9B8", "muted": "#5B554B", "surface": "#FBF8F2", "info": "#3A6A8C",
        "on_accent": "#FBF8F2", "bg": "#F3EDE2", "text": "#14130F",
        "splash_bg": "#F3EDE2", "splash_accent": "#E8722A", "splash_text": "#14130F",
        "qs": {
            "brand_tag": "RHINE LAB // QUICK START",
            "intro_lead": "ArkEPass RTOS 已接入莱茵生命终端，以下为设备硬件与存储概况：",
            "canvas": "#F3EDE2", "card": "#FBF8F2", "card_sub": "#EFE7D8", "border": "#D4C9B8", "track": "#DED5C5",
            "accent": "#E8722A", "on_accent": "#FFFFFF", "accent_soft": "#F8E3D4",
            "sec": "#3A6A8C", "on_sec": "#FFFFFF", "sec_soft": "#DCE7EE",
            "ok": "#367756", "ok_soft": "#DCEBE2", "ink": "#14130F", "muted": "#5B554B",
            "radius": 0, "stripe_h": 3, "bar_w": 4, "dual_stripe_mode": 0,
        },
    },
    "prts": {
        "code_tag": "PRTS // TERMINAL", "is_dark": True, "glass_opa": 230, "border_opa": 235, "tile_style": "dark",
        "primary": "#23ADE5", "primary_focus": "#4BC4F5", "warning": "#FFA11F", "danger": "#C93B3B",
        "danger_focus": "#E05252", "success": "#31A37B", "accent": "#23ADE5", "accent_secondary": "#FFA11F",
        "neutral": "#253245", "muted": "#7A8CA5", "surface": "#11161F", "info": "#3F9DFF",
        "on_accent": "#0A0D13", "bg": "#0A0D13", "text": "#E8EEF6",
        "splash_bg": "#0A0D13", "splash_accent": "#23ADE5", "splash_text": "#E8EEF6",
        "qs": {
            "brand_tag": "PRTS // TERMINAL SETUP",
            "intro_lead": "PRTS 神经网络终端已就绪，博士，请确认当前硬件与存储概况：",
            "canvas": "#0A0D13", "card": "#111822", "card_sub": "#16202E", "border": "#26384E", "track": "#1D2B3D",
            "accent": "#23ADE5", "on_accent": "#0A0D13", "accent_soft": "#112B3B",
            "sec": "#F0B429", "on_sec": "#0A0D13", "sec_soft": "#2B2414",
            "ok": "#2ECC71", "ok_soft": "#122E22", "ink": "#E8EEF6", "muted": "#8EA5BC",
            "radius": 0, "stripe_h": 3, "bar_w": 3, "dual_stripe_mode": 0,
        },
    },
    "endfield": {
        "code_tag": "ENDFIELD // IND", "is_dark": False, "glass_opa": 244, "border_opa": 255, "tile_style": "light",
        "primary": "#E0B800", "primary_focus": "#FFE600", "warning": "#D98A00", "danger": "#C93838",
        "danger_focus": "#E04E4E", "success": "#2E8B57", "accent": "#E0B800", "accent_secondary": "#606670",
        "neutral": "#C8CDD5", "muted": "#606670", "surface": "#F7F8FA", "info": "#606670",
        "on_accent": "#141518", "bg": "#ECEEF1", "text": "#141518",
        "splash_bg": "#ECEEF1", "splash_accent": "#E0B800", "splash_text": "#141518",
        "qs": {
            "brand_tag": "ENDFIELD // PROTOCOL INIT",
            "intro_lead": "塔卫二 AIC 协议终端初始化完成，管理员，以下为设备概况：",
            "canvas": "#ECEEF1", "card": "#FFFFFF", "card_sub": "#F3F5F8", "border": "#C5CCD6", "track": "#D5DBE3",
            "accent": "#E0B800", "on_accent": "#141518", "accent_soft": "#FAF1C8",
            "sec": "#1E222A", "on_sec": "#FFFFFF", "sec_soft": "#E2E6EC",
            "ok": "#2B8A57", "ok_soft": "#DDF2E6", "ink": "#141518", "muted": "#58606B",
            "radius": 0, "stripe_h": 4, "bar_w": 4, "dual_stripe_mode": 1,
        },
    },
    "starrail": {
        "code_tag": "ASTRAL EXPRESS // 03", "is_dark": True, "glass_opa": 232, "border_opa": 240, "tile_style": "dark",
        "primary": "#E6C775", "primary_focus": "#F5DC96", "warning": "#E8A848", "danger": "#D64B5A",
        "danger_focus": "#EB6574", "success": "#4EC496", "accent": "#E6C775", "accent_secondary": "#8EC5FC",
        "neutral": "#2A3658", "muted": "#91A0BE", "surface": "#151D38", "info": "#8EC5FC",
        "on_accent": "#0D1326", "bg": "#0D1326", "text": "#F6EED8",
        "splash_bg": "#0D1326", "splash_accent": "#E6C775", "splash_text": "#F6EED8",
        "qs": {
            "brand_tag": "ASTRAL EXPRESS // GUIDE",
            "intro_lead": "星穹列车跃迁终端已联机，开拓者，请查收当前设备概况：",
            "canvas": "#0D1326", "card": "#151E38", "card_sub": "#1B2747", "border": "#3B4D75", "track": "#253459",
            "accent": "#E6C775", "on_accent": "#0D1326", "accent_soft": "#2B2622",
            "sec": "#7EB8FF", "on_sec": "#0D1326", "sec_soft": "#19294A",
            "ok": "#4AD295", "ok_soft": "#14332C", "ink": "#F6EED8", "muted": "#A6B4CE",
            "radius": 6, "stripe_h": 2, "bar_w": 3, "dual_stripe_mode": 0,
        },
    },
    "zzz": {
        "code_tag": "NEW ERIDU // PROXY", "is_dark": True, "glass_opa": 236, "border_opa": 245, "tile_style": "dark",
        "primary": "#C8F900", "primary_focus": "#DBFF4D", "warning": "#FF5A1F", "danger": "#F03E3E",
        "danger_focus": "#FF5C5C", "success": "#5CE65C", "accent": "#C8F900", "accent_secondary": "#FF5A1F",
        "neutral": "#353942", "muted": "#8F96A3", "surface": "#1D1F24", "info": "#FF5A1F",
        "on_accent": "#141518", "bg": "#141518", "text": "#F6F8F4",
        "splash_bg": "#141518", "splash_accent": "#C8F900", "splash_text": "#F6F8F4",
        "qs": {
            "brand_tag": "H.D.D. // PROXY SETUP",
            "intro_lead": "绳网 H.D.D. 系统接入成功，绳匠，当前终端硬件与存储状态：",
            "canvas": "#141518", "card": "#1D1F24", "card_sub": "#262930", "border": "#3D424D", "track": "#2D313A",
            "accent": "#C8F900", "on_accent": "#141518", "accent_soft": "#283012",
            "sec": "#FF5E1A", "on_sec": "#141518", "sec_soft": "#331D14",
            "ok": "#58E874", "ok_soft": "#18301E", "ink": "#F6F8F4", "muted": "#9DA3AC",
            "radius": 4, "stripe_h": 4, "bar_w": 4, "dual_stripe_mode": 2,
        },
    },
    "genshin": {
        "code_tag": "TEYVAT // ARCHIVE", "is_dark": False, "glass_opa": 246, "border_opa": 255, "tile_style": "light",
        "primary": "#B89862", "primary_focus": "#CEAF78", "warning": "#C48A3B", "danger": "#B84A4A",
        "danger_focus": "#D06060", "success": "#4E8A6D", "accent": "#B89862", "accent_secondary": "#7A89A6",
        "neutral": "#D8D1C4", "muted": "#7A89A6", "surface": "#FCFBF7", "info": "#7A89A6",
        "on_accent": "#FCFBF7", "bg": "#F5F3EE", "text": "#38342E",
        "splash_bg": "#F5F3EE", "splash_accent": "#B89862", "splash_text": "#38342E",
        "qs": {
            "brand_tag": "TEYVAT // TRAVELER GUIDE",
            "intro_lead": "提瓦特星海链路已建立，旅行者，请查阅当前设备与存储概况：",
            "canvas": "#F5F3EE", "card": "#FFFEFA", "card_sub": "#EFECE3", "border": "#D5CBB6", "track": "#E2DACB",
            "accent": "#B89862", "on_accent": "#FFFFFF", "accent_soft": "#EFE6D3",
            "sec": "#4C8875", "on_sec": "#FFFFFF", "sec_soft": "#DFEEE8",
            "ok": "#3D8065", "ok_soft": "#DFEEE7", "ink": "#38342E", "muted": "#787062",
            "radius": 8, "stripe_h": 2, "bar_w": 3, "dual_stripe_mode": 0,
        },
    },
    "eva": {
        "code_tag": "NERV // MAGI-01", "is_dark": True, "glass_opa": 236, "border_opa": 255, "tile_style": "dark",
        "primary": "#FF9818", "primary_focus": "#FFB44C", "warning": "#FF9E1B", "danger": "#E81928",
        "danger_focus": "#FF3B4E", "success": "#8EE845", "accent": "#FF9818", "accent_secondary": "#3BE8FF",
        "neutral": "#1B202A", "muted": "#8F9BB0", "surface": "#0D1016", "info": "#3BE8FF",
        "on_accent": "#050608", "bg": "#050608", "text": "#EEF5FC",
        "splash_bg": "#050608", "splash_accent": "#FF9818", "splash_text": "#EEF5FC",
        "qs": {
            "brand_tag": "NERV // MAGI TERMINAL",
            "intro_lead": "MAGI 超级计算机三核联机完毕，适格者，请确认当前终端与存储概况：",
            "canvas": "#050608", "card": "#0D1016", "card_sub": "#141922", "border": "#333D4E", "track": "#1B202A",
            "accent": "#FF9818", "on_accent": "#050608", "accent_soft": "#2B1B08",
            "sec": "#3BE8FF", "on_sec": "#050608", "sec_soft": "#0B242B",
            "ok": "#8EE845", "ok_soft": "#16290E", "ink": "#EEF5FC", "muted": "#8F9BB0",
            "radius": 0, "stripe_h": 4, "bar_w": 4, "dual_stripe_mode": 2,
        },
    },
}


def write_theme_meta(
    out_dir: Path,
    theme_id: str,
    name: str,
    theme_index: int,
    egg_name: str,
    launch_duration_ms: int = 9600,
) -> Path:
    del theme_index  # Themes are identified by string id, not hardcoded index
    vis = THEME_VISUAL_SPECS.get(theme_id, {})
    meta = {
        "id": theme_id,
        "name": name,
        "code_tag": vis.get("code_tag", theme_id.upper()),
        "easter_egg_name": egg_name,
        "launch_duration_ms": launch_duration_ms,
    }
    for k, v in vis.items():
        if k != "code_tag":
            meta[k] = v
    p = out_dir / "theme.json"
    p.write_text(json.dumps(meta, ensure_ascii=False, indent=4) + "\n", encoding="utf-8", newline="\n")
    return p


# ============================================================================
# 1. PRTS (100% original dark-teal topographic assets + logo patch + Priestess egg)
# ============================================================================

def _resolve_prts_sans_font(size: int) -> ImageFont.FreeTypeFont:
    for cand in (
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/mnt/c/Windows/Fonts/segoeuib.ttf",
        r"C:\Windows\Fonts\segoeuib.ttf",
        "/mnt/c/Windows/Fonts/arialbd.ttf",
        r"C:\Windows\Fonts\arialbd.ttf",
        FONT_DISPLAY,
    ):
        if Path(cand).is_file():
            return ImageFont.truetype(cand, size)
    return ImageFont.truetype(FONT_DISPLAY, size)


def build_prts_logo_overlay_360() -> Image.Image:
    """Scheme 1: Terra tactical chamfered dual-layer industrial nameplate (2x 720x1280 -> 360x640).

    Fits strictly inside the top-left dark trapezoid header x=26..356, y=26..118 @ 2x.
    """
    orig = Image.open(ORIG_INTRO_PNG).convert("RGB")
    w2, h2 = 720, 1280
    orig_2x = orig.resize((w2, h2), Image.Resampling.LANCZOS)
    patch_src = orig_2x.crop((320, 14, 420, 62))

    ov_2x = Image.new("RGBA", (w2, h2), (0, 0, 0, 0))
    tile_w, tile_h = 284, 118
    patch_canvas = Image.new("RGBA", (tile_w, tile_h), (0, 0, 0, 255))
    patch_src_rgba = patch_src.convert("RGBA")
    for py in range(0, tile_h, 48):
        for px in range(0, tile_w, 100):
            patch_canvas.paste(patch_src_rgba, (px, py))
    ov_2x.paste(patch_canvas, (24, 14))

    draw = ImageDraw.Draw(ov_2x, "RGBA")

    col_white = (244, 246, 250, 255)   # #F4F6FA
    col_cyan = (25, 197, 245, 255)     # #19C5F5
    col_amber = (245, 184, 0, 255)     # #F5B800
    col_ink = (10, 13, 18, 255)        # #0A0D12
    col_slate = (90, 108, 128, 240)    # #5A6C80 (crisp #4A586B-tone hairline at 1x)
    col_line = (110, 140, 168, 240)

    # 1. Left chamfered hexagonal pass-latch emblem (w=46, h=62 @ 2x, centered at x=50, y=68)
    #    Upper white chamfered bracket (45-deg open cuts on mid-left and mid-right)
    upper_shell = [
        (27, 63), (27, 49), (50, 37), (73, 49), (73, 53),
        (67, 59), (67, 53), (50, 44), (33, 53), (33, 57),
    ]
    #    Lower white chamfered bracket (interlocking 45-deg cuts)
    lower_shell = [
        (27, 73), (33, 79), (33, 83), (50, 92), (67, 83),
        (67, 73), (73, 67), (73, 87), (50, 99), (27, 87),
    ]
    draw.polygon(upper_shell, fill=col_white)
    draw.polygon(lower_shell, fill=col_white)

    #    Inner high-saturation cold-cyan bold diagonal chevron/check interlocking with openings
    cyan_chevron = [
        (32, 68), (37, 63), (47, 73), (66, 54), (71, 59), (47, 83),
    ]
    draw.polygon(cyan_chevron, fill=col_cyan)

    #    Tilted amber-gold short rectangular highlight block above the cyan chevron
    amber_spark = [
        (41, 59), (49, 51), (54, 56), (46, 64),
    ]
    draw.polygon(amber_spark, fill=col_amber)

    # 2. Tactical hairline above wordmark (x=86..352, y=42) + micro left accent pips
    draw.rectangle([86, 39, 102, 43], fill=col_cyan)
    draw.rectangle([106, 39, 112, 43], fill=col_amber)
    draw.line([(118, 41), (352, 41)], fill=col_slate, width=2)

    # 3. Main wordmark "ARKEPASS" (bold geometric sans, cap-height ~42px @ 2x, starting x=86)
    f_main = _resolve_prts_sans_font(52)
    tmp_d = ImageDraw.Draw(Image.new("RGBA", (1, 1), (0, 0, 0, 0)))
    bb_full = tmp_d.textbbox((0, 0), "ARKEPASS", font=f_main, stroke_width=1)
    bb_ark = tmp_d.textbbox((0, 0), "ARK", font=f_main, stroke_width=1)
    raw_w = bb_full[2] - bb_full[0]
    raw_h = bb_full[3] - bb_full[1]
    pad = 4
    ark_epass_gap = 3
    word_im = Image.new("RGBA", (raw_w + ark_epass_gap + pad * 2, raw_h + pad * 2), (0, 0, 0, 0))
    wd = ImageDraw.Draw(word_im, "RGBA")
    x_orig = pad - bb_full[0]
    y_orig = pad - bb_full[1]
    wd.text((x_orig, y_orig), "ARK", font=f_main, fill=col_white, stroke_width=1, stroke_fill=col_white)
    # Add 3px kerning cushion at 2x so stroked K and E remain cleanly separated after 1x downsampling
    adv_ark = int(round(tmp_d.textlength("ARK", font=f_main))) + ark_epass_gap
    wd.text((x_orig + adv_ark, y_orig), "EPASS", font=f_main, fill=col_cyan, stroke_width=1, stroke_fill=col_cyan)

    # Target sturdy industrial width (~180px) while keeping bold ~43px cap height
    target_word_w = 180
    scale_x = min(0.84, target_word_w / float(max(1, raw_w + ark_epass_gap)))
    comp_w = max(1, int(round(word_im.width * scale_x)))
    word_comp = word_im.resize((comp_w, word_im.height), Image.Resampling.LANCZOS)
    wx = 86
    wy = 50
    ov_2x.alpha_composite(word_comp, (wx - int(round(pad * scale_x)), wy - pad))
    word_right = wx + int(round((raw_w + ark_epass_gap) * scale_x))
    word_bottom = wy + raw_h

    # 4. Right solid amber-gold chamfered tag "// RTOS" (height=26px @ 2x)
    px0 = word_right + 8
    px1 = min(354, px0 + 82)
    ph = 26
    py1 = word_bottom - 2
    py0 = py1 - ph
    cut = 7
    tag_poly = [
        (px0 + cut, py0), (px1, py0),
        (px1, py1 - cut), (px1 - cut, py1),
        (px0, py1), (px0, py0 + cut),
    ]
    draw.polygon(tag_poly, fill=col_amber)

    f_tag = _resolve_prts_sans_font(20)
    tag_txt = "// RTOS"
    tb = tmp_d.textbbox((0, 0), tag_txt, font=f_tag, stroke_width=0)
    tw, th = tb[2] - tb[0], tb[3] - tb[1]
    tag_im = Image.new("RGBA", (tw + 8, th + 8), (0, 0, 0, 0))
    td = ImageDraw.Draw(tag_im, "RGBA")
    td.text((4 - tb[0], 4 - tb[1]), tag_txt, font=f_tag, fill=col_ink)
    max_tag_tw = (px1 - px0) - 10
    if tw > max_tag_tw:
        tag_sx = max_tag_tw / float(tw)
        tag_im = tag_im.resize((max(1, int(round(tag_im.width * tag_sx))), tag_im.height), Image.Resampling.LANCZOS)
        tw_draw = int(round(tw * tag_sx))
        pad_tx = int(round(4 * tag_sx))
    else:
        tw_draw = tw
        pad_tx = 4
    tx_tag = int(round((px0 + px1) * 0.5 - tw_draw * 0.5 - pad_tx))
    ty_tag = int(round((py0 + py1) * 0.5 - th * 0.5 - 4))
    ov_2x.alpha_composite(tag_im, (tx_tag, ty_tag))

    # 5. Stepped tactical bottom underline spanning ARKEPASS & // RTOS (45-deg step up before tag)
    y_lo = min(109, word_bottom + 14)
    y_hi = y_lo - 10
    step_x0 = px0 - 12
    step_x1 = step_x0 + 10
    draw.line(
        [(86, y_lo), (step_x0, y_lo), (step_x1, y_hi), (px1 - 6, y_hi)],
        fill=col_line,
        width=2,
    )
    # Crisp micro left anchor bar & right terminal square
    draw.rectangle([86, y_lo - 2, 114, y_lo + 1], fill=col_cyan)
    draw.rectangle([px1 - 5, y_hi - 2, px1, y_hi + 3], fill=col_amber)

    return ov_2x.resize((W, H), Image.Resampling.LANCZOS)


def generate_prts():
    pack_dir = PACKS_ROOT / "prts"
    pack_dir.mkdir(parents=True, exist_ok=True)
    fb_dir = FALLBACK_ROOT / "prts"
    fb_dir.mkdir(parents=True, exist_ok=True)

    overlay = build_prts_logo_overlay_360()

    # intro.jpg (Q=90)
    orig_img = Image.open(ORIG_INTRO_PNG).convert("RGBA")
    if orig_img.size != (W, H):
        orig_img = orig_img.resize((W, H), Image.Resampling.LANCZOS)
    prts_rgb = Image.alpha_composite(orig_img, overlay).convert("RGB")
    intro_jpg = pack_dir / "intro.jpg"
    prts_rgb.save(intro_jpg, "JPEG", quality=90, optimize=True)

    # Preserve Priestess easter egg as both easter_egg.jpg and pr_glitch.jpg
    egg_jpg = pack_dir / "easter_egg.jpg"
    glitch_jpg = pack_dir / "pr_glitch.jpg"
    shutil.copyfile(ORIG_PR_GLITCH, egg_jpg)
    shutil.copyfile(ORIG_PR_GLITCH, glitch_jpg)

    tmp_ov = pack_dir / "_tmp_logo_patch.png"
    overlay.save(tmp_ov, "PNG")

    ff = find_ffmpeg()
    try:
        for src_mp4, dst_name, crf in (
            (ORIG_INTRO_MP4, "intro.mp4", 25),
            (ORIG_LOOP_MP4, "loop.mp4", 25),
        ):
            dst_mp4 = pack_dir / dst_name
            rel_src = os.path.relpath(src_mp4, REPO).replace("\\", "/")
            rel_ov = os.path.relpath(tmp_ov, REPO).replace("\\", "/")
            rel_dst = os.path.relpath(dst_mp4, REPO).replace("\\", "/")
            cmd = [
                ff, "-y", "-loglevel", "error",
                "-i", rel_src,
                "-i", rel_ov,
                "-filter_complex", "[0:v]scale=360:640,fps=30[base];[base][1:v]overlay=0:0:format=auto[v]",
                "-map", "[v]",
                "-an",
                "-c:v", "libx264",
                "-profile:v", "baseline", "-level:v", "3.1",
                "-pix_fmt", "yuv420p",
                "-crf", str(crf),
                "-preset", "slow",
                "-g", "60", "-bf", "0",
                "-movflags", "+faststart",
                rel_dst,
            ]
            rc = subprocess.call(cmd, cwd=str(REPO))
            if rc != 0:
                raise RuntimeError(f"ffmpeg overlay failed for prts/{dst_name} (rc={rc})")
    finally:
        if tmp_ov.exists():
            tmp_ov.unlink()

    write_epconfig(
        pack_dir,
        uuid="3de46ad7-11a1-4eda-bb64-a692f5873a02",
        name="待机 · PRTS",
        desc="明日方舟 PRTS 主题高清待机空素材",
        bg_hex="#000000",
        trans_img="easter_egg.jpg",
        trans_dur=200000,
    )
    write_theme_meta(pack_dir, "prts", "明日方舟 · PRTS", 1, "普瑞赛斯")

    # Sync lightweight built-in ROMFS default PRTS pack to assets/fallback/prts/
    for fname in ("intro.jpg", "pr_glitch.jpg", "intro.mp4", "loop.mp4"):
        shutil.copyfile(pack_dir / fname, fb_dir / fname)
    write_epconfig(
        fb_dir,
        uuid="3de46ad7-11a1-4eda-bb64-a692f5873a02",
        name="待机 · PRTS",
        desc="明日方舟 PRTS 主题高清待机空素材",
        bg_hex="#000000",
        trans_img="pr_glitch.jpg",
        trans_dur=200000,
    )
    print(
        f"[theme_packs/prts] intro.jpg={intro_jpg.stat().st_size} B, "
        f"easter_egg.jpg={egg_jpg.stat().st_size} B, "
        f"intro.mp4={(pack_dir/'intro.mp4').stat().st_size} B, "
        f"loop.mp4={(pack_dir/'loop.mp4').stat().st_size} B"
    )


# ============================================================================
# 2. Helper drawing primitives for the 5 canon source-image themes
# ============================================================================

def draw_4pt_star(od: ImageDraw.ImageDraw, cx: int, cy: int, r_long: float, r_short: float, rgba):
    pts = [
        (cx, cy - r_long),
        (cx + r_short, cy - r_short),
        (cx + r_long, cy),
        (cx + r_short, cy + r_short),
        (cx, cy + r_long),
        (cx - r_short, cy + r_short),
        (cx - r_long, cy),
        (cx - r_short, cy - r_short),
    ]
    od.polygon(pts, fill=rgba)


def draw_soft_hline(od: ImageDraw.ImageDraw, y: int, rgb, max_alpha: int, half_h: int = 8):
    for dy in range(-half_h, half_h + 1):
        yy = y + dy
        if 0 <= yy < H:
            a = int(max_alpha * max(0.0, 1.0 - abs(dy) / float(half_h + 1)))
            if a > 0:
                od.line([(0, yy), (W, yy)], fill=(rgb[0], rgb[1], rgb[2], a), width=1)


# ============================================================================
# 3. Theme-specific Intro (75f / 2.5s) & Loop (90f / 3.0s) generators
# ============================================================================

def gen_rhine_intro(base: Image.Image):
    paper = Image.new("RGB", (W, H), (242, 236, 225))
    orange = (232, 114, 42)
    total = 75
    for f in range(total):
        t = f / float(total - 1)
        if t < 0.72:
            p = ease_out_cubic(t / 0.72)
            scan_y = int(p * (H + 24)) - 12
            frame = Image.blend(paper, base, 0.18 + 0.82 * min(1.0, t / 0.55))
            if 0 < scan_y < H:
                frame.paste(base.crop((0, 0, W, min(H, scan_y))), (0, 0))
            ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
            od = ImageDraw.Draw(ov)
            fade = math.sin(math.pi * min(1.0, t / 0.72))
            draw_soft_hline(od, scan_y, orange, int(135 * fade), half_h=12)
            if 0 <= scan_y < H:
                od.line([(0, scan_y), (W, scan_y)], fill=(232, 114, 42, int(235 * fade)), width=2)
            frame = Image.alpha_composite(frame.convert("RGBA"), ov).convert("RGB")
        else:
            rem = (t - 0.72) / 0.28
            frame = Image.blend(paper, base, 0.92 + 0.08 * ease_out_cubic(rem))
        yield frame.tobytes()


def gen_rhine_loop(base: Image.Image):
    base_rgba = base.convert("RGBA")
    orange = (232, 114, 42)
    total = 90
    for f in range(total):
        t = f / float(total)
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        sy = int(105 + 415 * t)
        fade = math.sin(math.pi * t)
        draw_soft_hline(od, sy, orange, int(26 * fade), half_h=8)
        r = 14 + 28 * t
        ra = int(80 * (1.0 - t) * fade)
        if ra > 2:
            od.ellipse([180 - r, 295 - r, 180 + r, 295 + r], outline=(232, 114, 42, ra), width=1)
        yield Image.alpha_composite(base_rgba, ov).convert("RGB").tobytes()


def gen_endfield_intro(base: Image.Image):
    bg_light = Image.new("RGB", (W, H), (236, 238, 241))
    yellow = (255, 230, 0)
    dark = (22, 24, 28)
    total = 75
    for f in range(total):
        t = f / float(total - 1)
        if t < 0.74:
            p = ease_out_cubic(t / 0.74)
            scan_y = int(p * H)
            frame = Image.blend(bg_light, base, 0.15 + 0.30 * p)
            if scan_y > 0:
                frame.paste(base.crop((0, 0, W, min(H, scan_y))), (0, 0))
            ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
            od = ImageDraw.Draw(ov)
            bar_h = int(20 * (1.0 - 0.55 * p))
            if 0 <= scan_y < H + bar_h:
                y0 = max(0, scan_y - bar_h // 2)
                y1 = min(H, scan_y + bar_h // 2)
                if y1 > y0:
                    od.rectangle([0, y0, W, y1], fill=(yellow[0], yellow[1], yellow[2], 235))
                    sh = int(f * 6) % 28
                    for sx in range(-40 + sh, W + 40, 28):
                        od.polygon([(sx, y0), (sx + 12, y0), (sx + 2, y1), (sx - 10, y1)],
                                   fill=(dark[0], dark[1], dark[2], 210))
            draw_soft_hline(od, scan_y, yellow, 90, half_h=10)
            frame = Image.alpha_composite(frame.convert("RGBA"), ov).convert("RGB")
        else:
            frame = base
        yield frame.tobytes()


def gen_endfield_loop(base: Image.Image):
    base_rgba = base.convert("RGBA")
    yellow = (255, 230, 0)
    total = 90
    for f in range(total):
        t = f / float(total)
        pulse = 0.5 + 0.5 * math.sin(2.0 * math.pi * t)
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        r = 12 + 24 * t
        ra = int(95 * (1.0 - t) * math.sin(math.pi * t))
        if ra > 2:
            od.ellipse([180 - r, 290 - r, 180 + r, 290 + r], outline=(yellow[0], yellow[1], yellow[2], ra), width=2)
        na = int(65 + 145 * pulse)
        od.rectangle([16, 16, 22, 22], fill=(yellow[0], yellow[1], yellow[2], na))
        od.rectangle([W - 22, H - 22, W - 16, H - 16], fill=(yellow[0], yellow[1], yellow[2], na))
        sy = int(90 + 440 * t)
        draw_soft_hline(od, sy, yellow, int(22 * math.sin(math.pi * t)), half_h=6)
        yield Image.alpha_composite(base_rgba, ov).convert("RGB").tobytes()


def gen_starrail_intro(base: Image.Image):
    dark_sky = Image.new("RGB", (W, H), (13, 19, 38))
    gold = (230, 199, 117)
    total = 75
    for f in range(total):
        t = f / float(total - 1)
        bright_p = ease_out_cubic(min(1.0, t / 0.65))
        frame = Image.blend(dark_sky, base, bright_p)
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        if t < 0.85:
            sp = ease_out_cubic(t / 0.85)
            fade = math.sin(math.pi * (t / 0.85))
            cx = int(-100 + (W + 240) * sp)
            cy = int(120 + 360 * sp)
            for off in range(-28, 29, 3):
                a = int(72 * fade * max(0.0, 1.0 - abs(off) / 30.0))
                if a > 1:
                    od.line([(cx - 180 + off, cy + 140), (cx + 180 + off, cy - 140)],
                            fill=(gold[0], gold[1], gold[2], a), width=3)
            draw_4pt_star(od, max(0, min(W - 1, cx)), max(0, min(H - 1, cy)),
                          22 * fade, 4 * fade, (255, 244, 210, int(210 * fade)))
        yield Image.alpha_composite(frame.convert("RGBA"), ov).convert("RGB").tobytes()


def gen_starrail_loop(base: Image.Image):
    base_rgba = base.convert("RGBA")
    gold = (230, 199, 117)
    stars = [
        (56, 118, 0.0, 9.0),
        (304, 154, 0.33, 8.0),
        (78, 438, 0.66, 7.5),
        (292, 472, 0.18, 8.5),
        (182, 232, 0.50, 11.0),
    ]
    total = 90
    for f in range(total):
        t = f / float(total)
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        for sx, sy, ph, rmax in stars:
            p = 0.5 + 0.5 * math.sin(2.0 * math.pi * (t + ph))
            a = int(35 + 165 * (p ** 2))
            r = rmax * (0.45 + 0.55 * p)
            draw_4pt_star(od, sx, sy, r, max(1.5, r * 0.22), (gold[0], gold[1], gold[2], a))
        beam_a = int(14 + 26 * (0.5 + 0.5 * math.sin(2.0 * math.pi * t)))
        od.ellipse([110, 220, 250, 340], fill=(255, 236, 185, beam_a))
        yield Image.alpha_composite(base_rgba, ov).convert("RGB").tobytes()


def gen_zzz_intro(base: Image.Image):
    black = Image.new("RGB", (W, H), (20, 21, 24))
    r_ch, g_ch, b_ch = base.split()
    total = 75
    for f in range(total):
        t = f / float(total - 1)
        if t < 0.22:
            p = ease_out_cubic(t / 0.22)
            frame = black.copy()
            d = ImageDraw.Draw(frame)
            hw = int((W // 2) * p)
            d.rectangle([W // 2 - hw, H // 2 - 2, W // 2 + hw, H // 2 + 2], fill=(245, 255, 230))
            d.ellipse([W // 2 - 6, H // 2 - 6, W // 2 + 6, H // 2 + 6], fill=(200, 249, 0))
        elif t < 0.55:
            p = ease_out_cubic((t - 0.22) / 0.33)
            hh = max(2, int((H // 2) * p))
            frame = black.copy()
            band = base.resize((W, hh * 2), Image.Resampling.BILINEAR)
            frame.paste(band, (0, H // 2 - hh))
            d = ImageDraw.Draw(frame)
            d.line([(0, H // 2 - hh), (W, H // 2 - hh)], fill=(200, 249, 0), width=2)
            d.line([(0, H // 2 + hh - 1), (W, H // 2 + hh - 1)], fill=(255, 90, 31), width=2)
        elif t < 0.80:
            p = (t - 0.55) / 0.25
            shift = int(round(10 * (1.0 - p) * math.sin(p * math.pi * 5.0)))
            if shift != 0:
                rr = ImageChops.offset(r_ch, shift, 0)
                bb = ImageChops.offset(b_ch, -shift, 0)
                frame = Image.merge("RGB", (rr, g_ch, bb))
            else:
                frame = base.copy()
        else:
            frame = base
        yield frame.tobytes()


def gen_zzz_loop(base: Image.Image):
    base_rgba = base.convert("RGBA")
    acid_green = (200, 249, 0)
    orange = (255, 90, 31)
    total = 90
    for f in range(total):
        t = f / float(total)
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        sy = int(t * H)
        draw_soft_hline(od, sy, acid_green, 22, half_h=9)
        for y in range(0, H, 6):
            od.line([(0, y), (W, y)], fill=(0, 0, 0, 14), width=1)
        pulse = 0.5 + 0.5 * math.sin(2.0 * math.pi * t * 2.0)
        ga = int(45 + 155 * (pulse ** 3))
        od.rectangle([14, 14, 24, 18], fill=(acid_green[0], acid_green[1], acid_green[2], ga))
        od.rectangle([W - 24, H - 18, W - 14, H - 14], fill=(orange[0], orange[1], orange[2], ga))
        yield Image.alpha_composite(base_rgba, ov).convert("RGB").tobytes()


def gen_genshin_intro(base: Image.Image):
    moon = Image.new("RGB", (W, H), (245, 243, 238))
    gold = (184, 152, 98)
    total = 75
    for f in range(total):
        t = f / float(total - 1)
        reveal = ease_in_out(min(1.0, max(0.0, (t - 0.10) / 0.72)))
        frame = Image.blend(moon, base, reveal)
        if t < 0.78:
            p = t / 0.78
            fade = math.sin(math.pi * p)
            ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
            od = ImageDraw.Draw(ov)
            r_long = 24.0 + 175.0 * ease_out_cubic(p)
            r_short = 5.0 + 22.0 * ease_out_cubic(p)
            draw_4pt_star(od, W // 2, H // 2, r_long, r_short, (255, 252, 240, int(215 * fade)))
            draw_4pt_star(od, W // 2, H // 2, r_long * 0.65, r_short * 0.65, (gold[0], gold[1], gold[2], int(165 * fade)))
            frame = Image.alpha_composite(frame.convert("RGBA"), ov).convert("RGB")
        yield frame.tobytes()


def gen_genshin_loop(base: Image.Image):
    base_rgba = base.convert("RGBA")
    gold = (184, 152, 98)
    pts = [
        (W // 2, 210, 0.0, 12.0),
        (72, 165, 0.25, 8.5),
        (288, 185, 0.55, 8.5),
        (86, 468, 0.78, 8.0),
        (274, 456, 0.38, 8.0),
    ]
    total = 90
    for f in range(total):
        t = f / float(total)
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        for sx, sy, ph, rmax in pts:
            p = 0.5 + 0.5 * math.sin(2.0 * math.pi * (t + ph))
            a = int(28 + 150 * (p ** 2))
            r = rmax * (0.5 + 0.5 * p)
            draw_4pt_star(od, sx, sy, r, max(1.5, r * 0.22), (gold[0], gold[1], gold[2], a))
        yield Image.alpha_composite(base_rgba, ov).convert("RGB").tobytes()


def _draw_hazard_rgba(draw: ImageDraw.ImageDraw, x0: int, y0: int, x1: int, y1: int,
                      pitch: int, col_a, col_b) -> None:
    draw.rectangle([x0, y0, x1, y1], fill=col_b)
    h = y1 - y0
    for sx in range(x0 - h, x1 + pitch, pitch):
        poly = [(sx, y1), (sx + pitch // 2, y1), (sx + pitch // 2 + h, y0), (sx + h, y0)]
        draw.polygon(poly, fill=col_a)


# ============================================================================
# 6. EVA - HANDHELD MAGI-01 TACTICAL SUB-TERMINAL (Matisse EB Mincho + 7-Seg)
# ============================================================================

_EVA_MINCHO_CACHE: dict[int, ImageFont.FreeTypeFont] = {}
_EVA_MONO_CACHE: dict[tuple[bool, int], ImageFont.FreeTypeFont] = {}


def _resolve_eva_mincho_font(size: int) -> ImageFont.FreeTypeFont:
    if size in _EVA_MINCHO_CACHE:
        return _EVA_MINCHO_CACHE[size]
    ttc = Path("/usr/share/fonts/opentype/noto/NotoSerifCJK-Bold.ttc")
    if ttc.is_file():
        best_idx = None
        for idx in range(5):
            try:
                f = ImageFont.truetype(str(ttc), size, index=idx)
                name = " ".join(f.getname()).lower()
                if "jp" in name:
                    _EVA_MINCHO_CACHE[size] = f
                    return f
                if "tc" in name and best_idx is None:
                    best_idx = idx
            except Exception:
                continue
        if best_idx is not None:
            f = ImageFont.truetype(str(ttc), size, index=best_idx)
            _EVA_MINCHO_CACHE[size] = f
            return f
    for cand in (
        r"C:\Windows\Fonts\NotoSerifSC-VF.ttf",
        "/mnt/c/Windows/Fonts/NotoSerifSC-VF.ttf",
        str(REPO / "assets" / "fonts" / "SourceHanSerifSC-Heavy-sub.otf"),
        r"C:\Windows\Fonts\msyhbd.ttc",
        "/mnt/c/Windows/Fonts/msyhbd.ttc",
    ):
        if Path(cand).is_file():
            f = ImageFont.truetype(cand, size)
            _EVA_MINCHO_CACHE[size] = f
            return f
    raise FileNotFoundError("No Serif CJK font available for EVA Matisse Mincho rendering")


def _resolve_eva_mono_font(size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    key = (bold, size)
    if key in _EVA_MONO_CACHE:
        return _EVA_MONO_CACHE[key]
    cands = (
        (
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
            "/mnt/c/Windows/Fonts/consolab.ttf",
            r"C:\Windows\Fonts\consolab.ttf",
            FONT_DISPLAY,
        )
        if bold
        else (
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
            "/mnt/c/Windows/Fonts/consola.ttf",
            r"C:\Windows\Fonts\consola.ttf",
            FONT_DISPLAY,
        )
    )
    for cand in cands:
        if Path(cand).is_file():
            f = ImageFont.truetype(cand, size)
            _EVA_MONO_CACHE[key] = f
            return f
    f = ImageFont.truetype(FONT_DISPLAY, size)
    _EVA_MONO_CACHE[key] = f
    return f


def draw_eva_mincho(
    target: Image.Image,
    x: float,
    y: float,
    text: str,
    size: int,
    fill,
    scale_x: float = 0.72,
    stroke_width: int = 1,
    align: str = "center",
    tracking: int = -1,
    glow=None,
) -> tuple[int, int]:
    """Render Matisse EB style ultra-bold horizontally compressed (~72%) Mincho title."""
    fnt = _resolve_eva_mincho_font(size)
    fill_rgba = fill if len(fill) == 4 else (fill[0], fill[1], fill[2], 255)
    pad = max(12, stroke_width * 4 + (14 if glow else 4))
    tmp_d = ImageDraw.Draw(Image.new("RGBA", (1, 1), (0, 0, 0, 0)))

    # Measure each glyph individually to apply tight Evangelion tracking
    advances: list[int] = []
    min_y, max_y = 10**6, -(10**6)
    for ch in text:
        bb = tmp_d.textbbox((0, 0), ch, font=fnt, stroke_width=stroke_width)
        cw = max(int(size * 0.32) if ch == " " else 1, bb[2] - bb[0])
        advances.append(cw)
        min_y = min(min_y, bb[1])
        max_y = max(max_y, bb[3])
    if not text:
        return (0, 0)

    raw_w = sum(advances) + tracking * max(0, len(text) - 1)
    raw_h = max(1, max_y - min_y)
    scratch = Image.new("RGBA", (raw_w + pad * 2, raw_h + pad * 2), (0, 0, 0, 0))
    sd = ImageDraw.Draw(scratch, "RGBA")

    cx_cur = pad
    for ch, cw in zip(text, advances):
        bb = tmp_d.textbbox((0, 0), ch, font=fnt, stroke_width=stroke_width)
        sd.text(
            (cx_cur - bb[0], pad - min_y),
            ch,
            font=fnt,
            fill=fill_rgba,
            stroke_width=stroke_width,
            stroke_fill=fill_rgba,
        )
        cx_cur += cw + tracking

    comp_w = max(1, int(round(scratch.width * scale_x)))
    comp = scratch.resize((comp_w, scratch.height), Image.Resampling.LANCZOS)

    if glow is not None:
        g_col = glow if len(glow) == 4 else (glow[0], glow[1], glow[2], 170)
        alpha = comp.split()[3]
        glow_layer = Image.new("RGBA", comp.size, (g_col[0], g_col[1], g_col[2], 0))
        glow_alpha = alpha.point(lambda a: int(a * g_col[3] / 255))
        glow_layer.putalpha(glow_alpha)
        glow_layer = glow_layer.filter(ImageFilter.GaussianBlur(radius=max(2, size // 18)))
        comp = Image.alpha_composite(glow_layer, comp)

    vis_w = max(1, int(round(raw_w * scale_x)))
    vis_h = raw_h
    pad_x = int(round(pad * scale_x))
    if align == "center":
        px = int(round(x - vis_w / 2.0 - pad_x))
    elif align == "right":
        px = int(round(x - vis_w - pad_x))
    else:
        px = int(round(x - pad_x))
    py = int(round(y - vis_h / 2.0 - pad))

    if target.mode == "RGBA":
        target.alpha_composite(comp, (px, py))
    else:
        target.paste(comp, (px, py), comp)
    return (vis_w, vis_h)


def draw_eva_mincho_vertical(
    target: Image.Image,
    cx: float,
    y_top: float,
    text: str,
    size: int,
    fill,
    scale_x: float = 0.78,
    stroke_width: int = 1,
    step_y: float | None = None,
) -> None:
    """Render compact vertical Japanese Mincho edge annotations (e.g. 極秘 / 特務機関)."""
    if step_y is None:
        step_y = size * 1.06
    for idx, ch in enumerate(text):
        draw_eva_mincho(
            target, cx, y_top + idx * step_y, ch, size, fill,
            scale_x=scale_x, stroke_width=stroke_width, align="center",
        )


_SEG7_MASK = {
    "0": 0b0111111,
    "1": 0b0000110,
    "2": 0b1011011,
    "3": 0b1001111,
    "4": 0b1100110,
    "5": 0b1101101,
    "6": 0b1111101,
    "7": 0b0000111,
    "8": 0b1111111,
    "9": 0b1101111,
    "-": 0b1000000,
}


def _draw_7seg_bevel_bars(
    d: ImageDraw.ImageDraw,
    x: float,
    y: float,
    w: float,
    h: float,
    t: float,
    mask: int,
    color,
    slant: float = 0.0,
) -> None:
    """Draw beveled 7-segment LED bars for bits a(0)..g(6) with optional Evangelion italic slant."""
    g = max(1.0, t * 0.24)
    ht = t * 0.5
    mid = y + h * 0.5
    y_ref = y + h

    def sh(pts):
        if slant == 0.0:
            return pts
        # Negative slant (-0.12) leans top rightward, bottom leftward like TV EVA activity timers
        return [(px - slant * (y_ref - py), py) for px, py in pts]

    def hbar(y_mid: float):
        return sh([
            (x + ht + g, y_mid - ht),
            (x + w - ht - g, y_mid - ht),
            (x + w - g, y_mid),
            (x + w - ht - g, y_mid + ht),
            (x + ht + g, y_mid + ht),
            (x + g, y_mid),
        ])

    def vbar(x_mid: float, y0: float, y1: float):
        return sh([
            (x_mid, y0 + g),
            (x_mid + ht, y0 + ht + g),
            (x_mid + ht, y1 - ht - g),
            (x_mid, y1 - g),
            (x_mid - ht, y1 - ht - g),
            (x_mid - ht, y0 + ht + g),
        ])

    segs = (
        hbar(y + ht),                     # a (bit 0)
        vbar(x + w - ht, y + ht, mid),    # b (bit 1)
        vbar(x + w - ht, mid, y + h - ht),# c (bit 2)
        hbar(y + h - ht),                 # d (bit 3)
        vbar(x + ht, mid, y + h - ht),    # e (bit 4)
        vbar(x + ht, y + ht, mid),        # f (bit 5)
        hbar(mid),                        # g (bit 6)
    )
    for bit, poly in enumerate(segs):
        if mask & (1 << bit):
            d.polygon(poly, fill=color)


def measure_7seg_str(text: str, digit_w: float, gap: float) -> float:
    total = 0.0
    for i, ch in enumerate(text):
        if ch in (":", "."):
            cw = max(4.0, digit_w * 0.34)
        elif ch == "/":
            cw = max(8.0, digit_w * 0.62)
        elif ch == "%":
            cw = max(10.0, digit_w * 0.92)
        elif ch == " ":
            cw = digit_w * 0.45
        else:
            cw = digit_w
        total += cw
        if i + 1 < len(text):
            total += gap
    return total


def draw_7seg_str(
    target: Image.Image,
    x: float,
    y: float,
    text: str,
    digit_w: float,
    digit_h: float,
    thick: float,
    fg,
    ghost,
    gap: float | None = None,
    align: str = "left",
    glow=None,
    slant: float = -0.12,
) -> float:
    """Draw EVA slanted beveled 7-segment LED readout with unlit dark ghost '8' segments and glow."""
    if gap is None:
        gap = max(2.0, digit_w * 0.22)
    fg_rgba = fg if len(fg) == 4 else (fg[0], fg[1], fg[2], 255)
    gh_rgba = ghost if len(ghost) == 4 else (ghost[0], ghost[1], ghost[2], 255)

    slant_extra = abs(slant) * digit_h
    total_w = measure_7seg_str(text, digit_w, gap) + slant_extra
    if align == "center":
        start_x = x - total_w * 0.5
    elif align == "right":
        start_x = x - total_w
    else:
        start_x = x

    pad = max(10, int(thick * 3))
    cw_box = int(math.ceil(total_w)) + pad * 2
    ch_box = int(math.ceil(digit_h)) + pad * 2
    ghost_layer = Image.new("RGBA", (cw_box, ch_box), (0, 0, 0, 0))
    lit_layer = Image.new("RGBA", (cw_box, ch_box), (0, 0, 0, 0))
    gd = ImageDraw.Draw(ghost_layer, "RGBA")
    ld = ImageDraw.Draw(lit_layer, "RGBA")

    cur_x = float(pad) + (slant_extra if slant > 0 else 0.0)
    top_y = float(pad)
    y_ref = top_y + digit_h

    def sx_pt(px: float, py: float) -> tuple[float, float]:
        return (px - slant * (y_ref - py), py)

    for ch in text:
        if ch in _SEG7_MASK:
            _draw_7seg_bevel_bars(gd, cur_x, top_y, digit_w, digit_h, thick, 0b1111111, gh_rgba, slant=slant)
            _draw_7seg_bevel_bars(ld, cur_x, top_y, digit_w, digit_h, thick, _SEG7_MASK[ch], fg_rgba, slant=slant)
            cur_x += digit_w + gap
        elif ch == ":":
            cw = max(4.0, digit_w * 0.34)
            cx_d = cur_x + cw * 0.5
            r = max(1.5, thick * 0.58)
            for cy_d in (top_y + digit_h * 0.30, top_y + digit_h * 0.70):
                px_s, py_s = sx_pt(cx_d, cy_d)
                gd.rectangle([px_s - r, py_s - r, px_s + r, py_s + r], fill=gh_rgba)
                ld.rectangle([px_s - r, py_s - r, px_s + r, py_s + r], fill=fg_rgba)
            cur_x += cw + gap
        elif ch == ".":
            cw = max(4.0, digit_w * 0.34)
            cx_d = cur_x + cw * 0.5
            r = max(1.5, thick * 0.62)
            px_s, py_s = sx_pt(cx_d, top_y + digit_h - r)
            gd.rectangle([px_s - r, py_s - r, px_s + r, py_s + r], fill=gh_rgba)
            ld.rectangle([px_s - r, py_s - r, px_s + r, py_s + r], fill=fg_rgba)
            cur_x += cw + gap
        elif ch == "/":
            cw = max(8.0, digit_w * 0.62)
            p0 = sx_pt(cur_x + cw - thick * 0.5, top_y + thick * 0.5)
            p1 = sx_pt(cur_x + thick * 0.5, top_y + digit_h - thick * 0.5)
            ld.line([p0, p1], fill=fg_rgba, width=max(2, int(round(thick * 0.85))))
            cur_x += cw + gap
        elif ch == "%":
            cw = max(10.0, digit_w * 0.92)
            r = max(2.0, thick * 0.95)
            p_tl = sx_pt(cur_x + 1 + r, top_y + 1 + r)
            p_br = sx_pt(cur_x + cw - 1 - r, top_y + digit_h - 1 - r)
            ld.rectangle([p_tl[0] - r, p_tl[1] - r, p_tl[0] + r, p_tl[1] + r], outline=fg_rgba, width=max(2, int(thick * 0.65)))
            ld.rectangle([p_br[0] - r, p_br[1] - r, p_br[0] + r, p_br[1] + r], outline=fg_rgba, width=max(2, int(thick * 0.65)))
            ld.line([sx_pt(cur_x + cw - 2, top_y + 2), sx_pt(cur_x + 2, top_y + digit_h - 2)], fill=fg_rgba, width=max(2, int(thick * 0.72)))
            cur_x += cw + gap
        elif ch == " ":
            cur_x += digit_w * 0.45 + gap
        else:
            cur_x += digit_w + gap

    comp = ghost_layer
    if glow is not None:
        g_col = glow if len(glow) == 4 else (glow[0], glow[1], glow[2], 145)
        alpha = lit_layer.split()[3]
        gl = Image.new("RGBA", lit_layer.size, (g_col[0], g_col[1], g_col[2], 0))
        gl.putalpha(alpha.point(lambda a: int(a * g_col[3] / 255)))
        gl = gl.filter(ImageFilter.GaussianBlur(radius=max(2, int(thick * 0.9))))
        comp = Image.alpha_composite(comp, gl)
    comp = Image.alpha_composite(comp, lit_layer)

    px = int(round(start_x - pad))
    py = int(round(y - pad))
    if target.mode == "RGBA":
        target.alpha_composite(comp, (px, py))
    else:
        target.paste(comp, (px, py), comp)
    return total_w


def draw_eva_timer_split(
    target: Image.Image,
    x_left: float,
    y_bottom: float,
    mm_ss: str,
    cs_str: str,
    main_w: float,
    main_h: float,
    main_t: float,
    sub_w: float,
    sub_h: float,
    sub_t: float,
    fg,
    ghost,
    glow=None,
    slant: float = -0.12,
) -> tuple[float, float]:
    """Draw authentic TV EVA split-scale timer: large slanted MM:SS + smaller bottom-aligned :CS."""
    main_gap = max(2.5, main_w * 0.21)
    sub_gap = max(2.0, sub_w * 0.20)
    w_main = draw_7seg_str(
        target, x_left, y_bottom - main_h, mm_ss,
        digit_w=main_w, digit_h=main_h, thick=main_t,
        fg=fg, ghost=ghost, gap=main_gap, align="left", glow=glow, slant=slant,
    )
    sub_x = x_left + w_main + main_gap * 0.35
    w_sub = draw_7seg_str(
        target, sub_x, y_bottom - sub_h, f":{cs_str}",
        digit_w=sub_w, digit_h=sub_h, thick=sub_t,
        fg=fg, ghost=ghost, gap=sub_gap, align="left", glow=glow, slant=slant,
    )
    return (sub_x, sub_x + w_sub)


_CRT_OVERLAY_CACHE: dict[tuple[int, int, int], Image.Image] = {}


def _get_crt_vignette_scan_overlay(width: int, height: int, scan_alpha: int) -> Image.Image:
    key = (width, height, scan_alpha)
    if key in _CRT_OVERLAY_CACHE:
        return _CRT_OVERLAY_CACHE[key]
    ov = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov, "RGBA")
    # Delicate non-intrusive scanlines (alpha ~10, 1px every 8px)
    if scan_alpha > 0:
        step = 8 if height >= 900 else 4
        for sy in range(0, height, step):
            od.line([(0, sy), (width, sy)], fill=(0, 0, 0, scan_alpha), width=1)
    # Soft corner CRT vignette via downsampled radial alpha mask upscaled smoothly
    vw, vh = 90, 160
    vmask = Image.new("L", (vw, vh), 0)
    vp = vmask.load()
    for yy in range(vh):
        ny = (yy / float(vh - 1)) * 2.0 - 1.0
        for xx in range(vw):
            nx = (xx / float(vw - 1)) * 2.0 - 1.0
            r2 = nx * nx + ny * ny
            if r2 > 0.72:
                a = min(78, int(((r2 - 0.72) / 1.28) ** 1.6 * 96))
                vp[xx, yy] = a
    vmask = vmask.resize((width, height), Image.Resampling.BILINEAR)
    vig = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    vig.putalpha(vmask)
    ov = Image.alpha_composite(ov, vig)
    _CRT_OVERLAY_CACHE[key] = ov
    return ov


def apply_crt_phosphor_bloom(
    im: Image.Image,
    bloom_weight: float = 0.38,
    chroma_px: int = 0,
    scan_alpha: int = 10,
) -> Image.Image:
    """1995 cel/CRT monitor phosphor bloom + optional subtle R/B chromatic aberration + soft vignette."""
    rgb = im.convert("RGB")
    w, h = rgb.size
    if chroma_px > 0:
        r, g, b = rgb.split()
        r = ImageChops.offset(r, chroma_px, 0)
        b = ImageChops.offset(b, -chroma_px, 0)
        rgb = Image.merge("RGB", (r, g, b))

    # Extract glowing bright phosphor pixels (amber/red/cyan/green highlights above warm dark floor)
    bright = rgb.point(lambda p: 0 if p < 96 else int((p - 96) * 255 / 159))
    rad_tight = 4 if h >= 900 else 2
    rad_wide = 14 if h >= 900 else 7
    b_tight = bright.filter(ImageFilter.GaussianBlur(radius=rad_tight))
    b_wide = bright.filter(ImageFilter.GaussianBlur(radius=rad_wide))
    bloom = ImageChops.add(b_tight, b_wide, scale=1.55)
    if bloom_weight < 1.0:
        w_f = max(0.0, bloom_weight)
        bloom = bloom.point(lambda p: min(255, int(p * w_f)))
    out = ImageChops.screen(rgb, bloom)

    ov = _get_crt_vignette_scan_overlay(w, h, scan_alpha)
    out = Image.alpha_composite(out.convert("RGBA"), ov).convert("RGB")
    return out


def _draw_hex_grid(d: ImageDraw.ImageDraw, width: int, height: int, radius: float,
                   outline, fill=None, line_w: int = 2) -> None:
    dx = radius * 1.5
    dy = radius * math.sqrt(3.0)
    cols = int(width / dx) + 3
    rows = int(height / dy) + 3
    for col in range(-1, cols):
        for row in range(-1, rows):
            cx = col * dx
            cy = row * dy + (dy * 0.5 if (col % 2) else 0.0)
            pts = [
                (cx + radius * math.cos(math.radians(60 * k)),
                 cy + radius * math.sin(math.radians(60 * k)))
                for k in range(6)
            ]
            d.polygon(pts, fill=fill, outline=outline, width=line_w)


def _eva_bevel_poly(cx: int, cy: int, bw: int, bh: int, cut: int = 18):
    x0, y0 = cx - bw // 2, cy - bh // 2
    x1, y1 = cx + bw // 2, cy + bh // 2
    return [
        (x0 + cut, y0), (x1 - cut, y0),
        (x1, y0 + cut), (x1, y1 - cut),
        (x1 - cut, y1), (x0 + cut, y1),
        (x0, y1 - cut), (x0, y0 + cut),
    ]


def _inset_poly(pts: list[tuple[int, int]], cx: float, cy: float, scale: float) -> list[tuple[float, float]]:
    return [(cx + (px - cx) * scale, cy + (py - cy) * scale) for px, py in pts]


# Direction A: Authentic TV EVA Giant Interlocking Irregular MAGI Triad Polygons @ 2x (720x1280)
# Exact 14px black channels separate the 3 giant blocks; y=275..880 occupies ~48% of screen height.
EVA_TRIAD_POLYS_2X = {
    "BALTHASAR": {
        "poly": [
            (148, 275), (572, 275), (610, 313), (610, 487),
            (572, 525), (416, 525), (390, 497), (330, 497),
            (304, 525), (148, 525), (110, 487), (110, 313),
        ],
        "center": (360, 396),
        "code": "MAGI-02 // MOTHER",
        "title": "BALTHASAR·2",
        "title_y": 350,
        "status_y": 438,
        "status_sz": 96,
    },
    "MELCHIOR": {
        "poly": [
            (58, 545), (298, 545), (352, 599), (352, 856),
            (328, 880), (58, 880), (34, 856), (34, 569),
        ],
        "center": (193, 718),
        "code": "MAGI-01 // SCIENTIST",
        "title": "MELCHIOR·1",
        "title_y": 656,
        "status_y": 766,
        "status_sz": 92,
    },
    "CASPER": {
        "poly": [
            (422, 545), (662, 545), (686, 569), (686, 856),
            (662, 880), (392, 880), (368, 856), (368, 599),
        ],
        "center": (527, 718),
        "code": "MAGI-03 // WOMAN",
        "title": "CASPER·3",
        "title_y": 656,
        "status_y": 766,
        "status_sz": 92,
    },
}


def draw_eva_crt_backdrop(im: Image.Image, d: ImageDraw.ImageDraw, alert_red: bool = False) -> None:
    """Warm CRT phosphor black (#070504) + dark amber/red grid + vertical ruler ticks + subtle crosshairs."""
    sw, sh = im.size
    grid_col = (56, 16, 14, 255) if alert_red else (38, 22, 12, 255)
    tick_col = (145, 36, 32, 255) if alert_red else (126, 68, 22, 255)
    cross_col = (180, 42, 34, 255) if alert_red else (138, 74, 24, 255)

    for gx in range(48, sw - 24, 48):
        d.line([(gx, 20), (gx, sh - 20)], fill=grid_col, width=1)
    for gy in range(48, sh - 20, 48):
        d.line([(20, gy), (sw - 20, gy)], fill=grid_col, width=1)

    # Left & right ultra-fine vertical calibration ruler scales (00 10 20 ... 90)
    f_tick = _resolve_eva_mono_font(12, bold=True)
    d.line([(16, 28), (16, sh - 28)], fill=tick_col, width=1)
    d.line([(sw - 16, 28), (sw - 16, sh - 28)], fill=tick_col, width=1)
    for idx, y in enumerate(range(40, sh - 36, 24)):
        major = (idx % 5 == 0)
        tl = 9 if major else 4
        d.line([(16, y), (16 + tl, y)], fill=tick_col, width=1)
        d.line([(sw - 16 - tl, y), (sw - 16, y)], fill=tick_col, width=1)
        if major:
            val = (idx // 5) * 10
            if val <= 90:
                d.text((2, y - 6), f"{val:02d}", font=f_tick, fill=tick_col)

    # Subtle tactical calibration crosshairs at screen quadrants
    for cx, cy in ((110, 262), (610, 262), (110, 902), (610, 902)):
        d.line([(cx - 12, cy), (cx + 12, cy)], fill=cross_col, width=2)
        d.line([(cx, cy - 12), (cx, cy + 12)], fill=cross_col, width=2)


def draw_magi_triad_fullscreen(
    im: Image.Image,
    d: ImageDraw.ImageDraw,
    states: dict[str, dict],
    hub_color=(32, 226, 212, 255),
    bus_color=(255, 126, 0, 255),
) -> None:
    """Draw the giant interlocking TV-EVA 3-polygon MAGI voting matrix + central hexagonal hub.

    Each entry in `states` maps core key ("BALTHASAR", "MELCHIOR", "CASPER") to:
      {"solid": bool, "fill": RGBA, "outline": RGBA, "ink": RGBA, "status": str}
    """
    ink_void = (7, 5, 4, 255)
    f_code = _resolve_eva_mono_font(16, bold=True)
    f_name = ImageFont.truetype(FONT_DISPLAY, 46)

    # Glowing inter-core bus bars behind central hub
    hub_cx, hub_cy = 360, 548
    d.line([(hub_cx, 482), (hub_cx, 622)], fill=bus_color, width=6)
    d.line([(292, 608), (428, 608)], fill=bus_color, width=6)
    d.line([(hub_cx, 548), (296, 586)], fill=hub_color, width=4)
    d.line([(hub_cx, 548), (424, 586)], fill=hub_color, width=4)

    for key in ("BALTHASAR", "MELCHIOR", "CASPER"):
        spec = EVA_TRIAD_POLYS_2X[key]
        st = states[key]
        poly = spec["poly"]
        cx, cy = spec["center"]
        solid = st.get("solid", True)
        fill_col = st["fill"]
        out_col = st["outline"]
        ink_col = st["ink"]
        status_txt = st["status"]

        if solid:
            # High-saturation solid luminous core block + bright outer edge + inset crisp black hairline
            d.polygon(poly, fill=fill_col, outline=out_col, width=4)
            inner = _inset_poly(poly, cx, cy, 0.935)
            d.polygon(inner, outline=ink_void, width=3)
            # Top micro code strip inside polygon
            bar_w = 248 if key == "BALTHASAR" else 208
            bar_y = 294 if key == "BALTHASAR" else 566
            bar_x = cx - bar_w // 2 if key == "BALTHASAR" else (58 if key == "MELCHIOR" else 454)
            d.rectangle([bar_x, bar_y, bar_x + bar_w, bar_y + 24], fill=ink_void)
            d.text((bar_x + 10, bar_y + 3), spec["code"], font=f_code, fill=fill_col)
            # Huge bold inverted black core name
            bb = d.textbbox((0, 0), spec["title"], font=f_name)
            tw = bb[2] - bb[0]
            d.text((cx - tw / 2 - bb[0], spec["title_y"] - (bb[3] - bb[1]) / 2 - bb[1]),
                   spec["title"], font=f_name, fill=ink_col, stroke_width=1, stroke_fill=ink_col)
            # Crisp thin horizontal black rule separating name & verdict
            rule_w = 186 if key == "BALTHASAR" else 118
            d.line([(cx - rule_w, spec["title_y"] + 28), (cx + rule_w, spec["title_y"] + 28)], fill=ink_col, width=3)
            # Dominant Matisse EB inverted black kanji verdict (承認 / 否定 / 侵入 / 警報)
            draw_eva_mincho(
                im, cx, spec["status_y"], status_txt, spec["status_sz"], ink_col,
                scale_x=0.72, stroke_width=2, align="center",
            )
        else:
            # Unvoted / deliberating wireframe core state
            d.polygon(poly, fill=(14, 10, 8, 255), outline=out_col, width=5)
            inner = _inset_poly(poly, cx, cy, 0.925)
            d.polygon(inner, outline=(86, 44, 14, 255), width=2)
            # Subtle diagonal hatch lines inside deliberating block
            d.text((cx - 86, spec["title_y"] - 56), spec["code"], font=f_code, fill=out_col)
            bb = d.textbbox((0, 0), spec["title"], font=f_name)
            tw = bb[2] - bb[0]
            d.text((cx - tw / 2 - bb[0], spec["title_y"] - (bb[3] - bb[1]) / 2 - bb[1]),
                   spec["title"], font=f_name, fill=out_col)
            draw_eva_mincho(
                im, cx, spec["status_y"], status_txt, 56, out_col,
                scale_x=0.74, stroke_width=1, align="center", glow=(out_col[0], out_col[1], out_col[2], 120),
            )

    # Central interlocking chamfered hexagonal MAGI junction node
    hub_poly = [
        (hub_cx - 32, hub_cy - 34), (hub_cx + 32, hub_cy - 34),
        (hub_cx + 52, hub_cy), (hub_cx + 32, hub_cy + 34),
        (hub_cx - 32, hub_cy + 34), (hub_cx - 52, hub_cy),
    ]
    d.polygon(hub_poly, fill=ink_void, outline=hub_color, width=5)
    d.polygon(_inset_poly(hub_poly, hub_cx, hub_cy, 0.80), outline=bus_color, width=2)
    f_hub = ImageFont.truetype(FONT_DISPLAY, 32)
    bb = d.textbbox((0, 0), "MAGI", font=f_hub)
    d.text((hub_cx - (bb[2] - bb[0]) / 2 - bb[0], hub_cy - (bb[3] - bb[1]) / 2 - bb[1]),
           "MAGI", font=f_hub, fill=hub_color)


def draw_eva_v3_footer_timer_block(
    im: Image.Image,
    d: ImageDraw.ImageDraw,
    mm_ss: str,
    cs_str: str,
    active_lamps: tuple[str, ...] = ("INTERNAL", "NORMAL"),
    timer_fg=(255, 118, 18, 255),
    timer_glow=(255, 68, 12, 165),
    wave_phase: float = 0.0,
    footer_note: str = "待機状態  //  素材未検出",
) -> None:
    """Authentic TV-EVA bottom telemetry (y=915..1238 @ 2x): left lamp stack + slanted split timer + slim wave."""
    sw = im.size[0]
    amber = (255, 126, 0, 255)
    amber_dim = (118, 56, 14, 255)
    cyan = (32, 226, 212, 255)
    green = (74, 246, 38, 255)
    crimson = (232, 25, 40, 255)
    ink = (7, 5, 4, 255)
    ghost_red = (46, 11, 8, 255)

    # Top thin divider bar with electric-cyan & amber status accents
    d.line([(34, 914), (sw - 34, 914)], fill=amber_dim, width=2)
    d.rectangle([34, 911, 148, 917], fill=amber)
    d.rectangle([156, 911, 214, 917], fill=cyan)

    # Left: compressed Mincho header "活動限界" / "内部電源" + 5 stacked micro indicator lamps
    d.rectangle([34, 932, 198, 964], fill=amber)
    draw_eva_mincho(im, 116, 948, "活動限界", 26, ink, scale_x=0.74, stroke_width=1, align="center")
    draw_eva_mincho(im, 214, 948, "内部電源  //  ACTIVE TIME REMAINING", 20, amber, scale_x=0.74, stroke_width=1, align="left")

    lamps = [
        ("INTERNAL", amber, (42, 22, 10, 255)),
        ("EXTERNAL", amber, (36, 20, 12, 255)),
        ("SLOW", amber, (36, 20, 12, 255)),
        ("NORMAL", green, (14, 34, 14, 255)),
        ("RACING", crimson, (40, 12, 14, 255)),
    ]
    f_lamp = _resolve_eva_mono_font(15, bold=True)
    ly = 980
    for name, lit_col, dim_col in lamps:
        is_on = name in active_lamps
        bg_c = lit_col if is_on else (16, 11, 9, 255)
        out_c = lit_col if is_on else dim_col
        txt_c = ink if is_on else (96, 62, 38, 255)
        d.rectangle([34, ly, 162, ly + 28], fill=bg_c, outline=out_c, width=2)
        d.rectangle([38, ly + 5, 45, ly + 23], fill=ink if is_on else dim_col)
        d.text((54, ly + 5), name, font=f_lamp, fill=txt_c)
        ly += 33

    # Right: Slanted authentic split-scale EVA countdown timer (large 04:59 + smaller bottom-aligned :99)
    d.rectangle([180, 978, sw - 34, 1142], fill=(11, 6, 5, 255), outline=amber_dim, width=2)
    draw_eva_timer_split(
        im, x_left=202, y_bottom=1122,
        mm_ss=mm_ss, cs_str=cs_str,
        main_w=56, main_h=114, main_t=11.5,
        sub_w=34, sub_h=68, sub_t=7.5,
        fg=timer_fg, ghost=ghost_red, glow=timer_glow, slant=-0.12,
    )

    # Bottom slim telemetry ribbon: subtle dual-harmonic wave (left) + Japanese Mincho footer note (right)
    d.line([(34, 1166), (sw - 34, 1166)], fill=amber_dim, width=2)
    wx0, wx1, w_mid = 38, 332, 1202
    pts1, pts2 = [], []
    for x in range(wx0, wx1, 4):
        ph = (x - wx0) * 0.052 + wave_phase
        y1 = w_mid - int(18 * math.sin(ph) + 5 * math.sin(ph * 2.0 - wave_phase * 0.5))
        y2 = w_mid - int(11 * math.sin(ph * 1.5 - wave_phase * 1.4))
        pts1.append((x, y1))
        pts2.append((x, y2))
    d.line(pts2, fill=(255, 126, 0, 180), width=2)
    d.line(pts1, fill=cyan, width=3)

    draw_eva_mincho(im, sw - 36, 1202, footer_note, 28, amber, scale_x=0.73, stroke_width=1, align="right")
    d.line([(34, 1236), (sw - 34, 1236)], fill=(64, 34, 14, 255), width=1)


# ============================================================================
# EVA v4: Ninebot Precision Instrument × MAGI Handheld Terminal Fusion Primitives
# ============================================================================

EVA_V4_BG = (5, 6, 8, 255)             # #050608 deep high-whitespace black
EVA_V4_AMBER = (255, 158, 27, 255)     # #FF9E1B warm amber-gold side bar & telemetry
EVA_V4_ORANGE = (255, 152, 24, 255)    # #FF9818 solid honeycomb amber-orange
EVA_V4_CYAN = (59, 232, 255, 255)      # #3BE8FF electric ice-cyan ready side bar
EVA_V4_LIME = (142, 232, 69, 255)      # #8EE845 MAGI passed hex green
EVA_V4_WAVE_GRN = (59, 240, 75, 255)   # #3BF04B bright green honeycomb sweep wave
EVA_V4_CRIMSON = (232, 25, 40, 255)    # #E81928 alert crimson
EVA_V4_COOL_WHT = (238, 245, 252, 255) # #EEF5FC cool-white precision 7-seg
EVA_V4_GHOST_COOL = (22, 26, 34, 255)  # subtle dark blue-gray unlit 7-seg ghost

# Sparse floating hollow background hexagons (cx, cy, radius, is_red, phase_offset) @ 2x (720x1280)
EVA_V4_FLOAT_HEXES_2X = (
    (112, 342, 26, False, 0.00),
    (608, 376, 22, True,  0.22),
    (96,  776, 20, True,  0.41),
    (618, 760, 28, False, 0.63),
    (152, 926, 34, False, 0.14),
    (564, 962, 24, True,  0.78),
    (362, 1020, 20, False, 0.52),
    (248, 1072, 17, True,  0.88),
    (496, 1076, 19, False, 0.31),
)


def _reg_hex_pts(cx: float, cy: float, r: float, pointy: bool = True) -> list[tuple[float, float]]:
    base_deg = -90.0 if pointy else 0.0
    return [
        (cx + r * math.cos(math.radians(base_deg + 60.0 * k)),
         cy + r * math.sin(math.radians(base_deg + 60.0 * k)))
        for k in range(6)
    ]


def draw_eva_side_bars(
    target: Image.Image,
    color_left,
    color_right=None,
    intensity: float = 1.0,
    y0: int = 140,
    y1: int = 1140,
) -> None:
    """Draw signature Ninebot-EVA left (x=14..24) & right (x=696..706) glowing vertical light bars @ 2x."""
    if color_right is None:
        color_right = color_left
    intensity = max(0.0, min(1.2, intensity))
    if intensity <= 0.01:
        return
    sw, sh = target.size
    glow_layer = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    core_layer = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow_layer, "RGBA")
    cd = ImageDraw.Draw(core_layer, "RGBA")

    bars = ((14, 24, color_left), (sw - 24, sw - 14, color_right))
    for x0, x1, col in bars:
        r, g, b = col[0], col[1], col[2]
        ga = min(255, int(195 * intensity))
        ca = min(255, int(255 * min(1.0, intensity)))
        gd.rounded_rectangle([x0 - 4, y0 - 4, x1 + 4, y1 + 4], radius=7, fill=(r, g, b, ga))
        cd.rounded_rectangle([x0, y0, x1, y1], radius=5, fill=(r, g, b, ca))
        # Crisp bright inner phosphor filament
        hi = (min(255, r + 90), min(255, g + 90), min(255, b + 90), min(255, int(210 * min(1.0, intensity))))
        cd.rounded_rectangle([x0 + 3, y0 + 10, x1 - 3, y1 - 10], radius=2, fill=hi)

    glow_soft = glow_layer.filter(ImageFilter.GaussianBlur(radius=14))
    glow_tight = glow_layer.filter(ImageFilter.GaussianBlur(radius=5))
    if target.mode != "RGBA":
        comp = target.convert("RGBA")
        comp.alpha_composite(glow_soft)
        comp.alpha_composite(glow_tight)
        comp.alpha_composite(core_layer)
        target.paste(comp.convert(target.mode))
    else:
        target.alpha_composite(glow_soft)
        target.alpha_composite(glow_tight)
        target.alpha_composite(core_layer)


def draw_eva_v4_edge_trim(im: Image.Image, d: ImageDraw.ImageDraw, accent_col=EVA_V4_AMBER) -> None:
    """Ultra-thin 12px top & bottom precision hazard trims + fine calibration hairlines @ 2x."""
    sw, sh = im.size
    void = (5, 6, 8, 255)
    dim_line = (44, 52, 66, 255)
    muted = (118, 132, 152, 255)
    f_micro = _resolve_eva_mono_font(14, bold=True)

    # Top 12px precision hazard band (y=8..20) + 1px instrument rule
    _draw_hazard_rgba(d, 38, 8, sw - 38, 20, 26, accent_col, void)
    d.line([(38, 24), (sw - 38, 24)], fill=dim_line, width=1)
    for gx in range(54, sw - 48, 36):
        th = 5 if ((gx - 54) // 36) % 4 == 0 else 2
        d.line([(gx, 24), (gx, 24 + th)], fill=(78, 88, 106, 255), width=1)
    d.text((42, 34), "NERV // MAGI-01", font=f_micro, fill=muted)
    d.text((sw - 178, 34), "UNIT.01 // V4.0", font=f_micro, fill=muted)

    # Bottom 12px precision hazard band (y=1260..1272) + 1px rule
    d.line([(38, sh - 26), (sw - 38, sh - 26)], fill=dim_line, width=1)
    _draw_hazard_rgba(d, 38, sh - 20, sw - 38, sh - 8, 26, accent_col, void)


def draw_eva_v4_floating_hexes(
    im: Image.Image,
    d: ImageDraw.ImageDraw,
    phase: float = 0.0,
    opacity: float = 1.0,
) -> None:
    """Sparse 2px hollow dark-amber (#7A3C08) & dark-crimson (#6B1218) breathing hexagons in deep black space."""
    if opacity <= 0.01:
        return
    ov = Image.new("RGBA", im.size, (0, 0, 0, 0))
    od = ImageDraw.Draw(ov, "RGBA")
    for hx, hy, hr, is_red, ph in EVA_V4_FLOAT_HEXES_2X:
        pulse = 0.45 + 0.55 * math.sin(2.0 * math.pi * (phase + ph))
        a = int(min(255, (120 + 135 * pulse) * opacity))
        base_col = (107, 18, 24) if is_red else (122, 60, 8)
        col = (
            min(255, int(base_col[0] * (0.85 + 0.45 * pulse))),
            min(255, int(base_col[1] * (0.85 + 0.45 * pulse))),
            min(255, int(base_col[2] * (0.85 + 0.45 * pulse))),
            a,
        )
        pts = _reg_hex_pts(hx, hy, hr, pointy=True)
        od.polygon(pts, outline=col, width=2)
    im.alpha_composite(ov)


def eva_v4_spiral_hex_cells(cx: float, cy: float, hex_r: float, gap: float = 5.0, rings: int = 3) -> list[tuple[float, float]]:
    """Return 37 (rings=3) or 19 (rings=2) hex centers ordered in an outward spiral wave."""
    pitch = hex_r + gap * 0.5
    raw: list[tuple[int, float, float, float]] = []
    for q in range(-rings, rings + 1):
        for r in range(-rings, rings + 1):
            s = -q - r
            dist = max(abs(q), abs(r), abs(s))
            if dist <= rings:
                px = cx + pitch * math.sqrt(3.0) * (q + r * 0.5)
                py = cy + pitch * 1.5 * r
                ang = math.atan2(py - cy, px - cx)
                raw.append((dist, ang, px, py))
    raw.sort(key=lambda item: (item[0], item[1]))
    return [(px, py) for _, _, px, py in raw]


def draw_eva_v4_dashboard_2x(
    mode: str = "active",
    mm_ss: str = "04:59",
    cs_str: str = "99",
    sync_val: float = 98.4,
    wave_phase: float = 0.0,
    hex_phase: float = 0.0,
    side_intensity: float = 1.0,
    digits_alpha: float = 1.0,
    banner_alpha: float = 1.0,
) -> Image.Image:
    """Render EVA v4 Ninebot Precision Instrument × MAGI Dashboard @ 2x (720x1280 RGBA).

    mode='standby_locked': Amber side bars, hollow P hex, dimmed background digits, centered diagonal hazard '待機中' banner.
    mode='active': Electric ice-cyan side bars, solid amber A hex + 3 glowing green M1/B2/C3 hexes, giant cool-white slanted 04:59:99.
    """
    sw, sh = W * 2, H * 2
    im = Image.new("RGBA", (sw, sh), EVA_V4_BG)
    d = ImageDraw.Draw(im, "RGBA")

    is_active = (mode == "active")
    side_col = EVA_V4_CYAN if is_active else EVA_V4_AMBER
    trim_col = EVA_V4_AMBER

    # 1. Ultra-thin top & bottom precision hazard trims + subtle dark floating hollow hexagons
    draw_eva_v4_edge_trim(im, d, accent_col=trim_col)
    draw_eva_v4_floating_hexes(im, d, phase=hex_phase, opacity=1.0 if is_active else 0.55)

    # 2. Top precision telemetry strip (y=88..258 @ 2x):
    #    Left: Amber '98%' + segmented green->amber energy bar
    #    Right: Mode hexagon ('P' hollow + '0.0' when locked, solid amber 'A' + 3 mini green hexes M1/B2/C3 when active)
    f_mono_sm = _resolve_eva_mono_font(16, bold=True)
    f_mono_md = _resolve_eva_mono_font(22, bold=True)
    f_bebas_lg = ImageFont.truetype(FONT_DISPLAY, 56)
    f_bebas_md = ImageFont.truetype(FONT_DISPLAY, 40)

    # Left battery/sync energy module
    draw_7seg_str(
        im, 58, 102, "98%",
        digit_w=24, digit_h=44, thick=5.0,
        fg=EVA_V4_AMBER, ghost=(36, 22, 10, 255), gap=6, align="left",
        glow=(255, 152, 24, 95), slant=-0.10,
    )
    d.text((58, 154), "INTERNAL PWR", font=f_mono_sm, fill=(138, 150, 168, 255))
    # 12 fine segmented bars transitioning lime-green -> warm amber
    seg_x = 58
    seg_y = 180
    for idx in range(12):
        frac = idx / 11.0
        scol = (
            int(142 + (255 - 142) * frac),
            int(232 + (152 - 232) * frac),
            int(69 + (24 - 69) * frac),
            255,
        )
        if idx == 11:
            scol = (40, 44, 54, 255)
        d.rectangle([seg_x + idx * 17, seg_y, seg_x + idx * 17 + 12, seg_y + 18], fill=scol)
    d.line([(58, 212), (264, 212)], fill=(48, 56, 70, 255), width=1)
    d.text((58, 220), "MAGI BUS // NOMINAL", font=f_mono_sm, fill=(92, 108, 130, 255))

    # Right hexagonal mode badge
    hx, hy = 594, 148
    if is_active:
        pts_mode = _reg_hex_pts(hx, hy, 44, pointy=True)
        d.polygon(pts_mode, fill=EVA_V4_ORANGE, outline=(255, 210, 110, 255), width=2)
        bb = d.textbbox((0, 0), "A", font=f_bebas_lg)
        d.text((hx - (bb[2] - bb[0]) / 2 - bb[0], hy - (bb[3] - bb[1]) / 2 - bb[1] - 2),
               "A", font=f_bebas_lg, fill=EVA_V4_BG)
        d.text((502, 124), "ACTIVE", font=f_mono_sm, fill=EVA_V4_CYAN)
        d.text((494, 150), "MAGI", font=f_mono_md, fill=EVA_V4_COOL_WHT)
        # 3 glowing mini green hex lamps underneath: M1, B2, C3
        f_mini = _resolve_eva_mono_font(13, bold=True)
        for idx, (mx, lbl) in enumerate(((534, "M1"), (594, "B2"), (654, "C3"))):
            my = 228
            d.polygon(_reg_hex_pts(mx, my, 22, pointy=True), fill=EVA_V4_LIME, outline=(210, 255, 165, 255), width=1)
            mb = d.textbbox((0, 0), lbl, font=f_mini)
            d.text((mx - (mb[2] - mb[0]) / 2 - mb[0], my - (mb[3] - mb[1]) / 2 - mb[1]),
                   lbl, font=f_mini, fill=EVA_V4_BG)
    else:
        pts_mode = _reg_hex_pts(hx, hy, 44, pointy=True)
        d.polygon(pts_mode, fill=(10, 12, 16, 255), outline=EVA_V4_AMBER, width=3)
        bb = d.textbbox((0, 0), "P", font=f_bebas_lg)
        d.text((hx - (bb[2] - bb[0]) / 2 - bb[0], hy - (bb[3] - bb[1]) / 2 - bb[1] - 2),
               "P", font=f_bebas_lg, fill=EVA_V4_AMBER)
        draw_eva_mincho(im, 526, 134, "待機", 24, EVA_V4_AMBER, scale_x=0.76, stroke_width=0, align="right")
        draw_7seg_str(
            im, 526, 154, "0.0",
            digit_w=17, digit_h=30, thick=3.5,
            fg=EVA_V4_COOL_WHT, ghost=EVA_V4_GHOST_COOL, gap=4, align="right", slant=-0.10,
        )
        # 3 dimmed mini outline hexes
        for mx in (534, 594, 654):
            d.polygon(_reg_hex_pts(mx, 228, 22, pointy=True), outline=(66, 74, 88, 255), width=2)

    # 3. Centerpiece: Giant cool-white slanted precision 7-segment display (04:59 + :99)
    #    Generous pure-black breathing room around y=340..840
    if digits_alpha > 0.02:
        fg_c = (
            int(5 + (EVA_V4_COOL_WHT[0] - 5) * digits_alpha),
            int(6 + (EVA_V4_COOL_WHT[1] - 6) * digits_alpha),
            int(8 + (EVA_V4_COOL_WHT[2] - 8) * digits_alpha),
            255,
        )
        gh_c = (
            int(5 + (EVA_V4_GHOST_COOL[0] - 5) * digits_alpha),
            int(6 + (EVA_V4_GHOST_COOL[1] - 6) * digits_alpha),
            int(8 + (EVA_V4_GHOST_COOL[2] - 8) * digits_alpha),
            255,
        )
        gl_c = (180, 232, 255, int(108 * digits_alpha)) if is_active else None

        # Subtle precision top & bottom framing hairlines around the huge numeric zone
        d.line([(96, 474), (624, 474)], fill=(34, 42, 54, 255), width=1)
        d.rectangle([96, 472, 140, 476], fill=side_col)
        d.rectangle([580, 472, 624, 476], fill=EVA_V4_AMBER)
        d.text((152, 450), "ACTIVITY LIMIT // INTERNAL", font=f_mono_sm, fill=(108, 122, 142, 255))

        draw_eva_timer_split(
            im, x_left=74, y_bottom=682,
            mm_ss=mm_ss, cs_str=cs_str,
            main_w=82, main_h=178, main_t=13.5,
            sub_w=42, sub_h=92, sub_t=7.5,
            fg=fg_c, ghost=gh_c, glow=gl_c, slant=-0.10,
        )

        # Ultra-thin telemetry readout beneath main numerals: SYNC // 98.4%
        d.line([(96, 720), (624, 720)], fill=(34, 42, 54, 255), width=1)
        if is_active:
            d.text((104, 738), "SYNC RATIO", font=f_mono_sm, fill=(116, 134, 156, 255))
            draw_7seg_str(
                im, 616, 734, f"{sync_val:04.1f}%",
                digit_w=19, digit_h=34, thick=4.0,
                fg=EVA_V4_CYAN, ghost=(12, 34, 42, 255), gap=5, align="right",
                glow=(59, 232, 255, 95), slant=-0.10,
            )

    # 4. If standby_locked (Act 4): Full-width diagonal amber-black hazard banner + centered '待機中' plate
    if not is_active and banner_alpha > 0.02:
        b_ov = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
        bd = ImageDraw.Draw(b_ov, "RGBA")
        by0, by1 = 562, 698
        _draw_hazard_rgba(bd, 28, by0, sw - 28, by1, 56, EVA_V4_AMBER, (8, 8, 10, 255))
        bd.rectangle([28, by0 - 3, sw - 28, by0], fill=EVA_V4_AMBER)
        bd.rectangle([28, by1, sw - 28, by1 + 3], fill=EVA_V4_AMBER)
        # Centered crisp black nameplate with 2px white frame
        px0, py0, px1, py1 = 166, by0 + 10, sw - 166, by1 - 10
        bd.rectangle([px0, py0, px1, py1], fill=(5, 6, 8, 255), outline=EVA_V4_COOL_WHT, width=3)
        draw_eva_mincho(b_ov, sw // 2, (py0 + py1) // 2 - 11, "待機中", 68, EVA_V4_COOL_WHT, scale_x=0.74, stroke_width=2, align="center", glow=(255, 255, 255, 85))
        f_sub = _resolve_eva_mono_font(16, bold=True)
        sb = bd.textbbox((0, 0), "MAGI STANDBY", font=f_sub)
        bd.text((sw // 2 - (sb[2] - sb[0]) / 2 - sb[0], py1 - 26), "MAGI STANDBY", font=f_sub, fill=EVA_V4_AMBER)
        if banner_alpha < 0.99:
            a_ch = b_ov.split()[3].point(lambda a: int(a * banner_alpha))
            b_ov.putalpha(a_ch)
        im.alpha_composite(b_ov)

    # 5. Clean minimalist bottom telemetry (y=1142..1234 @ 2x): slim dual-harmonic wave + 待機状態 // 素材未検出
    d.line([(54, 1146), (sw - 54, 1146)], fill=(34, 42, 54, 255), width=1)
    wx0, wx1, w_mid = 58, 326, 1194
    pts1, pts2 = [], []
    for x in range(wx0, wx1, 4):
        ph = (x - wx0) * 0.052 + wave_phase
        y1 = w_mid - int(15 * math.sin(ph) + 4 * math.sin(ph * 2.0 - wave_phase * 0.5))
        y2 = w_mid - int(9 * math.sin(ph * 1.45 - wave_phase * 1.3))
        pts1.append((x, y1))
        pts2.append((x, y2))
    d.line(pts2, fill=(255, 152, 24, 165), width=2)
    d.line(pts1, fill=side_col, width=2)
    draw_eva_mincho(im, sw - 58, 1194, "待機状態  //  素材未検出", 26, EVA_V4_COOL_WHT if is_active else EVA_V4_AMBER, scale_x=0.74, stroke_width=0, align="right")

    # 6. Signature glowing left & right vertical side light bars
    draw_eva_side_bars(im, side_col, side_col, intensity=side_intensity)
    return im


def draw_eva_green_hex_wave_wipe(
    before_rgba: Image.Image,
    after_rgba: Image.Image,
    progress: float,
    band_w: float = 170.0,
) -> Image.Image:
    """Signature Ninebot-EVA ~170px bright neon-green (#3BF04B) honeycomb wave sweeping left-to-right."""
    sw, sh = before_rgba.size
    p = max(0.0, min(1.0, progress))
    wave_cx = -band_w * 0.65 + p * (sw + band_w * 1.3)

    # Smooth horizontal split mask: left of wave_cx = after_rgba, right = before_rgba
    split_x = int(round(wave_cx))
    if split_x <= 0:
        base = before_rgba.copy()
    elif split_x >= sw:
        base = after_rgba.copy()
    else:
        base = before_rgba.copy()
        base.paste(after_rgba.crop((0, 0, split_x, sh)), (0, 0))

    # Draw luminous honeycomb wave band centered at wave_cx
    wave_ov = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    wd = ImageDraw.Draw(wave_ov, "RGBA")
    hex_r = 30.0
    dx = hex_r * 1.5
    dy = hex_r * math.sqrt(3.0)
    half_b = band_w * 0.55

    col_min = max(-1, int((wave_cx - half_b - hex_r) / dx) - 1)
    col_max = min(int(sw / dx) + 2, int((wave_cx + half_b + hex_r) / dx) + 2)
    rows = int(sh / dy) + 3

    for col in range(col_min, col_max):
        cx = col * dx
        for row in range(-1, rows):
            cy = row * dy + (dy * 0.5 if (col % 2) else 0.0)
            # Subtle organic wave curvature along vertical axis
            curve = 22.0 * math.sin(cy * 0.0085 + p * 3.0)
            dist = abs((cx - (wave_cx + curve)))
            if dist > half_b:
                continue
            strength = max(0.0, 1.0 - dist / half_b)
            pts = _reg_hex_pts(cx, cy, hex_r - 2.5, pointy=False)
            if strength > 0.38:
                fill_a = int(235 * ((strength - 0.25) / 0.75))
                fill_c = (
                    int(59 + 110 * (strength ** 2)),
                    min(255, int(240 + 15 * strength)),
                    int(75 + 90 * (strength ** 2)),
                    min(245, fill_a),
                )
                wd.polygon(pts, fill=fill_c, outline=(195, 255, 195, min(255, int(255 * strength))), width=2)
            else:
                out_a = int(225 * (strength / 0.38))
                wd.polygon(pts, outline=(59, 240, 75, out_a), width=3)

    # Soft green phosphor halo along the sweeping honeycomb wave
    halo = wave_ov.filter(ImageFilter.GaussianBlur(radius=9))
    base.alpha_composite(halo)
    base.alpha_composite(wave_ov)
    return base


def build_eva_standby_src(out_path: Path | None = None) -> Image.Image:
    """Pure procedural 2x (720x1280 -> 360x640) EVA v4 Ninebot Precision × MAGI Active Standby Screen."""
    im_2x = draw_eva_v4_dashboard_2x(
        mode="active", mm_ss="04:59", cs_str="99", sync_val=98.4,
        wave_phase=0.0, hex_phase=0.0, side_intensity=1.0,
    )
    out_2x = apply_crt_phosphor_bloom(im_2x, bloom_weight=0.28, chroma_px=0, scan_alpha=8)
    out_rgb = out_2x.resize((W, H), Image.Resampling.LANCZOS)
    if out_path is not None:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_rgb.save(out_path, "JPEG", quality=92, optimize=True)
    return out_rgb


def build_eva_egg_src(out_path: Path | None = None) -> Image.Image:
    """Pure procedural 2x (720x1280 -> 360x640) EVA v4 Emergency All-Red MAGI Triad + Crimson Side Bars."""
    sw, sh = W * 2, H * 2
    im = Image.new("RGBA", (sw, sh), (14, 3, 4, 255))
    d = ImageDraw.Draw(im, "RGBA")

    crimson = EVA_V4_CRIMSON
    bright_red = (255, 52, 42, 255)
    amber = (255, 126, 0, 255)
    ink = (5, 3, 3, 255)
    white = (255, 242, 232, 255)

    # Crimson hexagonal emergency honeycomb backdrop
    _draw_hex_grid(d, sw, sh, 46.0, outline=(124, 16, 22, 255), fill=(22, 4, 6, 255), line_w=3)
    draw_eva_crt_backdrop(im, d, alert_red=True)

    # Top emergency header (extreme scale contrast)
    _draw_hazard_rgba(d, 0, 0, sw, 26, 44, crimson, ink)
    d.rectangle([38, 42, 212, 122], fill=crimson, outline=bright_red, width=3)
    draw_eva_mincho(im, 125, 82, "極秘警報", 48, ink, scale_x=0.72, stroke_width=2, align="center")
    draw_eva_mincho(im, 38, 192, "MAGI", 100, crimson, scale_x=0.76, stroke_width=2, align="left", glow=(255, 32, 32, 160))

    d.line([(348, 42), (348, 242)], fill=crimson, width=3)
    for idx, txt in enumerate((
        "コード : 666 // 緊急封鎖",
        "ファイル : MAGI_ALERT",
        "優先順位 : 最高警報",
        "第参新東京市 非常事態宣言",
        "パターン青 // 侵入検知",
        "全系統即時ロック発動",
    )):
        draw_eva_mincho(im, 362, 58 + idx * 30, txt, 20, bright_red if idx % 2 == 0 else white, scale_x=0.76, stroke_width=0, align="left")

    # Giant 3-polygon MAGI triad flipped ALL SOLID CRIMSON (#E81928) with giant inverted black 否定 / 侵入 / 警報
    egg_states = {
        "BALTHASAR": {"solid": True, "fill": crimson, "outline": bright_red, "ink": ink, "status": "否定"},
        "MELCHIOR":  {"solid": True, "fill": crimson, "outline": bright_red, "ink": ink, "status": "侵入"},
        "CASPER":    {"solid": True, "fill": crimson, "outline": bright_red, "ink": ink, "status": "警報"},
    }
    draw_magi_triad_fullscreen(im, d, egg_states, hub_color=bright_red, bus_color=crimson)

    # Full-width black emergency slash across center cutting over the triad: 緊急事態 + MAGI 決議：否決
    d.rectangle([28, 474, sw - 28, 696], fill=(10, 2, 3, 255))
    d.rectangle([28, 474, sw - 28, 484], fill=bright_red)
    d.rectangle([28, 686, sw - 28, 696], fill=bright_red)
    d.rectangle([28, 488, sw - 28, 492], fill=amber)
    d.rectangle([28, 678, sw - 28, 682], fill=amber)
    draw_eva_mincho(im, sw // 2, 558, "緊急事態", 136, bright_red, scale_x=0.70, stroke_width=2, align="center", glow=(255, 28, 24, 210))
    draw_eva_mincho(im, sw // 2, 646, "MAGI 決議：否決", 48, white, scale_x=0.74, stroke_width=1, align="center", glow=(255, 56, 36, 150))

    # Bottom blazing red slanted 00:00:00 timer + RACING lamp lit
    draw_eva_v3_footer_timer_block(
        im, d, mm_ss="00:00", cs_str="00",
        active_lamps=("INTERNAL", "RACING"),
        timer_fg=(255, 36, 28, 255),
        timer_glow=(255, 24, 24, 210),
        wave_phase=1.3,
        footer_note="全系統封鎖  //  EMERGENCY",
    )
    _draw_hazard_rgba(d, 0, sh - 26, sw, sh, 44, crimson, ink)

    # Signature crimson glowing vertical side light bars matching EVA v4 design language
    draw_eva_side_bars(im, crimson, crimson, intensity=1.05)

    out_2x = apply_crt_phosphor_bloom(im, bloom_weight=0.42, chroma_px=2, scan_alpha=10)
    out_rgb = out_2x.resize((W, H), Image.Resampling.LANCZOS)
    if out_path is not None:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_rgb.save(out_path, "JPEG", quality=90, optimize=True)
    return out_rgb


def gen_eva_boot_logo(out_png: Path) -> None:
    """Render 300x300 transparent RGBA minimalist 19-cell amber honeycomb core + MAGI-01 & 起動 (2x supersampled)."""
    sz = 600
    im = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    d = ImageDraw.Draw(im, "RGBA")
    cx, cy = sz // 2, sz // 2

    amber = EVA_V4_ORANGE
    amber_hi = (255, 206, 108, 255)
    cyan = EVA_V4_CYAN
    ink = EVA_V4_BG
    white = EVA_V4_COOL_WHT

    # Refined deep-black octagonal backing with crisp cyan & amber dual-edge trim
    outer_poly = _eva_bevel_poly(cx, cy, 556, 556, cut=74)
    d.polygon(outer_poly, fill=(5, 6, 8, 244), outline=amber, width=5)
    d.polygon(_eva_bevel_poly(cx, cy, 532, 532, cut=66), outline=cyan, width=2)

    # Left & right mini glowing cyan/amber accent bars inside emblem
    d.rounded_rectangle([42, 168, 52, 432], radius=4, fill=cyan)
    d.rounded_rectangle([sz - 52, 168, sz - 42, 432], radius=4, fill=cyan)

    # 19-cell (radius 2 rings) solid amber-orange honeycomb array centered slightly upper
    cells = eva_v4_spiral_hex_cells(cx, cy - 32, hex_r=44.0, gap=6.0, rings=2)
    for idx, (px, py) in enumerate(cells):
        pts = _reg_hex_pts(px, py, 41.0, pointy=True)
        # Center 7 cells brighter warm gold-amber, outer 12 rich amber-orange
        c_fill = (255, 174, 48, 255) if idx < 7 else amber
        d.polygon(pts, fill=c_fill, outline=amber_hi, width=2)

    # Recessed dark nameplate band across center of honeycomb for ultra-sharp '起動' + 'MAGI-01'
    d.rectangle([108, cy - 86, sz - 108, cy + 44], fill=(5, 6, 8, 246), outline=cyan, width=3)
    d.rectangle([108, cy - 86, 120, cy + 44], fill=amber)
    d.rectangle([sz - 120, cy - 86, sz - 108, cy + 44], fill=amber)
    draw_eva_mincho(im, cx, cy - 22, "起動", 92, white, scale_x=0.74, stroke_width=2, align="center", glow=(238, 245, 252, 120))

    # Compact bottom telemetry plate: MAGI-01
    d.rectangle([160, cy + 166, sz - 160, cy + 216], fill=(10, 12, 16, 255), outline=amber, width=2)
    f_tag = _resolve_eva_mono_font(28, bold=True)
    tb = d.textbbox((0, 0), "MAGI-01", font=f_tag)
    d.text((cx - (tb[2] - tb[0]) / 2 - tb[0], cy + 191 - (tb[3] - tb[1]) / 2 - tb[1]),
           "MAGI-01", font=f_tag, fill=cyan)

    out_im = im.resize((300, 300), Image.Resampling.LANCZOS)
    out_im.save(out_png, "PNG", optimize=True)


def gen_eva_quick_intro(base: Image.Image):
    """36-frame (1.20s @ 30fps, 2x supersampled) v4 quick 3-beat: orange hex gather -> giant 起動 -> green hex wave wipe."""
    del base
    sw, sh = W * 2, H * 2
    cells = eva_v4_spiral_hex_cells(sw * 0.5, sh * 0.49, hex_r=44.0, gap=6.0, rings=3)
    active_end = draw_eva_v4_dashboard_2x(
        mode="active", mm_ss="04:59", cs_str="99", sync_val=98.4,
        wave_phase=0.0, hex_phase=0.0, side_intensity=1.0,
    )
    total = 36

    def render_kidou_2x(alpha: float = 1.0) -> Image.Image:
        fr = Image.new("RGBA", (sw, sh), EVA_V4_BG)
        fd = ImageDraw.Draw(fr, "RGBA")
        draw_eva_v4_edge_trim(fr, fd, accent_col=EVA_V4_AMBER)
        draw_eva_side_bars(fr, EVA_V4_AMBER, EVA_V4_AMBER, intensity=alpha)
        c_w = (
            int(5 + (EVA_V4_COOL_WHT[0] - 5) * alpha),
            int(6 + (EVA_V4_COOL_WHT[1] - 6) * alpha),
            int(8 + (EVA_V4_COOL_WHT[2] - 8) * alpha),
            255,
        )
        draw_eva_mincho(fr, sw // 2, 576, "起動", 156, c_w, scale_x=0.72, stroke_width=2, align="center", glow=(238, 245, 252, int(115 * alpha)))
        draw_eva_mincho(fr, 286, 720, "特務機関 NERV", 28, (205, 214, 228, int(255 * alpha)), scale_x=0.76, stroke_width=0, align="right")
        fd.rectangle([310, 702, 466, 738], fill=EVA_V4_ORANGE)
        f_m = _resolve_eva_mono_font(22, bold=True)
        mb = fd.textbbox((0, 0), "MAGI-01", font=f_m)
        fd.text((388 - (mb[2] - mb[0]) / 2 - mb[0], 720 - (mb[3] - mb[1]) / 2 - mb[1]), "MAGI-01", font=f_m, fill=EVA_V4_BG)
        return fr

    kidou_full = render_kidou_2x(1.0)

    for f in range(total):
        if f < 12:
            # Beat 1 (0..11f): rapid spiral orange honeycomb assembly
            p = (f + 1) / 12.0
            fr = Image.new("RGBA", (sw, sh), EVA_V4_BG)
            fd = ImageDraw.Draw(fr, "RGBA")
            draw_eva_v4_edge_trim(fr, fd, accent_col=EVA_V4_AMBER)
            draw_eva_side_bars(fr, EVA_V4_AMBER, EVA_V4_AMBER, intensity=0.45 + 0.55 * p)
            lit_n = min(len(cells), int(round(ease_out_cubic(p) * len(cells))))
            for px, py in cells[:lit_n]:
                fd.polygon(_reg_hex_pts(px, py, 41.0, pointy=True), fill=EVA_V4_ORANGE, outline=(255, 206, 110, 255), width=2)
            rgb = apply_crt_phosphor_bloom(fr, bloom_weight=0.34, chroma_px=0, scan_alpha=8)
        elif f < 22:
            # Beat 2 (12..21f): pure black giant white '起動'
            p = min(1.0, (f - 11) / 4.0)
            fr = render_kidou_2x(p)
            rgb = apply_crt_phosphor_bloom(fr, bloom_weight=0.28, chroma_px=0, scan_alpha=8)
        else:
            # Beat 3 (22..35f): bright green honeycomb wave wipes from '起動' into v4 active dashboard
            p = (f - 22) / float(total - 1 - 22)
            fr = draw_eva_green_hex_wave_wipe(kidou_full, active_end, p, band_w=170.0)
            rgb = apply_crt_phosphor_bloom(fr, bloom_weight=0.30, chroma_px=0, scan_alpha=8)
        yield rgb.resize((W, H), Image.Resampling.LANCZOS).tobytes()


def gen_eva_intro(base: Image.Image):
    """Fallback intro (superseded by 9.6s ceremony in gen_startup_ceremonies.py)."""
    dark = Image.new("RGB", (W, H), (5, 6, 8))
    total = 75
    for f in range(total):
        t = f / float(total - 1)
        reveal = ease_in_out(min(1.0, max(0.0, (t - 0.08) / 0.78)))
        frame = Image.blend(dark, base, reveal)
        yield frame.tobytes()


def gen_eva_loop(base: Image.Image):
    """90f @ 30fps seamless v4 loop: live ticking :99..:00, breathing cyan side bars, pulsing hollow hexes & flowing wave."""
    del base
    total = 90
    for f in range(total):
        t = f / float(total)
        cs = 99 - ((f * 99) // total)
        side_breath = 0.86 + 0.18 * math.sin(2.0 * math.pi * t)
        sync_val = 98.4 + 0.3 * math.sin(2.0 * math.pi * t)
        im_2x = draw_eva_v4_dashboard_2x(
            mode="active",
            mm_ss="04:59",
            cs_str=f"{cs:02d}",
            sync_val=sync_val,
            wave_phase=2.0 * math.pi * t * 2.0,
            hex_phase=t,
            side_intensity=side_breath,
        )
        out_2x = apply_crt_phosphor_bloom(im_2x, bloom_weight=0.28, chroma_px=0, scan_alpha=8)
        yield out_2x.resize((W, H), Image.Resampling.LANCZOS).tobytes()


IMAGE_THEMES = [
    {
        "key": "rhine",
        "theme_index": 0,
        "theme_name": "莱茵生命 · Rhine Lab",
        "egg_name": "克丽斯腾",
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a01",
        "name": "待机 · 莱茵生命",
        "desc": "莱茵生命主题高清待机空素材",
        "intro_fn": gen_rhine_intro,
        "loop_fn": gen_rhine_loop,
        "intro_crf": 24,
        "loop_crf": 24,
    },
    {
        "key": "endfield",
        "theme_index": 2,
        "theme_name": "终末地 · Endfield",
        "egg_name": "佩丽卡",
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a03",
        "name": "待机 · 终末地",
        "desc": "终末地主题高清待机空素材",
        "intro_fn": gen_endfield_intro,
        "loop_fn": gen_endfield_loop,
        "intro_crf": 24,
        "loop_crf": 24,
    },
    {
        "key": "starrail",
        "theme_index": 3,
        "theme_name": "崩坏·星穹铁道 · Star Rail",
        "egg_name": "开拓星神",
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a04",
        "name": "待机 · 星穹铁道",
        "desc": "星穹铁道主题高清待机空素材",
        "intro_fn": gen_starrail_intro,
        "loop_fn": gen_starrail_loop,
        "intro_crf": 24,
        "loop_crf": 24,
    },
    {
        "key": "zzz",
        "theme_index": 4,
        "theme_name": "绝区零 · ZZZ",
        "egg_name": "挽昼",
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a05",
        "name": "待机 · 绝区零",
        "desc": "绝区零主题高清待机空素材",
        "intro_fn": gen_zzz_intro,
        "loop_fn": gen_zzz_loop,
        "intro_crf": 25,
        "loop_crf": 25,
    },
    {
        "key": "genshin",
        "theme_index": 5,
        "theme_name": "原神 · Genshin",
        "egg_name": "天理维系者",
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a06",
        "name": "待机 · 原神",
        "desc": "原神主题高清待机空素材",
        "intro_fn": gen_genshin_intro,
        "loop_fn": gen_genshin_loop,
        "intro_crf": 24,
        "loop_crf": 24,
    },
    {
        "key": "eva",
        "theme_index": 6,
        "theme_name": "新世纪福音战士 · NERV",
        "egg_name": "MAGI 紧急警告",
        "uuid": "3de46ad7-11a1-4eda-bb64-a692f5873a07",
        "name": "待机 · MAGI 终端",
        "desc": "新世纪福音战士 NERV / MAGI 手持战术终端高清待机空素材",
        "standby_src_fn": build_eva_standby_src,
        "egg_src_fn": build_eva_egg_src,
        "intro_fn": gen_eva_intro,
        "loop_fn": gen_eva_loop,
        "boot_logo_fn": gen_eva_boot_logo,
        "quick_intro_fn": gen_eva_quick_intro,
        "intro_crf": 24,
        "loop_crf": 24,
    },
]


def generate_image_theme(spec: dict):
    key = spec["key"]
    src_path = SRC_ROOT / f"{key}.jpg"
    egg_src = SRC_ROOT / f"{key}_egg.jpg"
    if "standby_src_fn" in spec:
        spec["standby_src_fn"](src_path)
    if "egg_src_fn" in spec:
        spec["egg_src_fn"](egg_src)
    if not src_path.exists():
        raise FileNotFoundError(f"Missing archived source image: {src_path}")
    if not egg_src.exists():
        raise FileNotFoundError(f"Missing archived easter egg image: {egg_src}")

    pack_dir = PACKS_ROOT / key
    pack_dir.mkdir(parents=True, exist_ok=True)

    base = Image.open(src_path).convert("RGB").resize((W, H), Image.Resampling.LANCZOS)
    intro_jpg = pack_dir / "intro.jpg"
    base.save(intro_jpg, "JPEG", quality=90, optimize=True)

    egg_dst = pack_dir / "easter_egg.jpg"
    egg_im = Image.open(egg_src).convert("RGB")
    if egg_im.size != (W, H):
        egg_im = egg_im.resize((W, H), Image.Resampling.LANCZOS)
    egg_im.save(egg_dst, "JPEG", quality=88, optimize=True)

    intro_mp4 = pack_dir / "intro.mp4"
    loop_mp4 = pack_dir / "loop.mp4"
    encode_raw_frames(intro_mp4, spec["intro_fn"](base), crf=spec["intro_crf"], gop=75)
    encode_raw_frames(loop_mp4, spec["loop_fn"](base), crf=spec["loop_crf"], gop=90)
    if "boot_logo_fn" in spec:
        spec["boot_logo_fn"](pack_dir / "boot_logo.png")
    if "quick_intro_fn" in spec:
        encode_raw_frames(pack_dir / "quick_intro.mp4", spec["quick_intro_fn"](base), crf=24, gop=36)

    write_epconfig(
        pack_dir,
        uuid=spec["uuid"],
        name=spec["name"],
        desc=spec["desc"],
        bg_hex="#000000",
        trans_img="easter_egg.jpg",
        trans_dur=200000,
    )
    write_theme_meta(pack_dir, key, spec["theme_name"], spec["theme_index"], spec["egg_name"])

    print(
        f"[theme_packs/{key}] intro.jpg={intro_jpg.stat().st_size} B, "
        f"easter_egg.jpg={egg_dst.stat().st_size} B, "
        f"intro.mp4={intro_mp4.stat().st_size} B, "
        f"loop.mp4={loop_mp4.stat().st_size} B"
    )


def main():
    ap = argparse.ArgumentParser(description="Generate ArkEPass theme packs")
    ap.add_argument("--only", default="", help="Only generate one theme id (e.g. eva)")
    args = ap.parse_args()
    only = args.only.strip().lower()

    # Clean redundant assets/fallback/<non-prts> directories so only PRTS stays in ROMFS tree
    for stale_key in ("rhine", "endfield", "starrail", "zzz", "genshin", "eva"):
        stale_dir = FALLBACK_ROOT / stale_key
        if stale_dir.exists():
            shutil.rmtree(stale_dir)
            print(f"[clean] removed redundant {stale_dir}")

    if not only or only == "prts":
        generate_prts()
    for spec in IMAGE_THEMES:
        if only and spec["key"] != only:
            continue
        generate_image_theme(spec)


if __name__ == "__main__":
    main()
