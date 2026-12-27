#!/usr/bin/env python3
"""
ArkEPass RTOS — Lilith 60 FPS Spine-to-LPK1+LOV1 Offline Baker (Pure Stdlib + ffmpeg + Edge/Chrome)

Zero external pip dependencies. Supports three high-flexibility workflows:
  1. Unified single-file pack + LOV1 real-time head-tracked mix-and-match overlays:
       --suite all --single-file --with-overlays --out lilith.lpack
     Packs 99 full-featured 60 FPS clips + 19 transparent RGBA PNG sprites (13 hats + 6 glasses)
     + per-frame head-tracking poses (lpk_head_pose_t) into a single byte-aligned lilith.lpack.
  2. Custom zero-clipping native-composited outfit pack:
       --outfit casual|pajamas --hat acc/blackcat --glasses acc/sunglasses
       --sofa acc/sofa_princess --bedding acc/bedding_strawberry --pack-name "..."
  3. Legacy single-pack (--out --preset flash|full) & modular 8-pack suite (--suite all --out-dir).

Also supports `--mock` (via ffmpeg `testsrc2` + pure-Python RGBA PNG generator) for fast CI/unit validation.
"""

from __future__ import annotations

import argparse
import binascii
import functools
import http.server
import json
import math
import os
import pathlib
import shutil
import struct
import subprocess
import tempfile
import threading
import time
import zlib
from typing import Any, Dict, List, Optional, Sequence, Tuple

LPK_MAGIC = 0x314B504C  # "LPK1" LE
LPK_VERSION = 1
LPK_MAX_CLIPS = 256  # Synced with port/epass_apps/lilith_pack.h

# LOV1 / LOV2 Real-Time Head-Tracked Overlay extension constants
LPK_OV_MAGIC = 0x31564F4C     # "LOV1" LE (legacy single-anchor)
LPK_OV_MAGIC_V2 = 0x32564F4C  # "LOV2" LE (dual-anchor front_head + front_glasses)
LPK_OV_MAX_SPRITES = 32
LPK_OV_SLOT_HAT = 0
LPK_OV_SLOT_GLASSES = 1

# 19 clip categories synced 1:1 with port/epass_apps/lilith_pack.h
LPK_CAT_IDLE_STAND = 0
LPK_CAT_INTERACT = 1
LPK_CAT_IDLE_SIT = 2
LPK_CAT_IDLE_SLEEP = 3
LPK_CAT_SHOW = 4
LPK_CAT_IDLE_LIE = 5
LPK_CAT_IDLE_PAJAMA_STAND = 6
LPK_CAT_SIT_INTERACT = 7
LPK_CAT_LIE_INTERACT = 8
LPK_CAT_SLEEP_INTERACT = 9
LPK_CAT_TRANSITION = 10
LPK_CAT_CLOSET_HAT = 11
LPK_CAT_CLOSET_GLASSES = 12
LPK_CAT_CLOSET_SOFA = 13
LPK_CAT_CLOSET_BEDDING = 14
LPK_CAT_BIRTHDAY = 15
LPK_CAT_WALK_NEGLECT = 16
LPK_CAT_EMOTION = 17
LPK_CAT_MUSIC = 18

LPK_FLAG_LOOP = 1 << 0
LPK_FLAG_RETURN_IDLE = 1 << 1

# 19 Real-Time Overlay Sprites (13 Hats + 6 Glasses/Face accessories)
OV_SPRITE_SPECS: List[Dict[str, Any]] = [
    # 13 Hats (LPK_OV_SLOT_HAT = 0)
    {"id": "ov_hat_blackcat", "skin": "acc/blackcat",         "label": "黑猫耳",     "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": True},
    {"id": "ov_hat_whitecat", "skin": "acc/whitecat",         "label": "白猫耳",     "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": True},
    {"id": "ov_hat_whitedog", "skin": "acc/whitedog",         "label": "小白狗耳",   "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": True},
    {"id": "ov_hat_beret",    "skin": "acc/beret",            "label": "贝雷帽",     "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_sunhat",   "skin": "acc/sunhat",           "label": "遮阳草帽",   "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_xmas",     "skin": "acc/christmashat",     "label": "圣诞帽",     "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_princess", "skin": "acc/princesshat",      "label": "公主皇冠",   "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_anniv",    "skin": "acc/anniversaryhat",   "label": "周年庆礼帽", "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_strawb",   "skin": "acc/strawberrypudhat", "label": "草莓布丁帽", "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_gplumes",  "skin": "acc/goldplumes",       "label": "金羽头饰",   "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_pplumes",  "skin": "acc/pinkplumes",       "label": "粉羽头饰",   "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_berry",    "skin": "cfund/berryhat",       "label": "蓝莓帽",     "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    {"id": "ov_hat_cake",     "skin": "cfund/cakehat",        "label": "蛋糕帽",     "slot_type": LPK_OV_SLOT_HAT, "skip_hat_none": False},
    # 6 Glasses / Face accessories (LPK_OV_SLOT_GLASSES = 1)
    {"id": "ov_gls_gold",     "skin": "acc/glodglasses",      "label": "金丝眼镜",   "slot_type": LPK_OV_SLOT_GLASSES, "skip_hat_none": False},
    {"id": "ov_gls_sun",      "skin": "acc/sunglasses",       "label": "酷酷墨镜",   "slot_type": LPK_OV_SLOT_GLASSES, "skip_hat_none": False},
    {"id": "ov_gls_monocle",  "skin": "acc/monocle",          "label": "单片眼镜",   "slot_type": LPK_OV_SLOT_GLASSES, "skip_hat_none": False},
    {"id": "ov_gls_rainbow",  "skin": "acc/rainbowglasses",   "label": "彩虹眼镜",   "slot_type": LPK_OV_SLOT_GLASSES, "skip_hat_none": False},
    {"id": "ov_gls_tear",     "skin": "acc/tearglasses",      "label": "泪滴眼镜",   "slot_type": LPK_OV_SLOT_GLASSES, "skip_hat_none": False},
    {"id": "ov_gls_heart",    "skin": "acc/heartsticker",     "label": "爱心贴纸",   "slot_type": LPK_OV_SLOT_GLASSES, "skip_hat_none": False},
]


def _clip(
    cid: str,
    label: str,
    category: int,
    flags: int,
    *,
    anim: Optional[str] = None,
    base_skin: str = "",
    hat_skin: str = "",
    glasses_skin: str = "",
    sofa_skin: str = "",
    bedding_skin: str = "",
    prop_skin: str = "",
    overlay_anim: str = "",
) -> Dict[str, Any]:
    return {
        "id": cid,
        "anim": anim or cid,
        "label": label,
        "category": category,
        "flags": flags,
        "base_skin": base_skin,
        "hat_skin": hat_skin,
        "glasses_skin": glasses_skin,
        "sofa_skin": sofa_skin,
        "bedding_skin": bedding_skin,
        "prop_skin": prop_skin,
        "overlay_anim": overlay_anim,
    }


# Legacy single-pack presets (100% backward compatible)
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
    ("stand_pajamas_idle",      "睡衣站立", LPK_CAT_IDLE_PAJAMA_STAND, LPK_FLAG_LOOP,        2.0),
    ("stand_casual_happy_sigh", "开心轻叹", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_lazy_wave",  "懒懒挥手", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_stretch",    "伸懒腰",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_think",      "托腮思考", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_confuse",    "困惑歪头", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, 2.0),
    ("stand_casual_cake_idle",  "生日蛋糕", LPK_CAT_BIRTHDAY,          LPK_FLAG_LOOP,        2.0),
    ("stand_dessert_idle",      "下午甜点", LPK_CAT_BIRTHDAY,          LPK_FLAG_LOOP,        2.0),
    ("sit_casual_sofa_doubt",   "沙发歪头", LPK_CAT_SIT_INTERACT,      LPK_FLAG_RETURN_IDLE, 2.0),
    ("sit_casual_turnhead",     "坐姿回头", LPK_CAT_SIT_INTERACT,      LPK_FLAG_RETURN_IDLE, 2.0),
    ("lie_pajamas_idle",        "被窝躺卧", LPK_CAT_IDLE_LIE,          LPK_FLAG_LOOP,        2.0),
    ("show_01",                 "开场演出", LPK_CAT_SHOW,              LPK_FLAG_RETURN_IDLE, 2.5),
]

