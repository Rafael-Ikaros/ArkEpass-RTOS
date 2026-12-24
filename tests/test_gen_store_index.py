#!/usr/bin/env python3
"""Unit tests for tools/gen_store_index.py."""

import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import gen_store_index as gsi  # noqa: E402


class TestGenStoreIndex(unittest.TestCase):
    def test_apps_index_generation_and_idempotence(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            app_dir = root / "apps" / "demo_clock"
            app_dir.mkdir(parents=True)
            epapp_bytes = b"EPAPP_DEMO_BINARY_PAYLOAD_123456"
            (app_dir / "app.epapp").write_bytes(epapp_bytes)
            (app_dir / "icon.png").write_bytes(b"\x89PNG\r\n\x1a\nFAKEICON")
            (app_dir / "manifest.json").write_text(
                json.dumps(
                    {
                        "slug": "demo_clock",
                        "name": "桌面时钟",
                        "desc": "翻页时钟与番茄钟",
                        "version": "1.2.0",
                        "author": "CommunityDev",
                        "category": "工具",
                        "entry": "app_clock_main",
                        "tags": ["时钟", "桌面", "时钟"],
                    },
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            rc = gsi.main(["--kind", "apps", "--root", str(root)])
            self.assertEqual(rc, 0)

            idx_path = root / "index.json"
            data = json.loads(idx_path.read_text(encoding="utf-8"))
            self.assertEqual(data["schema"], 1)
            self.assertEqual(data["kind"], "apps")
            self.assertEqual(data["branch"], "store-apps")
            self.assertEqual(data["total"], 1)
            item = data["apps"][0]
            self.assertEqual(item["slug"], "demo_clock")
            self.assertEqual(item["size"], len(epapp_bytes))
            self.assertEqual(item["author"], "CommunityDev")
            self.assertEqual(item["tags"], ["时钟", "桌面"])
            self.assertEqual(item["epapp_path"], "apps/demo_clock/app.epapp")
            self.assertEqual(item["icon_path"], "apps/demo_clock/icon.png")
            self.assertEqual(len(item["sha256"]), 64)
            self.assertTrue(item["crc32"].startswith("0x"))

            # Second run should preserve generated_at verbatim
            ts1 = data["generated_at"]
            rc2 = gsi.main(["--kind", "apps", "--root", str(root)])
            self.assertEqual(rc2, 0)
            data2 = json.loads(idx_path.read_text(encoding="utf-8"))
            self.assertEqual(data2["generated_at"], ts1)

    def test_apps_rejects_bad_crc_and_slug_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            app_dir = root / "apps" / "bad_app"
            app_dir.mkdir(parents=True)
            (app_dir / "app.epapp").write_bytes(b"PAYLOAD")
            (app_dir / "manifest.json").write_text(
                json.dumps(
                    {
                        "slug": "bad_app",
                        "name": "Bad App",
                        "version": "1.0.0",
                        "crc32": "0x00000000",
                    }
                ),
                encoding="utf-8",
            )
            rc = gsi.main(["--kind", "apps", "--root", str(root), "--check"])
            self.assertNotEqual(rc, 0)

    def test_operators_in_branch_and_external_dual_track(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)

            # 1) In-branch pack.zip with single top-level folder
            op1 = root / "operators" / "amiya_guard"
            op1.mkdir(parents=True)
            (op1 / "meta.json").write_text(
                json.dumps(
                    {
                        "id": "amiya_guard",
                        "name": "阿米娅·近卫",
                        "code_name": "AMIYA",
                        "faction": "罗德岛",
                        "author": "Doctor",
                        "version": "1.0.0",
                        "resolution": "360x640",
                        "tags": ["动态", "60fps"],
                    },
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            (op1 / "preview.png").write_bytes(b"\x89PNG\r\n\x1a\nPREVIEW")
            with zipfile.ZipFile(op1 / "pack.zip", "w") as zf:
                zf.writestr("amiya_guard/epconfig.json", '{"uuid":"amiya_guard","name":"Amiya"}')
                zf.writestr("amiya_guard/loop.mp4", b"\x00\x00\x00\x18ftypmp42" + b"A" * 64)

            # 2) External Release pack.zip (no pack.zip in branch)
            op2 = root / "operators" / "lappland_alter"
            op2.mkdir(parents=True)
            (op2 / "meta.json").write_text(
                json.dumps(
                    {
                        "id": "lappland_alter",
                        "name": "荒芜拉普兰德",
                        "code_name": "LAPPLAND",
                        "faction": "叙拉古",
                        "version": "2.0.0",
                        "resolution": "720x1280",
                        "download_url": "https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases/download/operator-packs/lappland_alter.zip",
                        "size": 9876543,
                        "sha256": "a" * 64,
                    },
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )

            rc = gsi.main(["--kind", "operators", "--root", str(root)])
            self.assertEqual(rc, 0)

            data = json.loads((root / "index.json").read_text(encoding="utf-8"))
            self.assertEqual(data["total"], 2)
            by_id = {x["id"]: x for x in data["operators"]}

            self.assertEqual(by_id["amiya_guard"]["pack_path"], "operators/amiya_guard/pack.zip")
            self.assertEqual(by_id["amiya_guard"]["preview_path"], "operators/amiya_guard/preview.png")
            self.assertEqual(by_id["amiya_guard"]["file_count"], 2)
            self.assertEqual(len(by_id["amiya_guard"]["sha256"]), 64)

            self.assertEqual(by_id["lappland_alter"]["pack_path"], "")
            self.assertTrue(by_id["lappland_alter"]["download_url"].endswith("lappland_alter.zip"))
            self.assertEqual(by_id["lappland_alter"]["size"], 9876543)

    def test_operators_rejects_zip_slip_and_missing_epconfig(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            op = root / "operators" / "evil_op"
            op.mkdir(parents=True)
            (op / "meta.json").write_text(json.dumps({"id": "evil_op", "name": "Evil"}), encoding="utf-8")

            # Missing epconfig.json
            with zipfile.ZipFile(op / "pack.zip", "w") as zf:
                zf.writestr("loop.mp4", b"video")
            self.assertNotEqual(gsi.main(["--kind", "operators", "--root", str(root), "--check"]), 0)

            # Zip-slip traversal
            with zipfile.ZipFile(op / "pack.zip", "w") as zf:
                zf.writestr("epconfig.json", "{}")
                zf.writestr("../escape.txt", "boom")
            self.assertNotEqual(gsi.main(["--kind", "operators", "--root", str(root), "--check"]), 0)

    def test_init_skeleton_creates_empty_valid_index(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            rc = gsi.main(["--kind", "operators", "--root", str(root), "--init-skeleton"])
            self.assertEqual(rc, 0)
            self.assertTrue((root / "README.md").is_file())
            self.assertTrue((root / "operators").is_dir())
            data = json.loads((root / "index.json").read_text(encoding="utf-8"))
            self.assertEqual(data["total"], 0)
            self.assertEqual(data["operators"], [])


if __name__ == "__main__":
    unittest.main()
