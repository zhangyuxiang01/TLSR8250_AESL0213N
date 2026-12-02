@echo off
chcp 65001 >nul
title TLSR8250 墨水屏刷机工具
cd /d "%~dp0"

set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    where python >nul 2>nul && set "PY=python"
)
if not defined PY (
    echo 未找到 Python，请先安装 Python 3.8+ 并勾选 Add to PATH。
    if "%~1"=="" pause
    exit /b 1
)

%PY% "tlsr8250_tool.py" %*
set "RC=%errorlevel%"
if not "%RC%"=="0" (
    echo.
    echo 退出码 %RC%：请确认已安装 pyserial（py -3 -m pip install pyserial）。
    if "%~1"=="" pause
)
exit /b %RC%
