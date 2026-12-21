<#
    智慧教室节点 · 运维守护脚本（独立运行，不修改板子固件）
    ------------------------------------------------------------------
    它每 N 秒做两件事：
      1) 访问 http://<板子IP>/api/state ，确认网页服务器还活着，并记下温湿度/信号
      2) 检查串口（默认 COM4）是否还在、是否被别的程序占着
    连续失败到阈值时可以自动“脉冲复位”板子（需加 -AllowReboot 开关，默认不会乱复位）。

    用法（单位都是秒）：
      .\board-watchdog.ps1                     # 默认：172.20.10.14 / COM4 / 每 10 秒查一次
      .\board-watchdog.ps1 -Once               # 只查一次，用来验证环境是否正常
      .\board-watchdog.ps1 -Ip 172.20.10.8 -PortName COM4 -Interval 5
      .\board-watchdog.ps1 -AllowReboot        # 网页连续失联时自动复位板子
      .\board-watchdog.ps1 -Interval 15 -FailLimit 3

    退出：Ctrl + C
#>

param(
    [string]$Ip        = '172.20.10.14',   # 板子的固定 IP
    [string]$PortName  = 'COM4',           # CH340 串口
    [int]$Interval     = 10,               # 轮询间隔（秒）
    [int]$FailLimit    = 3,                # 连续失败多少次判定为“挂了”
    [switch]$AllowReboot,                  # 允许脚本脉冲复位板子
    [switch]$Once                          # 只检查一轮就退出
)

$ErrorActionPreference = 'Continue'

# ---------------- 日志 ----------------
$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$logDir = Join-Path $scriptRoot 'logs'
if (-not (Test-Path -LiteralPath $logDir)) { New-Item -ItemType Directory -Path $logDir -Force | Out-Null }
$logFile = Join-Path $logDir ("watchdog-{0}.log" -f (Get-Date -Format 'yyyyMMdd'))

function Write-Log {
    param([string]$Level, [string]$Msg)
    $ts = Get-Date -Format 'HH:mm:ss'
    switch ($Level) {
        'OK'    { Write-Host ("[{0}] {1}" -f $ts, $Msg) -ForegroundColor Green }
        'WARN'  { Write-Host ("[{0}] {1}" -f $ts, $Msg) -ForegroundColor Yellow }
        'ERR'   { Write-Host ("[{0}] {1}" -f $ts, $Msg) -ForegroundColor Red }
        default { Write-Host ("[{0}] {1}" -f $ts, $Msg) -ForegroundColor Gray }
    }
    $line = "{0} [{1}] {2}" -f (Get-Date -Format 'yyyy-MM-dd'), $ts, $Msg
    try { Add-Content -LiteralPath $logFile -Value $line -Encoding utf8 } catch { }
}

# ---------------- 检查：网页 ----------------
function ConvertTo-WebText {
    param([string]$msg)
    if ($msg -match 'Timeout|timed out|取消') { return '请求超时：板子在这几秒内没回话（可能正在复位、供电不稳、或离路由器太远）' }
    if ($msg -match 'refused|拒绝')            { return '连接被拒绝：这个 IP 上没有网页服务（板子没跑起来）' }
    if ($msg -match 'unreachable|No route|找不到') { return '网络不可达：IP 不对，或电脑和板子不在同一个 WiFi' }
    if ($msg -match 'resolve|host')            { return '地址解析失败：IP 写错了' }
    return $msg
}

function Test-Web {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    try {
        $r = Invoke-WebRequest -Uri ("http://{0}/api/state" -f $Ip) -TimeoutSec 6 -UseBasicParsing
        $sw.Stop()
        $j = $r.Content | ConvertFrom-Json
        return [pscustomobject]@{ Ok = $true; Ms = [int]$sw.ElapsedMilliseconds; State = $j; Err = '' }
    } catch {
        $sw.Stop()
        return [pscustomobject]@{ Ok = $false; Ms = [int]$sw.ElapsedMilliseconds; State = $null; Err = (ConvertTo-WebText $_.Exception.Message) }
    }
}

# ---------------- 检查：串口 ----------------
function Get-SerialStatus {
    $ports = [System.IO.Ports.SerialPort]::GetPortNames()
    if ($ports -notcontains $PortName) { return 'missing' }
    $sp = $null
    try {
        $sp = New-Object System.IO.Ports.SerialPort($PortName, 115200, 'None', 8, 'One')
        $sp.ReadTimeout = 300
        $sp.DtrEnable = $false      # 不要去碰 DTR/RTS，避免把板子弄进下载模式
        $sp.RtsEnable = $false
        $sp.Open()
        return 'ok'
    } catch {
        $msg = $_.Exception.Message
        if ($msg -match 'denied|拒绝|used|占用|busy') { return 'busy' }
        return 'error'
    } finally {
        if ($sp) {
            try { if ($sp.IsOpen) { $sp.Close() } } catch { }
            try { $sp.Dispose() } catch { }
        }
    }
}

