# 刷写固件 · SWS 单线烧录工具

![python](https://img.shields.io/badge/Python-3.9%2B-3776ab)
![deps](https://img.shields.io/badge/Deps-pyserial%20%7C%20tkinter-lightgrey)
![interface](https://img.shields.io/badge/Interface-GUI%20%7C%20CLI%20%7C%20Web-1a73e8)
![license](https://img.shields.io/badge/License-GPL--3.0-blue)

面向 **Telink TLSR8250**（`AESL0213N-8250-V1.1` 价签）的单线 **SWS** 烧录器。协议层独立重写，不依赖 Telink 官方下载器；既然芯片只要一根 `SWS` 线就能进调试口，那么一根 USB-TTL 加一颗 1 kΩ 电阻就够刷机了。

支持备份 / 写入 / 校验 / 擦除 / 复位 / 离线检查固件，写入过程带自愈重连。

---

## 目录

- [接线](#接线)
- [三种用法](#三种用法)
- [命令行速查](#命令行速查)
- [图形界面](#图形界面)
- [网页版](#网页版)
- [实现要点](#实现要点)
- [常见故障](#常见故障)
- [已知限制](#已知限制)
- [安全须知](#安全须知)

## 接线

| USB-TTL | 板上 | 说明 |
|---|---|---|
| `TX` | `SWS`（PA7） | **必须串 1 kΩ**，直连会顶死调试口 |
| `RX` | `SWS`（PA7） | 直接并上，读取回波 |
| `GND` | `GND` | 共地 |
| `RTS` | `3V3`（可选） | 仅用于自动断电复位，本板实测常无效 |

> 只烧录可以不接电池；如果电池在位，工具会通过 `RTS` 尝试复位（部分 CH341 转接板 RTS 既不控电也不控复位，属正常）。

## 三种用法

| 方式 | 入口 | 适合 |
|---|---|---|
| 图形界面 | 双击 `启动刷机工具.bat` | 日常刷机，看得见进度与日志 |
| 命令行 | `python tlsr8250_tool.py <子命令>` | 批量、脚本、CI |
| 网页版 | 浏览器打开 `web/tlsr8250-sws-flasher.html` | 不想装 Python 的电脑（Web Serial） |

## 命令行速查

```powershell
python tlsr8250_tool.py                                   # 无参数 = 打开 GUI
python tlsr8250_tool.py list                              # 列出串口
python tlsr8250_tool.py info      -p COM6                 # 握手 + 读 PC/MAC
python tlsr8250_tool.py inspect   firmware\ble_epd.bin    # 离线检查固件（不需要串口）
python tlsr8250_tool.py backup    -p COM6 -o backups\full.bin [--segment 0x10000] [--resume]
python tlsr8250_tool.py flash     -p COM6 -b 460800 -f firmware\ble_epd.bin --verify --run
python tlsr8250_tool.py verify    -p COM6 -f firmware\ble_epd.bin
python tlsr8250_tool.py restore   -p COM6 [-f backups\AESL0213N_factory_full.bin]
python tlsr8250_tool.py erase     -p COM6 [-a 0 -s 0x80000]
python tlsr8250_tool.py reset     -p COM6
python tlsr8250_tool.py serve                             # 起 127.0.0.1:8000 打开网页版
```

通用参数：`-p/--port` 串口，`-b/--baud` 波特率（默认 921600），`-t/--tact` 激活窗口（默认 5000 ms）。

实战建议：

- **写固件用 460800**，比 921600 稳（本板实测 921600 偶发短写重试）。
- **`backup` 加 `--segment 0x10000`**：512 KB 分 8 段，每段重新握手，中途掉线用 `--resume` 续读。
- **`flash` 必带 `--verify`**，回读逐字节比对，第一条不一致会报出地址。

## 图形界面

`启动刷机工具.bat`（优先 `py -3`）打开，功能：

- 串口下拉自动刷新，一键握手，显示 `SW-CLK`、PC、MAC
- 「款式」下拉直接选固件：大字时间 / 课程表 / 停车牌 / 月历 / BLE 主力
- 写入前可勾选**自动备份整片**；写入后可勾选**自动校验 / 自动重启**
- 用「内容编辑…」在 GUI 里改课程表 6×5 格和停车牌 7 个字段 → 回写 `content.h` → 自动补字模 → 自动重编 → 直接刷入（限裸机版面固件）
- 进度条 + 彩色日志，失败自动重连重试

> GUI 自检：设环境变量 `FLASHER_SMOKE=1` 后运行，会依次打开两款编辑窗口再退出，输出 `SMOKE OK`。

## 网页版

`web/tlsr8250-sws-flasher.html` 单文件，Chrome / Edge 直接开（Web Serial）。适合「客户现场只有一台干净电脑」的场景。

```powershell
python tlsr8250_tool.py serve      # 或任意静态服务器
```

> 首次实机刷写建议用桌面版；网页版备份 512 KB 会比桌面版更慢。

**BLE 传图网页**在另一个目录：[`../webtool/`](../webtool/README.md)（Web Bluetooth，不是 Web Serial，两者别混）。

## 实现要点

单线 SWS 用 UART 模拟：

- 1 个 SWS 位 = 10 个 UART 字节：首字节 `0x80` 起始，之后 `0x80`=1、`0xFE`=0，末字节 `0xFE` 收尾。
- 命令帧：`[0x5A, A23..A0, 0x00] + data + [0xFF]`；读帧以 `0x80` 结尾，回读同长度数据。
- Flash 经 SPI 寄存器间接访问：`0x00B3` FIFO、`0x0D` CS、`0x0C` 数据。
- Flash 命令：写使能 `0x06`、读 `0x03`、读状态 `0x05`、页写 `0x02`、扇区擦 `0x20`、整片擦 `0x60`、唤醒 `0xAB`。
- CPU 冻结 `0x0602 ← 0x05`，复位 `0x006F ← 0x22`。

编码函数已与上游 `TLSR825xComFlasher.py` 做 200 组随机用例逐字节比对；Telink CRC32 与 `tl_firmware_tools.py` 一致。

代码结构：

```
tools/
├─ tlsr8250_tool.py     入口：子命令解析
├─ flasher_app.py       GUI（tkinter）+ CLI 实现
├─ sws_core.py          SWS 协议核心（编码 / 握手 / Flash 操作）
├─ content_store.py     读写 content.h（课程表、停车牌）
├─ gen_cjk_font.py      14×14 汉字点阵生成（SimSun 14px，阈值 70）
├─ rescue.py            救砖：抢灌 CPU-Stop + 写入（带重连）
├─ rescue_erase.py      救砖：只擦前 N 个扇区
├─ preview/             版面离线预览（C 版 + Python 版）
├─ buildenv/python3     编译用 python3 shim（不是刷机依赖）
└─ web/                 网页版烧录器（Web Serial）
```

## 常见故障

| 现象 | 原因 / 处理 |
|---|---|
| `SWS 无应答` | 检查 `TX` 是否串了 1 kΩ；换 `-b 460800`；换 USB 口后串口号会变，先 `list` |
| 写到一半 `Write timeout` / `拒绝访问` | USB 掉枚举（线材/供电），换短线下插口后重试，工具会从当前扇区续写 |
| `打开串口失败：拒绝访问` | 另一个 python 进程还占着串口，先结束残留进程再试 |
| 刷完不启动 | 确认写入地址 `0x0`、固件带 `KNLT` 头；`inspect` 看 CRC |
| 完全握不上手 | 走 [docs/05_排错与救砖.md](../docs/05_排错与救砖.md)，必要时飞线 RESET 后用 `rescue.py` |

## 已知限制

- **读 Flash 慢**：芯片逐字节握手，不能批量读。512 KB 约 30–40 分钟；写 45 KB 只要 10 秒左右。
- **Windows 高波特率短写**：pyserial 在 921600 下可能只写一部分，工具已按实际字节数续写。
- **一个串口一次只能跑一个任务**，多板并行请开多进程并指定不同 `-p`。
- 网页版未在本板做过完整实机验证，作备用入口。

## 安全须知

- 写入前确认地址为 `0x0`；写错地址会导致不启动（可重新刷回）。
- **整片擦除会清掉 MAC 与校准**，先 `backup`。
- 工具不会改写 `0x76000`，只在备份时读取。

## 许可

协议思路参考 [pvvx/TlsrComSwireWriter](https://github.com/pvvx/TlsrComSwireWriter)，本目录为独立实现，GPL-3.0。
