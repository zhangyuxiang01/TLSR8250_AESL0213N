# -*- coding: utf-8 -*-
"""生成 14x14 汉字点阵（裸机固件用，避免依赖 u8g2 子集字库）。

用法：python -B tools/gen_cjk_font.py
输出：src/examples/09_face_big/cjk14.c / cjk14.h（再同步到 10~14 各工程）
字表 = 下面 CHARS + content.h 里出现过的所有汉字（GUI 改内容后自动补字）
"""
import io
import os
import re
import shutil

from PIL import Image, ImageDraw, ImageFont

CHARS = (
    "课程表周一二三四五六日节"
    "语文数学英语物理化学体育自习美术音乐历史地理生物政治信息技术"
    "临时停车请多关照挪车电话挡住您的马上感理解谢至"
    "备忘录会前十分钟到场带资料手机调静音"
    "距元旦天年月距离倒计"
    "今第期星"
)

PEERS = ["10_face_count", "11_face_note", "12_face_sched", "13_face_park", "14_cal_v"]

FONT_PATH = r"C:\Windows\Fonts\simsun.ttc"
SIZE = 14          # 位图边长
FONT_PX = 14       # 渲染字号
THRESH = 70

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_C = os.path.join(ROOT, "src", "examples", "09_face_big", "cjk14.c")
OUT_H = os.path.join(ROOT, "src", "examples", "09_face_big", "cjk14.h")


def glyph(ch, font):
    img = Image.new("L", (SIZE + 4, SIZE + 4), 0)
    ImageDraw.Draw(img).text((0, 0), ch, fill=255, font=font)
    px = img.load()
    out = []
    for y in range(SIZE):
        v = 0
        for x in range(SIZE):
            if px[x, y] >= THRESH:
                v |= (0x8000 >> x)
        out.append(v)
    return out


def content_chars():
    """content.h 里出现过的汉字（课程表 + 停车牌），保证界面改的内容一定有字模。"""
    path = os.path.join(ROOT, "src", "examples", "09_face_big", "content.h")
    if not os.path.exists(path):
        return ""
    src = io.open(path, encoding="utf-8").read()
    return "".join(ch for ch in src if "\u4e00" <= ch <= "\u9fff")


def main():
    font = ImageFont.truetype(FONT_PATH, FONT_PX)
    chars = []
    for ch in CHARS + content_chars():
        if ch not in chars:
            chars.append(ch)
    data = [(ord(ch), glyph(ch, font)) for ch in chars]

    c = io.StringIO()
    c.write("/* 自动生成：tools/gen_cjk_font.py，勿手改 */\n")
    c.write('#include "cjk14.h"\n\n')
    c.write("const unsigned short cjk14_uni[%d] = {\n" % len(data))
    for i, (u, _g) in enumerate(data):
        c.write("    0x%04X," % u)
        if (i + 1) % 8 == 0:
            c.write("\n")
    c.write("\n};\n\n")
    c.write("const unsigned char cjk14_bits[%d][28] = {\n" % len(data))
    for u, g in data:
        c.write("    {")
        c.write(",".join("0x%02X,0x%02X" % (v >> 8, v & 0xFF) for v in g))
        c.write("}, /* %s */\n" % chr(u))
    c.write("};\n")
    c.write("const unsigned char cjk14_count = %d;\n" % len(data))
    io.open(OUT_C, "w", encoding="utf-8", newline="\n").write(c.getvalue())

    h = io.StringIO()
    h.write("#pragma once\n")
    h.write("/* 14x14 汉字点阵，每字 14 行 x 2 字节（高位在左） */\n")
    h.write("#define CJK14_W 14\n")
    h.write("extern const unsigned short cjk14_uni[];\n")
    h.write("extern const unsigned char cjk14_bits[][28];\n")
    h.write("extern const unsigned char cjk14_count;\n")
    io.open(OUT_H, "w", encoding="utf-8", newline="\n").write(h.getvalue())

    # 同步到其它 face 工程，并 touch main.c 让 make 重编
    for peer in PEERS:
        d = os.path.join(ROOT, "src", "examples", peer)
        if not os.path.isdir(d):
            continue
        for name in ("cjk14.c", "cjk14.h"):
            shutil.copyfile(os.path.join(ROOT, "src", "examples", "09_face_big", name),
                            os.path.join(d, name))
        m = os.path.join(d, "main.c")
        if os.path.exists(m):
            os.utime(m)

    print("chars=%d -> %s" % (len(data), OUT_C))
    for u, g in data[:1]:
        print("---", chr(u))
        for row in g:
            print("".join("#" if row & (0x8000 >> x) else "." for x in range(SIZE)))


if __name__ == "__main__":
    main()
