#!/usr/bin/env python3
"""
Build web/wiki/wiki-data.json from docs/wiki/_Sidebar.md and docs/wiki/*.md.

Zero third-party dependencies (Python standard library only).
Deterministic output: preserves generated_at if semantic content is unchanged.
"""

from __future__ import annotations

import argparse
import json
import re
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

RE_HEADING_3 = re.compile(r"^\s*###\s+(.+?)\s*$")
RE_BULLET_LINK = re.compile(r"^\s*[-*]\s+\[([^\]]+)\]\(([^)]+)\)\s*$")
RE_H1 = re.compile(r"^\s*#\s+(.+?)\s*$")
RE_INLINE_LINK = re.compile(r"\[([^\]]+)\]\([^)]+\)")
RE_MD_SYNTAX = re.compile(r"[`*_~>#]")
RE_HTML_TAG = re.compile(r"<[^>]+>")


def extract_title_and_summary(markdown: str, fallback_title: str) -> tuple[str, str, int]:
    title = fallback_title
    summary = ""
    in_fence = False
    para_lines: list[str] = []

    for raw_line in markdown.splitlines():
        line = raw_line.strip()
        if line.startswith("```") or line.startswith("~~~"):
            in_fence = not in_fence
            continue
        if in_fence:
            continue
        if not title or title == fallback_title:
            m = RE_H1.match(raw_line)
            if m:
                title = m.group(1).strip()
                continue
        if not summary:
            if not line or line.startswith("#") or line.startswith("|") or line.startswith("---") or line.startswith(">") or line.startswith("<"):
                if para_lines:
                    summary = " ".join(para_lines)
                    para_lines.clear()
                continue
            if line.startswith("- ") or line.startswith("* "):
                continue
            cleaned = RE_INLINE_LINK.sub(r"\1", line)
            cleaned = RE_HTML_TAG.sub("", cleaned)
            cleaned = RE_MD_SYNTAX.sub("", cleaned).strip()
            if cleaned:
                para_lines.append(cleaned)
    if not summary and para_lines:
        summary = " ".join(para_lines)
    if len(summary) > 160:
        summary = summary[:157].rstrip() + "…"

    # Word/character count: CJK chars + ASCII words
    plain = RE_HTML_TAG.sub(" ", markdown)
    cjk_count = len(re.findall(r"[\u4e00-\u9fff\u3400-\u4dbf]", plain))
    ascii_words = len(re.findall(r"[A-Za-z0-9_]+", plain))
    word_count = cjk_count + ascii_words
    return title, summary, word_count


def parse_sidebar(sidebar_text: str) -> tuple[list[dict[str, Any]], list[dict[str, str]]]:
    groups: list[dict[str, Any]] = []
    links: list[dict[str, str]] = []
    current_group: dict[str, Any] | None = None
    in_links_section = False

    for line in sidebar_text.splitlines():
        m_hdr = RE_HEADING_3.match(line)
        if m_hdr:
            heading = m_hdr.group(1).strip()
            if "链接" in heading or heading.lower() in ("links", "useful links"):
                in_links_section = True
                current_group = None
            else:
                in_links_section = False
                current_group = {"title": heading, "pages": []}
                groups.append(current_group)
            continue

        m_link = RE_BULLET_LINK.match(line)
        if not m_link:
            continue
        label = m_link.group(1).strip()
        target = m_link.group(2).strip()

        is_external = target.startswith("http://") or target.startswith("https://")
        if in_links_section or is_external:
            links.append({"label": label, "url": target})
            continue

        slug = target
        if "#" in slug:
            slug = slug.split("#", 1)[0]
        if slug.startswith("./"):
            slug = slug[2:]
        if slug.endswith(".md"):
            slug = slug[:-3]
        slug = slug.strip()
        if not slug:
            continue
        if current_group is None:
            current_group = {"title": "文档", "pages": []}
            groups.append(current_group)
        current_group["pages"].append({"slug": slug, "label": label})

    return groups, links


