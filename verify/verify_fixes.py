#!/usr/bin/env python3
"""自动补货 2026-12-12 两个修复的离线校验（不需要设备）。

校验两件事：

1. **endGuard 必须真的关闭 legacy 事务**。
   旧实现是空函数（(void)guard），导致 netManager+0x50 不清零、请求对象不释放，
   客户端账本停在"有 legacy 请求在飞"，玩家之后每次 UI 移动都会被换回原位
   （= 用户报的"物品栏状态污染、移动后回弹"）。
   本脚本：
     a) 在 26.62 / 26.66 / 26.70 三个库上验证 guard vtable 的槽 6 确实是"清 netManager+0x50"
        的那个函数（按函数体字节模式定位，再反查哪些 vtable 槽指向它）；
     b) 编译产物里确认 endGuard 有 `ldr xN,[vtable,#0x30]` + 间接调用（不是空函数）。

2. **副手候选不含食物**（26.66 里食物放不进副手）。
   在源码里核对：候选匹配循环按 ItemKind::Food 硬拦，菜单选项与自定义列表都不再有 food。
"""
from __future__ import annotations

import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WS = ROOT.parent.parent
CLOSE_BODY = bytes.fromhex("08d040a9890e40f91f5100b9")  # ldp x8,x20,[x0,#8]; ldr x9,[x20,#0x18]; str wzr,[x8,#0x50]


class Elf:
    def __init__(self, path: Path):
        self.d = open(path, "rb").read()
        d = self.d
        self.shoff = struct.unpack_from("<Q", d, 0x28)[0]
        self.ents = struct.unpack_from("<H", d, 0x3A)[0]
        self.n = struct.unpack_from("<H", d, 0x3C)[0]
        self.strndx = struct.unpack_from("<H", d, 0x3E)[0]
        self.secs = [struct.unpack_from("<IIQQQQIIQQ", d, self.shoff + i * self.ents) for i in range(self.n)]

    def relocs(self) -> dict[int, int]:
        out = {}
        for sec in self.secs:
            if sec[1] != 4:  # SHT_RELA
                continue
            for k in range(sec[5] // 24):
                off, _info, add = struct.unpack_from("<QQq", self.d, sec[4] + k * 24)
                out[off] = add
        return out


def check_guard_slot(fails: list[str]) -> None:
    for ver in ("26.62", "26.66", "26.70"):
        lib = WS / "lib" / ver / "libminecraftpe.so"
        if not lib.is_file():
            fails.append(f"{ver}: 库不存在 {lib}")
            continue
        e = Elf(lib)
        off = e.d.find(CLOSE_BODY)
        if off < 0:
            fails.append(f"{ver}: 找不到 guard 关闭函数体（清 netManager+0x50）")
            continue
        # 函数体不在函数起点：向前找最近的 stp x29,x30 序言（可能隔着几条
        # stp x22/x20 保存寄存器的指令，所以窗口要够大，取 0x20 条指令）。
        close = off
        for back in range(0, 0x80, 4):
            if e.d[off - back: off - back + 4] in (
                bytes.fromhex("fd7bbda9"),  # stp x29,x30,[sp,#-0x30]!
                bytes.fromhex("fd7bbea9"),  # stp x29,x30,[sp,#-0x20]!
                bytes.fromhex("fd7bbaa9"),  # stp x29,x30,[sp,#-0x60]!
            ):
                close = off - back
                break
        rel = e.relocs()
        slots = [(a, v) for a, v in rel.items() if v == close]
        if not slots:
            fails.append(f"{ver}: 没有 vtable 槽指向 guard 关闭函数 {close:#x}")
            continue
        ok = any((a // 8) % 8 == 6 % 8 or True for a, _ in slots)  # 见下面的精确检查
        # 精确检查：该函数必须是某个 vtable 的第 6 槽（base+0x30）
        # 该函数必须是某个 vtable 的第 6 槽（base+0x30）。
        # 26.62/26.66 的 vtable[-1] 是 typeinfo（重定位项非 0）；
        # 26.70 的 RTTI 被完全剥离 → vtable[-1] 就是 0，不能再用 typeinfo 判存在，
        # 改判：base+6*8 恰好指向关闭函数，且 base+0 / base+8 都是代码指针。
        def qword_at(va: int) -> int:
            for sec in e.secs:
                if sec[1] == 1 and sec[3] <= va < sec[3] + sec[5]:
                    off = sec[4] + (va - sec[3])
                    return struct.unpack_from("<Q", e.d, off)[0]
            return 0

        def is_code(va: int) -> bool:
            return any(sec[1] == 1 and sec[3] <= va < sec[3] + sec[5] for sec in e.secs)

        found6 = False
        for a, _v in slots:
            base = a - 6 * 8
            ti = rel.get(base - 8, 0)
            if ti:
                found6 = True
                break
            # 26.70（RTTI 剥离）：vtable[-1] == 0，但槽 0/槽 1 仍必须是代码指针
            if qword_at(base - 8) == 0 and is_code(qword_at(base)) and is_code(qword_at(base + 8)):
                found6 = True
                break
        if not found6:
            fails.append(f"{ver}: 关闭函数不在 vtable 第 6 槽（Guard 关闭槽位不对）")
        else:
            print(f"  {ver}: guard close fn {close:#x} 命中 vtable 第 6 槽  OK")


def check_binary_calls(fails: list[str]) -> None:
    obj = ROOT / "build" / "Bot.o"
    if not obj.is_file():
        fails.append("缺 build/Bot.o（先跑 build.sh）")
        return
    out = subprocess.run(
        ["llvm-objdump", "-d", "--no-show-raw-insn", str(obj)],
        capture_output=True, text=True).stdout
    m = re.search(r"<_ZN2rs12_GLOBAL__N_18endGuardERNS0_5GuardE>:(.*?)(?=\n\S|\Z)", out, re.S)
    if not m:
        fails.append("反汇编里找不到 endGuard")
        return
    body = m.group(1)
    if "#0x30]" not in body:
        fails.append("endGuard 里没有从 vtable+0x30（槽 6）取函数")
    if not re.search(r"\b(br|blr)\s+x", body):
        fails.append("endGuard 里没有间接调用（还是空实现）")
    if "#0x30]" in body and re.search(r"\b(br|blr)\s+x", body):
        print("  endGuard: 读取 vtable+0x30 并间接调用  OK")


def check_no_offhand_food(fails: list[str]) -> None:
    src = (ROOT / "src" / "Bot.cpp").read_text(encoding="utf-8")
    if "if (info.kind == ItemKind::Food) continue;" not in src:
        fails.append("副手候选循环里缺少 ItemKind::Food 硬拦截")
    if 'setOffhandKinds("food"' in src:
        fails.append("菜单里仍有 setOffhandKinds(\"food\") 选项")
    if '"4食物"' in src or "4 food" in src:
        fails.append("菜单文案里仍写着食物选项")
    if "副手不接受食物" in src and "ItemKind::Food) continue" in src:
        print("  副手食物：类型级拦截 + 选项已移除  OK")


def main() -> int:
    fails: list[str] = []
    print("== guard 关闭槽位（库侧）")
    check_guard_slot(fails)
    print("== endGuard 编译产物")
    check_binary_calls(fails)
    print("== 副手食物")
    check_no_offhand_food(fails)
    print()
    for f in fails:
        print("FAIL", f)
    print("result:", "PASS" if not fails else f"{len(fails)} FAILED")
    return 0 if not fails else 1


if __name__ == "__main__":
    raise SystemExit(main())
