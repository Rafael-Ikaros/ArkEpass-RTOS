#!/usr/bin/env python3
"""
Reproducible offline CJK subsetter for ArkEPass FreeRTOS Next (Tier 2B).

Subsets SourceHanSerifSC-Heavy.otf (used exclusively by FONT_TITLE) to:
  - Full ASCII (U+0020..U+007E)
  - Common punctuation, CJK symbols, fullwidth forms, arrows, geometric symbols
  - ALL 6,763 GB2312 Level-1 + Level-2 Simplified Chinese characters
  - Every non-ASCII character appearing across epass-freertos source files
  - Extended Arknights operator/lore character table
Runtime fallback chain in font_registry.c routes any rare/Traditional/Japanese
glyph outside the Serif subset seamlessly to the FULL SourceHanSansSC-Regular.otf.
"""

import argparse
import os
import subprocess
import sys
from pathlib import Path

EXTENDED_ARKNIGHTS_CHARS = (
    "明日方舟罗德岛干员通行证终末地塔卫二泰拉企鹅物流莱茵生命黑钢国际喀兰贸易"
    "乌萨斯维多利亚哥伦比亚炎国大炎岁陵汐斯塔拉特兰伊比利亚叙拉古萨米卡西米尔"
    "纯烬艾雅法拉圣聆初雪阿米娅凯尔希博士伊卡洛斯黍令夕年重岳余缄默德克萨斯"
    "荒芜拉普兰德浊心斯卡蒂归溟幽灵鲨耀骑士临光百炼嘉维尔鸿雪玛恩纳仇白澄闪"
    "号角铃兰棘刺引星棘刺银灰能天使新约能天使煌塞雷娅星熊斩业星熊泥岩嵯峨"
    "傀影砾瑕光异客焰影苇草琳琅诗怀雅涤火杰西卡塑心薇薇安娜左乐维什戴尔"
    "逻各斯乌尔比安妮芙佩佩娜仁图亚玛露西尔忍冬酒神蕾缪安丰川祥子初华睦海铃喵梦"
    "精一精二潜能信赖干员列表应用列表文件管理设备信息系统设置系统维护快速上手"
    "电子书阅读器图片查看器视频播放器维护终端电源操作重启设备关闭电源取消确认"
    "简洁默认等待素材未连接已连接空闲可用正在加载硬件自检按键测试"
)


def collect_gb2312_chars(level1_only: bool = False) -> set[str]:
    chars: set[str] = set()
    # Area 1..9 (0xA1..0xA9): Chinese punctuation, symbols, numerals
    # Area 16..55 (0xB0..0xD7): GB2312 Level-1 (3,755 most common Hanzi, ~99.9% modern Chinese coverage)
    # Area 56..87 (0xD8..0xF7): GB2312 Level-2 (3,008 less common Hanzi)
    end_area = 0xD8 if level1_only else 0xF8
    for b1 in list(range(0xA1, 0xAA)) + list(range(0xB0, end_area)):
        for b2 in range(0xA1, 0xFF):
            try:
                ch = bytes([b1, b2]).decode("gb2312")
                if len(ch) == 1:
                    chars.add(ch)
            except UnicodeDecodeError:
                pass
    return chars


def collect_repo_chars(repo_root: Path) -> set[str]:
    chars: set[str] = set()
    scan_dirs = [
        repo_root / "port",
        repo_root / "app",
        repo_root / "third_party" / "drm_app_neo" / "src",
        repo_root / "third_party" / "epass-applications" / "applications",
    ]
    exts = {".c", ".h", ".json"}
    for d in scan_dirs:
        if not d.exists():
            continue
        for root, _, files in os.walk(d):
            for fn in files:
                if Path(fn).suffix.lower() not in exts:
                    continue
                p = Path(root) / fn
                try:
                    text = p.read_text(encoding="utf-8", errors="ignore")
                    for ch in text:
                        if ord(ch) >= 0x20:
                            chars.add(ch)
                except OSError:
                    pass
    return chars


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", required=True, help="Source OTF path")
    ap.add_argument("--output", required=True, help="Subsetted OTF output path")
    ap.add_argument("--repo-root", default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument("--pyftsubset", default="/tmp/ft_venv/bin/pyftsubset")
    ap.add_argument("--level1-only", action="store_true", help="Use GB2312 Level-1 (3,755) + repo/Arknights chars")
    args = ap.parse_args()

    repo_root = Path(args.repo_root)
    out_path = Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)

    chars: set[str] = set()
    # Printable ASCII
    for cp in range(0x0020, 0x007F):
        chars.add(chr(cp))
    # Common typography, punctuation, CJK symbols, fullwidth punctuation
    for start, end in [
        (0x00A0, 0x00FF),
        (0x2000, 0x206F),
        (0x2190, 0x21FF),
        (0x2500, 0x25FF),
        (0x3000, 0x303F),
        (0xFF00, 0xFF60),
    ]:
        for cp in range(start, end + 1):
            chars.add(chr(cp))

    chars |= collect_gb2312_chars(level1_only=args.level1_only)
    chars |= collect_repo_chars(repo_root)
    chars |= set(EXTENDED_ARKNIGHTS_CHARS)

    # Filter control characters
    codepoints = sorted(ord(c) for c in chars if ord(c) >= 0x20 and not (0xD800 <= ord(c) <= 0xDFFF))
    unicodes_file = out_path.with_suffix(".unicodes.txt")
    unicodes_file.write_text("\n".join(f"U+{cp:04X}" for cp in codepoints) + "\n", encoding="ascii")

    cmd = [
        args.pyftsubset,
        args.input,
        f"--unicodes-file={unicodes_file}",
        f"--output-file={out_path}",
        "--layout-features=",
        "--no-hinting",
        "--drop-tables+=vhea,vmtx,VORG,GPOS,GSUB,DSIG",
        "--no-glyph-names",
    ]

    print(f"Subsetting {args.input} -> {out_path} ({len(codepoints)} unique codepoints)...")
    subprocess.run(cmd, check=True)
    unicodes_file.unlink(missing_ok=True)

    in_sz = Path(args.input).stat().st_size
    out_sz = out_path.stat().st_size
    print(f"Done: {in_sz:,} B -> {out_sz:,} B (saved {in_sz - out_sz:,} B, {100.0 * out_sz / in_sz:.1f}%)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
