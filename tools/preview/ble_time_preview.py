#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""BLE 固件横屏大字时间版面预览（不刷机、不依赖板子）。

直接按 05_ble_epd/src/app.c 里 time_draw() 的横屏坐标重画一遍：
    python -B tools/preview/ble_time_preview.py [HH:MM] [YYYY-MM-DD] [out.png]
默认 12:34 / 2026-12-01。
"""
import io
import os
import re
import sys

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
APP_C = os.path.join(ROOT, "src", "examples", "05_ble_epd", "src", "app.c")
CJK_C = os.path.join(ROOT, "src", "examples", "05_ble_epd", "src", "cjk14.c")

W, H = 250, 122          # 横屏版面
SCALE = 3

SEG7 = [0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F]


def _read(p):
    with io.open(p, encoding="utf-8", errors="ignore") as f:
        return f.read()


def load_font5x7():
    src = _read(APP_C)
    m = re.search(r"FONT5x7\[10\]\[5\]\s*=\s*\{(.*?)\n\};", src, re.S)
    if not m:
        raise SystemExit("app.c 里找不到 FONT5x7")
    rows = re.findall(r"\{([^}]*)\}", m.group(1))
    font = []
    for r in rows:
        vals = [int(x, 0) for x in re.findall(r"0[xX][0-9a-fA-F]+|\d+", r)]
        if len(vals) == 5:
            font.append(vals)
    if len(font) != 10:
        raise SystemExit("FONT5x7 解析出 %d 行" % len(font))
    return font


def load_cjk14():
    src = _read(CJK_C)
    mu = re.search(r"cjk14_uni\[\d*\]\s*=\s*\{(.*?)\};", src, re.S)
    uni = [int(x, 0) for x in re.findall(r"0[xX][0-9a-fA-F]+", mu.group(1))]
    mb = re.search(r"cjk14_bits\[\d*\]\[28\]\s*=\s*\{(.*?)\n\};", src, re.S)
    bits = []
    for grp in re.findall(r"\{([^}]*)\}", mb.group(1)):
        vals = [int(x, 0) for x in re.findall(r"0[xX][0-9a-fA-F]+", grp)]
        if len(vals) == 28:
            bits.append(vals)
    if len(uni) != len(bits):
        raise SystemExit("cjk14 uni/bits 数量不一致：%d / %d" % (len(uni), len(bits)))
    return dict(zip(uni, bits))


FONT = load_font5x7()
CJK = load_cjk14()


def main():
    hh, mm = 12, 34
    ymd = (2026, 12, 1)
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ble_time.png")
    a = sys.argv[1:]
    if len(a) >= 1 and ":" in a[0]:
        hh, mm = [int(v) for v in a[0].split(":")]
    if len(a) >= 2 and "-" in a[1]:
        ymd = tuple(int(v) for v in a[1].split("-"))
    if len(a) >= 3:
        out = a[2]

    img = Image.new("RGB", (W * SCALE, H * SCALE), "white")
    d = ImageDraw.Draw(img)

    def dot(x, y, color):
        if 0 <= x < W and 0 <= y < H:
            d.rectangle([x * SCALE, y * SCALE, x * SCALE + SCALE - 1, y * SCALE + SCALE - 1],
                        fill=color)

    def rect(x, y, w, h, color):
        for j in range(h):
            for i in range(w):
                dot(x + i, y + j, color)

    def text5(s, x, y, scale, color):
        pen = x
        for ch in s:
            if ch == "-":
                rect(pen + scale, y + 3 * scale, 3 * scale, scale, color)
            elif ch.isdigit():
                g = FONT[int(ch)]
                for cx in range(5):
                    for r in range(7):
                        if g[cx] & (1 << r):
                            rect(pen + cx * scale, y + r * scale, scale, scale, color)
            pen += 6 * scale

    def cjk_text(s, x, y, color):
        pen = x
        for ch in s:
            g = CJK.get(ord(ch))
            if g:
                for r in range(14):
                    v = (g[r * 2] << 8) | g[r * 2 + 1]
                    for c in range(14):
                        if v & (0x8000 >> c):
                            dot(pen + c, y + r, color)
            pen += 14

    def seg(x, y, w, h, t, dg):
        if dg == 1:
            rect(x + (w - t) // 2, y + t, t, h - 2 * t, BLACK)
            return
        m = SEG7[dg % 10]
        hh2 = h // 2
        if m & 0x01: rect(x + t, y, w - 2 * t, t, BLACK)
        if m & 0x02: rect(x + w - t, y + t, t, hh2 - t, BLACK)
        if m & 0x04: rect(x + w - t, y + hh2, t, hh2 - t, BLACK)
        if m & 0x08: rect(x + t, y + h - t, w - 2 * t, t, BLACK)
        if m & 0x10: rect(x, y + hh2, t, hh2 - t, BLACK)
        if m & 0x20: rect(x, y + t, t, hh2 - t, BLACK)
        if m & 0x40: rect(x + t, y + hh2 - t // 2, w - 2 * t, t, BLACK)

    BLACK = (0, 0, 0)
    RED = (214, 40, 40)

    # 顶部日期 + 星期
    text5("%04d-%02d-%02d" % ymd, 8, 5, 1, BLACK)
    import datetime
    wd = (datetime.date(*ymd).weekday() + 1) % 7      # 0=周日
    WK = ["周日", "周一", "周二", "周三", "周四", "周五", "周六"]
    cjk_text(WK[wd], W - 8 - 28, 2, RED)

    # 中间大时间
    dw, dw1, dh, t, gap, col, top = 46, 18, 76, 10, 8, 13, 22
    w0 = dw1 if hh // 10 == 1 else dw
    w1 = dw1 if hh % 10 == 1 else dw
    w2 = dw1 if mm // 10 == 1 else dw
    w3 = dw1 if mm % 10 == 1 else dw
    total = w0 + w1 + w2 + w3 + 3 * gap + col
    x = max(0, (W - total) // 2)

    seg(x, top, w0, dh, t, hh // 10); x += w0 + gap
    seg(x, top, w1, dh, t, hh % 10); x += w1 + gap
    rect(x + col // 2 - 2, top + dh // 4, 5, 6, BLACK)
    rect(x + col // 2 - 2, top + dh // 2 + 5, 5, 6, BLACK)
    x += col + gap
    seg(x, top, w2, dh, t, mm // 10); x += w2 + gap
    seg(x, top, w3, dh, t, mm % 10)

    # 底部红线
    rect(8, 110, W - 16, 2, RED)

    img.save(out)
    print("OK ->", out, "(%dx%d)" % img.size)
    print("版面: 时间块 left=%d width=%d top=%d h=%d" % (max(0, (W - total) // 2), total, top, dh))


if __name__ == "__main__":
    main()
