#!/usr/bin/env python3
"""
ArkEPass RTOS — Lilith 60 FPS Spine-to-LPK1 Offline Baker (Pure Stdlib + ffmpeg + Edge/Chrome)

Zero external pip dependencies. Renders deterministic 60 FPS WebGL frames from a
Lilith_Spine_Package directory using local headless Microsoft Edge / Google Chrome,
encodes Baseline Profile Annex-B H.264 (bf=0, refs=1, repeat-headers=1) via ffmpeg,
and packs all state-machine clips into a single byte-aligned LPK1 binary (`lilith.lpack`).

Also supports `--mock` (using ffmpeg `testsrc2`) for fast CI/unit validation without
requiring the Spine package or a browser.
"""

from __future__ import annotations

import argparse
import functools
import http.server
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from typing import Dict, List, Optional, Tuple

LPK_MAGIC = 0x314B504C  # "LPK1" LE
LPK_VERSION = 1
LPK_MAX_CLIPS = 64

LPK_CAT_IDLE_STAND = 0
LPK_CAT_INTERACT = 1
LPK_CAT_IDLE_SIT = 2
LPK_CAT_IDLE_SLEEP = 3
LPK_CAT_SHOW = 4

LPK_FLAG_LOOP = 1 << 0
LPK_FLAG_RETURN_IDLE = 1 << 1

