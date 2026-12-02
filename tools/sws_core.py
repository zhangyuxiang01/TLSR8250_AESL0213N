# -*- coding: utf-8 -*-
"""
TLSR825x SWS（单线）烧录协议核心 —— 仅依赖 pyserial
=====================================================

把 USB-TTL 的 TX 用 10 个 UART 字节模拟 1 个 SWS 位：
    UART 0x80（长低短高） -> SWS 1
    UART 0xFE（短低长高） -> SWS 0

一个 SWS 字节 = 起始位 + 8 数据位(MSB first) + 停止位 = 10 个 UART 字节。
SWS 不能直接访问 Flash，需要借 TLSR825x 的 SPI 主控寄存器：
    0x0D = SPI 控制（bit0 = CS 电平）
    0x0C = SPI 数据口
    0x0B3 = 扩展 SWS 模式（0x80 = FIFO 不自增，0x00 = 普通）

协议来源：pvvx / TlsrComSwireWriter、atc1441 / ATC_TLSR_Paper，
本文件为独立重写，遵循 GPL-3.0。
"""

from __future__ import annotations

import os
import struct
import sys
import threading
import time
from typing import Callable, Optional

try:
    import serial
    import serial.tools.list_ports
except ImportError:  # 允许在没装 pyserial 的机器上 import 本模块做协议测试
    serial = None

FLASH_SECTOR = 0x1000
FLASH_PAGE = 0x100
DEFAULT_SIZE = 0x80000  # 512 KB

BAUD_DEFAULT = 921600
BAUD_SAFE = 460800

BIT8MASK = 0x20


class SwsError(RuntimeError):
    pass


# --------------------------------------------------------------------------
# Windows 短写补丁：pyserial 在 overlapped 写只完成部分字节时直接抛
# SerialTimeoutException，而本协议必须靠“返回实际写入字节数 + 续写”才能工作。
# --------------------------------------------------------------------------
def install_windows_write_patch() -> bool:
    if sys.platform != "win32" or serial is None:
        return False
    try:
        import ctypes
        import serial.serialwin32 as _win32_serial
        from serial import win32
        from serial.serialutil import (
            PortNotOpenError,
            SerialException,
            SerialTimeoutException,
            to_bytes,
        )

        if getattr(_win32_serial.Serial, "_sws_patched", False):
            return True

        _orig_write = _win32_serial.Serial.write

        def _write_returning_count(self, data):
            if not self.is_open:
                raise PortNotOpenError()
            data = to_bytes(data)
            if not data:
                return 0
            if not self._write_timeout:
                return _orig_write(self, data)
            n = win32.DWORD()
            ov = self._overlapped_write
            success = win32.WriteFile(self._port_handle, data, len(data), ctypes.byref(n), ov)
            if not success and win32.GetLastError() not in (win32.ERROR_SUCCESS, win32.ERROR_IO_PENDING):
                raise SerialException("WriteFile failed ({!r})".format(ctypes.WinError()))
            win32.GetOverlappedResult(self._port_handle, ov, ctypes.byref(n), True)
            if win32.GetLastError() == win32.ERROR_OPERATION_ABORTED:
                return n.value
            if n.value == 0:
                raise SerialTimeoutException("Write timeout")
            return n.value

        _write_returning_count.__name__ = "write"
        _win32_serial.Serial.write = _write_returning_count
        _win32_serial.Serial._sws_patched = True
        return True
    except Exception:
        return False


# --------------------------------------------------------------------------
# 编码 / 解码
# --------------------------------------------------------------------------
def encode_block(data: bytes) -> bytearray:
    """把 n 个 SWS 字节编码成 10n 个 UART 字节。"""
    pkt = bytearray()
    for i, el in enumerate(data):
        pkt.append(0x80 if i == 0 else 0xFE)  # 帧首字节起始位 = 1，后续 = 0
        m = 0x80
        while m:
            pkt.append(0x80 if (el & m) else 0xFE)
            m >>= 1
        pkt.append(0xFE)  # 停止位 = 0
    return pkt


