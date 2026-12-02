# -*- coding: utf-8 -*-
"""
TLSR8250 墨水屏价签 · 单线 SWS 刷机工具（GUI + CLI）
=====================================================
适用：丝印 AESL0213N-8250-V1.1 / AESL0213C-TLSR8250、主控 Telink TLSR8250F512

功能：
  · 识别串口 / 一键握手（自动复位抢占用）
  · 备份整片 512KB Flash（含出厂 MAC、校准数据）
  · 写入固件（自动 4KB 扇区擦除 + 256B 页写 + 全 FF 页跳过）
  · 写入后回读校验
  · 擦除指定区域 / 整片擦除 / 复位运行
  · 固件信息面板、实时日志、进度条

用法：
  图形界面：  python tlsr8250_tool.py gui
  串口列表：  python tlsr8250_tool.py list
  读取信息：  python tlsr8250_tool.py info -p COM4
  检查固件：  python tlsr8250_tool.py inspect ..\\firmware\\ble_epd.bin
  备份固件：  python tlsr8250_tool.py backup -p COM4 [--segment 0x10000] [--resume]
  写入固件：  python tlsr8250_tool.py flash -p COM4 -f ..\\firmware\\ble_epd.bin --verify --run
  校验固件：  python tlsr8250_tool.py verify -p COM4 -f ..\\firmware\\ble_epd.bin
  擦除全片：  python tlsr8250_tool.py erase -p COM4
  复位芯片：  python tlsr8250_tool.py reset -p COM4
  本地网页：  python tlsr8250_tool.py serve

依赖：Python 3.8+、pyserial；GUI 需要 tkinter（Windows 官方 Python 自带）。
协议实现参考 pvvx/TlsrComSwireWriter、atc1441/ATC_TLSR_Paper，本工具为独立重写，GPL-3.0。
"""

from __future__ import annotations

import argparse
import os
import queue
import subprocess
import sys
import threading
import time
import webbrowser

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from sws_core import (  # noqa: E402
    BAUD_DEFAULT,
    DEFAULT_SIZE,
    SwsError,
    SwsLink,
    default_backup_name,
    inspect_firmware,
    list_ports,
)
import content_store  # noqa: E402

APP_NAME = "TLSR8250 墨水屏刷机工具"
APP_VER = "1.4"

# 固件款式库：(显示名, firmware\ 下文件名, 一句话说明)，顺序即下拉框顺序
STYLES = [
    ("① 图片 + 时钟 · BLE 传图版", "ble_epd_ssd1680.bin",
     "手机网页传图 / 蓝牙对时；时间屏每 5 分钟整刷"),
    ("② 大字时间 · 横屏 250×122", "face_bigtime.bin",
     "无蓝牙：上电即显示，整屏刷一次"),
    ("③ 数字时钟 · 竖屏 122×250", "clock.bin",
     "无蓝牙：每分钟整屏刷新，Timer0 走时"),
    ("④ 数字时钟 · 横屏 250×122", "clock_land.bin",
     "无蓝牙：每 5 分钟整屏刷新"),
    ("⑤ 月历 · 横屏 250×122", "calendar.bin",
     "无蓝牙：当月整月月历，上电刷一次"),
    ("⑥ 倒计时 · 竖屏", "face_countdown.bin",
     "无蓝牙：大号天数，目标日期在编译时指定"),
    ("⑦ 便签 / 停车牌 · 竖屏", "face_note.bin",
     "无蓝牙：固定文案，上电刷一次"),
    ("⑧ 课程表 · 横屏 5×6（可编辑）", "face_sched.bin",
     "无蓝牙：点「内容编辑…」改课表后自动重编"),
    ("⑨ 停车牌 · 横屏（可编辑）", "face_park.bin",
     "无蓝牙：点「内容编辑…」改电话/标语后自动重编"),
    ("⑩ 月历 · 横屏 7×6", "cal_v.bin",
     "无蓝牙：当天红底反白，每小时刷一次"),
    ("⑪ 三色横条测试", "epd_probe.bin",
     "点屏自检：红 / 黑 / 白三色横条"),
]

# 启动时默认选中的款式
DEFAULT_FW = "ble_epd_ssd1680.bin"

# 支持「内容编辑」的款式：固件名 -> (build.ps1 的 Target, 中文名)
EDITABLE = {
    "face_sched.bin": ("sched", "课程表"),
    "face_park.bin": ("park", "停车牌"),
}


def style_path(fname: str) -> str:
    return os.path.join(ROOT, "firmware", fname)


def human_size(n: int) -> str:
    return f"{n/1024:.1f} KB" if n < 1024 * 1024 else f"{n/1048576:.2f} MB"


# ==========================================================================
# 图形界面
# ==========================================================================
def _ensure_tcl_env():
    """部分 Windows Python 把 Tcl 数据装在 <prefix>\\tcl 下，tkinter 默认找不到 init.tcl。"""
    if os.environ.get("TCL_LIBRARY") and os.path.exists(
        os.path.join(os.environ["TCL_LIBRARY"], "init.tcl")
    ):
        return
    cands = []
    for base in (sys.base_prefix, sys.prefix, os.path.dirname(sys.executable), os.path.dirname(os.path.dirname(sys.executable))):
        if base:
            cands += [base, os.path.dirname(base)]
    # 某些 Windows 安装/被 PYTHONPATH 干扰时 sys.prefix 不可靠，直接扫描常见安装目录
    import glob

    for pattern in (
        os.path.join(os.environ.get("LOCALAPPDATA", ""), "Programs", "Python", "Python3*"),
        r"C:\Python3*",
        os.path.join(os.environ.get("PROGRAMFILES", ""), "Python3*"),
    ):
        cands += glob.glob(pattern)
    tag = f"Python{sys.version_info.major}{sys.version_info.minor}"
    cands.sort(key=lambda p: 0 if tag in p else 1)
    for base in dict.fromkeys(cands):
        found = False
        for rel, var in (("tcl\\tcl8.6", "TCL_LIBRARY"), ("tcl\\tk8.6", "TK_LIBRARY")):
            path = os.path.join(base, rel)
            if os.path.exists(os.path.join(path, "init.tcl")):
                os.environ[var] = path
                found = True
        if found:
            break


