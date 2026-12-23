# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Jeno081209

#!/usr/bin/env python3
"""JPEG(灰度) -> PNG(RGBA) 转换器，纯标准库（本机没有 PIL/ImageMagick/ffmpeg/webp 工具）。

为什么需要：本机（Android/bionic）没有 Pillow，也没有 dwebp/convert/ffmpeg；
而图标必须是 PNG（manifest 的 icon 字段与启动器的解码路径都按 PNG 走）。
输入的 "切换.webp" 实际是 **JPEG 数据**（FFD8FFE0/JFIF，512x512，单分量灰度）。

用法:
    mkicon.py <in.jpg> <out.png> [--size 512]
退出码: 0 ok, 2 不支持的格式。

只实现 baseline（SOF0）单分量：我们的输入就是这种。遇到渐进式/彩色直接报错，
不要"猜着解"——那会悄悄产出坏图。
"""
from __future__ import annotations

import struct
import sys
import zlib

ZIGZAG = [
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
]


class Bits:
    def __init__(self, data: bytes):
        self.d = data
        self.i = 0
        self.acc = 0
        self.n = 0

    def _byte(self) -> int:
        if self.i >= len(self.d):
            return 0
        b = self.d[self.i]
        self.i += 1
        if b == 0xFF:
            nxt = self.d[self.i] if self.i < len(self.d) else 0
            if nxt == 0x00:            # 填充字节
                self.i += 1
            elif 0xD0 <= nxt <= 0xD7:  # 重启标记：交给上层的 EOI/RST 处理
                self.i -= 1
                return 0
            else:
                self.i -= 1
                return 0
        return b

    def bit(self) -> int:
        if self.n == 0:
            self.acc = self._byte()
            self.n = 8
        self.n -= 1
        return (self.acc >> self.n) & 1

    def bits(self, count: int) -> int:
        v = 0
        for _ in range(count):
            v = (v << 1) | self.bit()
        return v

    def restart(self) -> bool:
        """跳过 RSTn 标记并复位位缓冲。"""
        while self.i + 1 < len(self.d):
            if self.d[self.i] == 0xFF and 0xD0 <= self.d[self.i + 1] <= 0xD7:
                self.i += 2
                self.n = 0
                return True
            self.i += 1
        return False


def build_huff(counts, symbols):
    # 规范 Huffman 表：(code, length) -> symbol
    table = {}
    code = 0
    k = 0
    for length in range(1, 17):
        for _ in range(counts[length - 1]):
            table[(code, length)] = symbols[k]
            k += 1
            code += 1
        code <<= 1
    return table


def decode_huff(bits: Bits, table) -> int:
    code = 0
    for length in range(1, 17):
        code = (code << 1) | bits.bit()
        sym = table.get((code, length))
        if sym is not None:
            return sym
    return 0


def extend(v: int, n: int) -> int:
    if n == 0:
        return 0
    return v if v >= (1 << (n - 1)) else v - (1 << n) + 1


def idct(block):
    """8x8 反 DCT（分离式，浮点）。输入已解量化，输出是 [-128,127] 量级。"""
    import math
    out = [0.0] * 64
    cos = [[math.cos((2 * x + 1) * u * math.pi / 16) for u in range(8)] for x in range(8)]
    cu = [1 / math.sqrt(2)] + [1.0] * 7
    tmp = [0.0] * 64
    for y in range(8):                     # 行变换
        for x in range(8):
            s = 0.0
            for u in range(8):
                s += cu[u] * block[y * 8 + u] * cos[x][u]
            tmp[y * 8 + x] = s * 0.5
    for x in range(8):                     # 列变换
        for y in range(8):
            s = 0.0
            for v in range(8):
                s += cu[v] * tmp[v * 8 + x] * cos[y][v]
            out[y * 8 + x] = s * 0.5
    return out


