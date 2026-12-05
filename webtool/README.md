# 蓝牙传图 · Web Bluetooth 网页

![web](https://img.shields.io/badge/Web%20Bluetooth-Chrome%20%7C%20Edge-1a73e8)
![ble](https://img.shields.io/badge/GATT-0xFE01%20%2F%200xFE02-6f42c1)
![build](https://img.shields.io/badge/Build-single%20HTML-success)

一块板子、一个浏览器标签页就能干完这些事：

- **传图**：任意图片 → 自动抖成三色 → 8000 B 分包写入 → 整屏刷
- **对时**：把电脑时间写进设备，立刻刷成大字时间；之后每 5 分钟自动整刷
- **切版面**：大字时间 / 月历 / 课程表 / 停车牌，一键切换并持久化
- **改文字**：课程表 6×5 格、停车牌 7 个字段，改完直接刷到设备
- **测走时**：读设备 epoch，两次采样算出 ppm，判断是频偏还是刷新节奏问题

配套固件：`firmware/ble_epd.bin`（本仓库 `src/examples/05_ble_epd` 编译）。

---

## 打开方式

Web Bluetooth 需要**安全上下文**，`file://` 打开会拿不到蓝牙权限；必须用 `http://127.0.0.1` 或 https。

```powershell
# 在仓库根目录起一个静态服务器
python -m http.server 8000 --bind 127.0.0.1
```

浏览器（**Chrome / Edge 桌面版**；手机端 Chrome 也行，iOS 需 Bluefy 类浏览器）打开：

```
http://127.0.0.1:8000/webtool/index.html     # 桌面版
http://127.0.0.1:8000/webtool/mobile.html    # 手机版（底部 Tab，更适合手指操作）
```

### 手机打不开蓝牙？先看这条

手机用 `http://192.168.x.x:8000` 打开时，`navigator.bluetooth` 直接是 `undefined`，报错形如
`undefined is not an object (evaluating 'navigator.bluetooth.requestDevice')`。
这不是代码 bug，而是**非安全上下文**：浏览器只对 `https://` 和 `localhost` 开放蓝牙。

三种解法（任选）：

| 方案 | 做法 | 适用 |
|---|---|---|
| **https 自签**（推荐） | 电脑上 `python tools/serve_https.py`，手机访问打印出的 `https://<电脑IP>:8443/webtool/mobile.html`，首次点「高级 → 继续访问」 | 安卓 / iOS Bluefy 都行 |
| Chrome 放行 | 手机 Chrome 打开 `chrome://flags/#unsafely-treat-insecure-origin-as-secure`，把 `http://<电脑IP>:8000` 填进去并重启浏览器 | 仅安卓 Chrome |
| 换浏览器 | iOS 用 **Bluefy** / **WebBLE**；安卓用 Chrome（微信内置浏览器不支持） | iOS |

`mobile.html` 自己会检测这两种情况，并在首页顶部给出对应提示，不会只甩一行 JS 报错。

## 使用流程

### 1. 连接

点「① 连接设备」→ 列表里选 `InkCard_XXXX`（`XXXX` 是 MAC 后两字节）。连上后日志会显示固件版本、状态、电量。

```
服务 0xFE01 / 特征 0xFE02（READ | WRITE | WRITE_NO_RSP | NOTIFY）
MTU 185，分包 160 B
```

### 2. 对时

点「② 对时」→ 设备立即切到大字时间并整屏刷新（这块屏整刷约 **24 秒**，会闪几下，正常）。

- 勾选「连接后每 5 分钟自动对时」可以挂着网页持续校准
- 「仅对时，不换画面」发 `0x07`，只更新 epoch，不动当前版面
- 「读设备时间」直接看设备当前 epoch 与本机的差值
- 「测漂移」自动采 3 分钟，输出 `设备 180s / 电脑 180s → N ppm`；`|ppm| < 2000` 属正常晶体误差

### 3. 传图

1. 选文件（等比裁切填满）
2. 选方向：
   - **竖屏 122×250** — 板子竖着看
   - **横屏 250×122** — 板子转 90° 看（与四款版面一致）
3. 调阈值 / 抖动 / 保留红色
4. 「③ 只发送图片」，或「④ 传图 + 底部时间条」（先传图，刷完再叠加时间）

> 固件里 `epd_stream_rows()` 是按「面板列 `p` ← 缓存列 `121-p`」取数的，所以打包时**必须做水平镜像**，否则图会左右反。本页已处理。

### 4. 切版面

「款式切换」四个按钮对应 `0x0A SET_FACE`：

| 按钮 | face | 版面 |
|---|---|---|
| 大字时间 | `0` | 日期 + 红色周X + 超大 HH:MM + 底部红线 |
| 月历 | `1` | 2026年12月、七列月历、当天红底反白 |
| 课程表 | `2` | 周一至周五 × 6 节 |
| 停车牌 | `3` | 黑条标题 + 挪车电话 + 双栏提示 |

选择会写进 Flash，断电重上电仍是这套版面。刷新策略：大字时间每 5 分钟整刷；其余版面只在跨天重画一次。

### 5. 改文字

- **课程表**：6 行 × 5 列，每格最多 3 个汉字
- **停车牌**：标题 / 副标题 / 左栏标签 / 电话号码 / 左栏提示 / 右栏红字 / 右栏黑字

点「保存并刷新」→ 打包成 NUL 分隔的 UTF-8 块（37 项）→ `0x0B / 0x0C / 0x0D` → 设备存 Flash 并重画。

若日志提示 **`⚠ 字库缺 N 个字`**，说明新文字里有 14×14 点阵没有的字（当前字库 118 字），屏上会显示空白。处理办法：

```powershell
python tools\gen_cjk_font.py      # 按 content.h + 固定字表重生成 cjk14.c
.\build.ps1 -Target ble           # 重编
python tools\tlsr8250_tool.py flash -p COM6 -b 460800 -f firmware\ble_epd.bin --verify --run
```

或者把要加的字告诉我，连同字库一起重新生成。

## 协议速查

| 命令 | 上行 | 下行 |
|---|---|---|
| `0x01` START | `mode(0=raw,1=RLE)`, `len u16`, `crc32 u32` | `0x81` status/chunk/vbat/low |
| `0x02` DATA | `seq u16`, `≤160 B` | `0x82` status/seq |
| `0x03` COMMIT | — | `0x83` status → 稍后 `0x84` 刷新完成 |
| `0x04` INFO | — | `0x85` 版本/状态/电量/尺寸 |
| `0x06` SET_TIME | `epoch u32` | `0x86` status |
| `0x07` SET_MIX | `epoch u32`（可省） | `0x87` status |
| `0x08` GET_TIME | — | `0x88` epoch/mode |
| `0x0A` SET_FACE | `face u8` | `0x8A` status |
| `0x0B` TEXT_START | `len u16`, `crc32 u32` | `0x8B` status |
| `0x0C` TEXT_DATA | `seq u16`, `≤160 B` | `0x8C` status |
| `0x0D` TEXT_COMMIT | — | `0x8D` status + 缺字数 |

CRC32 为 PNG 标准多项式（`0xEDB88320`，反射，初值/异或 `0xFFFFFFFF`），与固件 `calc_crc32()` 一致。

`0x84` 通知格式：`[0x84, status, vbat_lo, vbat_hi, low, partial, dur0..dur3]`，`partial=0` 表示整屏。

## 常见问题

| 现象 | 处理 |
|---|---|
| 点连接没有弹窗 | 不是 `127.0.0.1`/https 打开；或浏览器不支持 Web Bluetooth（用 Chrome/Edge） |
| 列表里找不到设备 | 设备已在别处连接；或离太远。先断开手机，再重试 |
| 传到一半断开 | 正常现象：`COMMIT` 后设备要写 8 KB Flash，此时可能主动断连，屏仍会刷新 |
| 刷新要 20 多秒 | 三色屏整屏波形，无法局部刷新，属硬件特性 |
| 屏上时间不动 | 时间模式默认每 5 分钟整刷一次，两次之间是冻住的；或设备没对过时 |
| 图片左右反了 | 用旧版页面传过，重新用本页传即可（已修镜像） |
| 文字显示成空格 | 字库缺字，按上面「改文字」重新生成字库 |

## 已知限制

- 图片只做「单色阈值 + Floyd–Steinberg 抖动 + 红色分量提取」，没有半调算法库；照片观感一般，适合图标、表格、字形类图。
- 横屏图片按 `250×122` 裁切，超出部分被裁；不支持旋转角度自选。
- 文字每格 3 汉字上限由版面宽度（47 px）决定。
- 时间屏不显示农历（BLE 工程未搬农历表）。

## 许可

GPL-3.0，与仓库其余部分一致。