# Native Zero-Clipping Outfit Pack Presets (pure LPK1, hot-swappable under outfits/*.lpack)
# --preset outfit: 24 core daily interactions + sit/lie/sleep transitions (~10-13 MiB @ 60fps)
OUTFIT_PRESET: List[Dict[str, Any]] = [
    _clip("stand_casual_idle",       "便服待机", LPK_CAT_IDLE_STAND,        LPK_FLAG_LOOP),
    _clip("stand_casual_rub_head",   "摸头",     LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_shy_giggle", "害羞窃笑", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_blush",      "脸红害羞", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_greet",      "打招呼",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_pout",       "鼓嘴撒娇", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_fake_angry", "假装生气", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_flirt",      "眨眼撩人", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_yawn",       "打哈欠",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_stretch",    "伸懒腰",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_think",      "托腮思考", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_happy_sigh", "开心轻叹", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_confuse",    "困惑歪头", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("sit_casual_sofa_idle",    "沙发休息", LPK_CAT_IDLE_SIT,          LPK_FLAG_LOOP),
    _clip("sit_casual_sofa_doubt",   "沙发歪头", LPK_CAT_SIT_INTERACT,      LPK_FLAG_RETURN_IDLE),
    _clip("sit_casual_turnhead",     "坐姿回头", LPK_CAT_SIT_INTERACT,      LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_to_sofa",    "走去沙发", LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE),
    _clip("sit_get_off_sofa",        "离开沙发", LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE, anim="sit_casual_get_off_sofa"),
    _clip("stand_pajamas_idle",      "睡衣站立", LPK_CAT_IDLE_PAJAMA_STAND, LPK_FLAG_LOOP,        base_skin="default/pajamas"),
    _clip("stand_pajamas_rub_head",  "睡衣摸头", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
    _clip("lie_pajamas_idle",        "被窝趴卧", LPK_CAT_IDLE_LIE,          LPK_FLAG_LOOP,        base_skin="default/pajamas"),
    _clip("sleep_pajamas_idle",      "睡衣晚安", LPK_CAT_IDLE_SLEEP,        LPK_FLAG_LOOP,        base_skin="default/pajamas"),
    _clip("sleep_lie_down",          "准备躺下", LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_lie_down", base_skin="default/pajamas"),
    _clip("sleep_stand_up",          "起床站立", LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_stand_up", base_skin="default/pajamas"),
]

# --preset outfit-lite: 12 ultra-compact daily + posture clips (~5-6 MiB @ 60fps)
OUTFIT_LITE_PRESET: List[Dict[str, Any]] = [
    _clip("stand_casual_idle",     "便服待机", LPK_CAT_IDLE_STAND,        LPK_FLAG_LOOP),
    _clip("stand_casual_rub_head", "摸头",     LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_blush",    "脸红害羞", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_pout",     "鼓嘴撒娇", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_flirt",    "眨眼撩人", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("stand_casual_yawn",     "打哈欠",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE),
    _clip("sit_casual_sofa_idle",  "沙发休息", LPK_CAT_IDLE_SIT,          LPK_FLAG_LOOP),
    _clip("stand_casual_to_sofa",  "走去沙发", LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE),
    _clip("sit_get_off_sofa",      "离开沙发", LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE, anim="sit_casual_get_off_sofa"),
    _clip("stand_pajamas_idle",    "睡衣站立", LPK_CAT_IDLE_PAJAMA_STAND, LPK_FLAG_LOOP,        base_skin="default/pajamas"),
    _clip("lie_pajamas_idle",      "被窝趴卧", LPK_CAT_IDLE_LIE,          LPK_FLAG_LOOP,        base_skin="default/pajamas"),
    _clip("sleep_pajamas_idle",    "睡衣晚安", LPK_CAT_IDLE_SLEEP,        LPK_FLAG_LOOP,        base_skin="default/pajamas"),
]

# Complete 13 Native Zero-Clipping Theme Outfits (100% coverage of all 13 hats x 6 glasses x sofas/beddings)
ALL_OUTFIT_THEMES: List[Dict[str, str]] = [
    {"key": "01", "filename": "01_blackcat_sun.lpack",    "pack_name": "黑猫墨镜 · 公主沙发", "hat": "acc/blackcat",         "glasses": "acc/sunglasses",     "sofa": "acc/sofa_princess", "bedding": "acc/bedding_strawberry"},
    {"key": "02", "filename": "02_whitecat_gold.lpack",   "pack_name": "白猫金丝 · 牛奶床品", "hat": "acc/whitecat",         "glasses": "acc/glodglasses",    "sofa": "acc/sofa01",        "bedding": "acc/bedding_milk"},
    {"key": "03", "filename": "03_whitedog_rainbow.lpack","pack_name": "小白狗 · 彩虹眼镜",   "hat": "acc/whitedog",         "glasses": "acc/rainbowglasses", "sofa": "acc/sofa03",        "bedding": "acc/bedding_lemon"},
    {"key": "04", "filename": "04_beret_monocle.lpack",   "pack_name": "贝雷帽 · 单片眼镜",   "hat": "acc/beret",            "glasses": "acc/monocle",        "sofa": "acc/sofa02",        "bedding": "acc/bedding_blueberry"},
    {"key": "05", "filename": "05_sunhat_sun.lpack",      "pack_name": "夏日草帽 · 酷酷墨镜", "hat": "acc/sunhat",           "glasses": "acc/sunglasses",     "sofa": "acc/sofa04",        "bedding": "acc/bedding_clover"},
    {"key": "06", "filename": "06_xmas_heart.lpack",      "pack_name": "圣诞帽 · 爱心贴纸",   "hat": "acc/christmashat",     "glasses": "acc/heartsticker",   "sofa": "acc/sofa05",        "bedding": "acc/bedding_strawberry"},
    {"key": "07", "filename": "07_princess_tear.lpack",   "pack_name": "公主皇冠 · 泪滴镜",   "hat": "acc/princesshat",      "glasses": "acc/tearglasses",    "sofa": "acc/sofa_princess", "bedding": "acc/bedding_princess"},
    {"key": "08", "filename": "08_anniv_gold.lpack",      "pack_name": "周年礼帽 · 金丝镜",   "hat": "acc/anniversaryhat",   "glasses": "acc/glodglasses",    "sofa": "acc/sofa06",        "bedding": "acc/bedding_chocolate"},
    {"key": "09", "filename": "09_strawb_heart.lpack",    "pack_name": "草莓布丁 · 爱心贴",   "hat": "acc/strawberrypudhat", "glasses": "acc/heartsticker",   "sofa": "acc/sofa07",        "bedding": "acc/bedding_dot"},
    {"key": "10", "filename": "10_gplumes_monocle.lpack", "pack_name": "金羽头饰 · 单片镜",   "hat": "acc/goldplumes",       "glasses": "acc/monocle",        "sofa": "acc/sofa08",        "bedding": "acc/bedding_princess"},
    {"key": "11", "filename": "11_pplumes_tear.lpack",    "pack_name": "粉羽头饰 · 泪滴镜",   "hat": "acc/pinkplumes",       "glasses": "acc/tearglasses",    "sofa": "acc/sofa02",        "bedding": "acc/bedding_milk"},
    {"key": "12", "filename": "12_berry_rainbow.lpack",   "pack_name": "众筹蓝莓 · 彩虹镜",   "hat": "cfund/berryhat",       "glasses": "acc/rainbowglasses", "sofa": "acc/sofa04",        "bedding": "acc/bedding_blueberry"},
    {"key": "13", "filename": "13_cake_gold.lpack",       "pack_name": "众筹蛋糕 · 金丝镜",   "hat": "cfund/cakehat",        "glasses": "acc/glodglasses",    "sofa": "acc/sofa_princess", "bedding": "acc/bedding_chocolate"},
]

# Full 8-Pack Modular Suite (119 clips total; 99 clips when single-file + LOV1 overlays skips 20 hat/glasses clips)
SUITE_PACKS: List[Dict[str, Any]] = [
    {
        "key": "01",
        "filename": "01_casual_core.lpack",
        "pack_name": "01 便服核心互动",
        "clips": [
            _clip("stand_casual_idle",       "便服待机", LPK_CAT_IDLE_STAND, LPK_FLAG_LOOP),
            _clip("stand_casual_rub_head",   "摸头",     LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_shy_giggle", "害羞窃笑", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_blush",      "脸红害羞", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_greet",      "打招呼",   LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_pout",       "鼓嘴撒娇", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_fake_angry", "假装生气", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_flirt",      "眨眼撩人", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_yawn",       "打哈欠",   LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_stretch",    "伸懒腰",   LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_think",      "托腮思考", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_happy_sigh", "开心轻叹", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_lazy_wave",  "懒懒挥手", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_confuse",    "困惑歪头", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_gift_give",  "送小礼物", LPK_CAT_INTERACT,   LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_music",      "便服听歌", LPK_CAT_MUSIC,      LPK_FLAG_LOOP),
        ],
    },
    {
        "key": "02",
        "filename": "02_pajamas_sleep.lpack",
        "pack_name": "02 睡衣与睡眠互动",
        "clips": [
            _clip("stand_pajamas_idle",     "睡衣站立",   LPK_CAT_IDLE_PAJAMA_STAND, LPK_FLAG_LOOP,        base_skin="default/pajamas"),
            _clip("stand_pajamas_rub_head", "睡衣摸头",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("stand_pajamas_stretch",  "睡衣伸懒腰", LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("stand_pajamas_tsundere", "睡衣傲娇",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("stand_pajamas_yawn",     "睡衣哈欠",   LPK_CAT_INTERACT,          LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("stand_pajamas_music",    "睡衣听歌",   LPK_CAT_MUSIC,             LPK_FLAG_LOOP,        base_skin="default/pajamas"),
            _clip("lie_pajamas_idle",       "被窝趴卧",   LPK_CAT_IDLE_LIE,          LPK_FLAG_LOOP,        base_skin="default/pajamas"),
            _clip("lie_pajamas_flirt",      "趴卧撩人",   LPK_CAT_LIE_INTERACT,      LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("lie_pajamas_shake_leg",  "趴卧晃腿",   LPK_CAT_LIE_INTERACT,      LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("lie_pajamas_snap",       "趴卧打响指", LPK_CAT_LIE_INTERACT,      LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("sleep_pajamas_idle",     "睡衣晚安",   LPK_CAT_IDLE_SLEEP,        LPK_FLAG_LOOP,        base_skin="default/pajamas"),
            _clip("sleep_pajamas_mumble",   "轻声梦呓",   LPK_CAT_SLEEP_INTERACT,    LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("sleep_pajamas_rub_eyes", "迷糊揉眼",   LPK_CAT_SLEEP_INTERACT,    LPK_FLAG_RETURN_IDLE, base_skin="default/pajamas"),
            _clip("sleep_cover_blanket",    "拉好被子",   LPK_CAT_SLEEP_INTERACT,    LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_cover_blanket", base_skin="default/pajamas"),
            _clip("sleep_take_blanket",     "踢开被子",   LPK_CAT_SLEEP_INTERACT,    LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_take_blanket",  base_skin="default/pajamas"),
            _clip("sleep_twitch_bare",      "睡梦轻颤",   LPK_CAT_SLEEP_INTERACT,    LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_twitch_bare",   base_skin="default/pajamas"),
            _clip("sleep_lie_down",         "准备躺下",   LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_lie_down",      base_skin="default/pajamas"),
            _clip("sleep_stand_up",         "起床站立",   LPK_CAT_TRANSITION,        LPK_FLAG_RETURN_IDLE, anim="sleep_pajamas_stand_up",      base_skin="default/pajamas"),
        ],
    },
    {
        "key": "03",
        "filename": "03_sofa_lounge.lpack",
        "pack_name": "03 沙发坐姿与过渡",
        "clips": [
            _clip("sit_casual_sofa_idle",  "沙发休息", LPK_CAT_IDLE_SIT,     LPK_FLAG_LOOP),
            _clip("sit_casual_shake_leg",  "沙发晃腿", LPK_CAT_SIT_INTERACT, LPK_FLAG_RETURN_IDLE),
            _clip("sit_casual_sofa_doubt", "沙发歪头", LPK_CAT_SIT_INTERACT, LPK_FLAG_RETURN_IDLE),
            _clip("sit_casual_turnhead",   "坐姿回头", LPK_CAT_SIT_INTERACT, LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_to_sofa",  "走去沙发", LPK_CAT_TRANSITION,   LPK_FLAG_RETURN_IDLE),
            _clip("sit_get_off_sofa",      "离开沙发", LPK_CAT_TRANSITION,   LPK_FLAG_RETURN_IDLE, anim="sit_casual_get_off_sofa"),
        ],
    },
    {
        "key": "04",
        "filename": "04_closet_hats.lpack",
        "pack_name": "04 衣橱头饰帽子14款",
        "clips": [
            _clip("hat_none",        "经典发带",   LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="default/hat_none"),
            _clip("hat_blackcat",    "黑猫耳",     LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/blackcat"),
            _clip("hat_whitecat",    "白猫耳",     LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/whitecat"),
            _clip("hat_whitedog",    "小白狗耳",   LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/whitedog"),
            _clip("hat_beret",       "优雅贝雷帽", LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/beret"),
            _clip("hat_sunhat",      "夏日遮阳帽", LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/sunhat"),
            _clip("hat_christmas",   "圣诞帽",     LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/christmashat"),
            _clip("hat_princess",    "公主皇冠",   LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/princesshat"),
            _clip("hat_anniversary", "周年礼帽",   LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/anniversaryhat"),
            _clip("hat_strawberry",  "草莓布丁帽", LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/strawberrypudhat"),
            _clip("hat_goldplumes",  "金色羽饰",   LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/goldplumes"),
            _clip("hat_pinkplumes",  "粉色羽饰",   LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="acc/pinkplumes"),
            _clip("hat_berryhat",    "众筹莓果帽", LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="cfund/berryhat"),
            _clip("hat_cakehat",     "众筹蛋糕帽", LPK_CAT_CLOSET_HAT, LPK_FLAG_LOOP, anim="stand_casual_idle", hat_skin="cfund/cakehat"),
        ],
    },
    {
        "key": "05",
        "filename": "05_closet_glasses_props.lpack",
        "pack_name": "05 眼镜沙发床品25款",
        "clips": [
            # 6 Glasses / Face accessories
            _clip("gls_gold",        "金丝眼镜",   LPK_CAT_CLOSET_GLASSES, LPK_FLAG_LOOP, anim="stand_casual_idle", glasses_skin="acc/glodglasses"),
            _clip("gls_sun",         "酷炫墨镜",   LPK_CAT_CLOSET_GLASSES, LPK_FLAG_LOOP, anim="stand_casual_idle", glasses_skin="acc/sunglasses"),
            _clip("gls_monocle",     "单片眼镜",   LPK_CAT_CLOSET_GLASSES, LPK_FLAG_LOOP, anim="stand_casual_idle", glasses_skin="acc/monocle"),
            _clip("gls_rainbow",     "彩虹眼镜",   LPK_CAT_CLOSET_GLASSES, LPK_FLAG_LOOP, anim="stand_casual_idle", glasses_skin="acc/rainbowglasses"),
            _clip("gls_tear",        "泪滴眼镜",   LPK_CAT_CLOSET_GLASSES, LPK_FLAG_LOOP, anim="stand_casual_idle", glasses_skin="acc/tearglasses"),
            _clip("gls_heart",       "爱心贴纸",   LPK_CAT_CLOSET_GLASSES, LPK_FLAG_LOOP, anim="stand_casual_idle", glasses_skin="acc/heartsticker"),
            # 10 Sofas
            _clip("sofa_default",    "经典沙发",   LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="default/sofa"),
            _clip("sofa_01",         "沙发 01",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa01"),
            _clip("sofa_02",         "沙发 02",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa02"),
            _clip("sofa_03",         "沙发 03",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa03"),
            _clip("sofa_04",         "沙发 04",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa04"),
            _clip("sofa_05",         "沙发 05",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa05"),
            _clip("sofa_06",         "沙发 06",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa06"),
            _clip("sofa_07",         "沙发 07",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa07"),
            _clip("sofa_08",         "沙发 08",    LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa08"),
            _clip("sofa_princess",   "公主沙发",   LPK_CAT_CLOSET_SOFA, LPK_FLAG_LOOP, anim="sit_casual_sofa_idle", sofa_skin="acc/sofa_princess"),
            # 9 Beddings
            _clip("bed_default",     "经典床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="default/bedding"),
            _clip("bed_blueberry",   "蓝莓床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_blueberry"),
            _clip("bed_chocolate",   "巧克力床品", LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_chocolate"),
            _clip("bed_clover",      "三叶草床品", LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_clover"),
            _clip("bed_dot",         "波点床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_dot"),
            _clip("bed_lemon",       "柠檬床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_lemon"),
            _clip("bed_milk",        "牛奶床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_milk"),
            _clip("bed_princess",    "公主床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_princess"),
            _clip("bed_strawberry",  "草莓床品",   LPK_CAT_CLOSET_BEDDING, LPK_FLAG_LOOP, anim="sleep_pajamas_idle", base_skin="default/pajamas", bedding_skin="acc/bedding_strawberry"),
        ],
    },
    {
        "key": "06",
        "filename": "06_opening_show.lpack",
        "pack_name": "06 完整15幕开场剧场",
        "clips": [
            _clip("show_01",      "开场 第1幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_02",      "开场 第2幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_03",      "开场 第3幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_03_idle", "开场 凝望",   LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_04",      "开场 第5幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_05",      "开场 第6幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_06",      "开场 第7幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_07",      "开场 第8幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_08",      "开场 第9幕",  LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_09",      "开场 第10幕", LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_010",     "开场 第11幕", LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_011",     "开场 第12幕", LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_012",     "开场 第13幕", LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_013",     "开场 第14幕", LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
            _clip("show_014",     "开场 终幕",   LPK_CAT_SHOW, LPK_FLAG_RETURN_IDLE),
        ],
    },
    {
        "key": "07",
        "filename": "07_birthday_tea.lpack",
        "pack_name": "07 生日庆祝与下午茶",
        "clips": [
            _clip("stand_casual_cake_up",   "端出蛋糕",   LPK_CAT_BIRTHDAY, LPK_FLAG_RETURN_IDLE, prop_skin="default/birthday"),
            _clip("stand_casual_cake_idle", "许愿待机",   LPK_CAT_BIRTHDAY, LPK_FLAG_LOOP,        prop_skin="default/birthday"),
            _clip("stand_casual_cake_end",  "吹灭蜡烛",   LPK_CAT_BIRTHDAY, LPK_FLAG_RETURN_IDLE, prop_skin="default/birthday"),
            _clip("stand_casual_confetti",  "礼花庆祝",   LPK_CAT_BIRTHDAY, LPK_FLAG_RETURN_IDLE),
            _clip("stand_dessert_up",       "端出甜点",   LPK_CAT_BIRTHDAY, LPK_FLAG_RETURN_IDLE, anim="stand_casual_dessert_up",   prop_skin="default/cake"),
            _clip("stand_dessert_idle",     "下午茶时光", LPK_CAT_BIRTHDAY, LPK_FLAG_LOOP,        anim="stand_casual_dessert_idle", prop_skin="default/cake"),
        ],
    },
    {
        "key": "08",
        "filename": "08_walk_neglect_emo.lpack",
        "pack_name": "08 巡逻躲猫猫与情绪",
        "clips": [
            # Patrol walk & Neglect peek-a-boo
            _clip("left_casual_walk",       "向左散步",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE),
            _clip("left_casual_walkend",    "左步停下",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE),
            _clip("right_casual_walk",      "向右散步",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE),
            _clip("right_casual_walkend",   "右步停下",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE),
            _clip("stand_look_around",      "四处张望",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE, anim="stand_casual_look_around"),
            _clip("stand_casual_hide",      "赌气躲藏",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE),
            _clip("stand_casual_peek_idle", "偷偷瞄看",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_LOOP),
            _clip("stand_screen_peek",      "趴屏偷看",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_LOOP,        anim="stand_casual_screen_peek"),
            _clip("stand_casual_peek_end",  "抓包跳出",     LPK_CAT_WALK_NEGLECT, LPK_FLAG_RETURN_IDLE),
            # Track 1 Emotion overlays
            _clip("emo_smile",    "情绪 开心微笑", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_smile_1"),
            _clip("emo_shy",      "情绪 害羞浅笑", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_smile_4"),
            _clip("emo_angry",    "情绪 气鼓鼓",   LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_angry_1"),
            _clip("emo_sad",      "情绪 失落难过", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_sad_1"),
            _clip("emo_wronged",  "情绪 委屈巴巴", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_wronged_1"),
            _clip("emo_surprise", "情绪 惊讶睁眼", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_surprise_1"),
            _clip("emo_fear",     "情绪 吓一跳",   LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_fear_1"),
            _clip("emo_daze",     "情绪 放空发呆", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_daze_1"),
            _clip("emo_sleepy",   "情绪 犯困迷糊", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_sleepy_1"),
            _clip("emo_blink",    "情绪 眨眼卖萌", LPK_CAT_EMOTION, LPK_FLAG_RETURN_IDLE, anim="stand_casual_idle", overlay_anim="emoji_front_blink"),
        ],
    },
]


def legacy_preset_to_clips(preset: Sequence[Tuple[str, str, int, int, float]]) -> List[Dict[str, Any]]:
    out: List[Dict[str, Any]] = []
    for cid, lbl, cat, flg, _dur in preset:
        anim_name = "stand_casual_dessert_idle" if cid == "stand_dessert_idle" else cid
        out.append(_clip(cid, lbl, cat, flg, anim=anim_name))
    return out


def apply_custom_outfit_overrides(
    clips: List[Dict[str, Any]],
    *,
    outfit: str = "",
    hat: str = "",
    glasses: str = "",
    sofa: str = "",
    bedding: str = "",
) -> List[Dict[str, Any]]:
    """
    Apply PC-side custom outfit overrides so Spine WebGL natively composites hair/hat/glasses
    depth ordering with 100% zero clipping across the entire pack.
    """
    out: List[Dict[str, Any]] = []
    base_override = f"default/{outfit}" if outfit in ("casual", "pajamas") else ""
    for orig in clips:
        c = dict(orig)
        cat = c["category"]
        anim_name = c["anim"]
        is_sleep_or_lie = (
            cat in (LPK_CAT_IDLE_LIE, LPK_CAT_LIE_INTERACT, LPK_CAT_IDLE_SLEEP, LPK_CAT_SLEEP_INTERACT, LPK_CAT_CLOSET_BEDDING)
            or anim_name.startswith("sleep_")
            or anim_name.startswith("lie_")
            or c["id"].startswith("sleep_")
            or c["id"].startswith("lie_")
        )
        is_pajama_clip = (
            cat == LPK_CAT_IDLE_PAJAMA_STAND
            or "pajamas" in anim_name
            or "pajamas" in c["id"]
            or is_sleep_or_lie
        )
        if base_override and not is_pajama_clip:
            c["base_skin"] = base_override
        if hat and cat != LPK_CAT_CLOSET_HAT and not is_sleep_or_lie:
            c["hat_skin"] = hat
        if glasses and cat != LPK_CAT_CLOSET_GLASSES and not is_sleep_or_lie:
            c["glasses_skin"] = glasses
        if sofa and cat != LPK_CAT_CLOSET_SOFA:
            if (
                cat in (LPK_CAT_IDLE_SIT, LPK_CAT_SIT_INTERACT)
                or anim_name.startswith("sit_")
                or "sofa" in anim_name
                or "sofa" in c["id"]
            ):
                c["sofa_skin"] = sofa
        if bedding and cat != LPK_CAT_CLOSET_BEDDING and is_sleep_or_lie:
            c["bedding_skin"] = bedding
        out.append(c)
    return out


def validate_suite_definitions() -> None:
    seen_ids = set()
    for pack in SUITE_PACKS:
        clips = pack["clips"]
        assert 1 <= len(clips) <= LPK_MAX_CLIPS, f"pack {pack['filename']} clip count out of range"
        for c in clips:
            cid = c["id"]
            assert len(cid.encode("ascii")) <= 23, f"clip id > 23 bytes: {cid}"
            assert cid not in seen_ids, f"duplicate clip id across suite: {cid}"
            seen_ids.add(cid)
            assert 0 <= c["category"] <= 18, f"invalid category {c['category']} for {cid}"

    seen_ov = set()
    assert 1 <= len(OV_SPRITE_SPECS) <= LPK_OV_MAX_SPRITES
    for sp in OV_SPRITE_SPECS:
        sid = sp["id"]
        assert len(sid.encode("ascii")) <= 19, f"ov sprite id > 19 bytes: {sid}"
        assert len(sp["label"].encode("utf-8")) <= 19, f"ov sprite label > 19 bytes: {sp['label']}"
        assert sid not in seen_ov, f"duplicate ov sprite id: {sid}"
        seen_ov.add(sid)
        assert sp["slot_type"] in (LPK_OV_SLOT_HAT, LPK_OV_SLOT_GLASSES)

    seen_themes = set()
    assert len(ALL_OUTFIT_THEMES) == 13
    for th in ALL_OUTFIT_THEMES:
        fn = th["filename"]
        assert fn not in seen_themes, f"duplicate theme filename: {fn}"
        seen_themes.add(fn)
        assert len(th["pack_name"].encode("utf-8")) <= 35, f"theme pack_name > 35 UTF-8 bytes: {th['pack_name']}"


def is_valid_existing_lpack(path: pathlib.Path) -> bool:
    if not path.is_file() or path.stat().st_size < 128:
        return False
    try:
        with open(path, "rb") as f:
            hdr = f.read(64)
        magic, ver, _w, _h, _fn, _fd, _res, cnt, toff = struct.unpack_from("<IHHHHHHII", hdr, 0)
        return magic == LPK_MAGIC and ver == LPK_VERSION and 1 <= cnt <= LPK_MAX_CLIPS and toff == 64
    except Exception:
        return False


def encode_rgba_png_pure(rgba: bytes, width: int, height: int) -> bytes:
    """Pure Python standard-library RGBA PNG encoder (zero pip dependencies)."""
    def _chunk(ctype: bytes, data: bytes) -> bytes:
        crc = binascii.crc32(ctype + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", crc)

    stride = width * 4
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)  # Filter type 0 (None)
        off = y * stride
        raw_rows.extend(rgba[off : off + stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=9)
    return b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", idat) + _chunk(b"IEND", b"")


def crop_and_encode_sprite_png(
    rgba_bytes: bytes,
    width: int,
    height: int,
    ref_x_px: float,
    ref_y_px: float,
    max_dim: int = 260,
) -> Optional[Tuple[int, int, int, int, bytes]]:
    """
    Un-premultiply WebGL Spine RGBA output, crop tight bounding box where alpha > 4
    (with 2px AA padding), proportionally downscale to <= max_dim if needed, and
    compute exact (w, h, pivot_x, pivot_y, png_bytes).
    """
    if len(rgba_bytes) < width * height * 4:
        return None

    # Find tight alpha > 4 bounding box
    min_x, min_y = width, height
    max_x, max_y = -1, -1
    stride = width * 4
    for y in range(height):
        row_off = y * stride
        for x in range(width):
            if rgba_bytes[row_off + x * 4 + 3] > 4:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y

    if max_x < min_x or max_y < min_y:
        return None

    min_x = max(0, min_x - 2)
    min_y = max(0, min_y - 2)
    max_x = min(width - 1, max_x + 2)
    max_y = min(height - 1, max_y + 2)

    cw = max_x - min_x + 1
    ch = max_y - min_y + 1
    piv_x = ref_x_px - float(min_x)
    piv_y = ref_y_px - float(min_y)

    # Extract cropped buffer and un-premultiply RGB so straight-alpha SRC_OVER has zero dark fringe
    cropped = bytearray(cw * ch * 4)
    dst_i = 0
    for y in range(min_y, max_y + 1):
        row_off = y * stride + min_x * 4
        for x in range(cw):
            si = row_off + x * 4
            r = rgba_bytes[si]
            g = rgba_bytes[si + 1]
            b = rgba_bytes[si + 2]
            a = rgba_bytes[si + 3]
            if a == 0:
                cropped[dst_i] = 0
                cropped[dst_i + 1] = 0
                cropped[dst_i + 2] = 0
                cropped[dst_i + 3] = 0
            elif a < 255:
                cropped[dst_i] = min(255, (r * 255 + (a >> 1)) // a)
                cropped[dst_i + 1] = min(255, (g * 255 + (a >> 1)) // a)
                cropped[dst_i + 2] = min(255, (b * 255 + (a >> 1)) // a)
                cropped[dst_i + 3] = a
            else:
                cropped[dst_i] = r
                cropped[dst_i + 1] = g
                cropped[dst_i + 2] = b
                cropped[dst_i + 3] = 255
            dst_i += 4

    out_w, out_h = cw, ch
    out_rgba = bytes(cropped)
    if cw > max_dim or ch > max_dim:
        scale = min(max_dim / float(cw), max_dim / float(ch))
        out_w = max(1, int(round(cw * scale)))
        out_h = max(1, int(round(ch * scale)))
        piv_x *= out_w / float(cw)
        piv_y *= out_h / float(ch)
        try:
            from PIL import Image

            im = Image.frombytes("RGBA", (cw, ch), out_rgba)
            im = im.resize((out_w, out_h), Image.Resampling.LANCZOS)
            out_rgba = im.tobytes()
        except ImportError:
            # Pure Python bilinear fallback resize
            resized = bytearray(out_w * out_h * 4)
            for dy in range(out_h):
                sy = min(ch - 1, int(dy * ch / out_h))
                for dx in range(out_w):
                    sx = min(cw - 1, int(dx * cw / out_w))
                    si = (sy * cw + sx) * 4
                    di = (dy * out_w + dx) * 4
                    resized[di : di + 4] = out_rgba[si : si + 4]
            out_rgba = bytes(resized)

    png_bytes = encode_rgba_png_pure(out_rgba, out_w, out_h)
    return out_w, out_h, int(round(piv_x)), int(round(piv_y)), png_bytes


def generate_mock_ov_sprites() -> List[Dict[str, Any]]:
    """Generate 19 compact valid RGBA PNG mock overlay sprites (zero PIL dependency)."""
    sprites: List[Dict[str, Any]] = []
    for idx, sp in enumerate(OV_SPRITE_SPECS):
        w, h = 64, 48 if sp["slot_type"] == LPK_OV_SLOT_HAT else 32
        buf = bytearray(w * h * 4)
        # Distinct pastel RGB per sprite
        r = 120 + ((idx * 37) % 130)
        g = 110 + ((idx * 53) % 135)
        b = 140 + ((idx * 71) % 115)
        if sp["slot_type"] == LPK_OV_SLOT_HAT:
            # Cute hat/cat-ear silhouette
            for y in range(6, h - 6):
                for x in range(8, w - 8):
                    dx = (x - w / 2.0) / (w * 0.36)
                    dy = (y - h * 0.65) / (h * 0.42)
                    in_dome = (dx * dx + dy * dy <= 1.0)
                    in_ear = (y < h * 0.55) and (abs(x - w * 0.28) < (y * 0.55) or abs(x - w * 0.72) < (y * 0.55))
                    if in_dome or in_ear:
                        off = (y * w + x) * 4
                        buf[off : off + 4] = bytes((r, g, b, 235))
            piv_x, piv_y = w // 2, h - 4
        else:
            # Glasses twin-lens silhouette
            for y in range(6, h - 6):
                for x in range(6, w - 6):
                    l_d = ((x - w * 0.30) ** 2 + (y - h * 0.50) ** 2) ** 0.5
                    r_d = ((x - w * 0.70) ** 2 + (y - h * 0.50) ** 2) ** 0.5
                    bridge = (abs(y - h * 0.45) <= 2 and w * 0.42 <= x <= w * 0.58)
                    if l_d <= 10.5 or r_d <= 10.5 or bridge:
                        off = (y * w + x) * 4
                        a = 240 if (l_d >= 7.5 and r_d >= 7.5) or bridge else 120
                        buf[off : off + 4] = bytes((r, g, b, a))
            piv_x, piv_y = w // 2, h // 2
        png_bytes = encode_rgba_png_pure(bytes(buf), w, h)
        sprites.append(
            {
                "id": sp["id"],
                "label": sp["label"],
                "slot_type": sp["slot_type"],
                "w": w,
                "h": h,
                "pivot_x": piv_x,
                "pivot_y": piv_y,
                "png_bytes": png_bytes,
            }
        )
    return sprites


def generate_mock_head_track(
    clip_spec: Dict[str, Any], frame_count: int
) -> List[Tuple[int, int, int, int, int, int, int, int]]:
    """Generate realistic mock per-frame LOV2 dual-anchor (hat + glasses) lpk_dual_pose_t list."""
    anim = clip_spec["anim"]
    hidden = (
        anim.startswith("sleep_")
        or anim.startswith("lie_")
        or anim.startswith("left_")
        or anim.startswith("right_")
        or "hide" in anim
    )
    if hidden:
        return [(0, 0, 0, 0, 0, 0, 0, 0)] * frame_count

    poses: List[Tuple[int, int, int, int, int, int, int, int]] = []
    for f in range(frame_count):
        phase = (2.0 * math.pi * f) / max(1, frame_count)
        hx_q4 = int(round((180.0 + 2.5 * math.sin(phase)) * 16.0))
        hy_q4 = int(round((188.0 + 1.5 * math.cos(phase)) * 16.0))
        hr_q4 = int(round((2.0 * math.sin(phase)) * 16.0))
        hs_q8 = 256
        gx_q4 = int(round((180.0 + 3.2 * math.sin(phase)) * 16.0))
        gy_q4 = int(round((208.0 + 2.4 * math.cos(phase)) * 16.0))
        gr_q4 = int(round((2.5 * math.sin(phase)) * 16.0))
        gs_q8 = 256
        poses.append((hx_q4, hy_q4, hr_q4, hs_q8, gx_q4, gy_q4, gr_q4, gs_q8))
    return poses


def split_annexb_access_units(bitstream: bytes) -> List[bytes]:
    """
    Split a Baseline Annex-B H.264 stream (bf=0, repeat-headers=1) into exact per-frame
    Access Units. Leading non-VCL NALUs (AUD/SPS/PPS/SEI) stay attached to the
    immediately following VCL slice (IDR/non-IDR) so Frame 0 starts with SPS+PPS+IDR.
    """
    n = len(bitstream)
    starts: List[Tuple[int, int]] = []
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
        if (is_prefix or is_vcl) and has_vcl:
            aus.append(bytes(cur))
            cur = bytearray()
            has_vcl = False
        cur.extend(chunk)
        if is_vcl:
            has_vcl = True

    if cur and has_vcl:
        aus.append(bytes(cur))
    return aus


def _utf8_pad(text: str, total_len: int) -> bytes:
    raw = text.encode("utf-8")[: total_len - 1]
    while True:
        try:
            raw.decode("utf-8")
            break
        except UnicodeDecodeError:
            raw = raw[:-1]
    return raw.ljust(total_len, b"\x00")


def pack_lpk1(
    out_path: pathlib.Path,
    clips_data: List[Dict[str, Any]],
    width: int = 360,
    height: int = 640,
    fps_num: int = 60,
    fps_den: int = 1,
    pack_name: str = "Lilith 60FPS Spine Pack",
    ov_sprites: Optional[List[Dict[str, Any]]] = None,
    ov_tracks: Optional[List[Optional[List[Tuple[int, int, int, int]]]]] = None,
) -> None:
    if not clips_data or len(clips_data) > LPK_MAX_CLIPS:
        raise ValueError(f"clip_count must be 1..{LPK_MAX_CLIPS}, got {len(clips_data)}")

    clip_count = len(clips_data)
    table_offset = 64
    cursor = table_offset + clip_count * 64

    entries_bin = bytearray()
    tables_bin = bytearray()
    payloads_bin = bytearray()

    frame_table_offsets: List[int] = []
    for c in clips_data:
        frame_table_offsets.append(cursor)
        cursor += len(c["aus"]) * 4

    data_offsets: List[int] = []
    for c in clips_data:
        data_offsets.append(cursor)
        cursor += sum(len(au) for au in c["aus"])

    for idx, c in enumerate(clips_data):
        aus: List[bytes] = c["aus"]
        id_b = c["id"].encode("ascii")[:23].ljust(24, b"\x00")
        lbl_b = _utf8_pad(c["label"], 24)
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

    hdr = struct.pack(
        "<IHHHHHHIII36s",
        LPK_MAGIC,
        LPK_VERSION,
        width,
        height,
        fps_num,
        fps_den,
        0,
        clip_count,
        table_offset,
        0,
        _utf8_pad(pack_name, 36),
    )
    assert len(hdr) == 64
    assert len(entries_bin) == clip_count * 64

    # Optional LOV1 real-time overlay trailer (located at EOF - 16)
    ov_trailer = bytearray()
    if ov_sprites:
        if len(ov_sprites) > LPK_OV_MAX_SPRITES:
            raise ValueError(f"ov_sprites count exceeds {LPK_OV_MAX_SPRITES}")

        def _align4() -> None:
            nonlocal cursor
            pad = (-cursor) & 3
            if pad:
                ov_trailer.extend(b"\x00" * pad)
                cursor += pad

        _align4()
        sprite_entries = bytearray()
        for sp in ov_sprites:
            png_bytes: bytes = sp["png_bytes"]
            sp_off = cursor
            ov_trailer.extend(png_bytes)
            cursor += len(png_bytes)
            _align4()
            sp_id_b = sp["id"].encode("ascii")[:19].ljust(20, b"\x00")
            sp_lbl_b = _utf8_pad(sp["label"], 20)
            sprite_entries.extend(
                struct.pack(
                    "<20s20sBBHHhhHIII",
                    sp_id_b,
                    sp_lbl_b,
                    int(sp["slot_type"]) & 0xFF,
                    0,
                    int(sp["w"]) & 0xFFFF,
                    int(sp["h"]) & 0xFFFF,
                    int(sp["pivot_x"]),
                    int(sp["pivot_y"]),
                    0,
                    sp_off,
                    len(png_bytes),
                    0,
                )
            )

        assert len(sprite_entries) == len(ov_sprites) * 64
        _align4()
        sprite_off = cursor
        ov_trailer.extend(sprite_entries)
        cursor += len(sprite_entries)

        _align4()
        track_offs: List[int] = []
        for idx, c in enumerate(clips_data):
            fcnt = len(c["aus"])
            tr = ov_tracks[idx] if (ov_tracks and idx < len(ov_tracks)) else None
            if tr and len(tr) > 0:
                # Pad or trim defensively to exact AU frame_count (LOV2: 16B lpk_dual_pose_t per frame)
                norm_tr = list(tr[:fcnt])
                while len(norm_tr) < fcnt:
                    norm_tr.append(norm_tr[-1])
                track_offs.append(cursor)
                for row in norm_tr:
                    if len(row) >= 8:
                        hx, hy, hr, hs, gx, gy, gr, gs = row[:8]
                    else:
                        hx, hy, hr, hs = row[:4]
                        gx, gy, gr, gs = hx, hy, hr, hs
                    ov_trailer.extend(
                        struct.pack(
                            "<hhhHhhhH",
                            max(-32768, min(32767, int(hx))),
                            max(-32768, min(32767, int(hy))),
                            max(-32768, min(32767, int(hr))),
                            max(0, min(65535, int(hs))),
                            max(-32768, min(32767, int(gx))),
                            max(-32768, min(32767, int(gy))),
                            max(-32768, min(32767, int(gr))),
                            max(0, min(65535, int(gs))),
                        )
                    )
                cursor += fcnt * 16
            else:
                track_offs.append(0)

        _align4()
        track_tab_off = cursor
        for off in track_offs:
            ov_trailer.extend(struct.pack("<I", off))
        cursor += len(track_offs) * 4

        footer = struct.pack("<IIII", LPK_OV_MAGIC_V2, sprite_off, len(ov_sprites), track_tab_off)
        assert len(footer) == 16
        ov_trailer.extend(footer)
        cursor += 16

    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = out_path.with_suffix(out_path.suffix + ".tmp")
    with open(tmp_out, "wb") as f:
        f.write(hdr)
        f.write(entries_bin)
        f.write(tables_bin)
        f.write(payloads_bin)
        if ov_trailer:
            f.write(ov_trailer)
    tmp_out.replace(out_path)


def find_ffmpeg() -> str:
    exe = shutil.which("ffmpeg") or shutil.which("ffmpeg.exe")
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
    frames = max(6, int(round(duration_sec * fps)))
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
        "-preset",
        "ultrafast",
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


def make_baker_html(
    width: int,
    height: int,
    fps: int,
    packs_spec: List[Dict[str, Any]],
    with_overlays: bool = False,
    ssaa: int = 2,
) -> str:
    rw = width * ssaa
    rh = height * ssaa
    spec_json = json.dumps(packs_spec, ensure_ascii=False)
    ov_json = json.dumps(OV_SPRITE_SPECS if with_overlays else [], ensure_ascii=False)
    ov_flag = "true" if with_overlays else "false"
    return f"""<!doctype html>
<html><head><meta charset="utf-8"><title>Lilith 60FPS Baker</title></head>
<body style="margin:0;background:#080c12;overflow:hidden">
<canvas id="c" width="{rw}" height="{rh}" style="width:{rw}px;height:{rh}px"></canvas>
<script type="module">
import * as spine from './spine-webgl.min.js';

const W = {width}, H = {height}, RW = {rw}, RH = {rh}, SSAA = {ssaa}, FPS = {fps};
const PACKS = {spec_json};
const WITH_OVERLAYS = {ov_flag};
const OV_SPRITES = {ov_json};

function suggestOutfit(animName) {{
  if (animName.includes('_pajamas_') || animName.startsWith('sleep_') || animName.startsWith('lie_')) {{
    return 'default/pajamas';
  }}
  return 'default/casual';
}}

function buildSkinList(data, spec, animName) {{
  const baseName = spec.base_skin || suggestOutfit(animName);
  const hatName = spec.hat_skin || 'default/hat_none';
  const glassesName = spec.glasses_skin || 'default/glasses_none';
  const sofaName = spec.sofa_skin || 'default/sofa';

  let beddingName = spec.bedding_skin || '';
  if (!beddingName && (animName.includes('pajamas') || animName.startsWith('sleep_') || animName.startsWith('lie_'))) {{
    beddingName = 'default/bedding';
  }}

  let propName = spec.prop_skin || '';
  if (!propName) {{
    if (animName.includes('cake')) propName = 'default/birthday';
    else if (animName.includes('dessert')) propName = 'default/cake';
  }}

  const ordered = [baseName, glassesName, hatName, sofaName];
  if (beddingName) ordered.push(beddingName);
  if (propName) ordered.push(propName);
  return ordered.filter((n) => n && data.findSkin(n));
}}

function unionBounds(a, b) {{
  const minX = Math.min(a.x, b.x);
  const minY = Math.min(a.y, b.y);
  const maxX = Math.max(a.x + a.width, b.x + b.width);
  const maxY = Math.max(a.y + a.height, b.y + b.height);
  return {{ x: minX, y: minY, width: maxX - minX, height: maxY - minY }};
}}

function wrap180(deg) {{
  let d = ((deg + 180) % 360 + 360) % 360 - 180;
  return d;
}}

function clampInt(v, lo, hi) {{
  const n = Math.round(v);
  return n < lo ? lo : (n > hi ? hi : n);
}}

async function postJson(url, obj) {{
  let lastErr = null;
  for (let attempt = 0; attempt < 4; attempt++) {{
    try {{
      const r = await fetch(url, {{
        method: 'POST',
        headers: {{ 'Content-Type': 'application/json' }},
        body: JSON.stringify(obj),
      }});
      if (r.ok) return r.json();
      lastErr = new Error('POST ' + url + ' failed: ' + r.status);
    }} catch (err) {{
      lastErr = err;
    }}
    if (attempt < 3) await new Promise((res) => setTimeout(res, 100));
  }}
  throw lastErr || new Error('POST ' + url + ' failed');
}}

async function postBinary(url, rgbaBytes) {{
  let lastErr = null;
  for (let attempt = 0; attempt < 4; attempt++) {{
    try {{
      const r = await fetch(url, {{
        method: 'POST',
        headers: {{ 'Content-Type': 'application/octet-stream' }},
        body: rgbaBytes,
      }});
      if (r.ok) return;
      lastErr = new Error('POST ' + url + ' failed: ' + r.status);
    }} catch (err) {{
      lastErr = err;
    }}
    if (attempt < 3) await new Promise((res) => setTimeout(res, 100));
  }}
  throw lastErr || new Error('POST ' + url + ' failed after retries');
}}

const canvasEl = document.getElementById('c');
const rawRow = new Uint8Array(RW * RH * 4);
const flipped = new Uint8Array(RW * RH * 4);

function readFlippedRGBA(gl) {{
  gl.finish();
  gl.readPixels(0, 0, RW, RH, gl.RGBA, gl.UNSIGNED_BYTE, rawRow);
  const rowBytes = RW * 4;
  for (let y = 0; y < RH; y++) {{
    const srcOff = (RH - 1 - y) * rowBytes;
    flipped.set(rawRow.subarray(srcOff, srcOff + rowBytes), y * rowBytes);
  }}
  return flipped;
}}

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

        const baseBounds = {{
          x: Number.isFinite(data.x) ? data.x : -1231.66,
          y: Number.isFinite(data.y) ? data.y : 401.65,
          width: Number.isFinite(data.width) && data.width > 0 ? data.width : 2703.69,
          height: Number.isFinite(data.height) && data.height > 0 ? data.height : 4018.93,
        }};

        const gl = canvas.context.gl;
        const renderer = canvas.renderer;
        const cam = renderer.camera;

        // Dual reference anchors for LOV2:
        //   - Hat anchor:     front_head (13 hats/hair accessories)
        //   - Glasses anchor: front_sp_sunglasses / front_glasses (6 glasses/face stickers)
        let refHeadXpx = W / 2, refHeadYpx = H * 0.32, refHeadRot = 0, refHeadScaleWorldToPx = 1.0;
        let refGlsXpx = W / 2, refGlsYpx = H * 0.35, refGlsRot = 0, refGlsScaleWorldToPx = 1.0;
        const refCamX = baseBounds.x + baseBounds.width / 2;
        const refCamY = baseBounds.y + baseBounds.height / 2;
        const refCamZoom = Math.max(baseBounds.width / RW, baseBounds.height / RH) * 1.02;

        if (WITH_OVERLAYS) {{
          const refCombined = new spine.Skin('lilith-ov-ref');
          for (const sn of ['default/casual', 'acc/sunglasses', 'default/hat_none', 'default/sofa']) {{
            const s = data.findSkin(sn);
            if (s) refCombined.addSkin(s);
          }}
          skeleton.setSkin(refCombined);
          skeleton.setToSetupPose();
          skeleton.setSlotsToSetupPose();
          const refState = new spine.AnimationState(stateData);
          if (data.findAnimation('stand_casual_idle')) {{
            refState.setAnimation(0, 'stand_casual_idle', true);
            refState.apply(skeleton);
          }}
          skeleton.updateWorldTransform(spine.Physics.update);

          const refSlot = skeleton.findSlot('front_sp_sunglasses');
          const refHeadBone = skeleton.findBone('front_head') || (refSlot && refSlot.bone);
          if (refHeadBone) {{
            refHeadXpx = (refHeadBone.worldX - refCamX) / (refCamZoom * SSAA) + W / 2;
            refHeadYpx = H / 2 - (refHeadBone.worldY - refCamY) / (refCamZoom * SSAA);
            refHeadRot = refHeadBone.getWorldRotationX();
            const sxH = Math.abs(refHeadBone.getWorldScaleX());
            refHeadScaleWorldToPx = (sxH > 1e-4 ? sxH : 1.0) / (refCamZoom * SSAA);
          }}
          const refGlsBone = (refSlot && refSlot.bone) ? refSlot.bone : (skeleton.findBone('front_glasses') || refHeadBone);
          if (refGlsBone) {{
            refGlsXpx = (refGlsBone.worldX - refCamX) / (refCamZoom * SSAA) + W / 2;
            refGlsYpx = H / 2 - (refGlsBone.worldY - refCamY) / (refCamZoom * SSAA);
            refGlsRot = refGlsBone.getWorldRotationX();
            const sxG = Math.abs(refGlsBone.getWorldScaleX());
            refGlsScaleWorldToPx = (sxG > 1e-4 ? sxG : 1.0) / (refCamZoom * SSAA);
          }}

          // Collect default/hat_none slot indices so cat/dog ears do not duplicate hair bows
          const hatNoneSlotSet = new Set();
          const hatNoneSkin = data.findSkin('default/hat_none');
          if (hatNoneSkin && typeof hatNoneSkin.getAttachments === 'function') {{
            for (const att of hatNoneSkin.getAttachments()) {{
              hatNoneSlotSet.add(att.slotIndex);
            }}
          }}

          // Export all 19 transparent RGBA overlay sprites on transparent WebGL canvas
          for (const sp of OV_SPRITES) {{
            const targetSkin = data.findSkin(sp.skin);
            if (!targetSkin) {{
              await postJson('/api/ov_sprite_skip', {{ id: sp.id, skin: sp.skin }});
              continue;
            }}
            const spCombined = new spine.Skin('lilith-ov-sp');
            const casualSkin = data.findSkin('default/casual');
            if (casualSkin) spCombined.addSkin(casualSkin);
            spCombined.addSkin(targetSkin);

            skeleton.setSkin(spCombined);
            skeleton.setToSetupPose();
            skeleton.setSlotsToSetupPose();
            const spState = new spine.AnimationState(stateData);
            if (data.findAnimation('stand_casual_idle')) {{
              spState.setAnimation(0, 'stand_casual_idle', true);
              spState.apply(skeleton);
            }}
            skeleton.updateWorldTransform(spine.Physics.update);

            const allowedSlots = new Set();
            if (typeof targetSkin.getAttachments === 'function') {{
              for (const att of targetSkin.getAttachments()) {{
                if (sp.skip_hat_none && hatNoneSlotSet.has(att.slotIndex)) continue;
                allowedSlots.add(att.slotIndex);
              }}
            }}
            for (const slot of skeleton.slots) {{
              if (!allowedSlots.has(slot.data.index)) {{
                slot.setAttachment(null);
                slot.color.a = 0;
              }}
            }}

            gl.viewport(0, 0, RW, RH);
            cam.viewportWidth = RW;
            cam.viewportHeight = RH;
            cam.position.x = refCamX;
            cam.position.y = refCamY;
            cam.position.z = 0;
            cam.zoom = refCamZoom;
            cam.update();

            canvas.clear(0.0, 0.0, 0.0, 0.0);
            renderer.begin();
            renderer.drawSkeleton(skeleton, true);
            renderer.end();

            const isHatSlot = (sp.slot_type === {LPK_OV_SLOT_HAT});
            await postJson('/api/ov_sprite_begin', {{
              id: sp.id,
              label: sp.label,
              slot_type: sp.slot_type,
              ref_x: (isHatSlot ? refHeadXpx : refGlsXpx) * SSAA,
              ref_y: (isHatSlot ? refHeadYpx : refGlsYpx) * SSAA,
            }});
            await postBinary('/api/ov_sprite_rgba', readFlippedRGBA(gl));
          }}
        }}

        // Lightweight tracking skeleton for per-frame head pose extraction
        const trackSkeleton = WITH_OVERLAYS ? new spine.Skeleton(data) : null;

        for (const pack of PACKS) {{
          await postJson('/api/pack_begin', {{
            key: pack.key,
            filename: pack.filename,
            pack_name: pack.pack_name,
          }});

          for (const spec of pack.clips) {{
            const animName = spec.anim || spec.id;
            const anim = data.findAnimation(animName);
            if (!anim) {{
              await postJson('/api/clip_skip', {{ id: spec.id, anim: animName }});
              continue;
            }}

            const overlayName = spec.overlay_anim || '';
            const overlayAnim = overlayName ? data.findAnimation(overlayName) : null;

            let dur = anim.duration > 0.05 ? anim.duration : 1.0;
            if (overlayAnim && overlayAnim.duration > 0.2 && spec.category === {LPK_CAT_EMOTION}) {{
              dur = Math.max(overlayAnim.duration, Math.min(dur, 2.0));
            }}
            const totalFrames = Math.max(2, Math.round(dur * FPS));

            await postJson('/api/clip_begin', {{
              id: spec.id,
              anim: animName,
              label: spec.label,
              category: spec.category,
              flags: spec.flags,
              frames: totalFrames,
              duration: dur,
            }});

            const combined = new spine.Skin('lilith-bake');
            const skinNames = buildSkinList(data, spec, animName);
            for (const sn of skinNames) {{
              const s = data.findSkin(sn);
              if (s) combined.addSkin(s);
            }}
            if (!skinNames.length && data.defaultSkin) combined.addSkin(data.defaultSkin);

            skeleton.setSkin(combined);
            skeleton.setToSetupPose();
            skeleton.setSlotsToSetupPose();

            let animState = new spine.AnimationState(stateData);
            const isLoop = (spec.flags & 1) !== 0;
            animState.setAnimation(0, animName, isLoop);
            if (overlayAnim) {{
              animState.setAnimation(1, overlayName, true);
            }}

            // Prepare tracking skeleton (same outfit + acc/sunglasses + Track 1 overlayAnim!)
            let trackState = null;
            let trackSlot = null;
            let trackHeadBone = null;
            let trackGlsBone = null;
            if (trackSkeleton) {{
              const trCombined = new spine.Skin('lilith-track');
              const baseOutfit = spec.base_skin || suggestOutfit(animName);
              for (const sn of [baseOutfit, 'acc/sunglasses', 'default/hat_none', 'default/sofa']) {{
                const s = data.findSkin(sn);
                if (s) trCombined.addSkin(s);
              }}
              trackSkeleton.setSkin(trCombined);
              trackSkeleton.setToSetupPose();
              trackSkeleton.setSlotsToSetupPose();
              trackState = new spine.AnimationState(stateData);
              trackState.setAnimation(0, animName, isLoop);
              if (overlayAnim) {{
                trackState.setAnimation(1, overlayName, true);
              }}
              trackSlot = trackSkeleton.findSlot('front_sp_sunglasses');
              trackHeadBone = trackSkeleton.findBone('front_head');
              trackGlsBone = (trackSlot && trackSlot.bone) ? trackSlot.bone : trackSkeleton.findBone('front_glasses');
            }}

            const sampleBonePose = (bone, rRot, rScaleW2P) => {{
              if (!bone) return [0, 0, 0, 0];
              const xPx = (bone.worldX - cam.position.x) / cam.zoom + W / 2;
              const yPx = H / 2 - (bone.worldY - cam.position.y) / cam.zoom;
              const rotDelta = wrap180(bone.getWorldRotationX() - rRot);
              const sx = Math.abs(bone.getWorldScaleX());
              const relScale = (sx / cam.zoom) / rScaleW2P;
              if (xPx >= -100 && xPx <= W + 100 && yPx >= -100 && yPx <= H + 100 && relScale > 0.05) {{
                return [
                  clampInt(xPx * 16, -32768, 32767),
                  clampInt(yPx * 16, -32768, 32767),
                  clampInt(-rotDelta * 16, -32768, 32767),
                  clampInt(relScale * 256, 16, 1024),
                ];
              }}
              return [0, 0, 0, 0];
            }};

            let clipBounds = baseBounds;
            const isTransitionOrExpand =
              animName.startsWith('show_') || animName.includes('peek') || animName.includes('hide') ||
              animName.includes('to_sofa') || animName.includes('get_off_sofa') ||
              animName.includes('stand_up') || animName.includes('lie_down');
            const isDynamicPose =
              animName.startsWith('sit_') || animName.startsWith('sleep_') || animName.startsWith('lie_') ||
              isTransitionOrExpand;

            if (isDynamicPose) {{
              // Sample 12 evenly spaced timestamps across [0..dur] and union all valid bounds
              // so transitions like sleep_stand_up never clip the head/ears/hat!
              const SAMPLES = 12;
              const stepDt = dur / (SAMPLES - 1);
              let sampled = null;
              const bOff = new spine.Vector2();
              const bSize = new spine.Vector2();
              for (let s = 0; s < SAMPLES; s++) {{
                if (s > 0) animState.update(stepDt);
                animState.apply(skeleton);
                skeleton.updateWorldTransform(spine.Physics.update);
                skeleton.getBounds(bOff, bSize);
                if (Number.isFinite(bOff.x) && Number.isFinite(bOff.y) &&
                    Number.isFinite(bSize.x) && Number.isFinite(bSize.y) &&
                    bSize.x > 200 && bSize.y > 200) {{
                  const curB = {{ x: bOff.x, y: bOff.y, width: bSize.x, height: bSize.y }};
                  sampled = sampled ? unionBounds(sampled, curB) : curB;
                }}
              }}
              if (sampled) {{
                clipBounds = isTransitionOrExpand ? unionBounds(baseBounds, sampled) : sampled;
              }}
              // Reset skeleton & recreate clean AnimationState before Frame 0 to avoid Spine Physics residue
              skeleton.setToSetupPose();
              skeleton.setSlotsToSetupPose();
              animState = new spine.AnimationState(stateData);
              animState.setAnimation(0, animName, isLoop);
              if (overlayAnim) {{
                animState.setAnimation(1, overlayName, true);
              }}
            }}

            const clipPoses = [];
            const dt = 1.0 / FPS;
            for (let f = 0; f < totalFrames; f++) {{
              if (f > 0) {{
                animState.update(dt);
                if (trackState) trackState.update(dt);
              }}
              animState.apply(skeleton);
              skeleton.updateWorldTransform(spine.Physics.update);

              gl.viewport(0, 0, RW, RH);
              cam.viewportWidth = RW;
              cam.viewportHeight = RH;
              cam.position.x = clipBounds.x + clipBounds.width / 2;
              cam.position.y = clipBounds.y + clipBounds.height / 2;
              cam.position.z = 0;
              cam.zoom = Math.max(clipBounds.width / RW, clipBounds.height / RH) * 1.02;
              cam.update();

              if (trackSkeleton && trackState) {{
                trackState.apply(trackSkeleton);
                trackSkeleton.updateWorldTransform(spine.Physics.update);
                const frontVisible = Boolean(
                  trackSlot && trackSlot.bone && trackSlot.bone.active &&
                  trackSlot.getAttachment() && trackSlot.color.a > 0.1
                );
                if (frontVisible) {{
                  const hp = sampleBonePose(trackHeadBone || trackGlsBone, refHeadRot, refHeadScaleWorldToPx);
                  const gp = sampleBonePose(trackGlsBone || trackHeadBone, refGlsRot, refGlsScaleWorldToPx);
                  clipPoses.push([hp[0], hp[1], hp[2], hp[3], gp[0], gp[1], gp[2], gp[3]]);
                }} else {{
                  clipPoses.push([0, 0, 0, 0, 0, 0, 0, 0]);
                }}
              }}

              canvas.clear(0.033, 0.047, 0.070, 1.0);
              renderer.begin();
              renderer.drawSkeleton(skeleton, true);
              renderer.end();

              await postBinary('/api/frame', readFlippedRGBA(gl));
            }}
            await postJson('/api/clip_end', {{
              id: spec.id,
              poses: WITH_OVERLAYS ? clipPoses : null,
            }});
          }}

          await postJson('/api/pack_end', {{ key: pack.key, filename: pack.filename }});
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
  webglConfig: {{ alpha: true, premultipliedAlpha: false, antialias: true, preserveDrawingBuffer: true }},
}});
</script>
</body></html>"""


def bake_packs_from_spine_package(
    package_dir: pathlib.Path,
    pack_jobs: List[Dict[str, Any]],
    width: int,
    height: int,
    fps: int,
    crf: int,
    browser_path: str,
    out_icon_path: Optional[pathlib.Path] = None,
    with_overlays: bool = False,
    ssaa: int = 2,
) -> List[Tuple[pathlib.Path, int, int]]:
    preview_dir = package_dir / "Preview"
    if not (preview_dir / "assets" / "Lilith.skel").is_file():
        raise RuntimeError(f"无效的 Spine 资源包目录，缺少 Preview/assets/Lilith.skel: {package_dir}")

    ssaa = 2 if ssaa >= 2 else 1
    render_w = width * ssaa
    render_h = height * ssaa

    ffmpeg_exe = find_ffmpeg()
    browser_exe = find_browser(browser_path)

    packs_spec = [
        {
            "key": job["key"],
            "filename": job["out_path"].name,
            "pack_name": job["pack_name"],
            "clips": job["clips"],
        }
        for job in pack_jobs
    ]
    job_by_key = {job["key"]: job for job in pack_jobs}
    baker_html = make_baker_html(
        width, height, fps, packs_spec, with_overlays=with_overlays, ssaa=ssaa
    ).encode("utf-8")

    done_evt = threading.Event()
    err_holder: List[str] = []
    results: List[Tuple[pathlib.Path, int, int]] = []
    ov_sprites_baked: List[Dict[str, Any]] = []
    state_lock = threading.Lock()
    cur_state: Dict[str, Any] = {
        "pack_key": None,
        "pack_clips": [],
        "pack_tracks": [],
        "proc": None,
        "stdout_chunks": [],
        "reader": None,
        "meta": None,
        "frame_idx": 0,
        "icon_saved": False,
        "ov_meta": None,
    }

    def start_ffmpeg() -> Tuple[subprocess.Popen, List[bytes], threading.Thread]:
        gop = str(max(fps * 10, 600))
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
            f"{render_w}x{render_h}",
            "-r",
            str(fps),
            "-i",
            "pipe:0",
        ]
        if ssaa > 1:
            cmd.extend(["-vf", f"scale={width}:{height}:flags=lanczos"])
        cmd.extend([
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
            gop,
            "-keyint_min",
            gop,
            "-x264-params",
            "repeat-headers=1:annexb=1",
            "-crf",
            str(crf),
            "-maxrate",
            "2200k",
            "-bufsize",
            "4400k",
            "-f",
            "h264",
            "pipe:1",
        ])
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
                            save_icon_from_rgba_frame(body, render_w, render_h, out_icon_path)
                        except Exception as exc:
                            print(f"[bake] warning: icon crop failed: {exc}")
                self.send_response(200)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            if self.path == "/api/ov_sprite_rgba":
                with state_lock:
                    om = cur_state["ov_meta"]
                    if om is not None:
                        cropped = crop_and_encode_sprite_png(
                            body,
                            render_w,
                            render_h,
                            float(om["ref_x"]),
                            float(om["ref_y"]),
                            max_dim=260,
                        )
                        if cropped is not None:
                            sw, sh, px, py, png_b = cropped
                            ov_sprites_baked.append(
                                {
                                    "id": om["id"],
                                    "label": om["label"],
                                    "slot_type": int(om["slot_type"]),
                                    "w": sw,
                                    "h": sh,
                                    "pivot_x": px,
                                    "pivot_y": py,
                                    "png_bytes": png_b,
                                }
                            )
                            print(
                                f"  [ov] {om['id']} ({om['label']}): "
                                f"{sw}x{sh} pivot=({px},{py}) png={len(png_b)} B"
                            )
                        else:
                            print(f"  [ov-warn] {om['id']} rendered empty alpha, skipped")
                        cur_state["ov_meta"] = None
                self.send_response(200)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            payload = json.loads(body.decode("utf-8")) if body else {}
            with state_lock:
                if self.path == "/api/ov_sprite_begin":
                    cur_state["ov_meta"] = payload
                elif self.path == "/api/ov_sprite_skip":
                    print(f"  [ov-skip] missing skin '{payload.get('skin')}' for '{payload.get('id')}'")
                elif self.path == "/api/pack_begin":
                    cur_state["pack_key"] = payload["key"]
                    cur_state["pack_clips"] = []
                    cur_state["pack_tracks"] = []
                    print(f"\n[pack] === Baking {payload['filename']} ({payload['pack_name']}) ===")
                elif self.path == "/api/clip_begin":
                    proc, chunks, reader = start_ffmpeg()
                    cur_state.update(
                        proc=proc,
                        stdout_chunks=chunks,
                        reader=reader,
                        meta=payload,
                        frame_idx=0,
                    )
                    print(
                        f"  [clip] {payload['id']} ({payload['label']}): "
                        f"{payload['frames']}f ({payload['duration']:.2f}s @ {fps}fps)"
                    )
                elif self.path == "/api/clip_end":
                    proc = cur_state["proc"]
                    reader = cur_state["reader"]
                    chunks = cur_state["stdout_chunks"]
                    meta = cur_state["meta"]
                    if proc is not None:
                        if proc.stdin:
                            proc.stdin.close()
                        proc.wait(timeout=45)
                    if reader is not None:
                        reader.join(timeout=15)
                    h264_bytes = b"".join(chunks)
                    aus = split_annexb_access_units(h264_bytes)
                    if not aus:
                        err_holder.append(f"Clip {meta['id']} produced 0 Annex-B frames")
                    else:
                        cur_state["pack_clips"].append(
                            {
                                "id": meta["id"],
                                "label": meta["label"],
                                "category": int(meta["category"]),
                                "flags": int(meta["flags"]),
                                "aus": aus,
                            }
                        )
                        raw_poses = payload.get("poses")
                        if with_overlays and isinstance(raw_poses, list):
                            cur_state["pack_tracks"].append(
                                [tuple(int(v) for v in p) for p in raw_poses]
                            )
                        else:
                            cur_state["pack_tracks"].append(None)
                        print(f"         -> {len(aus)} AUs, {len(h264_bytes) / 1024:.1f} KiB")
                    cur_state.update(
                        proc=None,
                        stdout_chunks=[],
                        reader=None,
                        meta=None,
                        frame_idx=0,
                    )
                elif self.path == "/api/clip_skip":
                    print(f"  [skip] missing anim '{payload.get('anim')}' for id '{payload.get('id')}'")
                elif self.path == "/api/pack_end":
                    pk = cur_state["pack_key"]
                    clips_done = cur_state["pack_clips"]
                    tracks_done = cur_state["pack_tracks"]
                    job = job_by_key[pk]
                    if clips_done:
                        pack_lpk1(
                            job["out_path"],
                            clips_done,
                            width=width,
                            height=height,
                            fps_num=fps,
                            fps_den=1,
                            pack_name=job["pack_name"],
                            ov_sprites=ov_sprites_baked if (with_overlays and ov_sprites_baked) else None,
                            ov_tracks=tracks_done if (with_overlays and ov_sprites_baked) else None,
                        )
                        sz = job["out_path"].stat().st_size
                        results.append((job["out_path"], len(clips_done), sz))
                        ov_note = f", LOV2={len(ov_sprites_baked)} sprites" if (with_overlays and ov_sprites_baked) else ""
                        print(
                            f"[pack] SAVED {job['out_path'].name}: "
                            f"{len(clips_done)} clips{ov_note}, {sz / (1024 * 1024):.2f} MiB"
                        )
                    else:
                        err_holder.append(f"Pack {job['out_path'].name} produced 0 clips")
                    cur_state["pack_clips"] = []
                    cur_state["pack_tracks"] = []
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
            f"--window-size={render_w},{render_h}",
            url,
        ]
        print(f"[bake] launching headless browser ({len(pack_jobs)} pack(s), ssaa={ssaa}x -> {render_w}x{render_h}, overlays={with_overlays}): {browser_exe}")
        browser_proc = subprocess.Popen(
            browser_cmd,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if not done_evt.wait(timeout=3600):
            raise RuntimeError("无头浏览器渲染超时（>3600s）")
        if err_holder:
            raise RuntimeError("烘焙出错: " + "; ".join(err_holder))
        return results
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


def parse_pack_filter(raw: str) -> Optional[set]:
    s = (raw or "").strip()
    if not s:
        return None
    out = set()
    for tok in s.split(","):
        t = tok.strip()
        if not t:
            continue
        if t.isdigit() and len(t) == 1:
            t = "0" + t
        out.add(t)
    return out


def print_summary(results: List[Tuple[pathlib.Path, int, int]], elapsed_s: float) -> None:
    total_clips = sum(r[1] for r in results)
    total_bytes = sum(r[2] for r in results)
    print("\n================ LILITH BAKE SUMMARY ================")
    for p, cnt, sz in results:
        print(f"  {p.name:<32s} | {cnt:3d} clips | {sz / (1024 * 1024):6.2f} MiB ({sz} B)")
    print("-----------------------------------------------------")
    print(
        f"  TOTAL: {len(results)} pack(s), {total_clips} clips, "
        f"{total_bytes / (1024 * 1024):.2f} MiB ({total_bytes} B) in {elapsed_s:.2f}s"
    )
    print("=====================================================")


def main() -> int:
    validate_suite_definitions()

    ap = argparse.ArgumentParser(description="Lilith 60 FPS Spine-to-LPK1+LOV1 Offline Baker")
    ap.add_argument("--package", default="", help="Path to Lilith_Spine_Package directory")
    ap.add_argument("--out", default="", help="Single-pack output lilith.lpack file path")
    ap.add_argument("--out-dir", default="", help="Modular suite output directory (e.g. packs/)")
    ap.add_argument("--suite", choices=("", "all"), default="", help="Full suite mode ('all')")
    ap.add_argument("--single-file", action="store_true", help="Combine suite clips into one single .lpack (--out)")
    ap.add_argument("--with-overlays", action="store_true", help="Embed LOV1 19 transparent accessory PNGs + per-frame head tracking")
    ap.add_argument("--bake-all-outfits", action="store_true", help="Batch-bake all 13 themed zero-clipping outfits into --out-dir in one browser session")
    ap.add_argument("--packs", default="", help="Comma-separated pack keys to bake (e.g. 01,04,05)")
    ap.add_argument("--only", default="", help="Filter pack keys when using --suite all (e.g. 01,04)")
    ap.add_argument("--skip-existing", action="store_true", help="Skip already valid non-empty .lpack files")
    ap.add_argument(
        "--preset",
        choices=("", "flash", "full", "outfit", "outfit-lite"),
        default="",
        help="Single-pack preset: flash | full | outfit (24 clips) | outfit-lite (12 clips)",
    )
    ap.add_argument("--fps", type=int, default=60, help="Target frame rate (default 60)")
    ap.add_argument("--crf", type=int, default=26, help="x264 CRF quality (default 26)")
    ap.add_argument("--width", type=int, default=360, help="Output video width (default 360)")
    ap.add_argument("--height", type=int, default=640, help="Output video height (default 640)")
    ap.add_argument("--ssaa", type=int, choices=(1, 2), default=2, help="WebGL supersampling factor (1 or 2, default 2)")
    ap.add_argument("--browser", default="", help="Optional custom msedge/chrome executable path")
    ap.add_argument("--out-icon", default="", help="Optional 64x64 PNG icon cropped from stand_casual_idle frame 0")
    # Custom zero-clipping native outfit customization
    ap.add_argument("--outfit", choices=("", "casual", "pajamas"), default="", help="Override main outfit skin")
    ap.add_argument("--hat", default="", help="Override hat skin natively across clips (e.g. acc/blackcat)")
    ap.add_argument("--glasses", default="", help="Override glasses skin natively across clips (e.g. acc/sunglasses)")
    ap.add_argument("--sofa", default="", help="Override sofa skin natively on sit clips (e.g. acc/sofa_princess)")
    ap.add_argument("--bedding", default="", help="Override bedding skin natively on sleep/lie clips")
    ap.add_argument("--pack-name", default="", help="Custom UTF-8 pack title stored in LPK1 header")
    ap.add_argument("--mock", action="store_true", help="Generate valid 60 FPS test LPK1(+LOV1) via ffmpeg testsrc2")
    args = ap.parse_args()

    key_filter = parse_pack_filter(args.only) or parse_pack_filter(args.packs)
    is_batch_outfits = bool(args.bake_all_outfits)
    is_suite_selected = bool(args.suite == "all" or args.packs)
    is_single_suite = bool(not is_batch_outfits and args.single_file and (is_suite_selected or not args.out_dir))
    is_modular_dir = bool(not is_batch_outfits and (is_suite_selected or args.out_dir) and not args.single_file)

    pack_jobs: List[Dict[str, Any]] = []
    skipped_results: List[Tuple[pathlib.Path, int, int]] = []

    if is_batch_outfits:
        if not args.out_dir:
            ap.error("--bake-all-outfits 模式必须提供 --out-dir <outfits目录>")
        out_dir = pathlib.Path(args.out_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        eff_preset = args.preset or "outfit-lite"
        if eff_preset == "outfit":
            tmpl_clips = list(OUTFIT_PRESET)
        elif eff_preset == "outfit-lite":
            tmpl_clips = list(OUTFIT_LITE_PRESET)
        else:
            ap.error("--bake-all-outfits 仅支持 --preset outfit-lite (默认) 或 outfit")
        for th in ALL_OUTFIT_THEMES:
            if key_filter is not None and th["key"] not in key_filter:
                continue
            target = out_dir / th["filename"]
            if args.skip_existing and is_valid_existing_lpack(target):
                print(f"[skip-existing] {target.name} ({target.stat().st_size} B)")
                skipped_results.append((target, len(tmpl_clips), target.stat().st_size))
                continue
            clips_theme = apply_custom_outfit_overrides(
                tmpl_clips,
                outfit=args.outfit or "casual",
                hat=th["hat"],
                glasses=th["glasses"],
                sofa=th["sofa"],
                bedding=th["bedding"],
            )
            pack_jobs.append(
                {
                    "key": f"outfit_{th['key']}",
                    "out_path": target,
                    "pack_name": th["pack_name"],
                    "clips": clips_theme,
                }
            )
        if not pack_jobs and not skipped_results:
            ap.error("未匹配到任何主题穿搭，请检查 --only / --packs 参数（支持 01..13）")
    elif is_single_suite:
        if not args.out:
            ap.error("--single-file 模式必须提供 --out <lilith.lpack路径>")
        combined_clips: List[Dict[str, Any]] = []
        for pack in SUITE_PACKS:
            if key_filter is not None and pack["key"] not in key_filter:
                continue
            for c in pack["clips"]:
                # Single-file base pack skips the 20 redundant single-slot hat (14) + glasses (6)
                # clips -> 99 full-featured clips (outfits/*.lpack handles native mix-and-match).
                if c["category"] in (LPK_CAT_CLOSET_HAT, LPK_CAT_CLOSET_GLASSES):
                    continue
                combined_clips.append(c)
        if not combined_clips:
            ap.error("未匹配到任何切片，请检查 --packs / --only 参数")
        combined_clips = apply_custom_outfit_overrides(
            combined_clips,
            outfit=args.outfit,
            hat=args.hat,
            glasses=args.glasses,
            sofa=args.sofa,
            bedding=args.bedding,
        )
        default_name = "Lilith 60FPS All-In-One LOV2" if args.with_overlays else "经典默认 (基础包)"
        pack_jobs.append(
            {
                "key": "single_suite",
                "out_path": pathlib.Path(args.out),
                "pack_name": args.pack_name or default_name,
                "clips": combined_clips,
            }
        )
    elif is_modular_dir:
        if not args.out_dir:
            ap.error("模块化分包模式 (--suite / --packs) 必须提供 --out-dir <目录>，或加 --single-file --out <路径>")
        out_dir = pathlib.Path(args.out_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        for pack in SUITE_PACKS:
            if key_filter is not None and pack["key"] not in key_filter:
                continue
            target = out_dir / pack["filename"]
            if args.skip_existing and is_valid_existing_lpack(target):
                print(f"[skip-existing] {target.name} ({target.stat().st_size} B)")
                skipped_results.append((target, len(pack["clips"]), target.stat().st_size))
                continue
            clips_mod = apply_custom_outfit_overrides(
                pack["clips"],
                outfit=args.outfit,
                hat=args.hat,
                glasses=args.glasses,
                sofa=args.sofa,
                bedding=args.bedding,
            )
            pack_jobs.append(
                {
                    "key": pack["key"],
                    "out_path": target,
                    "pack_name": args.pack_name or pack["pack_name"],
                    "clips": clips_mod,
                }
            )
        if not pack_jobs and not skipped_results:
            ap.error("未匹配到任何模块包，请检查 --packs / --only 参数（支持 01..08）")
    else:
        if not args.out:
            ap.error("单包模式必须提供 --out <lilith.lpack路径>，或使用 --suite all --out-dir <目录>")
        eff_preset = args.preset or "flash"
        if eff_preset == "outfit":
            raw_clips = list(OUTFIT_PRESET)
            default_pname = "莉莉丝专属穿搭"
        elif eff_preset == "outfit-lite":
            raw_clips = list(OUTFIT_LITE_PRESET)
            default_pname = "莉莉丝轻享穿搭"
        else:
            preset_rows = list(FLASH_PRESET)
            if eff_preset == "full":
                preset_rows.extend(FULL_EXTRA_PRESET)
            raw_clips = legacy_preset_to_clips(preset_rows)
            default_pname = f"Lilith {eff_preset.upper()} {args.fps}FPS"
        clips_leg = apply_custom_outfit_overrides(
            raw_clips,
            outfit=args.outfit,
            hat=args.hat,
            glasses=args.glasses,
            sofa=args.sofa,
            bedding=args.bedding,
        )
        pack_jobs.append(
            {
                "key": "single",
                "out_path": pathlib.Path(args.out),
                "pack_name": args.pack_name or default_pname,
                "clips": clips_leg,
            }
        )

    t0 = time.time()
    if not pack_jobs:
        print_summary(skipped_results, time.time() - t0)
        return 0

    if args.mock:
        ffmpeg_exe = find_ffmpeg()
        results = list(skipped_results)
        mock_ov_sprites = generate_mock_ov_sprites() if args.with_overlays else None
        mock_dur = 0.15 if (is_batch_outfits or is_single_suite or is_modular_dir) else 0.4
        for p_idx, job in enumerate(pack_jobs):
            clips_data: List[Dict[str, Any]] = []
            ov_tracks: List[Optional[List[Sequence[int]]]] = []
            for c_idx, c in enumerate(job["clips"]):
                aus = encode_mock_clip(
                    ffmpeg_exe,
                    args.width,
                    args.height,
                    args.fps,
                    args.crf,
                    duration_sec=mock_dur,
                    hue_deg=((p_idx * 45 + c_idx * 17) % 360),
                )
                clips_data.append(
                    {
                        "id": c["id"],
                        "label": c["label"],
                        "category": c["category"],
                        "flags": c["flags"],
                        "aus": aus,
                    }
                )
                if args.with_overlays:
                    ov_tracks.append(generate_mock_head_track(c, len(aus)))
            pack_lpk1(
                job["out_path"],
                clips_data,
                width=args.width,
                height=args.height,
                fps_num=args.fps,
                fps_den=1,
                pack_name=job["pack_name"],
                ov_sprites=mock_ov_sprites,
                ov_tracks=ov_tracks if args.with_overlays else None,
            )
            sz = job["out_path"].stat().st_size
            results.append((job["out_path"], len(clips_data), sz))
            ov_note = f", LOV2={len(mock_ov_sprites)} sprites" if mock_ov_sprites else ""
            print(f"[bake-mock] OK -> {job['out_path']} ({sz} B, {len(clips_data)} clips{ov_note})")
        print_summary(results, time.time() - t0)
        return 0

    if not args.package:
        ap.error("非 --mock 模式必须提供 --package <Lilith_Spine_Package目录>")

    baked = bake_packs_from_spine_package(
        package_dir=pathlib.Path(args.package),
        pack_jobs=pack_jobs,
        width=args.width,
        height=args.height,
        fps=args.fps,
        crf=args.crf,
        browser_path=args.browser,
        out_icon_path=pathlib.Path(args.out_icon) if args.out_icon else None,
        with_overlays=args.with_overlays,
        ssaa=args.ssaa,
    )
    print_summary(skipped_results + baked, time.time() - t0)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
