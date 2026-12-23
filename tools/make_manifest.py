# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Jeno081209

#!/usr/bin/env python3
"""按发行分支生成 dist/manifest.json（只改 name/description，其余沿用 manifest.json）。

用法: make_manifest.py <nototem|unrestricted>
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist")
variant = (sys.argv[1] if len(sys.argv) > 1 else "nototem").strip()

with open(os.path.join(ROOT, "manifest.json"), encoding="utf-8") as f:
    manifest = json.load(f)

if variant == "unrestricted":
    manifest["name"] = "自动补货-无限制"
    manifest["description"] = (
        "手上物品用完自动补货（同款/同类）+ 副手优先列表（盾牌/图腾/烟花/箭/自定义）。"
        "本分支不做任何场景限制，服务器内也照做。"
    )
else:
    manifest["name"] = "自动补货-无图腾"
    manifest["description"] = (
        "手上物品用完自动补货（同款/同类）；副手仍按优先列表补（盾牌/烟花/箭/自定义），但本分支去掉了图腾补货（单人、多人一样）。"
    )

os.makedirs(DIST, exist_ok=True)
with open(os.path.join(DIST, "manifest.json"), "w", encoding="utf-8") as f:
    json.dump(manifest, f, ensure_ascii=False, indent=2)
    f.write("\n")
print(f"manifest -> {variant}: {manifest['name']} v{manifest['version']}")
