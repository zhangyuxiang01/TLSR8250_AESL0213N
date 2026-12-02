# -*- coding: utf-8 -*-
"""第二步抢救：只擦不写。

擦除成功后坏固件就没了，芯片上电会落到空 Flash 里（不跑那段切时钟的代码），
之后就能用正常工具刷固件。

用法：python -B tools/rescue_erase.py -p COM11 --seconds 600
"""
from __future__ import annotations

import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from sws_core import SwsLink, encode_word  # noqa: E402

STOP = encode_word(0x0602, b"\x05")


def log(s):
    print(f"[{time.strftime('%H:%M:%S')}] {s}", flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", default="COM11")
    ap.add_argument("-b", "--baud", type=int, default=460800)
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--sectors", type=int, default=2, help="只擦前 N 个 4KB 扇区")
    args = ap.parse_args(argv)

    log(f"目标：擦除前 {args.sectors} 个扇区（{args.sectors*4096} 字节）")
    log("狂灌 CPU-Stop，请断电再上电…")

    deadline = time.time() + args.seconds
    link = None
    burst = 0
    while time.time() < deadline:
        if link is None:
            link = SwsLink(args.port, args.baud)
            try:
                link.open()
            except Exception:
                link = None
                time.sleep(0.4)
                continue
        try:
            for _ in range(40):
                link._write(STOP)
            burst += 1
            if burst % 8 == 0:
                ok = False
                try:
                    ok = link.auto_speed(lambda s: log("  " + s))
                except Exception:
                    ok = False
                if ok:
                    log("★ 停住 CPU")
                    log("flash wake…")
                    link.flash_wake()
                    log("unlock…")
                    if not link.unlock():
                        log("unlock 失败，重来")
                        link = None
                        continue
                    for i in range(args.sectors):
                        log(f"擦除扇区 0x{i*4096:05X}…")
                        link.erase_sector(i * 0x1000)
                        log("  ok")
                    log("擦除完成，复位运行")
                    link.reset_cpu(True)
                    log("ERASE OK")
                    return 0
            time.sleep(0.008)
        except Exception as exc:
            log(f"异常 {type(exc).__name__}: {exc}")
            try:
                link.close()
            except Exception:
                pass
            link = None
            time.sleep(0.4)
    log("TIMEOUT")
    return 1


if __name__ == "__main__":
    sys.exit(main())
