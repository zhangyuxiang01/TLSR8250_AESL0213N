# -*- coding: utf-8 -*-
"""抢救脚本：芯片被刷坏、SWS 握不上手时用。

原理：坏固件在 main() 开头就把系统时钟切死，芯片一上电几百微秒内就失去 SWS 响应。
所以这里持续狂灌 CPU-Stop，你一给板子上电，只要有一条落在那段窗口里，CPU 就被停住、
SWS 就能握手，脚本立刻把好固件写回去。

特性：串口被拔插掉线会自动重开，所以可以一边跑一边反复拔插板子。

用法：
  python -B tools/rescue.py -p COM6 -f firmware\\face_bigtime.bin --seconds 600
"""
from __future__ import annotations

import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from sws_core import SwsLink, encode_word  # noqa: E402

STOP = encode_word(0x0602, b"\x05")


def log(s: str):
    print(s, flush=True)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", default="COM6")
    ap.add_argument("-b", "--baud", type=int, default=921600)
    ap.add_argument("-f", "--file", default=os.path.join(ROOT, "firmware", "face_bigtime.bin"))
    ap.add_argument("--seconds", type=int, default=600)
    args = ap.parse_args(argv)

    data = open(args.file, "rb").read()
    log(f"待写入：{os.path.basename(args.file)}  {len(data)} 字节")
    log("开始狂灌 CPU-Stop；现在请给板子断电再上电（可反复拔插，脚本会自动重连）…")

    deadline = time.time() + args.seconds
    link = None
    burst = 0
    reopens = 0

    while time.time() < deadline:
        if link is None:
            link = SwsLink(args.port, args.baud)
            try:
                link.open()
                if reopens:
                    log(f"串口重新打开（第 {reopens} 次）")
            except Exception as exc:  # noqa: BLE001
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
                except Exception:  # noqa: BLE001
                    ok = False
                if ok:
                    log("★ 抓住启动窗口，CPU 已停住")
                    link.flash_wake()
                    log("擦写中…")
                    link.write_flash(0, data, erase=True)
                    bad = link.verify_flash(0, data)
                    if bad is not None:
                        log(f"校验失败 @0x{bad:06X}，继续抓窗口")
                        continue
                    log("校验通过，复位运行")
                    link.reset_cpu(True)
                    log("RESCUE OK")
                    return 0
            time.sleep(0.008)
        except Exception as exc:  # noqa: BLE001
            log(f"串口掉线（{type(exc).__name__}），等待重新枚举…")
            try:
                link.close()
            except Exception:  # noqa: BLE001
                pass
            link = None
            reopens += 1
            time.sleep(0.4)

    log("RESCUE TIMEOUT：没抓到窗口，再跑一次并重新拔插板子")
    return 1


if __name__ == "__main__":
    sys.exit(main())
