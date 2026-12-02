"""content.h 读写：刷机工具「内容编辑」用它把界面上的文字写进源码再重编。

content.h 是 09_face_big 里的主副本，其它 face 工程（10~14）各有一份，
写完主副本会同步到这些工程并以 touch main.c 的方式让 make 重编。

只做文本替换，不做 C 语法解析；格式固定，改坏了 GUI 会报错。
"""

from __future__ import annotations

import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MASTER_DIR = os.path.join(ROOT, "src", "examples", "09_face_big")
MASTER = os.path.join(MASTER_DIR, "content.h")
PEERS = ["10_face_count", "11_face_note", "12_face_sched", "13_face_park", "14_cal_v"]

SCHED_ROWS, SCHED_COLS = 6, 5
PARK_FIELDS = [
    ("PARK_TITLE", "顶部标题", 5),
    ("PARK_SUB", "右上角小字", 4),
    ("PARK_LABEL", "电话上方标签", 4),
    ("PARK_PHONE", "挪车电话", 16),
    ("PARK_L1", "左栏提示", 5),
    ("PARK_L2", "右栏提示（红）", 4),
    ("PARK_L3", "右栏提示（黑）", 4),
]

_HEADER = """#pragma once
/* 版面文字内容：由刷机工具的「内容编辑」自动生成，也可手改后重新编译
 * 改完执行：.\\build.ps1 -Target sched  或  -Target park
 */

/* -------- 课程表：6 行 × 5 列（周一~周五），空串表示没课 -------- */
static const char *const SCHED_TXT[6][5] = {
"""


def _read_text(path: str) -> str:
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def load() -> dict:
    """读出课程表 6×5 与停车牌各字段。"""
    src = _read_text(MASTER)

    m = re.search(r"SCHED_TXT\[6\]\[5\]\s*=\s*\{(.*?)\n\};", src, re.S)
    if not m:
        raise ValueError("content.h 里找不到 SCHED_TXT[6][5]")
    rows = []
    for line in m.group(1).splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        cells = re.findall(r'"((?:[^"\\]|\\.)*)"', line)
        if cells:
            rows.append(cells[:SCHED_COLS] + [""] * (SCHED_COLS - len(cells)))
    while len(rows) < SCHED_ROWS:
        rows.append([""] * SCHED_COLS)

    park = {}
    for key, _label, _maxlen in PARK_FIELDS:
        mm = re.search(rf'#define\s+{key}\s+"((?:[^"\\]|\\.)*)"', src)
        park[key] = mm.group(1) if mm else ""
    return {"sched": rows[:SCHED_ROWS], "park": park}


def _dump(sched, park) -> str:
    lines = [_HEADER.rstrip("\n")]
    for r in range(SCHED_ROWS):
        cells = ", ".join('"%s"' % sched[r][c] for c in range(SCHED_COLS))
        lines.append("    {%s}," % cells)
    lines.append("};")
    lines.append("")
    lines.append("/* -------- 停车牌 -------- */")
    for key, _label, _maxlen in PARK_FIELDS:
        lines.append('#define %-11s "%s"' % (key, park.get(key, "")))
    body = "\n".join(lines) + "\n"
    return body


def save(sched=None, park=None) -> None:
    """写主副本 + 同步到各 face 工程，并按新内容补字模。"""
    cur = load()
    new_sched = sched if sched is not None else cur["sched"]
    new_park = park if park is not None else cur["park"]
    text = _dump(new_sched, new_park)

    with open(MASTER, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    for peer in PEERS:
        d = os.path.join(ROOT, "src", "examples", peer)
        if not os.path.isdir(d):
            continue
        with open(os.path.join(d, "content.h"), "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        os.utime(os.path.join(d, "main.c"))  # 让 make 重编 main.o

    # 新加的字可能不在 14px 点阵里 —— 重跑字模生成器（它会读 content.h 补字并同步各工程）
    gen = os.path.join(ROOT, "tools", "gen_cjk_font.py")
    r = subprocess.run([sys.executable, "-B", gen], capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    if r.returncode != 0:
        raise RuntimeError("字模生成失败：" + (r.stderr or "")[-300:])


def validate(sched=None, park=None) -> list:
    """返回问题列表；空列表表示可以编译。"""
    errs = []
    if sched is not None:
        if len(sched) != SCHED_ROWS:
            errs.append("课程表必须是 6 行")
        for r, row in enumerate(sched):
            if len(row) != SCHED_COLS:
                errs.append(f"第 {r + 1} 行必须是 5 列")
            for c, cell in enumerate(row):
                if '"' in cell or "\\" in cell:
                    errs.append(f"第 {r + 1} 行第 {c + 1} 列含非法字符（引号/反斜杠）")
                if len(cell) > 3:
                    errs.append(f"第 {r + 1} 行第 {c + 1} 列「{cell}」超过 3 个字，格子只有 42px")
    if park is not None:
        for key, label, maxlen in PARK_FIELDS:
            v = park.get(key, "")
            if '"' in v or "\\" in v:
                errs.append(f"{label}含非法字符（引号/反斜杠）")
            if len(v) > maxlen:
                errs.append(f"{label}「{v}」超过 {maxlen} 个字符")
    return errs


if __name__ == "__main__":
    import json

    print(json.dumps(load(), ensure_ascii=False, indent=2))