def run_gui():
    _ensure_tcl_env()
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    class App(tk.Tk):
        def __init__(self):
            super().__init__()
            self.title(f"{APP_NAME} v{APP_VER}")
            self.geometry("900x660")
            self.minsize(840, 620)
            self.configure(bg="#f5f6f8")

            self.link = None
            self.worker = None
            self.msgq = queue.Queue()
            self.busy = False
            self.cancel_flag = threading.Event()
            self._cur_port = ""
            self._cur_baud = BAUD_DEFAULT

            self._init_style()
            self._build_ui()
            self.refresh_ports()
            self._auto_pick_default_style()
            self.after(100, self._drain_queue)
            self.protocol("WM_DELETE_WINDOW", self.on_close)
            if os.environ.get("FLASHER_SMOKE"):
                self.after(700, self._smoke)

        def _smoke(self):
            """自检：依次打开课程表 / 停车牌编辑窗，确认没有异常后退出。"""
            try:
                for i in (7, 8):
                    self.cmb_style.current(i)
                    self.on_pick_style()
                    self.on_edit_content()
                    self.update()
                    for w in self.winfo_children():
                        if isinstance(w, tk.Toplevel):
                            w.destroy()
                print("SMOKE OK")
            except Exception as exc:  # noqa: BLE001
                print("SMOKE FAIL", repr(exc))
            finally:
                self.destroy()

        # ---------- 样式 ----------
        def _init_style(self):
            style = ttk.Style(self)
            try:
                style.theme_use("clam")
            except tk.TclError:
                pass
            base = ("Microsoft YaHei UI", 10)
            self.option_add("*Font", base)
            style.configure(".", font=base, background="#f5f6f8")
            style.configure("TFrame", background="#f5f6f8")
            style.configure("Card.TFrame", background="#ffffff")
            style.configure("TLabel", background="#f5f6f8", foreground="#1f2937")
            style.configure("Card.TLabel", background="#ffffff", foreground="#1f2937")
            style.configure(
                "Hint.TLabel", background="#ffffff", foreground="#6b7280",
                font=("Microsoft YaHei UI", 9),
            )
            style.configure(
                "Title.TLabel", background="#f5f6f8", foreground="#111827",
                font=("Microsoft YaHei UI", 15, "bold"),
            )
            style.configure("TButton", padding=(12, 6))
            style.configure("Accent.TButton", padding=(14, 8), background="#2563eb", foreground="#ffffff")
            style.map("Accent.TButton", background=[("active", "#1d4ed8"), ("disabled", "#93c5fd")])
            style.configure("Danger.TButton", padding=(12, 6), background="#dc2626", foreground="#ffffff")
            style.map("Danger.TButton", background=[("active", "#b91c1c"), ("disabled", "#fca5a5")])
            style.configure("TEntry", padding=4)
            style.configure("TCombobox", padding=4)
            style.configure("TLabelframe", background="#ffffff", bordercolor="#e5e7eb")
            style.configure(
                "TLabelframe.Label", background="#ffffff", foreground="#374151",
                font=("Microsoft YaHei UI", 10, "bold"),
            )
            style.configure(
                "green.Horizontal.TProgressbar", troughcolor="#e5e7eb",
                background="#16a34a", thickness=14,
            )

        # ---------- 布局 ----------
        def _build_ui(self):
            root = ttk.Frame(self, padding=16)
            root.pack(fill="both", expand=True)

            head = ttk.Frame(root)
            head.pack(fill="x", pady=(0, 12))
            ttk.Label(head, text="TLSR8250 单线 SWS 刷机工具", style="Title.TLabel").pack(side="left")
            ttk.Label(
                head, text="适用于 AESL0213N / AESL0213C 2.13 英寸墨水屏价签",
                foreground="#6b7280",
            ).pack(side="left", padx=(12, 0), pady=(4, 0))

            card1 = ttk.LabelFrame(root, text=" 1. 连接设备 ", padding=12)
            card1.pack(fill="x")
            r = ttk.Frame(card1, style="Card.TFrame")
            r.pack(fill="x")
            ttk.Label(r, text="串口", style="Card.TLabel").pack(side="left")
            self.cmb_port = ttk.Combobox(r, width=10, state="readonly")
            self.cmb_port.pack(side="left", padx=(6, 4))
            ttk.Button(r, text="刷新", command=self.refresh_ports).pack(side="left")
            ttk.Label(r, text="波特率", style="Card.TLabel").pack(side="left", padx=(18, 6))
            self.cmb_baud = ttk.Combobox(
                r, width=9, state="readonly", values=["460800", "921600", "230400"]
            )
            self.cmb_baud.set("460800")
            self.cmb_baud.pack(side="left")
            self.btn_connect = ttk.Button(
                r, text="连接 / 握手", style="Accent.TButton", command=self.on_connect
            )
            self.btn_connect.pack(side="left", padx=(18, 0))
            self.lbl_status = ttk.Label(r, text="● 未连接", style="Card.TLabel", foreground="#9ca3af")
            self.lbl_status.pack(side="left", padx=(14, 0))
            ttk.Label(
                card1,
                text="接线：USB-TTL TX —1kΩ— SWS，RX 与 SWS 并联，GND 共地；RTS 接 3V3 可自动控电（推荐 CH343 / CH340）",
                style="Hint.TLabel",
            ).pack(fill="x", pady=(8, 0))

            card2 = ttk.LabelFrame(root, text=" 2. 选择固件 ", padding=12)
            card2.pack(fill="x", pady=(12, 0))

            row2q = ttk.Frame(card2, style="Card.TFrame")
            row2q.pack(fill="x", pady=(0, 8))
            ttk.Label(row2q, text="款式", style="Card.TLabel").pack(side="left")
            self.cmb_style = ttk.Combobox(
                row2q, values=[s[0] for s in STYLES], state="readonly", width=46
            )
            self.cmb_style.pack(side="left", padx=(8, 0))
            self.cmb_style.bind("<<ComboboxSelected>>", self.on_pick_style)

            self.lbl_style_note = ttk.Label(card2, text="", style="Hint.TLabel")
            self.lbl_style_note.pack(fill="x", pady=(6, 0))

            row2 = ttk.Frame(card2, style="Card.TFrame")
            row2.pack(fill="x")
            self.var_file = tk.StringVar()
            ttk.Entry(row2, textvariable=self.var_file).pack(side="left", fill="x", expand=True)
            ttk.Button(row2, text="浏览…", command=self.pick_file).pack(side="left", padx=(8, 0))
            ttk.Button(row2, text="默认款式", command=self.use_builtin).pack(side="left", padx=(6, 0))
            self.btn_edit = ttk.Button(
                row2, text="内容编辑…", command=self.on_edit_content, state="disabled"
            )
            self.btn_edit.pack(side="left", padx=(6, 0))

            row2b = ttk.Frame(card2, style="Card.TFrame")
            row2b.pack(fill="x", pady=(8, 0))
            ttk.Label(row2b, text="写入地址 0x", style="Card.TLabel").pack(side="left")
            self.var_addr = tk.StringVar(value="0")
            ttk.Entry(row2b, textvariable=self.var_addr, width=8).pack(side="left", padx=(2, 16))
            self.var_verify = tk.BooleanVar(value=True)
            self.var_run = tk.BooleanVar(value=True)
            self.var_backup = tk.BooleanVar(value=False)
            ttk.Checkbutton(row2b, text="写入后校验", variable=self.var_verify).pack(side="left")
            ttk.Checkbutton(row2b, text="完成后重启", variable=self.var_run).pack(side="left", padx=(14, 0))
            ttk.Checkbutton(
                row2b, text="写入前自动备份整片", variable=self.var_backup
            ).pack(side="left", padx=(14, 0))
            self.lbl_fileinfo = ttk.Label(card2, text="", style="Hint.TLabel")
            self.lbl_fileinfo.pack(fill="x", pady=(8, 0))

            card3 = ttk.LabelFrame(root, text=" 3. 操作 ", padding=12)
            card3.pack(fill="x", pady=(12, 0))
            ops = ttk.Frame(card3, style="Card.TFrame")
            ops.pack(fill="x")
            self.btn_flash = ttk.Button(
                ops, text="写入所选款式", style="Accent.TButton", command=self.on_flash
            )
            self.btn_flash.pack(side="left")
            self.btn_backup = ttk.Button(ops, text="备份整片 512KB", command=self.on_backup)
            self.btn_backup.pack(side="left", padx=(8, 0))
            self.btn_restore = ttk.Button(ops, text="整片还原…", command=self.on_restore)
            self.btn_restore.pack(side="left", padx=(8, 0))
            self.btn_verify = ttk.Button(ops, text="校验固件", command=self.on_verify)
            self.btn_verify.pack(side="left", padx=(8, 0))
            self.btn_info = ttk.Button(ops, text="读取芯片信息", command=self.on_info)
            self.btn_info.pack(side="left", padx=(8, 0))
            self.btn_reset = ttk.Button(ops, text="复位运行", command=self.on_reset)
            self.btn_reset.pack(side="left", padx=(8, 0))
            self.btn_erase = ttk.Button(
                ops, text="整片擦除", style="Danger.TButton", command=self.on_erase
            )
            self.btn_erase.pack(side="right")

            card4 = ttk.LabelFrame(root, text=" 4. 进度与日志 ", padding=12)
            card4.pack(fill="both", expand=True, pady=(12, 0))
            self.pb = ttk.Progressbar(card4, style="green.Horizontal.TProgressbar", maximum=100)
            self.pb.pack(fill="x")
            self.lbl_prog = ttk.Label(card4, text="就绪", style="Card.TLabel")
            self.lbl_prog.pack(fill="x", pady=(4, 6))
            wrap = ttk.Frame(card4, style="Card.TFrame")
            wrap.pack(fill="both", expand=True)
            self.txt = tk.Text(
                wrap, height=12, bg="#0f172a", fg="#d1fae5", insertbackground="#ffffff",
                relief="flat", font=("Consolas", 9), wrap="word",
            )
            sb = ttk.Scrollbar(wrap, orient="vertical", command=self.txt.yview)
            self.txt.configure(yscrollcommand=sb.set)
            self.txt.pack(side="left", fill="both", expand=True)
            sb.pack(side="right", fill="y")
            self.txt.tag_configure("warn", foreground="#fbbf24")
            self.txt.tag_configure("err", foreground="#f87171")
            self.txt.tag_configure("ok", foreground="#34d399")

            self.log(f"{APP_NAME} v{APP_VER} 已启动")
            self.log("提示：先点「连接 / 握手」，确认握手成功后再写入。")

            missing = [fn for (_n, fn, _d) in STYLES if not os.path.exists(style_path(fn))]
            if missing:
                self.log("以下款式固件还没编译：" + "、".join(missing), "warn")
            self.log(f"款式库 {len(STYLES) - len(missing)}/{len(STYLES)} 个固件就绪（firmware\\ 目录）")

        # ---------- 基础动作 ----------
        def log(self, msg: str, tag: str = ""):
            ts = time.strftime("%H:%M:%S")
            self.txt.insert("end", f"[{ts}] {msg}\n", tag or ())
            self.txt.see("end")

        def refresh_ports(self):
            ports = list_ports()
            values = [p["port"] for p in ports]
            self.cmb_port["values"] = values
            if values and not self.cmb_port.get():
                self.cmb_port.set(values[0])
            self._port_desc = {p["port"]: p["desc"] for p in ports}
            if not values:
                self.log("未发现串口，请检查 USB-TTL 驱动（CH343 / CH340）。", "warn")

        def _auto_pick_default_style(self):
            """启动时默认选中 DEFAULT_FW，找不到就选第一款已存在的固件。"""
            order = [i for i, s in enumerate(STYLES) if s[1] == DEFAULT_FW]
            order += [i for i, _s in enumerate(STYLES) if i not in order]
            for i in order:
                path = style_path(STYLES[i][1])
                if os.path.exists(path):
                    self.cmb_style.current(i)
                    self.on_pick_style()
                    return

        def on_pick_style(self, _evt=None):
            idx = self.cmb_style.current()
            if idx < 0:
                return
            name, fname, note = STYLES[idx]
            path = style_path(fname)
            if not os.path.exists(path):
                messagebox.showwarning(
                    APP_NAME, f"未找到 firmware\\{fname}\n请先编译对应工程（.\\build.ps1 -Target ...）"
                )
                self.lbl_style_note.configure(
                    text=f"⚠ 缺少 firmware\\{fname}，请先编译", foreground="#dc2626"
                )
                return
            self.var_file.set(path)
            self.show_file_info(path)
            note_extra = "  ·  可点「内容编辑…」改文字" if fname in EDITABLE else ""
            self.lbl_style_note.configure(
                text=f"{note}  ·  写入 0x0 后复位运行{note_extra}", foreground="#6b7280"
            )
            self.btn_edit.configure(state="normal" if fname in EDITABLE else "disabled")
            self.log(f"已选择款式：{name} → firmware\\{fname}")

        def pick_file(self):
            init = os.path.join(ROOT, "firmware")
            path = filedialog.askopenfilename(
                title="选择固件 .bin",
                initialdir=init if os.path.isdir(init) else HERE,
                filetypes=[("固件", "*.bin"), ("所有文件", "*.*")],
            )
            if path:
                self.var_file.set(path)
                self.show_file_info(path)
                self._sync_edit_btn()

        def use_builtin(self):
            path = style_path(DEFAULT_FW)
            if os.path.exists(path):
                self.var_file.set(path)
                self.show_file_info(path)
                self._sync_edit_btn()
            else:
                messagebox.showwarning(APP_NAME, f"未找到 firmware\\{DEFAULT_FW}")

        def show_file_info(self, path):
            try:
                info = inspect_firmware(path)
            except Exception as exc:  # noqa: BLE001
                self.lbl_fileinfo.configure(text=f"读取失败：{exc}")
                return
            if info["crc_ok"] is True:
                crc = "通过"
            elif info["crc_ok"] is False:
                crc = "不通过"
            else:
                crc = "无（裸机小固件）"
            self.lbl_fileinfo.configure(
                text=(
                    f"{os.path.basename(path)} · {human_size(info['size'])} · "
                    f"Telink 头：{'是' if info['telink'] else '否'} · OTA CRC：{crc}"
                )
            )

        # ---------- 内容编辑（课程表 / 停车牌） ----------
        def on_edit_content(self):
            fname = os.path.basename(self.var_file.get().strip())
            if fname not in EDITABLE:
                messagebox.showinfo(
                    APP_NAME, "当前款式没有可编辑的文字。\n请选「⑧ 课程表」或「⑨ 停车牌」。"
                )
                return
            target, cn = EDITABLE[fname]
            try:
                cur = content_store.load()
            except Exception as exc:  # noqa: BLE001
                messagebox.showerror(APP_NAME, f"读取 content.h 失败：{exc}")
                return
            if target == "sched":
                self._dialog_sched(cur["sched"])
            else:
                self._dialog_park(cur["park"])

        def _dialog(self, title, w, h):
            dlg = tk.Toplevel(self)
            dlg.title(title)
            dlg.configure(bg="#f5f6f8")
            dlg.transient(self)
            dlg.resizable(False, False)
            dlg.geometry(f"{w}x{h}")
            head = ttk.Label(
                dlg, text="改完点「保存并编译」，工具会重写 content.h、调用 build.ps1 重编，"
                          "完成后自动选中新固件，再点「写入所选款式」即可。",
                style="Hint.TLabel", wraplength=w - 40, justify="left",
            )
            head.pack(fill="x", padx=16, pady=(12, 8))
            body = ttk.Frame(dlg, style="Card.TFrame")
            body.pack(fill="both", expand=True, padx=16)
            bottom = ttk.Frame(dlg, style="Card.TFrame")
            bottom.pack(fill="x", padx=16, pady=12)
            return dlg, body, bottom

        def _dialog_sched(self, rows):
            dlg, body, bottom = self._dialog("编辑课程表内容", 560, 400)
            wk = ["周一", "周二", "周三", "周四", "周五"]
            for c, name in enumerate(wk):
                ttk.Label(body, text=name, style="Card.TLabel").grid(
                    row=0, column=c + 1, padx=4, pady=(0, 6)
                )
            grid = []
            for r in range(content_store.SCHED_ROWS):
                ttk.Label(body, text=f"第{r + 1}节", style="Card.TLabel").grid(
                    row=r + 1, column=0, padx=(0, 6), pady=3, sticky="e"
                )
                line = []
                for c in range(content_store.SCHED_COLS):
                    v = tk.StringVar(value=rows[r][c] if r < len(rows) else "")
                    ttk.Entry(body, textvariable=v, width=8, justify="center").grid(
                        row=r + 1, column=c + 1, padx=4, pady=3
                    )
                    line.append(v)
                grid.append(line)
            ttk.Label(
                body, text="每格最多 3 个汉字；留空表示没课。",
                style="Hint.TLabel",
            ).grid(row=content_store.SCHED_ROWS + 1, column=0, columnspan=6, pady=(8, 0), sticky="w")

            def do_save():
                data = [[v.get().strip() for v in line] for line in grid]
                errs = content_store.validate(sched=data)
                if errs:
                    messagebox.showwarning(APP_NAME, "请先修正：\n\n" + "\n".join(errs[:8]), parent=dlg)
                    return
                try:
                    content_store.save(sched=data)
                except Exception as exc:  # noqa: BLE001
                    messagebox.showerror(APP_NAME, f"写入 content.h 失败：{exc}", parent=dlg)
                    return
                dlg.destroy()
                self.log("课程表内容已写入 content.h（并同步到各 face 工程）")
                self._rebuild("sched", "课程表")

            ttk.Button(bottom, text="取消", command=dlg.destroy).pack(side="right")
            ttk.Button(
                bottom, text="保存并编译", style="Accent.TButton", command=do_save
            ).pack(side="right", padx=(0, 8))
            dlg.grab_set()

        def _dialog_park(self, park):
            dlg, body, bottom = self._dialog("编辑停车牌内容", 520, 380)
            vars_ = {}
            for i, (key, label, maxlen) in enumerate(content_store.PARK_FIELDS):
                ttk.Label(body, text=label, style="Card.TLabel").grid(
                    row=i, column=0, padx=(0, 10), pady=5, sticky="e"
                )
                v = tk.StringVar(value=park.get(key, ""))
                ttk.Entry(body, textvariable=v, width=30).grid(
                    row=i, column=1, pady=5, sticky="w"
                )
                ttk.Label(body, text=f"≤{maxlen} 字", style="Hint.TLabel").grid(
                    row=i, column=2, padx=(8, 0), sticky="w"
                )
                vars_[key] = v
            ttk.Label(
                body, text="电话建议按「138 0000 0000」分段写，14px 字号一行放得下。",
                style="Hint.TLabel",
            ).grid(row=len(content_store.PARK_FIELDS), column=0, columnspan=3, pady=(10, 0), sticky="w")

            def do_save():
                data = {k: v.get().strip() for k, v in vars_.items()}
                errs = content_store.validate(park=data)
                if errs:
                    messagebox.showwarning(APP_NAME, "请先修正：\n\n" + "\n".join(errs[:8]), parent=dlg)
                    return
                try:
                    content_store.save(park=data)
                except Exception as exc:  # noqa: BLE001
                    messagebox.showerror(APP_NAME, f"写入 content.h 失败：{exc}", parent=dlg)
                    return
                dlg.destroy()
                self.log("停车牌内容已写入 content.h（并同步到各 face 工程）")
                self._rebuild("park", "停车牌")

            ttk.Button(bottom, text="取消", command=dlg.destroy).pack(side="right")
            ttk.Button(
                bottom, text="保存并编译", style="Accent.TButton", command=do_save
            ).pack(side="right", padx=(0, 8))
            dlg.grab_set()

        def _rebuild(self, target, cn):
            out_name = "face_sched.bin" if target == "sched" else "face_park.bin"

            def job():
                self.msgq.put(("log", f"开始重编{cn}固件：build.ps1 -Target {target}"))
                ps = os.path.join(ROOT, "build.ps1")
                r = subprocess.run(
                    ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", ps,
                     "-Target", target],
                    cwd=ROOT, capture_output=True, text=True,
                    encoding="utf-8", errors="replace",
                )
                lines = [l.rstrip() for l in (r.stdout or "").splitlines() if l.strip()]
                for l in lines[-3:]:
                    self.msgq.put(("log", "  " + l))
                if r.returncode != 0:
                    tail = (r.stderr or "").strip().splitlines()[-3:]
                    raise RuntimeError(
                        f"编译失败（退出码 {r.returncode}）" + ("：" + " / ".join(tail) if tail else "")
                    )
                path = style_path(out_name)
                if not os.path.exists(path):
                    raise RuntimeError(f"编译完成但没找到 firmware\\{out_name}")
                size = os.path.getsize(path)
                self.msgq.put(("log", f"{cn}固件已重编：{out_name} {human_size(size)}", "ok"))
                self.after(0, lambda: (self.var_file.set(path), self.show_file_info(path)))

            self._worker(job, f"重编{cn}")

        def _set_busy(self, busy: bool):
            self.busy = busy
            state = "disabled" if busy else "normal"
            for b in (
                self.btn_flash, self.btn_backup, self.btn_verify,
                self.btn_info, self.btn_reset, self.btn_erase, self.btn_connect,
            ):
                b.configure(state=state)
            self._sync_edit_btn(force_off=busy)

        def _sync_edit_btn(self, force_off=False):
            if force_off:
                self.btn_edit.configure(state="disabled")
                return
            fname = os.path.basename(self.var_file.get().strip())
            self.btn_edit.configure(state="normal" if fname in EDITABLE else "disabled")

        def _drain_queue(self):
            try:
                while True:
                    kind, *rest = self.msgq.get_nowait()
                    if kind == "log":
                        msg = rest[0]
                        tag = rest[1] if len(rest) > 1 else ""
                        self.log(msg, tag)
                    elif kind == "progress":
                        done, total, text = rest
                        pct = 0 if total == 0 else min(100, done * 100 / total)
                        self.pb["value"] = pct
                        self.lbl_prog.configure(text=f"{text}   {pct:5.1f}%")
                    elif kind == "status":
                        self.lbl_status.configure(text=rest[0], foreground=rest[1])
                    elif kind == "done":
                        ok, msg = rest[0], rest[1]
                        popup = rest[2] if len(rest) > 2 else False
                        self._set_busy(False)
                        self.pb["value"] = 100 if ok else 0
                        self.lbl_prog.configure(text=msg)
                        self.log(msg, "ok" if ok else "err")
                        if not ok:
                            messagebox.showerror(APP_NAME, msg)
                        elif popup:
                            messagebox.showinfo(APP_NAME, msg)
            except queue.Empty:
                pass
            self.after(100, self._drain_queue)

        def _worker(self, fn, title: str, done_popup=False):
            if self.busy:
                return
            # Tkinter 变量只能在主线程读，这里先取好，线程里只用普通值
            self._cur_port = self.cmb_port.get().strip()
            self._cur_baud = int(self.cmb_baud.get())
            self._set_busy(True)
            self.pb["value"] = 0
            self.cancel_flag.clear()

            def run():
                try:
                    fn()
                    self.msgq.put(("done", True, f"{title} 完成", done_popup))
                except SwsError as exc:
                    self.msgq.put(("done", False, str(exc)))
                except Exception as exc:  # noqa: BLE001
                    self.msgq.put(("done", False, f"{title} 失败：{exc}"))

            self.worker = threading.Thread(target=run, daemon=True)
            self.worker.start()

        # ---------- 连接 ----------
        def ensure_link(self):
            port = self._cur_port
            baud = self._cur_baud
            if not port:
                raise SwsError("请选择串口")
            if self.link and self.link.ser and self.link.ser.is_open:
                if self.link.port == port and self.link.baud == baud:
                    return self.link
                self.link.close()
            self.link = SwsLink(port, baud)
            self.link.open()
            self.link.connect(5000, lambda s: self.msgq.put(("log", s)))
            self.msgq.put(("status", f"● 已连接 {port}", "#16a34a"))
            return self.link

        def _progress_thread(self, done, total, text):
            self.msgq.put(("progress", done, total, text))

        def on_connect(self):
            def job():
                if self.link:
                    self.link.close()
                    self.link = None
                link = self.ensure_link()
                pc = link.read_pc()
                if pc is not None:
                    self.msgq.put(("log", f"CPU PC = 0x{pc:06X}（芯片已冻结，可烧录）", "ok"))
            self._worker(job, "连接")

        # ---------- 各项操作 ----------
        def on_backup(self):
            path = default_backup_name(ROOT)
            self.log(f"备份整片 512KB → {path}")

            def job():
                link = self.ensure_link()
                data = link.read_flash(0, DEFAULT_SIZE, self._progress_thread)
                with open(path, "wb") as f:
                    f.write(data)
                self.msgq.put(("log", f"备份完成：{path}（{human_size(len(data))}）", "ok"))
                mac = data[0x76000:0x76006]
                self.msgq.put(("log", "出厂 MAC（0x76000）：" + ":".join(f"{b:02X}" for b in mac)))
                self.msgq.put(("log", "请妥善保存该文件，它是恢复原厂固件的唯一依据。", "warn"))

            self._worker(job, "备份", True)

        def on_flash(self):
            path = self.var_file.get().strip()
            if not path or not os.path.exists(path):
                messagebox.showwarning(APP_NAME, "请先选择固件文件")
                return
            try:
                addr = int(self.var_addr.get().strip() or "0", 0)
            except ValueError:
                messagebox.showwarning(APP_NAME, "写入地址格式错误（例如 0 或 0x20000）")
                return
            with open(path, "rb") as f:
                data = f.read()
            info = inspect_firmware(path)
            if not info["telink"]:
                if not messagebox.askyesno(APP_NAME, "该文件没有 Telink (KNLT) 固件头，确定继续写入？"):
                    return
            if info["crc_ok"] is False:
                if not messagebox.askyesno(
                    APP_NAME,
                    "该固件 Telink OTA CRC 不通过，刷入后可能无法启动 / 无法 OTA。\n仍要继续吗？",
                ):
                    return
            backup_first = self.var_backup.get()
            do_verify = self.var_verify.get()
            do_run = self.var_run.get()
            fname = os.path.basename(path)
            style_name = next((n for (n, fn, _d) in STYLES if fn == fname), "")

            def job():
                link = self.ensure_link()
                if backup_first:
                    bpath = default_backup_name(ROOT)
                    self.msgq.put(("log", f"写入前备份 → {bpath}"))
                    old = link.read_flash(0, DEFAULT_SIZE, self._progress_thread)
                    with open(bpath, "wb") as f:
                        f.write(old)
                    self.msgq.put(("log", "备份完成", "ok"))
                self.msgq.put(
                    ("log", f"开始写入 {style_name + ' · ' if style_name else ''}{fname}，"
                            f"地址 0x{addr:06X}，大小 {human_size(len(data))}")
                )
                t0 = time.time()
                link.write_flash(addr, data, erase=True, progress=self._progress_thread)
                dt = time.time() - t0
                self.msgq.put(
                    ("log", f"写入完成，用时 {dt:.1f}s（{len(data)/1024/max(dt,0.01):.1f} KB/s）", "ok")
                )
                if do_verify:
                    self.msgq.put(("log", "回读校验中…"))
                    bad = link.verify_flash(addr, data, self._progress_thread)
                    if bad is not None:
                        raise SwsError(f"校验失败：0x{addr+bad:06X} 处不一致，请重刷")
                    self.msgq.put(("log", "校验通过，Flash 内容与固件一致。", "ok"))
                if do_run:
                    link.reset_cpu(True)
                    self.msgq.put(("log", "已复位 CPU，新固件开始运行。", "ok"))

            self._worker(job, "写入固件", True)

        def on_restore(self):
            init = os.path.join(ROOT, "backups")
            path = filedialog.askopenfilename(
                title="选择整片备份 .bin（512KB）",
                initialdir=init if os.path.isdir(init) else HERE,
                filetypes=[("整片备份", "*.bin"), ("所有文件", "*.*")],
            )
            if not path:
                return
            with open(path, "rb") as f:
                data = f.read()
            if len(data) != DEFAULT_SIZE:
                if not messagebox.askyesno(
                    APP_NAME,
                    f"该文件 {len(data)} 字节，不是整片 512KB。\n"
                    "若是分段/不完整的备份，写入后设备可能无法启动。仍要继续？",
                ):
                    return
            if not messagebox.askyesno(
                APP_NAME,
                f"将把 {os.path.basename(path)} 的 {human_size(len(data))} 从地址 0 整片写回，"
                "覆盖固件、MAC 与配置区。\n\n确认继续？",
                icon="warning",
            ):
                return

            def job():
                link = self.ensure_link()
                self.msgq.put(("log", f"整片还原 {os.path.basename(path)} …", "warn"))
                t0 = time.time()
                link.write_flash(0, data, erase=True, progress=self._progress_thread)
                self.msgq.put(("log", f"写入完成，用时 {time.time()-t0:.1f}s", "ok"))
                bad = None
                for a, n in ((0, 0x100), (0x76000, 0x20)):
                    if link.read_flash(a, n) != data[a : a + n]:
                        bad = a
                        break
                if bad is not None:
                    raise SwsError(f"抽查校验失败：0x{bad:06X}")
                self.msgq.put(("log", "抽查校验通过（固件头 / MAC 区）。", "ok"))
                link.reset_cpu(True)
                self.msgq.put(("log", "已复位，设备开始运行。", "ok"))

            self._worker(job, "整片还原", True)

        def on_verify(self):
            path = self.var_file.get().strip()
            if not path or not os.path.exists(path):
                messagebox.showwarning(APP_NAME, "请先选择固件文件")
                return
            addr = int(self.var_addr.get().strip() or "0", 0)
            with open(path, "rb") as f:
                data = f.read()

            def job():
                link = self.ensure_link()
                bad = link.verify_flash(addr, data, self._progress_thread)
                if bad is None:
                    self.msgq.put(("log", "校验通过，芯片内数据与文件完全一致。", "ok"))
                else:
                    raise SwsError(f"校验失败：0x{addr+bad:06X} 处不一致")

            self._worker(job, "校验", True)

        def on_info(self):
            def job():
                link = self.ensure_link()
                pc = link.read_pc()
                mac = link.read_mac()
                self.msgq.put(("log", f"CPU PC = 0x{pc:06X}" if pc is not None else "读取 PC 失败"))
                self.msgq.put(("log", f"Flash 0x76000 MAC = {mac or '读取失败'}"))
                v = link.rd(0x00B2)
                if v:
                    self.msgq.put(("log", f"SWS 分频寄存器 0x00B2 = {v[0]}"))

            self._worker(job, "读取信息")

        def on_reset(self):
            def job():
                link = self.ensure_link()
                link.reset_cpu(True)
                self.msgq.put(("log", "已发送复位，芯片脱机运行。", "ok"))

            self._worker(job, "复位")

        def on_erase(self):
            if not messagebox.askyesno(
                APP_NAME,
                "整片擦除会清空 512KB Flash，包括出厂 MAC（0x76000）与校准数据。\n"
                "擦除后必须刷入完整固件，否则设备无法启动。\n\n确定继续？",
                icon="warning",
            ):
                return

            def job():
                link = self.ensure_link()
                self.msgq.put(("log", "整片擦除中，请勿断电…", "warn"))
                link.erase_all()
                self.msgq.put(("log", "整片擦除完成。", "ok"))

            self._worker(job, "整片擦除", True)

        def on_close(self):
            if self.busy:
                if not messagebox.askyesno(APP_NAME, "任务进行中，确定退出？"):
                    return
                self.cancel_flag.set()
            if self.link:
                self.link.close()
            self.destroy()

    App().mainloop()


