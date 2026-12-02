# -*- coding: utf-8 -*-
"""
TLSR8250 墨水屏价签刷机工具 · 启动入口
---------------------------------------
    python tlsr8250_tool.py            # 打开图形界面
    python tlsr8250_tool.py list       # 列出串口
    python tlsr8250_tool.py info -p COM6
    python tlsr8250_tool.py backup -p COM6
    python tlsr8250_tool.py flash -p COM6 -f firmware\\ble_epd.bin --verify --run

协议核心：sws_core.py    界面/命令行：flasher_app.py
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

try:
    import flasher_app
except ImportError as exc:  # pragma: no cover
    print("缺少依赖：", exc)
    print("请先安装： pip install pyserial")
    sys.exit(1)

if __name__ == "__main__":
    try:
        sys.exit(flasher_app.main())
    except KeyboardInterrupt:
        print("\n已中断")
        sys.exit(130)