def encode_word(addr: int, data: bytes = b"") -> bytearray:
    """写地址命令：[0x5A, A23..A0, 0x00] + data + [0xFF] 结束。"""
    head = bytes([0x5A, (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF, 0x00])
    return encode_block(head + bytes(data)) + encode_block(b"\xff")


def encode_read_addr(addr: int) -> bytearray:
    head = bytes([0x5A, (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF, 0x80])
    return encode_block(head)


def encode_end() -> bytearray:
    return encode_block(b"\xff")


def decode_byte(blk: bytes) -> Optional[int]:
    if len(blk) != 9 or (blk[8] & 0xFE) != 0xFE:
        return None
    mask = BIT8MASK
    val = 0
    for i in range(8):
        val <<= 1
        if (blk[i] & mask) == 0:
            val |= 1
        mask = 0x10
    return val


# --------------------------------------------------------------------------
# 链路
# --------------------------------------------------------------------------
class SwsLink:
    def __init__(self, port: str, baud: int = BAUD_DEFAULT, timeout: float = 0.2):
        if serial is None:
            raise SwsError("未安装 pyserial：pip install pyserial")
        install_windows_write_patch()
        self.port = port
        self.baud = int(baud)
        self.timeout = timeout
        self.ser = None
        self.clk_hz = 0
        self._cancel = threading.Event()

    # ---- 基础 IO ----
    def open(self):
        if self.ser is not None and getattr(self.ser, "is_open", False):
            return self
        try:
            self.ser = serial.Serial(self.port, self.baud, timeout=self.timeout)
        except Exception as exc:
            raise SwsError(f"打开串口 {self.port} 失败：{exc}") from exc
        self.ser.reset_input_buffer()
        self.ser.timeout = self.timeout
        return self

    def close(self):
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()

    def cancel(self):
        self._cancel.set()

    def _check_cancel(self):
        if self._cancel.is_set():
            raise SwsError("操作已取消")

    def _write(self, buf: bytes) -> int:
        """写并处理 USB-TTL 在高波特率下的短写。"""
        total = 0
        n = len(buf)
        while total < n:
            chunk = buf[total : total + 60] if self.baud > BAUD_SAFE else buf[total:]
            written = self.ser.write(chunk)
            self.ser.flush()
            if not written:
                raise SwsError("串口写超时（短写 0 字节）")
            total += written
        return total

    def _write_readback(self, buf: bytes) -> bool:
        n = self._write(buf)
        got = self.ser.read(n)
        return len(got) == n

    # ---- SWS 命令 ----
    def wr(self, addr: int, data: bytes = b"") -> bool:
        return self._write_readback(encode_word(addr, data))

    def rd(self, addr: int, size: int = 1) -> Optional[bytearray]:
        time.sleep(0.005)
        self.ser.reset_input_buffer()
        self._write_readback(encode_read_addr(addr))
        out = bytearray()
        for _ in range(size):
            self.ser.write(b"\xfe")
            blk = self.ser.read(9)
            if len(blk) < 9:
                blk += self.ser.read(9 - len(blk))
            val = decode_byte(blk)
            if val is None:
                self._write_readback(encode_end())
                return None
            out.append(val)
        self._write_readback(encode_end())
        return out

    # ---- 启动握手 ----
    def power_cycle(self, hold_ms: int = 60):
        """RTS 接板子 3V3 时，拉低 RTS 即断电，可实现自动上电。"""
        self.ser.setDTR(True)
        self.ser.setRTS(True)
        time.sleep(max(hold_ms, 30) / 1000.0)
        self.ser.setDTR(False)
        self.ser.setRTS(False)

    def activate(self, tact_ms: int = 5000, log: Callable[[str], None] = lambda s: None):
        """复位 + 持续灌 CPU Stop，抓住芯片启动窗口。"""
        log("复位 / 上电（RTS 控电）...")
        try:
            self.power_cycle()
        except Exception:
            pass
        try:
            self.wr(0x06F, b"\x20")  # 软复位
        except SwsError:
            pass
        blk = encode_word(0x0602, b"\x05")  # CPU Stop
        log(f"抢占 CPU Stop（{tact_ms} ms）...")
        deadline = time.time() + tact_ms / 1000.0
        while time.time() < deadline:
            self._check_cancel()
            for _ in range(5):
                self._write(blk)
            self.ser.reset_input_buffer()
        time.sleep(0.01)
        self.ser.reset_input_buffer()
        self._write_readback(encode_end())
        self._write_readback(blk)
        time.sleep(0.02)
        self.ser.reset_input_buffer()

    def auto_speed(self, log: Callable[[str], None] = lambda s: None) -> bool:
        """扫描 SWCLK 分频，找到本波特率下可稳定回读的值。"""
        swsdiv = int(round(16_000_000 * 2 / self.baud))
        swsdiv_max = int(round(48_000_000 * 2 / self.baud))
        if swsdiv > 0x7F:
            log("波特率过低，无法握手")
            return False
        bit8m = ((~(BIT8MASK - 1)) << 1) & 0xFF
        while swsdiv <= swsdiv_max:
            self._check_cancel()
            self.wr(0x00B2, bytes([swsdiv]))
            self._write_readback(encode_read_addr(0x00B2))
            self.ser.write(b"\xfe")
            blk = self.ser.read(9)
            if len(blk) < 9:
                blk += self.ser.read(9 - len(blk))
            self._write_readback(encode_end())
            if len(blk) == 9 and blk[8] == 0xFE:
                cmp = encode_block(bytes([swsdiv]))
                if (
                    (blk[0] & bit8m) == bit8m
                    and blk[1] == cmp[2]
                    and blk[2] == cmp[3]
                    and blk[4] == cmp[5]
                    and blk[6] == cmp[7]
                    and blk[7] == cmp[8]
                ):
                    self.clk_hz = int(self.baud * swsdiv / 2)
                    log(
                        f"SWS 握手成功：UART {self.baud} baud，"
                        f"SW-CLK ≈ {self.clk_hz/1e6:.2f} MHz（div={swsdiv}）"
                    )
                    return True
            swsdiv += 1
        self.wr(0x00B2, b"\x05")
        return False

    def flash_wake(self):
        """唤醒可能处于深度掉电的 SPI Flash，否则读出来可能全是 0x00。"""
        self.wr(0x0D, b"\x00")
        self.wr(0x0C, b"\xAB")
        self.wr(0x0D, b"\x01")
        time.sleep(0.002)

    def connect(self, tact_ms: int = 5000, log: Callable[[str], None] = lambda s: None):
        if self.ser is None:
            self.open()
        last = ""
        for attempt in range(3):
            try:
                self.activate(tact_ms, log)
                if self.auto_speed(log):
                    self.flash_wake()
                    return self
                last = "SWS 无应答"
            except SwsError as exc:
                last = str(exc)
            log(f"第 {attempt+1} 次握手失败（{last}），重试...")
            time.sleep(0.3)
        raise SwsError(
            "SWS 握手失败：请检查 TX→1kΩ→SWS、RX→SWS、GND 共地；"
            "若仍失败，给板子断电重上电（或把 RTS 接到 3V3 自动控电）后重试。"
        )

    def read_pc(self) -> Optional[int]:
        pc = self.rd(0x06BC, 4)
        if not pc or len(pc) != 4:
            return None
        return pc[0] | (pc[1] << 8) | (pc[2] << 16) | (pc[3] << 24)

    def reset_cpu(self, run: bool = True):
        self.wr(0x006F, b"\x22" if run else b"\x20")

    def read_mac(self) -> Optional[str]:
        data = self.read_flash(0x76000, 6, progress=None)
        if not data or len(data) != 6:
            return None
        # Telink 出厂 MAC 以小端存放，显示时反转
        return ":".join(f"{b:02X}" for b in reversed(data))

    # ---- Flash 底层 ----
    def recover(self, log: Callable[[str], None] = lambda s: None):
        """重新抓住 CPU 并重扫 SWS 分频：擦除/写失败后 CPU 可能已复位跑飞。"""
        try:
            self.activate(3000, log)
        except SwsError:
            pass
        if not self.auto_speed(log):
            raise SwsError("重新握手失败：请给板子断电重上电后重试")
        self.flash_wake()

    def _flash_ready(self, tries: int = 200) -> bool:
        last = 0
        miss = 0
        recovers = 0
        for _ in range(tries):
            self._check_cancel()
            self.wr(0x0D, b"\x00")
            self.wr(0x0C, b"\x05")
            val = self.rd(0x0C)
            self.wr(0x0D, b"\x01")
            if val is None:
                # 高波特率或长操作后偶发丢包：先唤醒 Flash 重试，连续丢包则重新握手
                miss += 1
                if miss >= 4:
                    recovers += 1
                    if recovers > 2:
                        raise SwsError("读取 Flash 状态失败")
                    miss = 0
                    self.recover()
                    continue
                time.sleep(0.01)
                try:
                    self.flash_wake()
                except Exception:
                    pass
                continue
            miss = 0
            last = val[0]
            if (last & 0x01) == 0:
                return True
            time.sleep(0.002)
        raise SwsError(f"Flash 忙超时（状态 0x{last:02X}）")

    def _write_enable(self):
        self.wr(0x0D, b"\x00")
        self.wr(0x0C, b"\x06")
        self.wr(0x0D, b"\x01")

    def _fifo_wr(self, reg: int, data: bytes):
        self.wr(0x00B3, b"\x80")
        self.wr(reg, data)
        self.wr(0x00B3, b"\x00")

    def unlock(self) -> bool:
        self._write_enable()
        self.wr(0x0D, b"\x00")
        self.wr(0x0C, b"\x01")
        self.wr(0x0C, b"\x00")
        self.wr(0x0D, b"\x01")
        return self._flash_ready()

    def erase_sector(self, addr: int):
        self._write_enable()
        self.wr(0x0D, b"\x00")
        self.wr(0x0C, b"\x20")
        self.wr(0x0C, bytes([(addr >> 16) & 0xFF]))
        self.wr(0x0C, bytes([(addr >> 8) & 0xFF]))
        self.wr(0x0C, bytes([addr & 0xFF]))
        self.wr(0x0D, b"\x01")
        time.sleep(0.05)
        if not self._flash_ready():
            raise SwsError(f"擦除扇区 0x{addr:06X} 失败")

    def erase_all(self):
        self._write_enable()
        self.wr(0x0D, b"\x00")
        self._fifo_wr(0x0C, b"\x60")
        self.wr(0x0D, b"\x01")
        if not self._flash_ready(tries=3000):
            raise SwsError("整片擦除失败")

    def erase_range(self, addr: int, size: int, progress=None):
        addr &= ~(FLASH_SECTOR - 1)
        end = (addr + size + FLASH_SECTOR - 1) & ~(FLASH_SECTOR - 1)
        total = max(1, end - addr)
        self.unlock()
        cur = addr
        while cur < end:
            self._check_cancel()
            self.erase_sector(cur)
            cur += FLASH_SECTOR
            if progress:
                progress(min(cur - addr, total), total, f"擦除 0x{cur:06X}")

    def write_page(self, addr: int, data: bytes):
        self._write_enable()
        self.wr(0x0D, b"\x00")
        payload = bytes([0x02, (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF]) + data
        self._fifo_wr(0x0C, payload)
        self.wr(0x0D, b"\x01")
        if not self._flash_ready():
            raise SwsError(f"写页 0x{addr:06X} 失败")

    # ---- 高层操作 ----
    def read_flash(self, addr: int = 0, size: int = DEFAULT_SIZE, progress=None) -> bytearray:
        out = bytearray()
        offset = addr & 0x00FFFFFF
        remain = size
        rdsize = 0x100
        while remain > 0:
            self._check_cancel()
            n = min(rdsize, remain)
            data = None
            last_err = ""
            for attempt in range(8):
                time.sleep(0.01)
                if attempt:
                    # 长距离读取偶尔整段 0x00：先唤醒 Flash 再重试
                    try:
                        self.flash_wake()
                    except Exception:
                        pass
                self.wr(0x00B3, b"\x80")
                self.wr(0x0D, b"\x00")
                self.wr(
                    0x0C,
                    bytes([0x03, (offset >> 16) & 0xFF, (offset >> 8) & 0xFF, offset & 0xFF, 0x00]),
                )
                self.wr(0x0D, b"\x0A")
                data = self.rd(0x0C, n)
                self.wr(0x0D, b"\x01")
                self.wr(0x00B3, b"\x00")
                if data is not None and len(data) == n:
                    break
                last_err = f"第 {attempt+1} 次只读到 {0 if data is None else len(data)}/{n} 字节"
                data = None
                time.sleep(0.05)
                if attempt >= 2 and n > 64:
                    n = 64
            if data is None:
                raise SwsError(f"读 Flash 0x{offset:06X} 失败（{last_err}）")
            out += data
            offset += n
            remain -= n
            if progress:
                progress(size - remain, size, f"读取 0x{offset:06X}")
        return out

    def write_flash(self, addr: int, data: bytes, erase: bool = True, progress=None) -> None:
        """按 4KB 扇区擦除 + 256B 页写入；全 0xFF 页跳过。

        擦除/写入后 CPU 可能从空 Flash 复位跑飞导致 SWS 失联，这里按扇区做
        “失败 → 重新握手 → 重写本扇区”的兜底，最多重试 3 轮。
        """
        offset = addr & 0x00FFFFFF
        size = len(data)
        if not size:
            raise SwsError("固件为空")
        if erase:
            self.unlock()
        pos = 0
        attempts = 0
        while pos < size:
            sec_base = (offset + pos) & ~(FLASH_SECTOR - 1)
            pos = max(0, sec_base - offset)
            try:
                erased = -1
                while pos < size and (offset + pos) < sec_base + FLASH_SECTOR:
                    self._check_cancel()
                    page = data[pos : pos + FLASH_PAGE]
                    page_addr = offset + pos
                    if erase:
                        sec = page_addr & ~(FLASH_SECTOR - 1)
                        if sec != erased:
                            self.erase_sector(sec)
                            erased = sec
                    if any(b != 0xFF for b in page):
                        if len(page) < FLASH_PAGE:
                            page = page + b"\xff" * (FLASH_PAGE - len(page))
                        self.write_page(page_addr, page)
                    pos += len(page)
                    if progress:
                        progress(pos, size, f"写入 0x{page_addr:06X}")
            except SwsError as exc:
                attempts += 1
                if attempts > 3:
                    raise
                if progress:
                    progress(pos, size, f"0x{sec_base:06X} 失败（{exc}），重新握手后重写")
                time.sleep(0.2)
                self.recover()

    def verify_flash(self, addr: int, data: bytes, progress=None) -> Optional[int]:
        """返回第一个不一致的偏移，全部一致返回 None。"""
        offset = addr & 0x00FFFFFF
        size = len(data)
        pos = 0
        chunk = 0x1000
        while pos < size:
            self._check_cancel()
            n = min(chunk, size - pos)
            got = self.read_flash(offset + pos, n, progress=None)
            if got != data[pos : pos + n]:
                for i in range(n):
                    if got[i] != data[pos + i]:
                        return pos + i
            pos += n
            if progress:
                progress(pos, size, "校验中")
        return None


# --------------------------------------------------------------------------
# 工具函数
# --------------------------------------------------------------------------
def list_ports():
    if serial is None:
        return []
    result = []
    for p in serial.tools.list_ports.comports():
        result.append({"port": p.device, "desc": p.description or "", "hwid": p.hwid or ""})
    return sorted(result, key=lambda x: x["port"])


def telink_crc32(data: bytes) -> int:
    tbl = (
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC,
        0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
        0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
    )
    crc = 0xFFFFFFFF
    for b in data:
        crc = (crc >> 4) ^ tbl[(crc ^ (b & 0x0F)) & 0x0F]
        crc = (crc >> 4) ^ tbl[(crc ^ (b >> 4)) & 0x0F]
    return crc & 0xFFFFFFFF


def inspect_firmware(path: str) -> dict:
    with open(path, "rb") as f:
        data = f.read()
    info = {
        "size": len(data),
        "magic": data[8:12].decode("ascii", "replace") if len(data) >= 12 else "",
        "telink": len(data) >= 0x20 and data[8:12] == b"KNLT",
        "declared_size": struct.unpack("<I", data[0x18:0x1C])[0] if len(data) >= 0x1C else 0,
        "crc_ok": None,
        "crc": None,
    }
    if len(data) >= 0x1C and (len(data) % 16) == 4:
        calc = telink_crc32(data[:-4])
        stored = struct.unpack("<I", data[-4:])[0]
        info["crc"] = stored
        # 裸机小固件没有追加 OTA CRC，长度也恰好 %16==4，这里不做误判
        info["crc_ok"] = (calc == stored) if len(data) >= 8192 else None
    return info


def default_backup_name(root: str) -> str:
    os.makedirs(os.path.join(root, "backups"), exist_ok=True)
    return os.path.join(root, "backups", time.strftime("flash_backup_%Y%m%d_%H%M%S.bin"))
