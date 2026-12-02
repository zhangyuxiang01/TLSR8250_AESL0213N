# firmware —— 可刷固件清单

全部固件写入地址均为 **0x0**，刷完自动复位即可运行。

```powershell
python tools\tlsr8250_tool.py flash -p COM6 -b 460800 -f firmware\ble_epd.bin --verify --run
```

## 主力固件

| 文件 | 大小 | MD5 | 说明 |
|---|---|---|---|
| `ble_epd.bin` | 57428 B | `963e7bd990a238df9218b7f73bfbc97d` | BLE 传图 + 对时 + 大字时间/月历/课程表/停车牌，版面与文字可在网页切换编辑 |

## 裸机版面（单一面版，刷哪个显示哪个）

| 文件 | 大小 | MD5 | 版面 |
|---|---|---|---|
| `face_bigtime.bin` | 20400 B | `dd4aa37744f877281f7a951c2b2346f4` | 大字时间横屏 |
| `face_sched.bin` | 17124 B | `27c829ead66243d675cfe3a486448c69` | 课程表横屏 |
| `face_park.bin` | 12548 B | `90727425b4aad0696a4c1c9e12e970b9` | 停车牌横屏 |
| `cal_v.bin` | 20172 B | `18bba5044b79bf5f379ee75fb2d51505` | 月历横屏 |
| `face_countdown.bin` | 17928 B | `f0fa58cfff051a8c77dc9bf9ea13ec38` | 倒计时 |
| `face_note.bin` | 17592 B | `950219bdacd5c8550b89f627766d4502` | 备忘录 |
| `clock.bin` | 21400 B | `8f2e7ea517a64a857a4ba02649a39266` | 竖屏时钟（旧版） |
| `clock_land.bin` | 20260 B | `a174deafa248e616ce247ff7725bee0e` | 横屏时钟（旧版） |
| `calendar.bin` | 21496 B | `a18e5c03fd2216e87a382a77a36ea583` | 日历（旧版） |

> 这批裸机固件的走时依赖编译期 `BUILD_EPOCH` + 内部 tick，长期走时会漂；**要准的时间请用 `ble_epd.bin` 对时**。

## 自检固件

| 文件 | 大小 | MD5 | 用途 |
|---|---|---|---|
| `epd_bars.bin` | 1540 B | `25ffab7b7cb222e29af64e9eaacb250f` | 三色横条点屏，验证引脚/排线 |
| `epd_probe.bin` | 1804 B | `f8efe3a8daa88ef2fc27e83e890ea6bb` | 屏幕寄存器探针 |
| `uart_echo.bin` | 1976 B | `5321a32e36dd7c36b61cbb92e278d921` | 串口 115200 8N1 回显 |

## 第三方

| 文件 | 大小 | MD5 | 说明 |
|---|---|---|---|
| `ATC_BLE_OEPL.bin` | 160900 B | `b7b18ce8c8c80896a444a8e15e182958` | 公版 OEPL 固件，救砖兜底 |
| `ble_epd_ssd1680.bin` | 49892 B | `9a93d6ae523c48ac3be1bc8a720a5b0a` | 早期 BLE 单一面版，留档 |

## 校验

```powershell
python tools\tlsr8250_tool.py inspect firmware\ble_epd.bin
```

- `ble_epd.bin`：`KNLT` 头、声明长度 57428、Telink CRC32 校验通过。
- `epd_bars.bin` / `uart_echo.bin` / `epd_probe.bin`：<8 KB 裸机固件，不追加 OTA CRC，`inspect` 会跳过 CRC 校验。

批量核对：

```powershell
python -c "import hashlib,os;[print(hashlib.md5(open('firmware/'+n,'rb').read()).hexdigest(),os.path.getsize('firmware/'+n),n) for n in sorted(os.listdir('firmware')) if n.endswith('.bin')]"
```

## 原厂备份

`../backups/AESL0213N_factory_full.bin` 是本块 N 版实机读出的 512 KB 全片镜像（MD5 `3269d11dce7f0e28090e03fdba1f7e89`，MAC `A4:C1:38:E2:14:F3`），**不是通用固件包**，只在救砖时整片写回。每块板 MAC 不同，换板请重新备份。该目录已被 `.gitignore` 排除。

## 重新生成

```powershell
.\build.ps1 -Target all      # 或 -Target ble / sched / park / calv / facebig
```

编译后自动复制到本目录；若 MD5 与上表不一致，说明源码或工具链有改动，提交前请核对并更新本表与 `MD5SUMS.txt`。
