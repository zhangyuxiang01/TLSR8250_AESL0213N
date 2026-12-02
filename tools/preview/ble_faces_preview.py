#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""BLE 固件横屏版面预览：月历 / 课程表 / 停车牌（250×122）。

用法：
    python -B tools/preview/ble_faces_preview.py [cal|sched|park] [out.png]

布局常量与 05_ble_epd/src/app.c 里的 face_cal / face_sched / face_park 保持一致，
字模直接用 cjk14.c 和 app.c 里的 FONT5x7，改完 C 代码记得同步改这里。
"""
import calendar
import datetime
import io
import os
import re
import sys

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
APP_C = os.path.join(ROOT, "src", "examples", "05_ble_epd", "src", "app.c")
CJK_C = os.path.join(ROOT, "src", "examples", "05_ble_epd", "src", "cjk14.c")

W, H, SCALE = 250, 122, 3
BLACK, RED, WHITE = (0, 0, 0), (214, 40, 40), (255, 255, 255)


def _read(p):
    return io.open(p, encoding="utf-8", errors="ignore").read()


def load_font():
    src = _read(APP_C)
    m = re.search(r"FONT5x7\[10\]\[5\]\s*=\s*\{(.*?)\n\};", src, re.S)
    rows = re.findall(r"\{([^}]*)\}", m.group(1))
    return [[int(x, 0) for x in re.findall(r"0[xX][0-9a-fA-F]+|\d+", r)] for r in rows
            if len(re.findall(r"0[xX][0-9a-fA-F]+|\d+", r)) == 5]


def load_cjk():
    src = _read(CJK_C)
    uni = [int(x, 0) for x in re.findall(r"0[xX][0-9a-fA-F]+",
           re.search(r"cjk14_uni\[\d*\]\s*=\s*\{(.*?)\};", src, re.S).group(1))]
    bits = []
    for grp in re.findall(r"\{([^}]*)\}",
                          re.search(r"cjk14_bits\[\d*\]\[28\]\s*=\s*\{(.*?)\n\};", src, re.S).group(1)):
        vals = [int(x, 0) for x in re.findall(r"0[xX][0-9a-fA-F]+", grp)]
        if len(vals) == 28:
            bits.append(vals)
    return dict(zip(uni, bits))


FONT = load_font()
CJK = load_cjk()


class Canvas:
    def __init__(self):
        self.img = Image.new("RGB", (W * SCALE, H * SCALE), "white")
        self.d = ImageDraw.Draw(self.img)

    def dot(self, x, y, color):
        if 0 <= x < W and 0 <= y < H:
            self.d.rectangle([x * SCALE, y * SCALE, x * SCALE + SCALE - 1,
                              y * SCALE + SCALE - 1], fill=color)

    def rect(self, x, y, w, h, color):
        for j in range(h):
            for i in range(w):
                self.dot(x + i, y + j, color)

    def text5(self, s, x, y, scale=1, adv=None, color=BLACK):
        pen = x
        adv = adv or 6 * scale
        for ch in s:
            if ch == " ":
                pen += adv
                continue
            if ch == "-":
                self.rect(pen + scale, y + 3 * scale, 3 * scale, scale, color)
            elif ch.isdigit():
                g = FONT[int(ch)]
                for cx in range(5):
                    for r in range(7):
                        if g[cx] & (1 << r):
                            self.rect(pen + cx * scale, y + r * scale, scale, scale, color)
            pen += adv

    def cjk(self, s, x, y, color=BLACK):
        pen = x
        for ch in s:
            g = CJK.get(ord(ch))
            if g:
                for r in range(14):
                    v = (g[r * 2] << 8) | g[r * 2 + 1]
                    for c in range(14):
                        if v & (0x8000 >> c):
                            self.dot(pen + c, y + r, color)
            pen += 14

    def cjk_center(self, s, cx, y, color=BLACK):
        self.cjk(s, cx - len(s) * 14 // 2, y, color)


def face_cal(cv, y, m, d):
    cv.text5("%04d" % y, 8, 2, 2, 12, BLACK)
    cv.cjk("年", 58, 2, BLACK)
    cv.text5("%02d" % m, 74, 2, 2, 12, RED)
    cv.cjk("月", 100, 2, RED)
    cv.rect(0, 18, 250, 1, BLACK)

    WK = ["日", "一", "二", "三", "四", "五", "六"]
    cw = 35
    for i in range(7):
        cv.cjk_center(WK[i], 3 + i * cw + cw // 2, 20, RED if i in (0, 6) else BLACK)

    wd0 = (datetime.date(y, m, 1).weekday() + 1) % 7
    nd = calendar.monthrange(y, m)[1]
    for day in range(1, nd + 1):
        idx = wd0 + day - 1
        col, row = idx % 7, idx // 7
        cx = 3 + col * cw + cw // 2
        ty = 36 + row * 13
        s = str(day)
        w = len(s) * 6 - 1
        if day == d:
            cv.rect(cx - 8, ty, 17, 12, RED)
            cv.text5(s, cx - w // 2, ty + 3, 1, 6, WHITE)
        else:
            cv.text5(s, cx - w // 2, ty + 3, 1, 6, RED if col in (0, 6) else BLACK)


def face_sched(cv, cells):
    x0, cw, top = 14, 47, 15
    cv.rect(0, 0, 250, 14, BLACK)
    cv.cjk("课程表", 4, 0, WHITE)
    cv.cjk("周一至周五", 250 - 4 - 5 * 14, 0, WHITE)
    for i, ch in enumerate(["一", "二", "三", "四", "五"]):
        cv.cjk_center(ch, x0 + i * cw + cw // 2, top, RED)
    cv.rect(0, top - 1, 250, 1, BLACK)
    cv.rect(0, top + 14, 250, 1, BLACK)
    for c in range(6):
        cv.rect(x0 + c * cw, top, 1, 122 - top, BLACK)
    for r in range(1, 7):
        cv.rect(0, top + 14 + (r * 93) // 6, 250, 1, BLACK)
    for r in range(6):
        ry = top + 14 + (r * 93) // 6
        cv.text5(str(r + 1), x0 // 2 - 2, ry + 4, 1, 6, BLACK)
        for c in range(5):
            t = cells[r * 5 + c]
            if t:
                cv.cjk_center(t, x0 + c * cw + cw // 2, ry + 1, BLACK)


def face_park(cv, t):
    cv.rect(0, 0, 250, 18, BLACK)
    cv.cjk(t[0], 6, 2, WHITE)
    cv.cjk(t[1], 244 - len(t[1]) * 14, 2, WHITE)
    cv.cjk(t[2], 8, 26, BLACK)
    cv.text5(t[3], 8, 48, 2, 10, BLACK)
    cv.rect(8, 76, 130, 2, RED)
    cv.cjk(t[4], 8, 86, BLACK)
    cv.rect(144, 26, 2, 82, RED)
    cv.cjk(t[5], 154, 34, RED)
    cv.cjk(t[6], 154, 70, BLACK)


SCHED = ["语文", "数学", "英语", "物理", "化学",
         "数学", "英语", "语文", "化学", "体育",
         "英语", "物理", "数学", "语文", "自习",
         "自习", "化学", "物理", "英语", "数学",
         "", "", "", "", "",
         "", "", "", "", ""]
PARK = ["临时停车", "请多关照", "挪车电话", "138 0000 0000",
        "挡住您的车", "马上挪车", "感谢理解"]


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "cal"
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "ble_%s.png" % mode)
    cv = Canvas()
    if mode == "cal":
        today = datetime.date.today()
        face_cal(cv, today.year, today.month, today.day)
    elif mode == "sched":
        face_sched(cv, SCHED)
    elif mode == "park":
        face_park(cv, PARK)
    else:
        raise SystemExit("mode: cal | sched | park")
    cv.img.save(out)
    print("OK ->", out)


if __name__ == "__main__":
    main()