# ==========================================================================
# 命令行
# ==========================================================================
def _log(s: str):
    print(s, flush=True)


def _ask_port(args) -> str:
    if args.port:
        return args.port
    ports = list_ports()
    if len(ports) == 1:
        return ports[0]["port"]
    raise SystemExit("请用 -p 指定串口，可用： " + ", ".join(p["port"] for p in ports))


def _connect(args) -> SwsLink:
    link = SwsLink(_ask_port(args), args.baud)
    link.open()
    link.connect(args.tact, _log)
    return link


def main(argv=None):
    p = argparse.ArgumentParser(description=f"{APP_NAME} v{APP_VER}")
    p.add_argument("--version", action="version", version=APP_VER)
    sub = p.add_subparsers(dest="cmd")

    sub.add_parser("gui", help="打开图形界面")
    sub.add_parser("list", help="列出串口")
    sub.add_parser("serve", help="本地起 HTTP 服务，打开网页版烧录器")

    def add_common(sp):
        sp.add_argument("-p", "--port", help="串口，例如 COM4")
        sp.add_argument("-b", "--baud", type=int, default=BAUD_DEFAULT)
        sp.add_argument("-t", "--tact", type=int, default=5000, help="激活时间 ms，默认 5000")

    sp = sub.add_parser("info", help="读取芯片信息")
    add_common(sp)
    sp = sub.add_parser("backup", help="备份整片 512KB")
    add_common(sp)
    sp.add_argument("-o", "--output", help="输出文件")
    sp.add_argument("-s", "--segment", default="0x10000", help="分段大小，默认 64KB，失败自动重连续读")
    sp.add_argument("--resume", action="store_true", help="从输出文件已有内容之后继续读")
    sp = sub.add_parser("flash", help="写入固件")
    add_common(sp)
    sp.add_argument("-f", "--file", required=True)
    sp.add_argument("-a", "--addr", default="0")
    sp.add_argument("--no-erase", action="store_true")
    sp.add_argument("--verify", action="store_true")
    sp.add_argument("--run", action="store_true")
    sp = sub.add_parser("restore", help="整片还原备份（救砖，默认出厂备份）")
    add_common(sp)
    sp.set_defaults(baud=460800)
    sp.add_argument("-f", "--file", default=os.path.join(ROOT, "backups", "AESL0213N_factory_full.bin"))
    sp.add_argument("--no-run", action="store_true")
    sp = sub.add_parser("verify", help="回读校验")
    add_common(sp)
    sp.add_argument("-f", "--file", required=True)
    sp.add_argument("-a", "--addr", default="0")
    sp = sub.add_parser("erase", help="擦除区域（默认整片）")
    add_common(sp)
    sp.add_argument("-a", "--addr", default="0")
    sp.add_argument("-s", "--size", default="0x80000")
    sp = sub.add_parser("reset", help="复位芯片运行")
    add_common(sp)
    sp = sub.add_parser("inspect", help="离线检查固件文件（不需要串口）")
    sp.add_argument("file", help="固件路径，例如 firmware\\ble_epd.bin")

    args = p.parse_args(argv)
    cmd = args.cmd or "gui"

    if cmd == "gui":
        run_gui()
        return 0
    if cmd == "list":
        ports = list_ports()
        if not ports:
            print("未发现串口")
        for it in ports:
            print(f"{it['port']}\t{it['desc']}\t{it['hwid']}")
        return 0
    if cmd == "inspect":
        info = inspect_firmware(args.file)
        print(f"文件        : {args.file}")
        print(f"大小        : {info['size']} 字节")
        print(f"magic       : {info['magic'] or '(文件过短)'}")
        print(f"KNLT 固件头 : {'是' if info['telink'] else '否'}")
        print(f"声明长度    : {info['declared_size']}")
        if info["crc"] is not None:
            print(f"CRC32       : 0x{info['crc']:08X}")
            if info["crc_ok"] is None:
                print("CRC 校验    : 跳过（<8KB 的裸机固件）")
            else:
                print(f"CRC 校验    : {'通过' if info['crc_ok'] else '不通过'}")
        else:
            print("CRC32       : 无（长度不满足 %16==4，裸机固件属正常）")
        return 0
    if cmd == "serve":
        import functools
        import http.server
        import socketserver

        os.chdir(os.path.join(HERE, "web"))
        port = 8000
        handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=os.getcwd())
        with socketserver.TCPServer(("127.0.0.1", port), handler) as httpd:
            url = f"http://127.0.0.1:{port}/tlsr8250-sws-flasher.html"
            print(f"网页烧录器：{url}  （Ctrl+C 结束）")
            try:
                webbrowser.open(url)
            except Exception:
                pass
            httpd.serve_forever()
        return 0

    def prog(done, total, text):
        print(f"\r{text}  {done*100/max(total,1):5.1f}%", end="", flush=True)

    if cmd == "info":
        with _connect(args) as link:
            pc = link.read_pc()
            print(f"\nCPU PC      : 0x{pc:06X}" if pc is not None else "\nCPU PC      : 读取失败")
            print(f"Flash MAC   : {link.read_mac()}")
        return 0

    if cmd == "backup":
        out = args.output or default_backup_name(ROOT)
        total = DEFAULT_SIZE
        seg = int(str(args.segment), 0)
        buf = bytearray(b"\xff" * total)
        pos = 0
        if args.resume and os.path.exists(out):
            old = open(out, "rb").read()
            pos = min(len(old), total) & ~0xFFF
            buf[:pos] = old[:pos]
            print(f"续读：{out} 已有 {len(old)} 字节，从 0x{pos:06X} 继续")
        t_start = time.time()
        while pos < total:
            n = min(seg, total - pos)
            for attempt in range(1, 5):
                try:
                    print(f"\n[0x{pos:06X}] 读取 {n} 字节（第 {attempt} 次，已用 {time.time()-t_start:.0f}s）")
                    with _connect(args) as link:
                        part = link.read_flash(
                            pos, n, lambda done, _total, txt: prog(pos + done, total, txt)
                        )
                    buf[pos : pos + len(part)] = part
                    pos += len(part)
                    break
                except Exception as exc:
                    print(f"\n  段 0x{pos:06X} 失败：{exc}")
                    time.sleep(1.5)
            else:
                with open(out, "wb") as f:
                    f.write(buf[:pos])
                print(f"\n连续失败，已保存前 {pos} 字节到 {out}，可重新运行续读")
                return 2
        print()
        with open(out, "wb") as f:
            f.write(buf)
        print(f"已保存 {out}（{len(buf)} 字节，用时 {time.time()-t_start:.0f}s）")
        print("MAC 0x76000 (raw):", ":".join(f"{b:02X}" for b in buf[0x76000:0x76006]))
        print("MAC 显示顺序     :", ":".join(f"{b:02X}" for b in reversed(buf[0x76000:0x76006])))
        return 0

    if cmd == "flash":
        addr = int(str(args.addr), 0)
        with open(args.file, "rb") as f:
            data = f.read()
        info = inspect_firmware(args.file)
        print(
            f"固件 {os.path.basename(args.file)}  {len(data)} 字节  "
            f"KNLT={info['telink']}  CRC={info['crc_ok']}"
        )
        with _connect(args) as link:
            t0 = time.time()
            link.write_flash(addr, data, erase=not args.no_erase, progress=prog)
            print(f"\n写入完成 {time.time()-t0:.1f}s")
            if args.verify:
                print("校验中…")
                bad = link.verify_flash(addr, data, prog)
                print()
                if bad is not None:
                    raise SystemExit(f"校验失败：0x{addr+bad:06X}")
                print("校验通过")
            if args.run:
                link.reset_cpu(True)
                print("已复位运行")
        return 0

    if cmd == "restore":
        path = args.file
        if not os.path.exists(path):
            raise SystemExit(f"备份文件不存在：{path}")
        with open(path, "rb") as f:
            data = f.read()
        if len(data) != DEFAULT_SIZE:
            print(f"警告：{path} 为 {len(data)} 字节，不是整片 512KB；仅写入该长度。")
        print(f"还原 {os.path.basename(path)}  {len(data)} 字节 → 地址 0x000000（{args.baud} baud）")
        with _connect(args) as link:
            t0 = time.time()
            link.write_flash(0, data, erase=True, progress=prog)
            print(f"\n写入完成 {time.time()-t0:.1f}s")
            print("抽查校验：0x000000 前 256B / 0x76000 配置区 …")
            bad = None
            for a, n in ((0, 0x100), (0x76000, 0x20)):
                got = link.read_flash(a, n)
                if got != data[a : a + n]:
                    bad = a
                    break
            if bad is not None:
                raise SystemExit(f"抽查失败：0x{bad:06X}")
            print("抽查通过")
            if not args.no_run:
                link.reset_cpu(True)
                print("已复位运行")
        return 0

    if cmd == "verify":
        addr = int(str(args.addr), 0)
        with open(args.file, "rb") as f:
            data = f.read()
        with _connect(args) as link:
            bad = link.verify_flash(addr, data, prog)
        print()
        if bad is not None:
            raise SystemExit(f"校验失败：0x{addr+bad:06X}")
        print("校验通过")
        return 0

    if cmd == "erase":
        addr = int(str(args.addr), 0)
        size = int(str(args.size), 0)
        with _connect(args) as link:
            if addr == 0 and size >= DEFAULT_SIZE:
                link.erase_all()
            else:
                link.erase_range(addr, size, prog)
        print("\n擦除完成")
        return 0

    if cmd == "reset":
        with _connect(args) as link:
            link.reset_cpu(True)
        print("已复位")
        return 0

    p.print_help()
    return 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\n已中断")
        sys.exit(130)
    except SwsError as exc:
        print(f"错误：{exc}", file=sys.stderr)
        sys.exit(1)
