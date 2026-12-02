# build.ps1 - AESL0213N-8250 固件一键编译
# 用法:
#   .\build.ps1              编译全部示例
#   .\build.ps1 -Target ble  只编译蓝牙固件
#   .\build.ps1 -Target bars 只编译点屏自检
#   .\build.ps1 -Check       只检查环境
#   .\build.ps1 -Clean       先清理再编译

[CmdletBinding()]
param(
    [ValidateSet('all', 'ble', 'bars', 'echo', 'probe', 'calendar', 'clock', 'clockland', 'facebig', 'facecount', 'facenote', 'sched', 'park', 'calv')]
    [string]$Target = 'all',
    [switch]$Check,
    [switch]$Clean,
    # 编译期时间偏移（秒）：把 BUILD_EPOCH 往后推，抵掉"编译→刷完"这段耗时，
    # 刷完开机后屏上时间≈真实时间。默认 0，仅对有 BUILD_EPOCH 的 face 工程生效。
    [int]$EpochAdj = 0,
    # reg_tmr0_tick 实测频率（Hz）。裸机工程没开晶振，默认时钟约 2MHz。
    [int]$TickHz = 2000000,
    # 指定 Python（需带 pyserial）；不填则自动找 .venv / 常见位置
    [string]$PythonExe = ''
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path

function To-UnixPath([string]$p) {
    $p = (Resolve-Path -LiteralPath $p).Path
    return '/' + $p.Substring(0, 1).ToLower() + ($p.Substring(2) -replace '\\', '/')
}

function Find-Exe([string]$name, [string[]]$candidates) {
    foreach ($c in $candidates) { if ($c -and (Test-Path -LiteralPath $c)) { return $c } }
    $cmd = Get-Command $name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

$Bash = Find-Exe 'bash' @('D:\Git\bin\bash.exe', 'C:\Program Files\Git\bin\bash.exe')
$MakeExe = Find-Exe 'mingw32-make' @('D:\STM32Cube\MinGW\bin\mingw32-make.exe', 'C:\msys64\mingw64\bin\mingw32-make.exe')
$MakeDir = if ($MakeExe) { Split-Path -Parent $MakeExe } else { $null }
$Python = Find-Exe 'python' @(
    $PythonExe,
    "$Root\.venv\Scripts\python.exe",
    "$Root\..\AESL0213C_TLSR8250\.venv\Scripts\python.exe"
)
$Toolchain = "$Root\src\toolchain\tc32\bin\tc32-elf-gcc.exe"
$Shim = "$Root\tools\buildenv\python3"
$Tc32Found = if (Test-Path -LiteralPath $Toolchain) { $Toolchain } else { $null }
$ShimFound = if (Test-Path -LiteralPath $Shim) { $Shim } else { $null }

Write-Host "== 环境检查 ==" -ForegroundColor Cyan
$ok = $true
function Report($name, $value, $hint) {
    if ($value) { Write-Host ("  [OK]   {0}: {1}" -f $name, $value) -ForegroundColor Green }
    else { Write-Host ("  [缺失] {0}  -> {1}" -f $name, $hint) -ForegroundColor Red; $script:ok = $false }
}
Report 'bash' $Bash '安装 Git for Windows，或把 bash.exe 放到 PATH'
Report 'mingw32-make' $MakeDir '安装 MinGW，或把 mingw32-make.exe 所在目录放到 PATH'
Report 'python' $Python '安装 Python 3.8+'
Report 'tc32 工具链' $Tc32Found '解压 tc32 工具链到 src\toolchain\tc32\（见 docs/02）'
Report 'python3 shim' $ShimFound '新建 tools\buildenv\python3，内容见 docs/02'

if ($Python) {
    $serial = & $Python -c "import serial,sys;print(serial.__version__)" 2>$null
    Report 'pyserial' $serial "运行 $Python -m pip install pyserial"
}

if (-not $ok) { Write-Host "`n环境不完整，已停止。" -ForegroundColor Yellow; exit 1 }
if ($Check) { Write-Host "`n环境检查通过。" -ForegroundColor Green; exit 0 }

$uRoot = To-UnixPath $Root
$uMake = To-UnixPath $MakeDir
$uTc32 = "$uRoot/src/toolchain/tc32/bin/tc32"

$envLine = "export PATH=$uRoot/tools/buildenv:$uMake/:" + '$PATH'
$targets = @()
if ($Target -in @('all', 'ble'))  { $targets += @{ Name = 'ble_epd';  Src = "$Root\src\examples\05_ble_epd\build\ble_epd.bin"; Dir = "$uRoot/src/examples/05_ble_epd";  Args = '' } }
if ($Target -in @('all', 'bars')) { $targets += @{ Name = 'epd_bars'; Dir = "$uRoot/src/examples/02_epd_bars"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'probe')) { $targets += @{ Name = 'epd_probe'; Dir = "$uRoot/src/examples/03_epd_probe"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'calendar')) { $targets += @{ Name = 'calendar'; Dir = "$uRoot/src/examples/06_calendar"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'clock')) { $targets += @{ Name = 'clock'; Dir = "$uRoot/src/examples/07_clock"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'facebig'))   { $targets += @{ Name = 'face_bigtime';   Src = "$Root\src\examples\09_face_big\build\face_big.bin";       Dir = "$uRoot/src/examples/09_face_big";   Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'facecount')) { $targets += @{ Name = 'face_countdown'; Src = "$Root\src\examples\10_face_count\build\face_count.bin"; Dir = "$uRoot/src/examples/10_face_count"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'facenote'))  { $targets += @{ Name = 'face_note';      Src = "$Root\src\examples\11_face_note\build\face_note.bin";   Dir = "$uRoot/src/examples/11_face_note";  Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'clockland')) { $targets += @{ Name = 'clock_land';     Src = "$Root\src\examples\08_clock_land\build\clock_land.bin"; Dir = "$uRoot/src/examples/08_clock_land"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'sched'))     { $targets += @{ Name = 'face_sched';     Src = "$Root\src\examples\12_face_sched\build\face_sched.bin"; Dir = "$uRoot/src/examples/12_face_sched"; Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'park'))      { $targets += @{ Name = 'face_park';      Src = "$Root\src\examples\13_face_park\build\face_park.bin";   Dir = "$uRoot/src/examples/13_face_park";  Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'calv'))      { $targets += @{ Name = 'cal_v';          Src = "$Root\src\examples\14_cal_v\build\cal_v.bin";           Dir = "$uRoot/src/examples/14_cal_v";      Args = "TC32_PREFIX=$uTc32" } }
if ($Target -in @('all', 'echo')) { $targets += @{ Name = 'uart_echo'; Dir = "$uRoot/src/examples/01_uart_echo"; Args = "TC32_PREFIX=$uTc32" } }

foreach ($t in $targets) {
    Write-Host "`n== 编译 $($t.Name) ==" -ForegroundColor Cyan
    $cleanCmd = ''
    if ($Clean) { $cleanCmd = 'mingw32-make clean >/dev/null 2>&1;' }
    $script = "cd $($t.Dir) && $envLine && $cleanCmd mingw32-make -j4 $($t.Args) EPOCH_ADJ=$EpochAdj TICK_HZ=$TickHz 2>&1"
    & $Bash -lc $script
    if ($LASTEXITCODE -ne 0) { Write-Host "编译失败：$($t.Name)" -ForegroundColor Red; exit $LASTEXITCODE }

    $src = if ($t.Src) { $t.Src } else { Join-Path $Root "src\examples\$($t.Name)\build\$($t.Name).bin" }
    $dst = Join-Path $Root "firmware\$($t.Name).bin"
    if (Test-Path $src) {
        Copy-Item -LiteralPath $src -Destination $dst -Force
        $len = (Get-Item -LiteralPath $dst).Length
        Write-Host ("  -> firmware\{0}.bin  {1} 字节" -f $t.Name, $len) -ForegroundColor Green
    }
}

if ($Python) {
    Write-Host "`n== 固件信息 ==" -ForegroundColor Cyan
    & $Python -B (Join-Path $Root 'tools\tlsr8250_tool.py') inspect (Join-Path $Root 'firmware\ble_epd.bin')
}
Write-Host "`n完成。" -ForegroundColor Green
