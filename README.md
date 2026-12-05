# AESL0213N 电子价签 · TLSR8250 三色墨水屏

![chip](https://img.shields.io/badge/MCU-Telink%20TLSR8250F512-1a73e8)
![panel](https://img.shields.io/badge/Panel-2.13%22%20SSD1680%20BWR-ba1c1c)
![toolchain](https://img.shields.io/badge/Toolchain-tc32%20GCC%204.5.1-555)
![platform](https://img.shields.io/badge/Host-Windows%20%7C%20pwsh%207-0078d4)
![license](https://img.shields.io/badge/License-GPL--3.0-blue)

面向丝印 **`AESL0213N-8250-V1.1`**（PCB `ZK_TESR21S_V2.1`）的固件与工具集：主控 Telink **TLSR8250F512**，2.13 英寸 **128×250 黑白红三色** 墨水屏（SSD1680 类）。

在开源项目 [hungtcs/aesl0213c-tlsr8250](https://github.com/hungtcs/aesl0213c-tlsr8250) 的基础上，重写了单线 SWS 烧录工具链、补齐 Windows 编译环境，并新增了 BLE 传图 / 对时 / 多版面切换、可在线编辑的文字版面、以及一整套离线版面预览。

---

## 亮点

- **一条 SWS 线搞定烧录**：`tools/tlsr8250_tool.py`，GUI + CLI + 网页三种入口，支持备份 / 写入 / 校验 / 擦除 / 复位，写入自愈（按 4 KB 扇区记账，断线自动重握手续写）。
- **BLE 传图 + 对时**：自定义 GATT（服务 `0xFE01` / 特征 `0xFE02`），8000 B 双平面位图分包写入，CRC32 校验；对时后自动走时，断电重启从 Flash 恢复。
- **四款横屏版面，可在网页上切换**：大字时间、月历、课程表、停车牌，切换与文字内容都存 Flash，不用重刷固件。
- **文字在线编辑**：课程表 6×5 格、停车牌 7 个字段，Web Bluetooth 直发设备；缺字会回传缺字数提示。
- **离线版面预览**：`tools/preview/` 下把 C 里的版面参数用 Python 复刻渲染成三色 PNG，改版面前先在 PC 上看效果。
- **救砖工具**：`tools/rescue.py` / `rescue_erase.py`，停电复位瞬间抢灌 CPU-Stop 的兜底脚本。

## 硬件速查

| 项 | 值 |
|---|---|
| 主控 | TLSR8250F512（内嵌 512 KB Flash、64 KB SRAM，BLE 5.0） |
| 屏幕 | 2.13″ 三色墨水屏，128×250，可见 122 列，单平面 4000 B（16 B/行） |
| 供电 | CR2450 纽扣电池（3 V），低电阈值 2550 mV |
| 烧录 | SWS 单线（PA7），USB-TTL 串 1 kΩ |

引脚：

| 功能 | 引脚 | 功能 | 引脚 |
|---|---|---|---|
| EPD_PWR | PB1 | EPD_CS | PD2 |
| EPD_DC | PD3 | EPD_RST | PA1 |
| EPD_CLK | PD7 | EPD_MOSI | PB7 |
| EPD_BUSY | PA0（高=忙） | SWS | PA7 |
| LED 红 | PB4 | LED 绿 | PB5（低亮） |

## 目录结构

```
.
├── firmware/          # 现成固件（.bin）+ 清单与校验
├── src/examples/      # 各固件工程（05_ble_epd 为主力）
│   ├── 05_ble_epd/    # BLE 传图 + 对时 + 四款版面
│   ├── 09_face_big/   # 裸机版大字时间（共用版面源码）
│   ├── 12_face_sched/ # 课程表
│   ├── 13_face_park/  # 停车牌
│   ├── 14_cal_v/      # 月历
│   └── ble_sdk/       # Telink B85m SDK
├── tools/             # 烧录工具、字模生成、内容编辑、救砖、预览
├── webtool/           # Web Bluetooth 网页：桌面版 index.html + 手机版 mobile.html
├── docs/              # 硬件、环境、编译、刷机、排错、二次开发
├── backups/           # 出厂整片备份（含 MAC，勿公开）
└── build.ps1          # 一键编译
```

## 快速开始

**1. 接线**

USB-TTL 的 `TX` 串一颗 **1 kΩ** 电阻接板上 `SWS`；`RX` 直接并到 `SWS`；`GND` 共地。只烧录不必接电池。

**2. 备份（第一次务必做）**

```powershell
python tools\tlsr8250_tool.py backup -p COM6 -o backups\AESL0213N_factory_full.bin --segment 0x10000
```

**3. 刷写**

```powershell
python tools\tlsr8250_tool.py flash -p COM6 -b 460800 -f firmware\ble_epd.bin --verify --run
```

**4. 验机**

拔掉 SWS 线、装电池，绿灯闪 2 下；蓝牙里出现 `InkCard_XXXX`，浏览器打开 `webtool/index.html` 传图或对时。

刷机细节、波特率、常见报错见 [docs/04_刷机步骤.md](docs/04_刷机步骤.md)，工具用法见 [tools/README.md](tools/README.md)。

## 固件清单

写入地址均为 `0x0`。完整清单与 MD5 见 [firmware/README.md](firmware/README.md)。

| 文件 | 大小 | 用途 |
|---|---|---|
| `ble_epd.bin` | 57572 B | **主力**：BLE 传图 + 对时 + 大字时间/月历/课程表/停车牌 |
| `face_bigtime.bin` | 20400 B | 裸机大字时间横屏 |
| `face_sched.bin` | 17124 B | 裸机课程表横屏 |
| `face_park.bin` | 12548 B | 裸机停车牌横屏 |
| `cal_v.bin` | 20172 B | 裸机月历横屏 |
| `epd_bars.bin` | 1540 B | 点屏自检（三色横条） |
| `uart_echo.bin` | 1976 B | 串口回显自检 |

## BLE 协议

服务 `0xFE01`，特征 `0xFE02`（READ / WRITE / WRITE_NO_RSP / NOTIFY）。分包 `CHUNK = 160 B`，`offset = seq × 160`。

| 命令 | 上行 | 下行 | 说明 |
|---|---|---|---|
| `0x01` START | `mode(0=raw,1=RLE)`, `len u16`, `crc32 u32` | `0x81` status/chunk/vbat/low | 开始传图，raw 必须 8000 B |
| `0x02` DATA | `seq u16`, `≤160 B` | `0x82` status/seq | 分包数据 |
| `0x03` COMMIT | — | `0x83` status | 校验 CRC → 落 Flash → 整屏刷 |
| `0x04` INFO | — | `0x85` 固件版本/状态/电量/屏尺寸 | 设备信息 |
| `0x05` TEST_LOWBAT | — | `0x83` | 刷出低电画面 |
| `0x06` SET_TIME | `epoch u32` | `0x86` status | 对时并切到大字时间 |
| `0x07` SET_MIX | `epoch u32`（可省） | `0x87` status | 图片打底 + 底部时间条 |
| `0x08` GET_TIME | — | `0x88` epoch/mode | 读设备时间，用于测漂移 |
| `0x0A` SET_FACE | `face(0=时间,1=月历,2=课程表,3=停车牌)` | `0x8A` status | 换版面并持久化 |
| `0x0B` TEXT_START | `len u16`, `crc32 u32` | `0x8B` status | 文字块开始 |
| `0x0C` TEXT_DATA | `seq u16`, `≤160 B` | `0x8C` status | 文字块分包 |
| `0x0D` TEXT_COMMIT | — | `0x8D` status + **缺字数** | 保存文字并重画 |
| — | — | `0x84` 刷新完成 | status/vbat/low/partial/耗时 ms |

**文字块格式**：NUL 分隔的 UTF-8 串，共 37 项 —— 前 30 项为课程表 6 行 × 5 列（行优先），后 7 项为停车牌（标题 / 副标题 / 左标签 / 电话 / 左提示 / 右红 / 右黑）。

## Flash 布局

| 地址 | 用途 |
|---|---|
| `0x00000` | 应用 / OTA bank 0 |
| `0x20000` | OTA bank 1 |
| `0x4E000` | 文字块（课程表 + 停车牌） |
| `0x4F000` | 时间记录（mode + epoch） |
| `0x50000` | 图片头（`EPD1` + CRC） |
| `0x51000` | 图片数据 8000 B |
| `0x76000` | 出厂 MAC / 配置字 |

## 编译

需要 Windows + PowerShell 7 + MinGW make + tc32 工具链 + Python 3（pyserial）。环境搭建见 [docs/02_环境搭建.md](docs/02_环境搭建.md)。

```powershell
.\build.ps1 -Target ble          # 只编 BLE 主力固件
.\build.ps1 -Target sched        # 课程表裸机版
.\build.ps1 -Target all          # 全量
.\build.ps1 -Target ble -DriftPpm 2564   # 走时微调（ppm，正数=补快）
```

产物自动复制到 `firmware/`。

## 已知限制

- 这块三色屏**没有可用的局部刷新**（`0x22 0xFF` 会挂住），时间屏只能整屏刷，一次约 **24 秒**；默认每 5 分钟刷一次，屏上分钟数在两次刷新之间是冻住的。
- 汉字用 14×14 点阵（`cjk14`，118 字，按 `content.h` 自动生成）。改文字若超出字库，屏上会留空，网页会提示缺字数，需要用 `tools/gen_cjk_font.py` 重生成。
- 月历版没有农历栏（BLE 工程未搬农历表）。
- 深睡省电未做：时间模式 MCU 不休眠，续航与 CR2450 容量不匹配，适合 USB 供电场景。

## 文档

| 文档 | 内容 |
|---|---|
| [docs/01_硬件与资料.md](docs/01_硬件与资料.md) | 板子、屏幕、引脚、Flash 布局 |
| [docs/02_环境搭建.md](docs/02_环境搭建.md) | 工具链与依赖安装 |
| [docs/03_固件编译.md](docs/03_固件编译.md) | 工程结构与编译参数 |
| [docs/04_刷机步骤.md](docs/04_刷机步骤.md) | 从接线到验证 |
| [docs/05_排错与救砖.md](docs/05_排错与救砖.md) | 握手失败、变砖、飞线 |
| [docs/06_二次开发.md](docs/06_二次开发.md) | 版面与协议扩展 |
| [tools/README.md](tools/README.md) | **刷写固件工具** |
| [webtool/README.md](webtool/README.md) | **蓝牙传图网页**（含手机端 https 配置） |

## 致谢与许可

SDK 与原始固件来自 [hungtcs/aesl0213c-tlsr8250](https://github.com/hungtcs/aesl0213c-tlsr8250)（GPL-3.0），本仓库的修改部分同样以 **GPL-3.0** 发布。Telink B85m SDK 版权归 Telink Semiconductor 所有。
