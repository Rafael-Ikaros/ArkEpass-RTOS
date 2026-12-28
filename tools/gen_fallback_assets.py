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
import json
import math
import os
import shutil
import subprocess
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFont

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
    p.write_text(json.dumps(cfg, ensure_ascii=False, indent=4) + "\n", encoding="utf-8")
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
    p.write_text(json.dumps(meta, ensure_ascii=False, indent=4) + "\n", encoding="utf-8")
    return p


# ============================================================================
# 1. PRTS (100% original dark-teal topographic assets + logo patch + Priestess egg)
# ============================================================================

def build_prts_logo_overlay_360() -> Image.Image:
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

    draw = ImageDraw.Draw(ov_2x)
    f_big = ImageFont.truetype(FONT_DISPLAY, 72)
    f_rtos = ImageFont.truetype(FONT_DISPLAY, 30)
    accent_gold = (255, 224, 130, 255)
    accent_cyan = (35, 173, 229, 255)

    draw.rectangle([38, 36, 46, 108], fill=accent_gold)
    tx, ty = 58, 36
    draw.text((tx, ty), "ARKEPASS", font=f_big, fill=accent_gold)
    bb = draw.textbbox((tx, ty), "ARKEPASS", font=f_big)
    bx0 = bb[2] + 10
    by0 = bb[1] + 2
    rb = draw.textbbox((0, 0), "RTOS", font=f_rtos)
    bw = (rb[2] - rb[0]) + 16
    bh = (rb[3] - rb[1]) + 10
    draw.rectangle([bx0, by0, bx0 + bw, by0 + bh], fill=accent_cyan)
    draw.text((bx0 + 8 - rb[0], by0 + 5 - rb[1]), "RTOS", font=f_rtos, fill=(10, 14, 20, 255))
    draw.line([(58, 120), (bb[2] - 8, 120), (bb[2] + 6, 106), (bx0 + bw - 8, 106)], fill=accent_gold, width=2)
    draw.ellipse([bx0 + bw - 8, 101, bx0 + bw + 2, 111], outline=accent_gold, width=2)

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
]


def generate_image_theme(spec: dict):
    key = spec["key"]
    src_path = SRC_ROOT / f"{key}.jpg"
    egg_src = SRC_ROOT / f"{key}_egg.jpg"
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
    # Clean redundant assets/fallback/<non-prts> directories so only PRTS stays in ROMFS tree
    for stale_key in ("rhine", "endfield", "starrail", "zzz", "genshin"):
        stale_dir = FALLBACK_ROOT / stale_key
        if stale_dir.exists():
            shutil.rmtree(stale_dir)
            print(f"[clean] removed redundant {stale_dir}")

    generate_prts()
    for spec in IMAGE_THEMES:
        generate_image_theme(spec)


if __name__ == "__main__":
    main()
