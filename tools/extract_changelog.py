#!/usr/bin/env python3
"""
Parse CHANGELOG.md to extract release version (e.g. 1.0.0 -> v1.0.0) and its
matching release notes section for automated GitHub Releases.

Expected heading format:
    ## [1.0.0] - 2026-12-20
or:
    ## [v1.0.0] - 2026-12-20
"""

import argparse
import json
import re
from pathlib import Path

HEADING_RE = re.compile(
    r"^##\s+\[v?(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)\](?:\s*-\s*([^\r\n]+))?\s*$",
    re.MULTILINE,
)


def parse_changelog(text: str) -> list[dict]:
    matches = list(HEADING_RE.finditer(text))
    entries = []
    for idx, m in enumerate(matches):
        ver = m.group(1).strip()
        date = (m.group(2) or "").strip()
        body_start = m.end()
        body_end = matches[idx + 1].start() if idx + 1 < len(matches) else len(text)
        body = text[body_start:body_end].strip()
        entries.append({
            "version": ver,
            "tag": f"v{ver}",
            "date": date,
            "body": body,
        })
    return entries


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--changelog", type=Path, default=Path("CHANGELOG.md"))
    ap.add_argument("--tag", default="", help="Optional specific tag (e.g. v1.0.0); defaults to latest entry")
    ap.add_argument("--write-notes", type=Path, default=None, help="Optional file to write extracted markdown notes")
    ap.add_argument("--github-output", type=Path, default=None, help="Optional $GITHUB_OUTPUT file")
    args = ap.parse_args()

    text = args.changelog.read_text(encoding="utf-8")
    entries = parse_changelog(text)
    if not entries:
        raise SystemExit(f"No valid '## [X.Y.Z]' entries found in {args.changelog}")

    if args.tag:
        want = args.tag.lstrip("v")
        chosen = next((e for e in entries if e["version"] == want), None)
        if not chosen:
            raise SystemExit(f"Version {args.tag} not found in {args.changelog}")
    else:
        chosen = entries[0]

    if args.write_notes:
        args.write_notes.parent.mkdir(parents=True, exist_ok=True)
        args.write_notes.write_text(chosen["body"] + "\n", encoding="utf-8")

    if args.github_output:
        with args.github_output.open("a", encoding="utf-8") as f:
            f.write(f"version={chosen['version']}\n")
            f.write(f"tag={chosen['tag']}\n")
            f.write(f"date={chosen['date']}\n")

    print(json.dumps({
        "version": chosen["version"],
        "tag": chosen["tag"],
        "date": chosen["date"],
        "body_len": len(chosen["body"]),
    }, ensure_ascii=False))


if __name__ == "__main__":
    main()
