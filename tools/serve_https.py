#!/usr/bin/env python3
"""serve_https.py - 用自签证书起一个 https 静态服务，让手机能拿到 Web Bluetooth 权限。

Web Bluetooth 只在「安全上下文」里可用：https:// 或 http://localhost。
手机通过 http://192.168.x.x:8000 打开时 navigator.bluetooth 是 undefined，
本脚本就是给手机用的那台电脑起 https 服务。

用法（在仓库根目录）：
    python tools/serve_https.py                 # https://<本机IP>:8443/
    python tools/serve_https.py --port 9443
    python tools/serve_https.py --no-cert        # 已有证书时跳过生成

首次访问浏览器会提示证书不受信任，选「高级 → 继续访问」即可（自签证书的正常现象）。
"""
from __future__ import annotations

import argparse
import os
import socket
import ssl
import subprocess
import sys
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CERT_DIR = os.path.join(ROOT, "tools", ".cert")
CERT = os.path.join(CERT_DIR, "server.crt")
KEY = os.path.join(CERT_DIR, "server.key")


def lan_ip() -> str:
    """取本机在局域网里的地址（不会真的发包）。"""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except Exception:
        return "127.0.0.1"
    finally:
        s.close()


def find_openssl() -> str | None:
    for p in (
        r"D:\Git\usr\bin\openssl.exe",
        r"C:\Program Files\Git\usr\bin\openssl.exe",
        r"C:\Program Files (x86)\Git\usr\bin\openssl.exe",
    ):
        if os.path.exists(p):
            return p
    from shutil import which

    return which("openssl")


def make_cert(ip: str) -> None:
    if os.path.exists(CERT) and os.path.exists(KEY):
        return
    os.makedirs(CERT_DIR, exist_ok=True)
    openssl = find_openssl()
    if not openssl:
        sys.exit(
            "找不到 openssl：请安装 Git for Windows（自带 openssl），\n"
            "或手动把证书放到 tools/.cert/server.crt 与 server.key。"
        )
    san = f"subjectAltName=DNS:localhost,IP:127.0.0.1,IP:{ip}"
    cmd = [
        openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
        "-keyout", KEY, "-out", CERT, "-days", "825",
        "-subj", f"/CN={ip}",
        "-addext", san,
    ]
    print("[cert] 生成自签证书 ->", CERT)
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=ROOT, **kw)

    def log_message(self, fmt, *args):  # 精简日志
        sys.stdout.write("  %s\n" % (fmt % args))


def main() -> None:
    ap = argparse.ArgumentParser(description="https 静态服务（给手机用 Web Bluetooth）")
    ap.add_argument("--port", type=int, default=8443)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--no-cert", action="store_true", help="不自动生成证书")
    args = ap.parse_args()

    ip = lan_ip()
    if not args.no_cert:
        make_cert(ip)

    if not (os.path.exists(CERT) and os.path.exists(KEY)):
        sys.exit(f"缺少证书：{CERT} / {KEY}")

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(CERT, KEY)

    httpd = ThreadingHTTPServer((args.bind, args.port), Handler)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)

    print("=" * 62)
    print("  https 服务已启动（Ctrl+C 停止）")
    print(f"  电脑:  https://127.0.0.1:{args.port}/webtool/mobile.html")
    print(f"  手机:  https://{ip}:{args.port}/webtool/mobile.html")
    print("  手机首次打开会提示证书不安全 → 高级 → 继续访问")
    print("  注意：手机和电脑要在同一个 Wi-Fi，且放行防火墙端口")
    print("=" * 62)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n已停止")


if __name__ == "__main__":
    main()
