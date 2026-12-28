#!/usr/bin/env python3
"""
Generate & validate cloud store index.json for ArkEPass RTOS orphan branches:
  - store-apps      : third-party & optional .epapp packages under apps/<slug>/
  - store-operators : operator asset packs under operators/<op_id>/
  - store-themes    : official & community theme packs under themes/<id>/

Supports:
  1. Generating deterministic index.json with SHA-256 / CRC32 / file sizes
  2. Strict PR validation (--check) including zip-slip & epconfig.json checks
  3. Dual-track operator storage: in-branch pack.zip OR external download_url
     (e.g. a dedicated GitHub Release tag `operator-packs` to keep .git small)
  4. Preserving generated_at when catalog entries are semantically unchanged
     to avoid noisy CI commits
  5. Bootstrapping skeleton directories/README for a new orphan branch (--init-skeleton)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import posixpath
import re
import struct
import sys
import zipfile
import zlib
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

STORE_INDEX_SCHEMA = 1
DEFAULT_REPO = "Rafael-Ikaros/ArkEpass-RTOS"

RE_SLUG = re.compile(r"^[a-z0-9][a-z0-9_-]{0,47}$")
RE_OP_ID = re.compile(r"^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$")
RE_THEME_ID = re.compile(r"^[a-z0-9][a-z0-9_-]{0,22}$")
RE_SHA256 = re.compile(r"^[0-9a-fA-F]{64}$")

MAX_THEME_PACK_FILES = 32
MAX_THEME_UNCOMPRESSED_BYTES = 7 * 1024 * 1024  # 7 MiB TPK1 / RFJ1 DRAM limit

PREVIEW_CANDIDATES = ("preview.png", "preview.jpg", "preview.jpeg", "preview.webp")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def crc32_file(path: Path) -> str:
    crc = 0
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            crc = zlib.crc32(chunk, crc)
    return f"0x{crc & 0xFFFFFFFF:08x}"


def epapp_crc32(path: Path) -> str:
    """Return IEEE CRC32 of the ELF payload for mk_epapp.py EPAP containers, else whole-file CRC32."""
    raw = path.read_bytes()
    if len(raw) >= 64 and raw[:4] == b"EPAP":
        _magic, _ver, _abi, _flags, elf_len, hdr_crc = struct.unpack_from("<IHHIII", raw, 0)
        if 64 + elf_len != len(raw):
            raise ValueError(
                f"{path.name}: corrupt EPAP container (64 + elf_len {elf_len} != file size {len(raw)})"
            )
        payload_crc = zlib.crc32(raw[64 : 64 + elf_len]) & 0xFFFFFFFF
        if payload_crc != hdr_crc:
            raise ValueError(
                f"{path.name}: EPAP payload CRC32 0x{payload_crc:08x} != header crc32 0x{hdr_crc:08x}"
            )
        return f"0x{hdr_crc:08x}"
    return crc32_file(path)


def _clean_str_list(raw: Any) -> list[str]:
    if not isinstance(raw, list):
        return []
    out: list[str] = []
    seen: set[str] = set()
    for item in raw:
        s = str(item).strip()
        if s and s not in seen:
            seen.add(s)
            out.append(s)
    return out


def validate_operator_pack_zip(zip_path: Path) -> tuple[int, int]:
    """
    Validate an operator pack.zip archive:
      - Must be a readable zip archive
      - No path traversal (..), absolute paths, or Windows drive letters
      - Must contain epconfig.json at root or under a single common top-level directory
    Returns (file_count, total_uncompressed_bytes).
    """
    if not zip_path.is_file():
        raise ValueError(f"pack archive not found: {zip_path}")

    try:
        zf = zipfile.ZipFile(zip_path, "r")
    except zipfile.BadZipFile as exc:
        raise ValueError(f"invalid zip archive {zip_path.name}: {exc}") from exc

    with zf:
        file_entries: list[tuple[str, int]] = []
        for info in zf.infolist():
            raw_name = info.filename.replace("\\", "/")
            if not raw_name or raw_name.endswith("/"):
                continue
            if raw_name.startswith("/") or re.match(r"^[a-zA-Z]:", raw_name):
                raise ValueError(f"unsafe absolute path in {zip_path.name}: {info.filename!r}")
            parts = [p for p in raw_name.split("/") if p not in ("", ".")]
            if any(p == ".." for p in parts):
                raise ValueError(f"unsafe path traversal in {zip_path.name}: {info.filename!r}")
            # Skip macOS metadata noise
            if parts and (parts[0] == "__MACOSX" or parts[-1] == ".DS_Store"):
                continue
            norm = posixpath.join(*parts)
            file_entries.append((norm, info.file_size))

        if not file_entries:
            raise ValueError(f"zip archive {zip_path.name} contains no files")

        # Determine whether all files sit inside one common top-level folder
        top_dirs = {p.split("/", 1)[0] for p, _ in file_entries if "/" in p}
        has_root_file = any("/" not in p for p, _ in file_entries)
        strip_prefix = ""
        if not has_root_file and len(top_dirs) == 1:
            strip_prefix = next(iter(top_dirs)) + "/"

        has_epconfig = False
        total_uncompressed = 0
        for rel, sz in file_entries:
            eff = rel[len(strip_prefix):] if strip_prefix and rel.startswith(strip_prefix) else rel
            if eff.lower() == "epconfig.json":
                has_epconfig = True
            total_uncompressed += sz

        if not has_epconfig:
            raise ValueError(
                f"zip archive {zip_path.name} must contain epconfig.json "
                f"(at archive root or inside a single top-level directory)"
            )
        return len(file_entries), total_uncompressed


def validate_theme_pack_zip(zip_path: Path) -> tuple[int, int]:
    """
    Validate a theme pack.zip archive:
      - Must be a readable zip archive
      - No path traversal (..), absolute paths, or Windows drive letters (skip __MACOSX/.DS_Store)
      - Must contain at least one of theme.json or epconfig.json (at root or under a single common top-level directory)
      - Total uncompressed size <= 7 MiB (TPK1 / RFJ1 DRAM limit)
      - File count 1..32
    Returns (file_count, total_uncompressed_bytes).
    """
    if not zip_path.is_file():
        raise ValueError(f"theme pack archive not found: {zip_path}")

    try:
        zf = zipfile.ZipFile(zip_path, "r")
    except zipfile.BadZipFile as exc:
        raise ValueError(f"invalid zip archive {zip_path.name}: {exc}") from exc

    with zf:
        file_entries: list[tuple[str, zipfile.ZipInfo]] = []
        for info in zf.infolist():
            raw_name = info.filename.replace("\\", "/")
            if not raw_name or raw_name.endswith("/"):
                continue
            if raw_name.startswith("/") or re.match(r"^[a-zA-Z]:", raw_name):
                raise ValueError(f"unsafe absolute path in {zip_path.name}: {info.filename!r}")
            parts = [p for p in raw_name.split("/") if p not in ("", ".")]
            if any(p == ".." for p in parts):
                raise ValueError(f"unsafe path traversal in {zip_path.name}: {info.filename!r}")
            if parts and (parts[0] == "__MACOSX" or parts[-1] == ".DS_Store" or parts[-1].startswith("._")):
                continue
            norm = posixpath.join(*parts)
            file_entries.append((norm, info))

        if not file_entries:
            raise ValueError(f"zip archive {zip_path.name} contains no files")
        if len(file_entries) > MAX_THEME_PACK_FILES:
            raise ValueError(
                f"zip archive {zip_path.name} has {len(file_entries)} files (max {MAX_THEME_PACK_FILES})"
            )

        top_dirs = {p.split("/", 1)[0] for p, _ in file_entries if "/" in p}
        has_root_file = any("/" not in p for p, _ in file_entries)
        strip_prefix = ""
        if not has_root_file and len(top_dirs) == 1:
            strip_prefix = next(iter(top_dirs)) + "/"

        has_theme_json = False
        has_epconfig = False
        total_uncompressed = 0
        for rel, info in file_entries:
            eff = rel[len(strip_prefix):] if strip_prefix and rel.startswith(strip_prefix) else rel
            if "/" in eff or len(eff) == 0 or len(eff) >= 40 or ":" in eff or ".." in eff:
                raise ValueError(
                    f"theme pack {zip_path.name} requires flat safe basenames (<40 chars): {eff!r}"
                )
            low = eff.lower()
            if low == "theme.json":
                has_theme_json = True
                try:
                    json.loads(zf.read(info).decode("utf-8"))
                except Exception as exc:
                    raise ValueError(f"{zip_path.name}: invalid theme.json ({exc})") from exc
            elif low == "epconfig.json":
                has_epconfig = True
                try:
                    json.loads(zf.read(info).decode("utf-8"))
                except Exception as exc:
                    raise ValueError(f"{zip_path.name}: invalid epconfig.json ({exc})") from exc
            total_uncompressed += info.file_size
            if total_uncompressed > MAX_THEME_UNCOMPRESSED_BYTES:
                raise ValueError(
                    f"theme pack {zip_path.name} uncompressed size {total_uncompressed} exceeds "
                    f"7 MiB TPK1 limit ({MAX_THEME_UNCOMPRESSED_BYTES})"
                )

        if not (has_theme_json or has_epconfig):
            raise ValueError(
                f"zip archive {zip_path.name} must contain theme.json or epconfig.json "
                f"(at archive root or inside a single top-level directory)"
            )
        return len(file_entries), total_uncompressed


def build_apps_index(root: Path, repo: str, branch: str) -> tuple[dict[str, Any], list[str]]:
    apps_dir = root / "apps"
    errors: list[str] = []
    items: list[dict[str, Any]] = []

    if apps_dir.is_dir():
        for entry in sorted(apps_dir.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_dir() or entry.name.startswith("."):
                continue
            slug = entry.name
            if not RE_SLUG.match(slug):
                errors.append(
                    f"apps/{slug}: invalid slug (must match {RE_SLUG.pattern})"
                )
                continue

            man_path = entry / "manifest.json"
            if not man_path.is_file():
                errors.append(f"apps/{slug}: missing required manifest.json")
                continue

            try:
                man = json.loads(man_path.read_text(encoding="utf-8"))
            except Exception as exc:
                errors.append(f"apps/{slug}/manifest.json: invalid JSON ({exc})")
                continue

            if not isinstance(man, dict):
                errors.append(f"apps/{slug}/manifest.json: root must be a JSON object")
                continue

            man_slug = str(man.get("slug") or slug).strip()
            if man_slug != slug:
                errors.append(
                    f"apps/{slug}/manifest.json: slug {man_slug!r} does not match directory name {slug!r}"
                )
                continue

            name = str(man.get("name") or "").strip()
            version = str(man.get("version") or "").strip()
            if not name:
                errors.append(f"apps/{slug}/manifest.json: missing non-empty 'name'")
                continue
            if not version:
                errors.append(f"apps/{slug}/manifest.json: missing non-empty 'version'")
                continue

            epapp_file = entry / "app.epapp"
            download_url = str(man.get("download_url") or "").strip()
            epapp_rel = ""
            epapp_size = 0
            epapp_sha = ""
            epapp_crc = str(man.get("crc32") or "").strip()

            if epapp_file.is_file():
                epapp_rel = f"apps/{slug}/app.epapp"
                epapp_size = epapp_file.stat().st_size
                if epapp_size <= 0:
                    errors.append(f"apps/{slug}/app.epapp: file is empty")
                    continue
                epapp_sha = sha256_file(epapp_file)
                try:
                    computed_crc = epapp_crc32(epapp_file)
                except ValueError as exc:
                    errors.append(f"apps/{slug}/app.epapp: {exc}")
                    continue
                if epapp_crc and epapp_crc.lower() != computed_crc.lower():
                    errors.append(
                        f"apps/{slug}/manifest.json: crc32 {epapp_crc} != actual {computed_crc}"
                    )
                    continue
                epapp_crc = computed_crc
            elif download_url:
                epapp_size = int(man.get("size") or 0)
                epapp_sha = str(man.get("sha256") or "").strip().lower()
                if epapp_sha and not RE_SHA256.match(epapp_sha):
                    errors.append(f"apps/{slug}/manifest.json: invalid external sha256")
                    continue
            else:
                errors.append(
                    f"apps/{slug}: missing app.epapp (and manifest.json has no download_url)"
                )
                continue

            icon_file = entry / "icon.png"
            icon_rel = ""
            icon_sha = ""
            if icon_file.is_file() and icon_file.stat().st_size > 0:
                icon_rel = f"apps/{slug}/icon.png"
                icon_sha = sha256_file(icon_file)

            storage_hint = str(man.get("storage_hint") or "").strip()
            raw_packs = man.get("data_packs")
            parsed_packs: list[dict[str, Any]] = []
            pack_err = False
            if raw_packs is not None:
                if not isinstance(raw_packs, list):
                    errors.append(f"apps/{slug}/manifest.json: 'data_packs' must be a JSON array")
                    continue
                seen_pack_ids: set[str] = set()
                for pi, dp in enumerate(raw_packs):
                    if not isinstance(dp, dict):
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] must be an object")
                        pack_err = True
                        break
                    pid = str(dp.get("id") or "").strip()
                    pname = str(dp.get("name") or "").strip()
                    raw_rel = str(dp.get("rel_path") or "").strip().replace("\\", "/")
                    dl_url = str(dp.get("download_url") or "").strip()
                    p_sha = str(dp.get("sha256") or "").strip().lower()
                    if not pid:
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] missing non-empty 'id'")
                        pack_err = True
                        break
                    if pid in seen_pack_ids:
                        errors.append(f"apps/{slug}/manifest.json: duplicate data_packs id {pid!r}")
                        pack_err = True
                        break
                    seen_pack_ids.add(pid)
                    if not pname:
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) missing non-empty 'name'")
                        pack_err = True
                        break
                    if (
                        not raw_rel
                        or "\x00" in raw_rel
                        or raw_rel.startswith("/")
                        or raw_rel.endswith("/")
                        or re.match(r"^[a-zA-Z]:", raw_rel)
                    ):
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) unsafe rel_path {raw_rel!r}")
                        pack_err = True
                        break
                    rel_parts = [p for p in raw_rel.split("/") if p not in ("", ".")]
                    if not rel_parts or any(p == ".." for p in rel_parts):
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) unsafe rel_path {raw_rel!r}")
                        pack_err = True
                        break
                    clean_rel = posixpath.join(*rel_parts)
                    if not (dl_url.startswith("http://") or dl_url.startswith("https://")):
                        errors.append(
                            f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) download_url must be http/https"
                        )
                        pack_err = True
                        break
                    if p_sha and not RE_SHA256.match(p_sha):
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) invalid sha256")
                        pack_err = True
                        break
                    try:
                        p_size = int(dp.get("size") or 0)
                    except (TypeError, ValueError):
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) invalid size")
                        pack_err = True
                        break
                    if p_size < 0:
                        errors.append(f"apps/{slug}/manifest.json: data_packs[{pi}] ({pid}) size must be >= 0")
                        pack_err = True
                        break
                    parsed_packs.append(
                        {
                            "id": pid,
                            "name": pname,
                            "desc": str(dp.get("desc") or "").strip(),
                            "rel_path": clean_rel,
                            "required": bool(dp.get("required", False)),
                            "default_selected": bool(dp.get("default_selected", False)),
                            "recommended_storage": str(dp.get("recommended_storage") or "").strip(),
                            "size": p_size,
                            "sha256": p_sha,
                            "download_url": dl_url,
                        }
                    )
            if pack_err:
                continue

            item_obj: dict[str, Any] = {
                "slug": slug,
                "name": name,
                "desc": str(man.get("desc") or "").strip(),
                "version": version,
                "author": str(man.get("author") or "").strip(),
                "category": str(man.get("category") or "").strip(),
                "homepage": str(man.get("homepage") or "").strip(),
                "min_fw_version": str(man.get("min_fw_version") or "").strip(),
                "tags": _clean_str_list(man.get("tags")),
                "entry": str(man.get("entry") or "").strip(),
                "needs_file": bool(man.get("needs_file", False)),
                "exts": _clean_str_list(man.get("exts")),
                "default_file": str(man.get("default_file") or "").strip(),
                "size": epapp_size,
                "crc32": epapp_crc,
                "sha256": epapp_sha,
                "manifest_path": f"apps/{slug}/manifest.json",
                "manifest_sha256": sha256_file(man_path),
                "icon_path": icon_rel,
                "icon_sha256": icon_sha,
                "epapp_path": epapp_rel,
                "download_url": download_url,
            }
            if storage_hint:
                item_obj["storage_hint"] = storage_hint
            if parsed_packs:
                item_obj["data_packs"] = parsed_packs
            items.append(item_obj)

    items.sort(key=lambda x: (x["slug"].lower(), x["name"].lower()))
    payload: dict[str, Any] = {
        "schema": STORE_INDEX_SCHEMA,
        "kind": "apps",
        "branch": branch,
        "repo": repo,
        "generated_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "total": len(items),
        "apps": items,
    }
    return payload, errors


def build_operators_index(root: Path, repo: str, branch: str) -> tuple[dict[str, Any], list[str]]:
    ops_dir = root / "operators"
    errors: list[str] = []
    items: list[dict[str, Any]] = []

    if ops_dir.is_dir():
        for entry in sorted(ops_dir.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_dir() or entry.name.startswith("."):
                continue
            op_id = entry.name
            if not RE_OP_ID.match(op_id):
                errors.append(
                    f"operators/{op_id}: invalid directory id (must match {RE_OP_ID.pattern})"
                )
                continue

            meta_path = entry / "meta.json"
            if not meta_path.is_file():
                errors.append(f"operators/{op_id}: missing required meta.json")
                continue

            try:
                meta = json.loads(meta_path.read_text(encoding="utf-8"))
            except Exception as exc:
                errors.append(f"operators/{op_id}/meta.json: invalid JSON ({exc})")
                continue

            if not isinstance(meta, dict):
                errors.append(f"operators/{op_id}/meta.json: root must be a JSON object")
                continue

            meta_id = str(meta.get("id") or op_id).strip()
            if meta_id != op_id:
                errors.append(
                    f"operators/{op_id}/meta.json: id {meta_id!r} does not match directory {op_id!r}"
                )
                continue

            name = str(meta.get("name") or "").strip()
            if not name:
                errors.append(f"operators/{op_id}/meta.json: missing non-empty 'name'")
                continue

            pack_name = str(meta.get("pack_file") or "pack.zip").strip()
            pack_path = entry / pack_name
            download_url = str(meta.get("download_url") or "").strip()
            pack_rel = ""
            pack_size = 0
            pack_sha = ""
            file_count = int(meta.get("file_count") or 0)
            uncompressed_size = int(meta.get("uncompressed_size") or 0)

            if pack_path.is_file():
                try:
                    file_count, uncompressed_size = validate_operator_pack_zip(pack_path)
                except ValueError as exc:
                    errors.append(f"operators/{op_id}: {exc}")
                    continue
                pack_rel = f"operators/{op_id}/{pack_name}"
                pack_size = pack_path.stat().st_size
                pack_sha = sha256_file(pack_path)
            elif download_url:
                pack_size = int(meta.get("size") or 0)
                pack_sha = str(meta.get("sha256") or "").strip().lower()
                if pack_sha and not RE_SHA256.match(pack_sha):
                    errors.append(f"operators/{op_id}/meta.json: invalid external sha256")
                    continue
            else:
                errors.append(
                    f"operators/{op_id}: missing {pack_name} (and meta.json has no download_url)"
                )
                continue

            preview_rel = ""
            preview_sha = ""
            preview_url = str(meta.get("preview_url") or "").strip()
            explicit_preview = str(meta.get("preview_file") or "").strip()
            cand_list = ([explicit_preview] if explicit_preview else []) + list(PREVIEW_CANDIDATES)
            for cand in cand_list:
                if not cand:
                    continue
                pf = entry / cand
                if pf.is_file() and pf.stat().st_size > 0:
                    preview_rel = f"operators/{op_id}/{cand}"
                    preview_sha = sha256_file(pf)
                    break

            items.append(
                {
                    "id": op_id,
                    "name": name,
                    "code_name": str(meta.get("code_name") or "").strip(),
                    "faction": str(meta.get("faction") or "").strip(),
                    "author": str(meta.get("author") or "").strip(),
                    "desc": str(meta.get("desc") or "").strip(),
                    "version": str(meta.get("version") or "1.0.0").strip(),
                    "resolution": str(meta.get("resolution") or "").strip(),
                    "storage_hint": str(meta.get("storage_hint") or "").strip(),
                    "tags": _clean_str_list(meta.get("tags")),
                    "size": pack_size,
                    "uncompressed_size": uncompressed_size,
                    "file_count": file_count,
                    "sha256": pack_sha,
                    "preview_path": preview_rel,
                    "preview_sha256": preview_sha,
                    "preview_url": preview_url,
                    "pack_path": pack_rel,
                    "download_url": download_url,
                }
            )

    items.sort(key=lambda x: (x["id"].lower(), x["name"].lower()))
    payload: dict[str, Any] = {
        "schema": STORE_INDEX_SCHEMA,
        "kind": "operators",
        "branch": branch,
        "repo": repo,
        "generated_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "total": len(items),
        "operators": items,
    }
    return payload, errors


def index_themes(root: Path, repo: str, branch: str) -> tuple[dict[str, Any], list[str]]:
    themes_dir = root / "themes"
    errors: list[str] = []
    items: list[dict[str, Any]] = []

    if themes_dir.is_dir():
        for entry in sorted(themes_dir.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_dir() or entry.name.startswith("."):
                continue
            theme_id = entry.name
            if not RE_THEME_ID.match(theme_id):
                errors.append(
                    f"themes/{theme_id}: invalid theme id (must match {RE_THEME_ID.pattern})"
                )
                continue

            meta_path = entry / "meta.json"
            if not meta_path.is_file():
                errors.append(f"themes/{theme_id}: missing required meta.json")
                continue

            try:
                meta = json.loads(meta_path.read_text(encoding="utf-8"))
            except Exception as exc:
                errors.append(f"themes/{theme_id}/meta.json: invalid JSON ({exc})")
                continue

            if not isinstance(meta, dict):
                errors.append(f"themes/{theme_id}/meta.json: root must be a JSON object")
                continue

            meta_id = str(meta.get("id") or theme_id).strip()
            if meta_id != theme_id:
                errors.append(
                    f"themes/{theme_id}/meta.json: id {meta_id!r} does not match directory {theme_id!r}"
                )
                continue

            name = str(meta.get("name") or "").strip()
            if not name:
                errors.append(f"themes/{theme_id}/meta.json: missing non-empty 'name'")
                continue

            pack_name = str(meta.get("pack_file") or "pack.zip").strip()
            pack_path = entry / pack_name
            download_url = str(meta.get("download_url") or "").strip()
            pack_rel = ""
            pack_size = 0
            pack_sha = ""
            file_count = int(meta.get("file_count") or 0)
            uncompressed_size = int(meta.get("uncompressed_size") or 0)

            if pack_path.is_file():
                try:
                    file_count, uncompressed_size = validate_theme_pack_zip(pack_path)
                except ValueError as exc:
                    errors.append(f"themes/{theme_id}: {exc}")
                    continue
                pack_rel = f"themes/{theme_id}/{pack_name}"
                pack_size = pack_path.stat().st_size
                pack_sha = sha256_file(pack_path)
            elif download_url:
                pack_size = int(meta.get("pack_size") or meta.get("size") or 0)
                pack_sha = str(meta.get("pack_sha256") or meta.get("sha256") or "").strip().lower()
                if pack_sha and not RE_SHA256.match(pack_sha):
                    errors.append(f"themes/{theme_id}/meta.json: invalid external sha256")
                    continue
                if uncompressed_size > MAX_THEME_UNCOMPRESSED_BYTES:
                    errors.append(
                        f"themes/{theme_id}/meta.json: uncompressed_size {uncompressed_size} exceeds 7 MiB"
                    )
                    continue
            else:
                errors.append(
                    f"themes/{theme_id}: missing {pack_name} (and meta.json has no download_url)"
                )
                continue

            preview_rel = ""
            explicit_preview = str(meta.get("preview_file") or "").strip()
            cand_list = ([explicit_preview] if explicit_preview else []) + list(PREVIEW_CANDIDATES)
            for cand in cand_list:
                if not cand:
                    continue
                pf = entry / cand
                if pf.is_file() and pf.stat().st_size > 0:
                    preview_rel = f"themes/{theme_id}/{cand}"
                    break

            try:
                launch_dur = int(meta.get("launch_duration_ms") or 9600)
            except (TypeError, ValueError):
                errors.append(f"themes/{theme_id}/meta.json: invalid launch_duration_ms")
                continue

            desc = str(meta.get("description") or meta.get("desc") or "").strip()
            items.append(
                {
                    "id": theme_id,
                    "name": name,
                    "author": str(meta.get("author") or "").strip(),
                    "version": str(meta.get("version") or "1.0.0").strip(),
                    "description": desc,
                    "is_dark": bool(meta.get("is_dark", True)),
                    "accent": str(meta.get("accent") or "#23ADE5").strip(),
                    "easter_egg_name": str(meta.get("easter_egg_name") or "").strip(),
                    "launch_duration_ms": launch_dur,
                    "tags": _clean_str_list(meta.get("tags")),
                    "preview_path": preview_rel,
                    "pack_path": pack_rel,
                    "pack_size": pack_size,
                    "pack_sha256": pack_sha,
                    "uncompressed_size": uncompressed_size,
                    "file_count": file_count,
                    "download_url": download_url,
                }
            )

    items.sort(key=lambda x: (x["id"].lower(), x["name"].lower()))
    payload: dict[str, Any] = {
        "schema": STORE_INDEX_SCHEMA,
        "kind": "themes",
        "branch": branch,
        "repo": repo,
        "generated_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "total": len(items),
        "themes": items,
    }
    return payload, errors


def semantic_payload(data: dict[str, Any]) -> dict[str, Any]:
    out = dict(data)
    out.pop("generated_at", None)
    return out


def init_skeleton(root: Path, kind: str, repo: str, branch: str) -> None:
    root.mkdir(parents=True, exist_ok=True)
    if kind == "apps":
        (root / "apps").mkdir(parents=True, exist_ok=True)
        keep = root / "apps" / ".gitkeep"
        if not any(root.joinpath("apps").iterdir()):
            keep.write_text("", encoding="utf-8")
        readme = root / "README.md"
        if not readme.exists():
            readme.write_text(
                f"# ArkEPass RTOS 云端第三方应用商店 (`{branch}`)\n\n"
                f"本分支是 `{repo}` 的独立内容孤儿支线，与 `main` 主线代码历史完全隔离。\n"
                f"ArkEPass 桌面工具箱会自动拉取本分支根目录的 `index.json`，实时同步应用数量并支持一键下载与 EPM 热安装。\n\n"
                f"## 如何上架一个 `.epapp` 应用\n\n"
                f"在 `apps/<slug>/` 目录下放置以下文件并提交（或发起 PR 到 `{branch}` 分支）：\n\n"
                f"```text\n"
                f"apps/<slug>/\n"
                f"├── manifest.json   # 必填：slug/name/version/desc/author/category/entry 等\n"
                f"├── icon.png        # 推荐：应用图标 PNG\n"
                f"└── app.epapp       # 必填：编译后的动态应用包（大文件也可留空并在 manifest.json 填写 download_url + sha256）\n"
                f"```\n\n"
                f"合并后 GitHub Actions 会自动校验并更新 `index.json`，无需手动修改 `index.json`。\n",
                encoding="utf-8",
            )
    elif kind == "themes":
        (root / "themes").mkdir(parents=True, exist_ok=True)
        keep = root / "themes" / ".gitkeep"
        if not any(root.joinpath("themes").iterdir()):
            keep.write_text("", encoding="utf-8")
        readme = root / "README.md"
        if not readme.exists():
            readme.write_text(
                f"# ArkEPass RTOS 云端主题包商店 (`{branch}`)\n\n"
                f"本分支是 `{repo}` 的独立外置主题包孤儿支线，与 `main` 主线固件代码历史完全隔离。\n"
                f"固件仅内置默认 `prts` 主题；ArkEPass 桌面工具箱与 WebUSB 控制台会自动拉取本分支根目录的 `index.json`，支持官方与社区主题包的一键按需下载、SHA-256 校验、EPM 热推送至 `1:/themes/<id>/` 及 FEL 8 秒极速刷机写入。\n\n"
                f"## 目录结构与投稿规范\n\n"
                f"在 `themes/<id>/` 目录下放置以下文件并向 `{branch}` 分支提交 PR（`<id>` 仅允许 1..23 位小写字母、数字、下划线或连字符，匹配 `^[a-z0-9][a-z0-9_-]{{0,22}}$`）：\n\n"
                f"```text\n"
                f"themes/<id>/\n"
                f"├── meta.json     # 必填：id/name/author/version/description/is_dark/accent/easter_egg_name/launch_duration_ms/tags\n"
                f"├── preview.png   # 推荐：主题预览图（支持 png/jpg/jpeg/webp）\n"
                f"└── pack.zip      # 必填：扁平主题资源包（也可留空并在 meta.json 填写 download_url + size + sha256）\n"
                f"```\n\n"
                f"## `pack.zip` 与 `theme.json` 规范\n\n"
                f"- **解压总大小上限**：必须 `<= 7 MiB`（`7,340,032` 字节），以确保兼容 F1C100s 32 MiB DRAM 的 RFJ1/TPK1 极速烧录窗口；\n"
                f"- **文件数量与路径**：1..32 个扁平文件（允许包内顶层嵌套一层同名文件夹，禁止 `..` 路径穿越或绝对路径）；\n"
                f"- **必需清单**：至少包含 `theme.json` 或 `epconfig.json` 之一；\n"
                f"- **`theme.json` 字段示例**：\n"
                f"  - 基础：`id`, `name`, `code_tag`, `easter_egg_name`, `launch_duration_ms`, `is_dark`, `glass_opa`, `border_opa`, `tile_style` (`\"dark\"` / `\"light\"`)\n"
                f"  - 全局色板：`primary`, `primary_focus`, `warning`, `danger`, `danger_focus`, `success`, `accent`, `accent_secondary`, `neutral`, `muted`, `surface`, `info`, `on_accent`, `bg`, `text`\n"
                f"  - 开机画面：`splash_bg`, `splash_accent`, `splash_text`\n"
                f"  - 快速上手覆盖（可选嵌套 `qs` 对象）：`brand_tag`, `intro_lead`, `canvas`, `card`, `card_sub`, `border`, `track`, `accent`, `on_accent`, `accent_soft`, `sec`, `on_sec`, `sec_soft`, `ok`, `ok_soft`, `ink`, `muted`, `radius`, `stripe_h`, `bar_w`, `dual_stripe_mode`\n\n"
                f"## PR 自动校验\n\n"
                f"提交 PR 后 GitHub Actions 会自动运行 `tools/gen_store_index.py --kind themes --check` 校验 ID、JSON 合法性、zip-slip 安全性及 7 MiB 体积上限；合并后会自动更新 `index.json`，无需手动编辑 `index.json`。\n",
                encoding="utf-8",
            )
    else:
        (root / "operators").mkdir(parents=True, exist_ok=True)
        keep = root / "operators" / ".gitkeep"
        if not any(root.joinpath("operators").iterdir()):
            keep.write_text("", encoding="utf-8")
        readme = root / "README.md"
        if not readme.exists():
            readme.write_text(
                f"# ArkEPass RTOS 云端干员素材库 (`{branch}`)\n\n"
                f"本分支是 `{repo}` 的独立内容孤儿支线，与 `main` 主线代码历史完全隔离。\n"
                f"ArkEPass 桌面工具箱会自动拉取本分支根目录的 `index.json`，展示干员预览图并支持一键下载、SHA-256 校验、通过 EPM WinUSB 推送至 `assets/<op_id>/` 并热刷新 `prts reload`。\n\n"
                f"## 如何上架一位干员素材\n\n"
                f"在 `operators/<op_id>/` 目录下放置以下文件并提交（或发起 PR 到 `{branch}` 分支）：\n\n"
                f"```text\n"
                f"operators/<op_id>/\n"
                f"├── meta.json       # 必填：id/name/code_name/faction/author/version/resolution/tags\n"
                f"├── preview.png     # 推荐：干员卡片预览图（支持 png/jpg/webp）\n"
                f"└── pack.zip        # 压缩包内含 epconfig.json 与视频/静态资源（若体积较大，可上传至同仓 `operator-packs` Release 并在 meta.json 中填写 download_url + size + sha256）\n"
                f"```\n\n"
                f"合并后 GitHub Actions 会自动校验 `epconfig.json` 与压缩包安全性并更新 `index.json`，无需手动修改 `index.json`。\n",
                encoding="utf-8",
            )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "--kind",
        choices=("apps", "operators", "themes"),
        required=True,
        help="Store catalog type to scan",
    )
    ap.add_argument(
        "--root",
        type=Path,
        default=Path("."),
        help="Branch working tree root directory",
    )
    ap.add_argument(
        "--output",
        type=Path,
        default=None,
        help="Output index.json path (defaults to <root>/index.json)",
    )
    ap.add_argument(
        "--repo",
        default=DEFAULT_REPO,
        help="GitHub owner/repo recorded in index.json",
    )
    ap.add_argument(
        "--branch",
        default="",
        help="Branch name recorded in index.json (defaults to store-<kind>)",
    )
    ap.add_argument(
        "--check",
        action="store_true",
        help="Validate directories only without writing index.json",
    )
    ap.add_argument(
        "--init-skeleton",
        action="store_true",
        help="Create skeleton README.md and apps/, operators/, or themes/ directory before indexing",
    )
    args = ap.parse_args(argv)

    root = args.root.resolve()
    branch = args.branch.strip() or f"store-{args.kind}"
    repo = args.repo.strip().strip("/") or DEFAULT_REPO
    out_path = args.output.resolve() if args.output else (root / "index.json")

    if args.init_skeleton and not args.check:
        init_skeleton(root, args.kind, repo, branch)

    if args.kind == "apps":
        payload, errors = build_apps_index(root, repo, branch)
    elif args.kind == "themes":
        payload, errors = index_themes(root, repo, branch)
    else:
        payload, errors = build_operators_index(root, repo, branch)

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    if args.check:
        print(f"OK: validated {payload['total']} {args.kind} entries in {root}")
        return 0

    # Keep previous generated_at if semantic content is identical to prevent noisy CI commits
    if out_path.is_file():
        try:
            prev = json.loads(out_path.read_text(encoding="utf-8"))
            if isinstance(prev, dict) and semantic_payload(prev) == semantic_payload(payload):
                if prev.get("generated_at"):
                    payload["generated_at"] = prev["generated_at"]
        except Exception:
            pass

    rendered = json.dumps(payload, ensure_ascii=False, indent=2) + "\n"
    if not out_path.is_file() or out_path.read_text(encoding="utf-8") != rendered:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(rendered, encoding="utf-8")
        print(f"Updated {out_path} ({args.kind}: {payload['total']} entries)")
    else:
        print(f"Unchanged {out_path} ({args.kind}: {payload['total']} entries)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