def decode_grayscale_jpeg(data: bytes):
    if data[:2] != b"\xff\xd8":
        raise SystemExit("not a JPEG")
    qt = {}
    dc_tables = {}
    ac_tables = {}
    width = height = 0
    restart_interval = 0
    comp = None
    i = 2
    entropy = b""
    while i < len(data) - 1:
        if data[i] != 0xFF:
            i += 1
            continue
        marker = data[i + 1]
        if marker == 0xD9:
            break
        if marker in (0x01,) or 0xD0 <= marker <= 0xD7:
            i += 2
            continue
        seg_len = struct.unpack_from(">H", data, i + 2)[0]
        seg = data[i + 4:i + 2 + seg_len]
        if marker == 0xDB:                       # DQT
            p = 0
            while p < len(seg):
                pq, tq = seg[p] >> 4, seg[p] & 15
                p += 1
                if pq != 0:
                    raise SystemExit("16-bit quant table unsupported")
                qt[tq] = list(seg[p:p + 64])
                p += 64
        elif marker == 0xDD:                     # DRI
            restart_interval = struct.unpack_from(">H", seg, 0)[0]
        elif marker == 0xC0:                     # SOF0 baseline
            precision, height, width, nf = struct.unpack_from(">BHHB", seg, 0)
            if precision != 8:
                raise SystemExit("only 8-bit precision supported")
            if nf != 1:
                raise SystemExit(f"only single-component (grayscale) JPEG supported, got {nf}")
            cid, hv, tq = seg[6], seg[7], seg[8]
            comp = {"id": cid, "h": hv >> 4, "v": hv & 15, "tq": tq}
        elif marker in (0xC1, 0xC2):
            raise SystemExit("progressive/extended JPEG unsupported (only baseline SOF0)")
        elif marker == 0xC4:                     # DHT
            p = 0
            while p < len(seg):
                tc, th = seg[p] >> 4, seg[p] & 15
                counts = list(seg[p + 1:p + 17])
                total = sum(counts)
                symbols = list(seg[p + 17:p + 17 + total])
                p += 17 + total
                table = build_huff(counts, symbols)
                (dc_tables if tc == 0 else ac_tables)[th] = table
        elif marker == 0xDA:                     # SOS
            ns = seg[0]
            comps = []
            for k in range(ns):
                cs, ta = seg[1 + k * 2], seg[2 + k * 2]
                comps.append({"id": cs, "td": ta >> 4, "ta": ta & 15})
            entropy = data[i + 2 + seg_len:]
            break
        i += 2 + seg_len

    if not comp or not entropy:
        raise SystemExit("no frame/scan found")
    if comp["h"] != 1 or comp["v"] != 1:
        raise SystemExit(f"sampling {comp['h']}x{comp['v']} unsupported")
    q = qt[comp["tq"]]
    dc = dc_tables[comps[0]["td"]]
    ac = ac_tables[comps[0]["ta"]]

    bits = Bits(entropy)
    px = bytearray(width * height)
    pred = 0
    mcu = 0
    for by in range(0, height, 8):
        for bx in range(0, width, 8):
            if restart_interval and mcu and mcu % restart_interval == 0:
                bits.restart()
                pred = 0
            mcu += 1
            blk = [0] * 64
            t = decode_huff(bits, dc)
            diff = extend(bits.bits(t), t) if t else 0
            pred += diff
            blk[0] = pred * q[0]
            k = 1
            while k < 64:
                rs = decode_huff(bits, ac)
                run, size = rs >> 4, rs & 15
                if size == 0:
                    if run == 15:
                        k += 16
                        continue
                    break
                k += run
                if k > 63:
                    break
                val = extend(bits.bits(size), size)
                blk[ZIGZAG[k]] = val * q[ZIGZAG[k]]
                k += 1
            out = idct([float(v) for v in blk])
            for y in range(8):
                for x in range(8):
                    v = int(round(out[y * 8 + x] + 128))
                    px[(by + y) * width + (bx + x)] = 0 if v < 0 else (255 if v > 255 else v)
    return width, height, px


def write_png_rgba(path, width, height, gray):
    raw = bytearray()
    for y in range(height):
        raw.append(0)                                   # filter type 0
        row = gray[y * width:(y + 1) * width]
        for v in row:
            raw += bytes((v, v, v, 255))

    def chunk(tag, payload):
        return (struct.pack(">I", len(payload)) + tag + payload
                + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    src, dst = argv[0], argv[1]
    data = open(src, "rb").read()
    w, h, gray = decode_grayscale_jpeg(data)
    write_png_rgba(dst, w, h, gray)
    print(f"ok: {src} {w}x{h} (JPEG/gray) -> {dst} RGBA PNG")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