function ConvertTo-SerialText {
    param([string]$s)
    switch ($s) {
        'ok'      { '可打开' }
        'missing' { '系统里找不到该串口（USB 掉线 / 驱动没加载 / 换了根线）' }
        'busy'    {
            $hint = ''
            if (Get-Process -Name 'Arduino IDE' -ErrorAction SilentlyContinue) {
                $hint = ' —— 检测到 Arduino IDE 正在运行，多半是它的串口监视器占着，按 Ctrl+Shift+M 关掉即可'
            }
            '被其他程序占用（串口监视器 / 串口助手 / 正在烧录）' + $hint
        }
        default   { '打开失败（驱动或权限问题）' }
    }
}

function ConvertTo-SerialShort {
    param([string]$s)
    switch ($s) {
        'ok'      { '正常' }
        'missing' { '串口不存在' }
        'busy'    { '串口被占用' }
        default   { '串口打不开' }
    }
}

# ---------------- 动作：脉冲复位板子 ----------------
function Reset-Board {
    $sp = $null
    try {
        $sp = New-Object System.IO.Ports.SerialPort($PortName, 115200, 'None', 8, 'One')
        $sp.DtrEnable = $false          # GPIO0 保持高 -> 复位后进入正常运行
        $sp.RtsEnable = $false
        $sp.Open()
        Start-Sleep -Milliseconds 200
        $sp.RtsEnable = $true           # 拉低 EN，复位
        Start-Sleep -Milliseconds 250
        $sp.RtsEnable = $false          # 释放，正常启动
        Start-Sleep -Milliseconds 200
        return $true
    } catch {
        Write-Log 'ERR' ("复位失败：{0}" -f $_.Exception.Message)
        return $false
    } finally {
        if ($sp) {
            try { if ($sp.IsOpen) { $sp.Close() } } catch { }
            try { $sp.Dispose() } catch { }
        }
    }
}

# ---------------- 主循环 ----------------
$mode = if ($Once) { '单次检查' } else { ("持续守护，每 {0} 秒一轮" -f $Interval) }
Write-Log 'INFO' ("=== 守护启动（{0}） ===" -f $mode)
Write-Log 'INFO' ("目标：http://{0}/  串口：{1}  失败阈值：{2} 次  自动复位：{3}" -f $Ip, $PortName, $FailLimit, $(if ($AllowReboot) { '开' } else { '关' }))

$webFail = 0
$serFail = 0
$cycle   = 0
$statWeb = 0
$statWebFail = 0

while ($true) {
    $cycle++

    # --- 网页 ---
    $w = Test-Web
    if ($w.Ok) {
        $statWeb++
        if ($webFail -ge $FailLimit) { Write-Log 'OK' '网页已恢复响应' }
        $webFail = 0
        $st = $w.State
        $slow = if ($w.Ms -gt 3000) { '  ← 响应偏慢' } else { '' }
        if ($Once -or ($cycle % 6 -eq 1)) {
            $fan  = if ($st.fan  -eq 1) { '开' } else { '关' }
            $lamp = if ($st.lamp -eq 1) { '开' } else { '关' }
            Write-Log 'OK' ("网页正常 {0}ms | 温度 {1}℃ 湿度 {2}% 光照 {3} | 风扇 {4} 灯 {5} | 信号 {6}dBm{7}" -f `
                $w.Ms, $st.temp, $st.hum, $st.light, $fan, $lamp, $st.rssi, $slow)
        }
    } else {
        $statWebFail++
        $webFail++
        Write-Log 'WARN' ("网页无响应（连续 {0} 次）：{1}" -f $webFail, $w.Err)
    }

    # --- 串口 ---
    $sStat = Get-SerialStatus
    if ($sStat -eq 'ok') {
        if ($serFail -gt 0) { Write-Log 'OK' ("串口 {0} 恢复正常" -f $PortName) }
        $serFail = 0
    } else {
        $serFail++
        Write-Log 'WARN' ("串口 {0} 异常（连续 {1} 次）：{2}" -f $PortName, $serFail, (ConvertTo-SerialText $sStat))
    }

    # --- 自动复位 ---
    if ($webFail -ge $FailLimit) {
        if ($AllowReboot -and $sStat -eq 'ok') {
            Write-Log 'WARN' ("网页连续 {0} 次无响应，尝试脉冲复位板子…" -f $webFail)
            if (Reset-Board) {
                Write-Log 'INFO' '已发出复位，等待 10 秒后复查'
                Start-Sleep -Seconds 10
                $w2 = Test-Web
                if ($w2.Ok) { Write-Log 'OK' '复位后网页恢复'; $webFail = 0 } else { Write-Log 'ERR' '复位后仍未恢复，请检查供电与接线' }
            }
        } elseif (-not $AllowReboot) {
            Write-Log 'ERR' '网页持续无响应（未开启 -AllowReboot，不自动复位）。建议检查：板子是否断电、热点是否改名、IP 是否仍是这个'
        } elseif ($sStat -ne 'ok') {
            Write-Log 'ERR' ("网页无响应，串口也不可用（{0}），无法复位 —— 先解决串口：关掉串口监视器、重新插拔 USB" -f (ConvertTo-SerialShort $sStat))
        }
    }

    if ($Once) { break }
    Start-Sleep -Seconds $Interval
}

if ($Once) {
    Write-Log 'INFO' ("单次检查结束：网页成功 {0} 次 / 失败 {1} 次" -f $statWeb, $statWebFail)
    Write-Log 'INFO' ("日志文件：{0}" -f $logFile)
}
