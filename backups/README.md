# backups —— 实机原厂备份

本目录保存从 **AESL0213N-8250-V1.1 实机**（TLSR8250F512）读出的 Flash 镜像，只读数据，不要随意改写。

## AESL0213N_factory_full.bin

| 项目 | 值 |
|---|---|
| 大小 | 524288 字节（512KB，整片） |
| MD5 | `3269d11dce7f0e28090e03fdba1f7e89` |
| 读取方式 | SWS 单线，921600 baud，64KB 分段 + 断点续读 |
| 读取日期 | 2026-12-01 |
| 头部 | `56 80 00 00 00 00 5d 02 4b 4e 4c 54 …`，magic `KNLT` |
| 固件声明长度 | 0x18EF4 = 102132 字节 |
| MAC（Flash 0x76000 原始） | `F3 14 E2 38 C1 A4` |
| MAC（蓝牙显示顺序） | **A4:C1:38:E2:14:F3** |

结构说明：

- `0x00000 – 0x18EF3`：出厂固件本体（约 100KB），带 Telink `KNLT` 头。
- `0x18EF4 – 0x75FFF`：大部分为 `0xFF`（未使用区）。
- `0x76000 – 0x76005`：出厂 MAC（小端存放，蓝牙广播时按反转顺序显示）。
- 其余少量非 `0xFF` 字节为校准/配置数据，整片还原时会一并写回。

## 还原

```powershell
python tools\tlsr8250_tool.py flash -p COM6 -f backups\AESL0213N_factory_full.bin --verify --run
```

整片写回后，固件、MAC、蓝牙名全部恢复为出厂状态。

## 注意

- 这是**本块板子**的镜像，MAC 唯一。换一块 N 版价签必须重新备份，不要直接刷这份。
- 文件较大，不要用文本编辑器打开；校验请用 `certutil -hashfile AESL0213N_factory_full.bin MD5` 或 Python。
