#!/usr/bin/env python3
"""
Generate decoupled update-manifest.json for ArkEPass RTOS GitHub Releases,
stage the standalone lightweight ArkEPass-Flasher-<ver>.exe, and append checksums
to SHA256SUMS.
"""

import argparse
import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def make_asset(path: Path, download_base: str) -> dict | None:
    if not path.is_file():
        return None
    return {
        "name": path.name,
        "url": f"{download_base}/{path.name}",
        "size": path.stat().st_size,
        "sha256": sha256_file(path),
    }


def append_sha256sums(files: list[Path], out_file: Path) -> None:
    new_names = {p.name for p in files}
    lines: list[str] = []
    if out_file.is_file():
        for raw in out_file.read_text(encoding="utf-8").splitlines():
            s = raw.strip()
            if not s:
                continue
            parts = s.split(None, 1)
            if len(parts) == 2 and parts[1].strip() in new_names:
                continue
            lines.append(s)
    lines.extend(f"{sha256_file(p)}  {p.name}" for p in files)
    out_file.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dist-dir", type=Path, required=True, help="Release dist directory containing packaged artifacts")
    ap.add_argument("--version", required=True, help="Release tag (e.g. v1.2.1)")
    ap.add_argument("--toolbox-version", default="", help="Optional independent toolbox version (defaults to --version)")
    ap.add_argument("--repo", default="Rafael-Ikaros/ArkEpass-RTOS", help="GitHub owner/repo")
    ap.add_argument("--gui-exe", type=Path, default=None, help="Path to standalone ArkEPass-Flasher.exe to stage into dist/")
    ap.add_argument("--notes-file", type=Path, default=None, help="Optional markdown release notes file")
    ap.add_argument("--fw-tag", default="", help="Embedded FW tag for Standard edition")
    ap.add_argument("--fw-tag-lite", default="", help="Embedded FW tag for Lite edition")
    ap.add_argument("--append-sha256sums", action="store_true", help="Append standalone exe & manifest to dist/SHA256SUMS")
    args = ap.parse_args()

    dist = args.dist_dir
    dist.mkdir(parents=True, exist_ok=True)
    ver = args.version.strip()
    tb_ver = args.toolbox_version.strip() or ver
    repo = args.repo.strip().strip("/")
    dl_base = f"https://github.com/{repo}/releases/download/{ver}"
    release_url = f"https://github.com/{repo}/releases/tag/{ver}"

    notes = ""
    if args.notes_file and args.notes_file.is_file():
        notes = args.notes_file.read_text(encoding="utf-8").strip()
        if len(notes) > 2000:
            notes = notes[:2000].rstrip() + "..."

    extra_sum_files: list[Path] = []
    tb_info = {
        "version": tb_ver,
        "asset": "",
        "url": "",
        "size": 0,
        "sha256": "",
        "notes": notes,
    }

    staged_exe = dist / f"ArkEPass-Flasher-{tb_ver}.exe"
    if args.gui_exe and args.gui_exe.is_file():
        shutil.copy2(args.gui_exe, staged_exe)
    if staged_exe.is_file():
        tb_info["asset"] = staged_exe.name
        tb_info["url"] = f"{dl_base}/{staged_exe.name}"
        tb_info["size"] = staged_exe.stat().st_size
        tb_info["sha256"] = sha256_file(staged_exe)
        extra_sum_files.append(staged_exe)

    variants = []

    std_epu = make_asset(dist / f"ArkEPass-RTOS-OTA-{ver}.epu", dl_base)
    std_sd = make_asset(dist / f"ArkEPass-RTOS-SDCard-{ver}.img.zip", dl_base)
    if std_epu or std_sd:
        v = {
            "id": "standard",
            "label": "标准完整版 (Standard)",
            "desc": "含全部内置字体、PRTS、MicroPython 与动态 .epapp 商店，推荐电子通行证使用",
            "fw_tag": args.fw_tag or f"ArkEPass-RTOS-{ver}",
        }
        if std_epu:
            v["epu"] = std_epu
        if std_sd:
            v["sdcard"] = std_sd
        variants.append(v)

    lite_epu = make_asset(dist / f"ArkEPass-RTOS-Lite-OTA-{ver}.epu", dl_base)
    lite_sd = make_asset(dist / f"ArkEPass-RTOS-Lite-SDCard-{ver}.img.zip", dl_base)
    if lite_epu or lite_sd:
        v = {
            "id": "lite",
            "label": "大屏精简版 (Lite)",
            "desc": "专为 B0.1 10寸价签 / 拓竹副屏与 USB 副屏投屏优化，释放更大 DMA 缓冲池",
            "fw_tag": args.fw_tag_lite or f"ArkEPass-Lite-{ver}",
        }
        if lite_epu:
            v["epu"] = lite_epu
        if lite_sd:
            v["sdcard"] = lite_sd
        variants.append(v)

    manifest = {
        "schema": 1,
        "published_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "release_url": release_url,
        "toolbox": tb_info,
        "firmware": {
            "version": ver,
            "notes": notes,
            "variants": variants,
        },
    }

    out_path = dist / "update-manifest.json"
    out_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    extra_sum_files.append(out_path)

    if args.append_sha256sums and extra_sum_files:
        append_sha256sums(extra_sum_files, dist / "SHA256SUMS")

    print(f"Generated {out_path} (toolbox={tb_ver}, firmware={ver}, variants={len(variants)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
