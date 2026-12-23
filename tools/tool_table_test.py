# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Jeno081209

#!/usr/bin/env python3
"""从 src/Bot.cpp 抽出 toolForBlock 的词表，逐项断言常见方块判对了工具（离线回归）。"""
import re, sys, pathlib

src = pathlib.Path(__file__).resolve().parents[1] / "src/Bot.cpp"
s = src.read_text(encoding="utf-8")
body = s[s.index("ItemKind toolForBlock"):]
body = body[:body.index("return ItemKind::Unknown;")]
tables = {}
for name in ("kShears", "kHoe", "kPick", "kAxe", "kShovel"):
    m = re.search(r"%s\[\] = \{(.*?)\};" % name, body, re.S)
    tables[name] = re.findall(r'"([^"]+)"', m.group(1))

def tool_for(n: str):
    is_full = n.endswith("_block")
    if not is_full:
        for k in tables["kShears"]:
            if k in n: return "Shears"
    for kind, key in (("Hoe", "kHoe"), ("Pickaxe", "kPick"), ("Axe", "kAxe"), ("Shovel", "kShovel")):
        for k in tables[key]:
            if k in n: return kind
    return "Unknown"

CASES = {
    "grass_block": "Shovel", "dirt": "Shovel", "sand": "Shovel", "gravel": "Shovel",
    "short_grass": "Shears", "tall_grass": "Shears", "fern": "Shears", "oak_leaves": "Shears",
    "white_wool": "Shears", "cobweb": "Shears", "vine": "Shears", "seagrass": "Shears",
    "moss_carpet": "Shears", "dead_bush": "Shears",
    "stone": "Pickaxe", "sandstone": "Pickaxe", "netherrack": "Pickaxe", "diamond_ore": "Pickaxe",
    "cobbled_deepslate": "Pickaxe", "iron_block": "Pickaxe", "obsidian": "Pickaxe",
    "oak_log": "Axe", "oak_planks": "Axe", "crafting_table": "Axe", "chest": "Axe",
    "hay_block": "Hoe", "moss_block": "Hoe", "nether_wart_block": "Hoe", "sculk": "Hoe",
    "dried_kelp_block": "Hoe", "target": "Hoe",
}
bad = 0
for name, want in CASES.items():
    got = tool_for(name)
    ok = got == want
    if not ok:
        bad += 1
        print(f"FAIL {name:24s} want={want:8s} got={got}")
print(f"{len(CASES)-bad}/{len(CASES)} 通过")
sys.exit(1 if bad else 0)
