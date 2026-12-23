# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Jeno081209

#!/usr/bin/env python3
"""verify_sigs.py — 构建前强制校验（主表 + 26.70 替代表）。

规则（与运行时 resolveAll 的"整表切换"语义一致）：
  * 26.62 / 26.66：主表 16 条必须各自唯一命中；26.70 替代表 4 条必须 0 命中
    （替代表在旧构建上命中说明指纹判断会误切换）。
  * 26.70：主表中的 12 条必须唯一命中；4 条被替换的 Id 不参与（旧模式在
    26.70 上会命中错误函数或 MISSING，绝不能再用）；替代表 4 条必须唯一命中。

用法: python3 tools/verify_sigs.py <libminecraftpe.so> [--alt-old-build]
"""
import re
import sys

ALT_IDS = ("UpdateTransactions", "DestroyInventoryAction", "CopyItemStackBase",
           "ItemStackFromBlock")


def _parse(block):
    out = []
    for m in re.finditer(r'\{Id::(\w+),\s*((?:"[^"]*"\s*)+)\}', block):
        parts = re.findall(r'"([^"]*)"', m.group(2))
        out.append((m.group(1), " ".join(parts).split()))
    return out


def parse_patterns(path):
    src = open(path, encoding="utf-8").read()
    alt = []
    if "kAlt2670{{" in src:
        head = src.index("kAlt2670{{")
        tail = src.index("};", head)
        alt = _parse(src[head:tail])
    body = src[src.index("kEntries{{"):]
    main = _parse(body)
    return main, alt


def matches(data, tokens):
    n = len(tokens)
    mask = bytes(0 if t in ("?", "??") else int(t, 16) for t in tokens)
    wild = bytes(1 if t in ("?", "??") else 0 for t in tokens)
    fixed = [i for i, t in enumerate(tokens) if t not in ("?", "??")]
    if not fixed:
        return []
    first = fixed[0]
    anchor_len = min(8, n - first)
    if any(wild[first + i] for i in range(anchor_len)):
        anchor, off = bytes([mask[first]]), first
    else:
        anchor, off = mask[first:first + anchor_len], first
    hits = []
    i = data.find(anchor)
    while i >= 0:
        s = i - off
        if s >= 0 and s + n <= len(data):
            ok = True
            for k in range(n):
                if not wild[k] and data[s + k] != mask[k]:
                    ok = False
                    break
            if ok:
                hits.append(s)
        i = data.find(anchor, i + 1)
    return hits


def status(data, tokens):
    hits = matches(data, tokens)
    return ("UNIQUE" if len(hits) == 1 else ("MISSING" if not hits else "AMBIGUOUS"),
            hits[0] if len(hits) == 1 else None)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    lib = args[0]
    data = open(lib, "rb").read()
    main_entries, alt_entries = parse_patterns("src/Sig.cpp")
    if not main_entries:
        print("verify_sigs: 没从 src/Sig.cpp 解析出任何模式", file=sys.stderr)
        return 2
    if not alt_entries:
        print("verify_sigs: 没从 src/Sig.cpp 解析出 26.70 替代表 kAlt2670", file=sys.stderr)
        return 2

    alt_ids = {name for name, _ in alt_entries}
    if alt_ids != set(ALT_IDS):
        print(f"verify_sigs: 替代表 Id 集合不符: {sorted(alt_ids)}", file=sys.stderr)
        return 2

    bad = 0
    is_alt_build = all(status(data, t)[0] == "UNIQUE" for _, t in alt_entries)
    print(f"verify_sigs: {lib}" + ("  [26.70 替代表命中 -> 按 26.70 表校验]" if is_alt_build else "  [按 26.62/26.66 主表校验]"))

    if is_alt_build:
        # 26.70：主表 12 条（不含被替换的 4 条）+ 替代表 4 条。
        for name, tokens in main_entries:
            if name in alt_ids:
                continue
            st, addr = status(data, tokens)
            print(f"  {name:24s} {st:9s} {('0x%x' % addr) if addr else ''}")
            if st != "UNIQUE":
                bad += 1
        for name, tokens in alt_entries:
            st, addr = status(data, tokens)
            print(f"  alt_{name:20s} {st:9s} {('0x%x' % addr) if addr else ''}")
            if st != "UNIQUE":
                bad += 1
        # 被替换的旧模式不得被采用：只报告，不算失败（它们本来就可能 MISSING 或命中错函数）。
        for name, tokens in main_entries:
            if name not in alt_ids:
                continue
            st, addr = status(data, tokens)
            print(f"  (旧 {name} {st} {('0x%x' % addr) if addr else ''} — 本构建不使用)")
    else:
        # 26.62/26.66：主表 16 条各自唯一；替代表 4 条必须 0 命中（防误切换）。
        for name, tokens in main_entries:
            st, addr = status(data, tokens)
            print(f"  {name:24s} {st:9s} {('0x%x' % addr) if addr else ''}")
            if st != "UNIQUE":
                bad += 1
        for name, tokens in alt_entries:
            hits = matches(data, tokens)
            print(f"  alt_{name:20s} {'0 hit' if not hits else f'{len(hits)} hit(s) (!)'}")
            if hits:
                bad += 1

    if bad:
        print(f"verify_sigs: {bad} 条签名不满足校验，拒绝构建", file=sys.stderr)
        return 1
    print("verify_sigs: 通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