# Preset definitions: (anim_id, utf8_label, category, flags, fallback_mock_sec)
FLASH_PRESET: List[Tuple[str, str, int, int, float]] = [
    ("stand_casual_idle",       "便服待机", LPK_CAT_IDLE_STAND, LPK_FLAG_LOOP,        2.0),
    ("stand_casual_rub_head",   "摸头",     LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_shy_giggle", "害羞窃笑", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_blush",      "脸红害羞", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_greet",      "打招呼",   LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_pout",       "鼓嘴撒娇", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_fake_angry", "假装生气", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_flirt",      "眨眼撩人", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_confetti",   "礼花庆祝", LPK_CAT_SHOW,       LPK_FLAG_RETURN_IDLE, 2.0),
    ("sit_casual_sofa_idle",    "沙发休息", LPK_CAT_IDLE_SIT,   LPK_FLAG_LOOP,        2.0),
    ("sleep_pajamas_idle",      "睡衣晚安", LPK_CAT_IDLE_SLEEP, LPK_FLAG_LOOP,        2.0),
    ("stand_casual_yawn",       "打哈欠",   LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
]

FULL_EXTRA_PRESET: List[Tuple[str, str, int, int, float]] = [
    ("stand_pajamas_idle",      "睡衣站立", LPK_CAT_IDLE_STAND, LPK_FLAG_LOOP,        2.0),
    ("stand_casual_happy_sigh", "开心轻叹", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_lazy_wave",  "懒懒挥手", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_stretch",    "伸懒腰",   LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_think",      "托腮思考", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_confuse",    "困惑歪头", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_cake_idle",  "生日蛋糕", LPK_CAT_SHOW,       LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_dessert_idle", "下午甜点", LPK_CAT_SHOW,     LPK_FLAG_RETURN_IDLE, 2.0),
    ("sit_casual_sofa_doubt",   "沙发歪头", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("sit_casual_turnhead",     "坐姿回头", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE, 2.0),
    ("lie_pajamas_idle",        "被窝躺卧", LPK_CAT_IDLE_SLEEP, LPK_FLAG_LOOP,        2.0),
    ("show_01",                 "开场演出", LPK_CAT_SHOW,       LPK_FLAG_RETURN_IDLE, 2.5),
]


def split_annexb_access_units(bitstream: bytes) -> List[bytes]:
    """
    Split a Baseline Annex-B H.264 stream (bf=0, repeat-headers=1) into exact per-frame
    Access Units. Leading non-VCL NALUs (AUD/SPS/PPS/SEI) stay attached to the
    immediately following VCL slice (IDR/non-IDR) so Frame 0 starts with SPS+PPS+IDR.
    """
    n = len(bitstream)
    starts: List[Tuple[int, int]] = []  # (start_code_pos, nal_header_pos)
    i = 0
    while i < n - 3:
        if bitstream[i] == 0 and bitstream[i + 1] == 0:
            if bitstream[i + 2] == 1:
                starts.append((i, i + 3))
                i += 3
                continue
            if i + 3 < n and bitstream[i + 2] == 0 and bitstream[i + 3] == 1:
                starts.append((i, i + 4))
                i += 4
                continue
        i += 1

    if not starts:
        return []

    nalus: List[Tuple[int, bytes]] = []
    for idx, (sc_pos, hdr_pos) in enumerate(starts):
        end = starts[idx + 1][0] if idx + 1 < len(starts) else n
        if hdr_pos < end:
            nal_type = bitstream[hdr_pos] & 0x1F
            nalus.append((nal_type, bitstream[sc_pos:end]))

    aus: List[bytes] = []
    cur = bytearray()
    has_vcl = False
    for nal_type, chunk in nalus:
        is_vcl = nal_type in (1, 5)
        is_prefix = nal_type in (6, 7, 8, 9)
        if is_prefix and has_vcl:
            aus.append(bytes(cur))
            cur = bytearray()
            has_vcl = False
        elif is_vcl and has_vcl:
            # First-MB-in-slice == 0 check (simple single-slice Baseline assumption)
            aus.append(bytes(cur))
            cur = bytearray()
            has_vcl = False
        cur.extend(chunk)
        if is_vcl:
            has_vcl = True

    if cur and has_vcl:
        aus.append(bytes(cur))
    return aus


def pack_lpk1(
    out_path: pathlib.Path,
    clips_data: List[Dict],
    width: int = 360,
    height: int = 640,
    fps_num: int = 60,
    fps_den: int = 1,
    pack_name: str = "Lilith 60FPS Spine Pack",
) -> None:
    if not clips_data or len(clips_data) > LPK_MAX_CLIPS:
        raise ValueError(f"clip_count must be 1..{LPK_MAX_CLIPS}, got {len(clips_data)}")

    clip_count = len(clips_data)
    table_offset = 64
    cursor = table_offset + clip_count * 64

    entries_bin = bytearray()
    tables_bin = bytearray()
    payloads_bin = bytearray()

    # Reserve contiguous frame_len tables first, then contiguous AU payloads
    frame_table_offsets: List[int] = []
    for c in clips_data:
        frame_table_offsets.append(cursor)
        cursor += len(c["aus"]) * 4

    data_offsets: List[int] = []
    for c in clips_data:
        data_offsets.append(cursor)
        total_sz = sum(len(au) for au in c["aus"])
        cursor += total_sz

    for idx, c in enumerate(clips_data):
        aus: List[bytes] = c["aus"]
        id_b = c["id"].encode("ascii")[:23].ljust(24, b"\x00")
        lbl_b = c["label"].encode("utf-8")[:23]
        # Avoid slicing mid-UTF-8 multibyte sequence
        while True:
            try:
                lbl_b.decode("utf-8")
                break
            except UnicodeDecodeError:
                lbl_b = lbl_b[:-1]
        lbl_b = lbl_b.ljust(24, b"\x00")

        data_sz = sum(len(au) for au in aus)
        entries_bin.extend(
            struct.pack(
                "<24s24sBBHIII",
                id_b,
                lbl_b,
                c["category"] & 0xFF,
                c["flags"] & 0xFF,
                len(aus) & 0xFFFF,
                frame_table_offsets[idx],
                data_offsets[idx],
                data_sz,
            )
        )
        for au in aus:
            tables_bin.extend(struct.pack("<I", len(au)))
            payloads_bin.extend(au)

    name_b = pack_name.encode("utf-8")[:35]
    while True:
        try:
            name_b.decode("utf-8")
            break
        except UnicodeDecodeError:
            name_b = name_b[:-1]
    name_b = name_b.ljust(36, b"\x00")

    hdr = struct.pack(
        "<IHHHHHHIII36s",
        LPK_MAGIC,
        LPK_VERSION,
        width,
        height,
        fps_num,
        fps_den,
        0,  # reserved
        clip_count,
        table_offset,
        0,  # flags
        name_b,
    )
    assert len(hdr) == 64
    assert len(entries_bin) == clip_count * 64

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(hdr)
        f.write(entries_bin)
        f.write(tables_bin)
        f.write(payloads_bin)


def find_ffmpeg() -> str:
    exe = shutil.which("ffmpeg")
    if not exe:
        raise RuntimeError("未找到 ffmpeg，请确保 ffmpeg 已加入 PATH")
    return exe


def find_browser(custom_path: str = "") -> str:
    if custom_path:
        if os.path.isfile(custom_path):
            return custom_path
        raise RuntimeError(f"指定的浏览器路径不存在: {custom_path}")
    candidates = [
        shutil.which("msedge"),
        shutil.which("chrome"),
        shutil.which("google-chrome"),
        shutil.which("chromium"),
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    ]
    for c in candidates:
        if c and os.path.isfile(c):
            return c
    raise RuntimeError("未找到 Edge 或 Chrome 浏览器，请通过 --browser 指定路径")


def encode_mock_clip(
    ffmpeg_exe: str,
    width: int,
    height: int,
    fps: int,
    crf: int,
    duration_sec: float,
    hue_deg: int,
) -> List[bytes]:
    frames = max(12, int(round(duration_sec * fps)))
    cmd = [
        ffmpeg_exe,
        "-hide_banner",
        "-loglevel",
        "error",
        "-f",
        "lavfi",
        "-i",
        f"testsrc2=size={width}x{height}:rate={fps}:duration={frames / fps:.4f}",
        "-vf",
        f"hue=h={hue_deg}",
        "-frames:v",
        str(frames),
        "-c:v",
        "libx264",
        "-profile:v",
        "baseline",
        "-level",
        "3.1",
        "-pix_fmt",
        "yuv420p",
        "-bf",
        "0",
        "-refs",
        "1",
        "-g",
        str(fps),
        "-keyint_min",
        str(fps),
        "-x264-params",
        "repeat-headers=1:annexb=1",
        "-crf",
        str(crf),
        "-f",
        "h264",
        "pipe:1",
    ]
    raw = subprocess.check_output(cmd)
    aus = split_annexb_access_units(raw)
    if not aus:
        raise RuntimeError("ffmpeg mock 编码未生成有效的 Annex-B H.264 帧")
    return aus


def make_baker_html(width: int, height: int, fps: int, clips_spec: List[Dict]) -> str:
    spec_json = json.dumps(clips_spec, ensure_ascii=False)
    return f"""<!doctype html>
<html><head><meta charset="utf-8"><title>Lilith 60FPS Baker</title></head>
<body style="margin:0;background:#080c12;overflow:hidden">
<canvas id="c" width="{width}" height="{height}" style="width:{width}px;height:{height}px"></canvas>
<script type="module">
import * as spine from './spine-webgl.min.js';

const W = {width}, H = {height}, FPS = {fps};
const CLIPS = {spec_json};

function suggestOutfit(name) {{
  if (name.includes('_pajamas_') || name.startsWith('sleep_') || name.startsWith('lie_')) return 'default/pajamas';
  return 'default/casual';
}}

function autoExtrasFor(data, name) {{
  const extras = ['default/glasses_none', 'default/hat_none', 'default/sofa'];
  if (name.includes('pajamas') || name.startsWith('sleep_') || name.startsWith('lie_')) {{
    extras.push('default/bedding');
  }}
  if (name.includes('cake')) extras.push('default/birthday');
  else if (name.includes('dessert')) extras.push('default/cake');
  return extras.filter((n) => data.findSkin(n));
}}

async function postJson(url, obj) {{
  const r = await fetch(url, {{
    method: 'POST',
    headers: {{ 'Content-Type': 'application/json' }},
    body: JSON.stringify(obj),
  }});
  if (!r.ok) throw new Error('POST ' + url + ' failed: ' + r.status);
  return r.json();
}}

async function postFrame(rgbaBytes) {{
  let lastErr = null;
  for (let attempt = 0; attempt < 4; attempt++) {{
    try {{
      const r = await fetch('/api/frame', {{
        method: 'POST',
        headers: {{ 'Content-Type': 'application/octet-stream' }},
        body: rgbaBytes,
      }});
      if (r.ok) return;
      lastErr = new Error('POST /api/frame failed: ' + r.status);
    }} catch (err) {{
      lastErr = err;
    }}
    if (attempt < 3) {{
      await new Promise((resolve) => setTimeout(resolve, 100));
    }}
  }}
  throw lastErr || new Error('POST /api/frame failed after retries');
}}

const canvasEl = document.getElementById('c');
const rawRow = new Uint8Array(W * H * 4);
const flipped = new Uint8Array(W * H * 4);

const app = {{
  loadAssets(canvas) {{
    canvas.assetManager.loadBinary('assets/Lilith.skel');
    canvas.assetManager.loadTextureAtlas('assets/Lilith.atlas');
  }},
  initialize(canvas) {{
    (async () => {{
      try {{
        const atlas = canvas.assetManager.require('assets/Lilith.atlas');
        const binary = new spine.SkeletonBinary(new spine.AtlasAttachmentLoader(atlas));
        const data = binary.readSkeletonData(canvas.assetManager.require('assets/Lilith.skel'));
        const skeleton = new spine.Skeleton(data);
        const stateData = new spine.AnimationStateData(data);
        stateData.defaultMix = 0;

        const bounds = {{
          x: Number.isFinite(data.x) ? data.x : -1231.66,
          y: Number.isFinite(data.y) ? data.y : 401.65,
          width: Number.isFinite(data.width) && data.width > 0 ? data.width : 2703.69,
          height: Number.isFinite(data.height) && data.height > 0 ? data.height : 4018.93,
        }};

        const gl = canvas.context.gl;
        const renderer = canvas.renderer;
        const cam = renderer.camera;

        for (const spec of CLIPS) {{
          const anim = data.findAnimation(spec.id);
          if (!anim) {{
            await postJson('/api/clip_skip', {{ id: spec.id }});
            continue;
          }}
          const dur = anim.duration > 0.05 ? anim.duration : 1.0;
          const totalFrames = Math.max(2, Math.round(dur * FPS));
          await postJson('/api/clip_begin', {{
            id: spec.id,
            label: spec.label,
            category: spec.category,
            flags: spec.flags,
            frames: totalFrames,
            duration: dur,
          }});

          const combined = new spine.Skin('lilith-bake');
          const baseName = suggestOutfit(spec.id);
          const baseSkin = data.findSkin(baseName) || data.findSkin('default/casual') || data.defaultSkin;
          if (baseSkin) combined.addSkin(baseSkin);
          for (const ex of autoExtrasFor(data, spec.id)) {{
            const s = data.findSkin(ex);
            if (s) combined.addSkin(s);
          }}
          skeleton.setSkin(combined);
          skeleton.setToSetupPose();
          skeleton.setSlotsToSetupPose();

          const animState = new spine.AnimationState(stateData);
          const isLoop = (spec.flags & 1) !== 0;
          animState.setAnimation(0, spec.id, isLoop);

          // Probe frame-0 visible bounds for sit/sleep/lie poses so furniture/bedding
          // stays centered in 360x640, while stand_* keeps uniform bounds without jumping.
          let clipBounds = bounds;
          const isDynamicPose = spec.id.startsWith('sit_') || spec.id.startsWith('sleep_') || spec.id.startsWith('lie_');
          if (isDynamicPose) {{
            animState.apply(skeleton);
            skeleton.updateWorldTransform(spine.Physics.update);
            const bOff = new spine.Vector2();
            const bSize = new spine.Vector2();
            skeleton.getBounds(bOff, bSize);
            if (Number.isFinite(bOff.x) && Number.isFinite(bOff.y) &&
                Number.isFinite(bSize.x) && Number.isFinite(bSize.y) &&
                bSize.x > 200 && bSize.y > 200) {{
              clipBounds = {{ x: bOff.x, y: bOff.y, width: bSize.x, height: bSize.y }};
            }}
          }}

          const dt = 1.0 / FPS;
          for (let f = 0; f < totalFrames; f++) {{
            if (f > 0) animState.update(dt);
            animState.apply(skeleton);
            skeleton.updateWorldTransform(spine.Physics.update);

            gl.viewport(0, 0, W, H);
            cam.viewportWidth = W;
            cam.viewportHeight = H;
            cam.position.x = clipBounds.x + clipBounds.width / 2;
            cam.position.y = clipBounds.y + clipBounds.height / 2;
            cam.position.z = 0;
            cam.zoom = Math.max(clipBounds.width / W, clipBounds.height / H) * 1.06;
            cam.update();

            canvas.clear(0.033, 0.047, 0.070, 1.0);
            renderer.begin();
            renderer.drawSkeleton(skeleton, true);
            renderer.end();

            gl.finish();
            gl.readPixels(0, 0, W, H, gl.RGBA, gl.UNSIGNED_BYTE, rawRow);
            const rowBytes = W * 4;
            for (let y = 0; y < H; y++) {{
              const srcOff = (H - 1 - y) * rowBytes;
              flipped.set(rawRow.subarray(srcOff, srcOff + rowBytes), y * rowBytes);
            }}
            await postFrame(flipped);
          }}
          await postJson('/api/clip_end', {{ id: spec.id }});
        }}
        await postJson('/api/done', {{ ok: true }});
      }} catch (err) {{
        await postJson('/api/error', {{ message: String(err && err.stack || err) }});
      }}
    }})();
  }},
  update() {{}},
  render() {{}},
  error(_canvas, errs) {{
    postJson('/api/error', {{ message: JSON.stringify(errs) }}).catch(() => {{}});
  }},
}};

new spine.SpineCanvas(canvasEl, {{
  app,
  webglConfig: {{ alpha: false, antialias: true, preserveDrawingBuffer: true }},
}});
</script>
</body></html>"""


def save_icon_from_rgba_frame(
    rgba_bytes: bytes, width: int, height: int, out_icon_path: pathlib.Path
) -> bool:
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        print("[bake] PIL (Pillow) not installed; skipping --out-icon generation.")
        return False

    if len(rgba_bytes) < width * height * 4:
        return False

    im = Image.frombytes("RGBA", (width, height), rgba_bytes[: width * height * 4])
    px = im.load()
    xs, ys = [], []
    for y in range(0, height, 2):
        for x in range(0, width, 2):
            r, g, b, _a = px[x, y]
            # Background clear color is approx RGB(8, 12, 18) -> sum ~38
            if (r + g + b) > 65:
                xs.append(x)
                ys.append(y)

    if xs and ys:
        minx, maxx = min(xs), max(xs)
        miny, maxy = min(ys), max(ys)
        cx = (minx + maxx) // 2
        char_h = max(64, maxy - miny)
        box_sz = max(64, min(width, height, int(char_h * 0.46)))
        top = max(0, miny - int(box_sz * 0.06))
        if top + box_sz > height:
            top = max(0, height - box_sz)
        left = max(0, min(width - box_sz, cx - box_sz // 2))
        crop = im.crop((left, top, left + box_sz, top + box_sz))
    else:
        s = min(width, height)
        crop = im.crop(((width - s) // 2, 0, (width + s) // 2, s))

    icon = crop.resize((64, 64), Image.Resampling.LANCZOS)
    mask = Image.new("L", (64, 64), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, 63, 63), radius=12, fill=255)
    icon.putalpha(mask)
    out_icon_path.parent.mkdir(parents=True, exist_ok=True)
    icon.save(out_icon_path, "PNG")
    print(f"[bake] icon saved -> {out_icon_path} (64x64, {out_icon_path.stat().st_size} B)")
    return True


def _read_exact(stream, length: int) -> bytes:
    if length <= 0:
        return b""
    buf = bytearray()
    rem = length
    while rem > 0:
        chunk = stream.read(rem)
        if not chunk:
            break
        buf.extend(chunk)
        rem -= len(chunk)
    return bytes(buf)


def bake_from_spine_package(
    package_dir: pathlib.Path,
    out_path: pathlib.Path,
    preset: List[Tuple[str, str, int, int, float]],
    width: int,
    height: int,
    fps: int,
    crf: int,
    browser_path: str,
    out_icon_path: Optional[pathlib.Path] = None,
) -> None:
    preview_dir = package_dir / "Preview"
    if not (preview_dir / "assets" / "Lilith.skel").is_file():
        raise RuntimeError(f"无效的 Spine 资源包目录，缺少 Preview/assets/Lilith.skel: {package_dir}")

    ffmpeg_exe = find_ffmpeg()
    browser_exe = find_browser(browser_path)

    clips_spec = [
        {"id": cid, "label": lbl, "category": cat, "flags": flg}
        for (cid, lbl, cat, flg, _dur) in preset
    ]
    baker_html = make_baker_html(width, height, fps, clips_spec).encode("utf-8")

    baked_clips: List[Dict] = []
    done_evt = threading.Event()
    err_holder: List[str] = []
    state_lock = threading.Lock()
    cur_state: Dict = {
        "proc": None,
        "stdout_chunks": [],
        "reader": None,
        "meta": None,
        "frame_idx": 0,
        "icon_saved": False,
    }

    def start_ffmpeg() -> Tuple[subprocess.Popen, List[bytes], threading.Thread]:
        cmd = [
            ffmpeg_exe,
            "-hide_banner",
            "-loglevel",
            "error",
            "-f",
            "rawvideo",
            "-pix_fmt",
            "rgba",
            "-s",
            f"{width}x{height}",
            "-r",
            str(fps),
            "-i",
            "pipe:0",
            "-c:v",
            "libx264",
            "-preset",
            "slow",
            "-profile:v",
            "baseline",
            "-level",
            "3.1",
            "-pix_fmt",
            "yuv420p",
            "-bf",
            "0",
            "-refs",
            "1",
            "-g",
            str(fps),
            "-keyint_min",
            str(fps),
            "-x264-params",
            "repeat-headers=1:annexb=1",
            "-crf",
            str(crf),
            "-maxrate",
            "1000k",
            "-bufsize",
            "2000k",
            "-f",
            "h264",
            "pipe:1",
        ]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        chunks: List[bytes] = []

        def _drain() -> None:
            assert proc.stdout is not None
            while True:
                blk = proc.stdout.read(65536)
                if not blk:
                    break
                chunks.append(blk)

        t = threading.Thread(target=_drain, daemon=True)
        t.start()
        return proc, chunks, t

    class BakerHandler(http.server.SimpleHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt: str, *args) -> None:
            return

        def do_GET(self) -> None:
            if self.path in ("/baker.html", "/"):
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(baker_html)))
                self.end_headers()
                self.wfile.write(baker_html)
                return
            super().do_GET()

        def do_POST(self) -> None:
            length = int(self.headers.get("Content-Length", "0"))
            body = _read_exact(self.rfile, length)
            if self.path == "/api/frame":
                with state_lock:
                    proc: Optional[subprocess.Popen] = cur_state["proc"]
                    meta = cur_state["meta"]
                    fidx = cur_state["frame_idx"]
                    cur_state["frame_idx"] = fidx + 1
                    if proc is not None and proc.stdin is not None:
                        proc.stdin.write(body)
                    if (
                        out_icon_path is not None
                        and not cur_state["icon_saved"]
                        and meta is not None
                        and meta.get("id") == "stand_casual_idle"
                        and fidx == 0
                    ):
                        cur_state["icon_saved"] = True
                        try:
                            save_icon_from_rgba_frame(body, width, height, out_icon_path)
                        except Exception as exc:
                            print(f"[bake] warning: icon crop failed: {exc}")
                self.send_response(200)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            payload = json.loads(body.decode("utf-8")) if body else {}
            with state_lock:
                if self.path == "/api/clip_begin":
                    proc, chunks, reader = start_ffmpeg()
                    cur_state.update(
                        proc=proc,
                        stdout_chunks=chunks,
                        reader=reader,
                        meta=payload,
                        frame_idx=0,
                    )
                    print(
                        f"[bake] {payload['id']} ({payload['label']}): "
                        f"{payload['frames']} frames ({payload['duration']:.2f}s @ {fps}fps)"
                    )
                elif self.path == "/api/clip_end":
                    proc = cur_state["proc"]
                    reader = cur_state["reader"]
                    chunks = cur_state["stdout_chunks"]
                    meta = cur_state["meta"]
                    if proc is not None:
                        if proc.stdin:
                            proc.stdin.close()
                        proc.wait(timeout=30)
                    if reader is not None:
                        reader.join(timeout=15)
                    h264_bytes = b"".join(chunks)
                    aus = split_annexb_access_units(h264_bytes)
                    if not aus:
                        err_holder.append(f"Clip {meta['id']} produced 0 Annex-B frames")
                    else:
                        baked_clips.append(
                            {
                                "id": meta["id"],
                                "label": meta["label"],
                                "category": int(meta["category"]),
                                "flags": int(meta["flags"]),
                                "aus": aus,
                            }
                        )
                        print(
                            f"       -> {len(aus)} AUs, {len(h264_bytes) / 1024:.1f} KiB"
                        )
                    cur_state.update(
                        proc=None,
                        stdout_chunks=[],
                        reader=None,
                        meta=None,
                        frame_idx=0,
                    )
                elif self.path == "/api/clip_skip":
                    print(f"[bake] skip missing animation: {payload.get('id')}")
                elif self.path == "/api/done":
                    done_evt.set()
                elif self.path == "/api/error":
                    err_holder.append(str(payload.get("message", "unknown browser error")))
                    done_evt.set()

            resp = b'{"ok":true}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(resp)))
            self.end_headers()
            self.wfile.write(resp)

    handler_cls = functools.partial(BakerHandler, directory=str(preview_dir))
    httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler_cls)
    port = httpd.server_address[1]
    srv_thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    srv_thread.start()

    user_data_dir = tempfile.mkdtemp(prefix="lilith_baker_browser_")
    browser_proc: Optional[subprocess.Popen] = None
    try:
        url = f"http://127.0.0.1:{port}/baker.html"
        browser_cmd = [
            browser_exe,
            "--headless=new",
            "--disable-gpu-sandbox",
            "--use-gl=angle",
            "--enable-webgl",
            "--ignore-gpu-blocklist",
            "--no-first-run",
            "--no-default-browser-check",
            f"--user-data-dir={user_data_dir}",
            f"--window-size={width},{height}",
            url,
        ]
        print(f"[bake] launching headless browser: {browser_exe}")
        browser_proc = subprocess.Popen(
            browser_cmd,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if not done_evt.wait(timeout=600):
            raise RuntimeError("无头浏览器渲染超时（>600s）")
        if err_holder:
            raise RuntimeError("烘焙出错: " + "; ".join(err_holder))
        if not baked_clips:
            raise RuntimeError("未成功烘焙任何动画片段")
        pack_lpk1(out_path, baked_clips, width=width, height=height, fps_num=fps, fps_den=1)
        print(
            f"[bake] DONE -> {out_path} ({out_path.stat().st_size / (1024 * 1024):.2f} MiB, "
            f"{len(baked_clips)} clips)"
        )
    finally:
        if browser_proc is not None and browser_proc.poll() is None:
            browser_proc.terminate()
            try:
                browser_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                browser_proc.kill()
        httpd.shutdown()
        httpd.server_close()
        shutil.rmtree(user_data_dir, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="Lilith 60 FPS Spine-to-LPK1 Offline Baker")
    ap.add_argument("--package", default="", help="Path to Lilith_Spine_Package directory")
    ap.add_argument("--out", required=True, help="Output lilith.lpack file path")
    ap.add_argument("--preset", choices=("flash", "full"), default="flash", help="flash (12 clips) or full (24 clips)")
    ap.add_argument("--fps", type=int, default=60, help="Target frame rate (default 60)")
    ap.add_argument("--crf", type=int, default=26, help="x264 CRF quality (default 26)")
    ap.add_argument("--width", type=int, default=360, help="Output video width (default 360)")
    ap.add_argument("--height", type=int, default=640, help="Output video height (default 640)")
    ap.add_argument("--browser", default="", help="Optional custom msedge/chrome executable path")
    ap.add_argument("--out-icon", default="", help="Optional 64x64 PNG icon output cropped from stand_casual_idle frame 0")
    ap.add_argument("--mock", action="store_true", help="Generate valid 60 FPS test LPK1 via ffmpeg testsrc2")
    args = ap.parse_args()

    preset = list(FLASH_PRESET)
    if args.preset == "full":
        preset.extend(FULL_EXTRA_PRESET)

    out_path = pathlib.Path(args.out)

    if args.mock:
        ffmpeg_exe = find_ffmpeg()
        clips_data: List[Dict] = []
        t0 = time.time()
        for idx, (cid, lbl, cat, flg, _dur) in enumerate(preset):
            # Keep mock quick (0.4s = 24 frames @ 60fps per clip) while producing real 60 FPS H.264 AUs
            aus = encode_mock_clip(
                ffmpeg_exe,
                args.width,
                args.height,
                args.fps,
                args.crf,
                duration_sec=0.4,
                hue_deg=(idx * 30) % 360,
            )
            clips_data.append(
                {
                    "id": cid,
                    "label": lbl,
                    "category": cat,
                    "flags": flg,
                    "aus": aus,
                }
            )
        pack_lpk1(
            out_path,
            clips_data,
            width=args.width,
            height=args.height,
            fps_num=args.fps,
            fps_den=1,
            pack_name=f"Lilith Mock {args.preset.upper()} {args.fps}FPS",
        )
        print(
            f"[bake-mock] OK -> {out_path} ({out_path.stat().st_size} B, "
            f"{len(clips_data)} clips, {time.time() - t0:.2f}s)"
        )
        return 0

    if not args.package:
        ap.error("非 --mock 模式必须提供 --package <Lilith_Spine_Package目录>")

    bake_from_spine_package(
        package_dir=pathlib.Path(args.package),
        out_path=out_path,
        preset=preset,
        width=args.width,
        height=args.height,
        fps=args.fps,
        crf=args.crf,
        browser_path=args.browser,
        out_icon_path=pathlib.Path(args.out_icon) if args.out_icon else None,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