def build_wiki_data(wiki_dir: Path, out_path: Path) -> dict[str, Any]:
    sidebar_path = wiki_dir / "_Sidebar.md"
    if not sidebar_path.is_file():
        raise FileNotFoundError(f"Missing sidebar file: {sidebar_path}")

    groups, links = parse_sidebar(sidebar_path.read_text(encoding="utf-8"))

    # Discover all markdown content files (excluding _Sidebar.md)
    md_files = {
        p.stem: p
        for p in sorted(wiki_dir.glob("*.md"), key=lambda x: x.name.lower())
        if not p.name.startswith("_")
    }

    pages: dict[str, dict[str, Any]] = {}
    seen_slugs: set[str] = set()

    # Keep only existing pages inside sidebar groups & record their order
    cleaned_groups: list[dict[str, Any]] = []
    for grp in groups:
        valid_entries: list[dict[str, str]] = []
        for entry in grp["pages"]:
            slug = entry["slug"]
            if slug not in md_files:
                continue
            md_text = md_files[slug].read_text(encoding="utf-8")
            title, summary, word_count = extract_title_and_summary(md_text, entry["label"] or slug)
            pages[slug] = {
                "slug": slug,
                "title": title,
                "label": entry["label"] or title,
                "group": grp["title"],
                "summary": summary,
                "word_count": word_count,
                "markdown": md_text,
            }
            seen_slugs.add(slug)
            valid_entries.append({"slug": slug, "label": entry["label"] or title})
        if valid_entries:
            cleaned_groups.append({"title": grp["title"], "pages": valid_entries})

    # Include any extra *.md pages not explicitly listed in _Sidebar.md
    extra_entries: list[dict[str, str]] = []
    for slug, md_path in md_files.items():
        if slug in seen_slugs:
            continue
        md_text = md_path.read_text(encoding="utf-8")
        title, summary, word_count = extract_title_and_summary(md_text, slug)
        pages[slug] = {
            "slug": slug,
            "title": title,
            "label": title,
            "group": "更多文档",
            "summary": summary,
            "word_count": word_count,
            "markdown": md_text,
        }
        extra_entries.append({"slug": slug, "label": title})
    if extra_entries:
        cleaned_groups.append({"title": "更多文档", "pages": extra_entries})

    default_slug = "Home" if "Home" in pages else (next(iter(pages.keys()), ""))
    semantic = {
        "schema": 1,
        "default_slug": default_slug,
        "groups": cleaned_groups,
        "links": links,
        "pages": pages,
    }

    generated_at = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    if out_path.is_file():
        try:
            prev = json.loads(out_path.read_text(encoding="utf-8"))
            if isinstance(prev, dict):
                prev_semantic = {k: prev.get(k) for k in semantic.keys()}
                if prev_semantic == semantic and isinstance(prev.get("generated_at"), str) and prev["generated_at"]:
                    generated_at = prev["generated_at"]
        except Exception:
            pass

    payload = {
        "schema": 1,
        "generated_at": generated_at,
        "default_slug": default_slug,
        "groups": cleaned_groups,
        "links": links,
        "pages": pages,
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    rendered = json.dumps(payload, ensure_ascii=False, indent=2) + "\n"
    if not out_path.is_file() or out_path.read_text(encoding="utf-8") != rendered:
        out_path.write_text(rendered, encoding="utf-8", newline="\n")
    return payload


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Build web/wiki/wiki-data.json from docs/wiki/")
    parser.add_argument("--wiki-dir", type=Path, default=repo_root / "docs" / "wiki")
    parser.add_argument("--out", type=Path, default=repo_root / "web" / "wiki" / "wiki-data.json")
    args = parser.parse_args()

    payload = build_wiki_data(args.wiki_dir, args.out)
    print(
        f"Built {args.out} ({len(payload['pages'])} pages, "
        f"{len(payload['groups'])} groups, {len(payload['links'])} links)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
