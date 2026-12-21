<#
    智慧教室节点 · 运维守护脚本  V2
    ==================================================================
    旧版原样保留在：旧版\board-watchdog-v1-原始版.ps1
    组织方式：上半部分是 v1 原有代码（改过的旧代码用注释块留在原位对照），
              新写的部分集中在文件后半段「V2 新增」，主循环在最后。

    v1 的 bug 与 V2 的改法（每条都能在 logs\watchdog-*.log 里对上号）：

      A. 日志不换天
         v1 启动时算一次 $logFile 就不管了，跨过 0 点继续往昨天的文件里写。
         证据：8-21 12:05 的记录还写在 watchdog-20261220.log 里，而 20261221.log 只有两行。
         修法：每条日志按当天日期取文件，并做 2MB 自动归档。

      B. 串口只会"报案"，不会"修"（本次重点）
         v1 每 10 秒 new 一个 SerialPort，Open 一下就 Close，只判断"能不能打开"，
         从不读写一个字节 —— 而串口真正崩掉的样子是：能打开、但一个字节都没有；
         或者读一下直接抛 IOException。这两种 v1 都判成正常/一句话告警，然后刷屏 716 次。
         修法（串口维护四件事）：
           ① 常开单例：串口打开后一直留着，不再每轮开开关关
             （反复开关会频繁抖 DTR/RTS，CH340 的 DTR 接 GPIO0、RTS 接 EN，容易把板子带进下载模式）；
           ② 心跳检测：板子每秒打印一行 "Temp: ... C"，所以"有没有数据进来"就是活着的证据；
             每轮读一次，读到数据=健康，连续 -SerialIdleLimit 轮没数据=假死；
           ③ 自动自愈（Repair-Serial）：关掉 → 重新找端口（-PortName auto 按 CH340 的
             VID_1A86 自动识别换过号的 COM）→ 等 USB 重新枚举 → 重开 → 重开心跳，最多 3 次；
             30 秒冷却，避免频繁折腾反而把驱动弄乱；
           ④ 救不回来：给了 -AllowUsbReset 就用 pnputil 重启这个 USB 设备（要管理员）。
             被串口监视器占用时只报一次，并列出疑似占用的程序，不刷屏。

      C. 网页检查同样会被 keep-alive 拖死
         证据：12-21 02:xx 起连续 246 次"请求超时"，什么都好不了，重启脚本立刻恢复。
         修法：每次请求新建 HttpClient + Connection: close，失败再立即重试 1 次才判定。

      D. 告警刷屏：同一状态只记一次，之后每 30 轮汇总一次。

      E. 脚本自身会崩：主循环没有 try/catch，一次异常整个守护就没了。修法：整轮兜住。

      F. 复位改为复用已打开的串口（v1 要再开一次，串口被占用时复不了位）。

      G. 新增 -LogDir，方便把日志写到别处做测试；默认端口由 COM4 改为 auto。

    用法：
      .\board-watchdog.ps1                          # 自动找板子串口，每 10 秒一轮
      .\board-watchdog.ps1 -Once                    # 只查一次，自检
      .\board-watchdog.ps1 -PortName COM4 -Interval 5
      .\board-watchdog.ps1 -Ip 172.20.10.8 -FailLimit 3 -SerialIdleLimit 6
      .\board-watchdog.ps1 -AllowReboot              # 网页连续失联时脉冲复位板子
      .\board-watchdog.ps1 -AllowReboot -AllowUsbReset   # 再加 USB 级抢救（管理员运行）
#>

param(
    [string]$Ip        = '172.20.10.14',
    [string]$PortName  = 'auto',          # auto = 自动识别 CH340；也可写死 'COM4'
    [ValidateRange(1, 3600)][int]$Interval = 10,
    [ValidateRange(1, 100)][int]$FailLimit = 3,
    [ValidateRange(1, 100)][int]$SerialIdleLimit = 5,   # 连续几轮读不到数据判串口假死
    [ValidateRange(1200, 921600)][int]$Baud = 115200,
    [ValidateRange(1, 30)][int]$TimeoutSec = 6,
    [switch]$AllowReboot,
    [switch]$AllowUsbReset,
    [switch]$Once,
    [string]$LogDir = ''
)

$ErrorActionPreference = 'Continue'
try { Add-Type -AssemblyName System.Net.Http -ErrorAction Stop } catch { }

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $LogDir) { $LogDir = Join-Path $scriptRoot 'logs' }
if (-not (Test-Path -LiteralPath $LogDir)) { New-Item -ItemType Directory -Path $LogDir -Force | Out-Null }

$script:logDay      = ''
$script:logPath     = ''
$script:logMaxBytes = 2MB
$script:sp          = $null          # 常开的串口对象
$script:port        = $PortName      # 当前实际用的端口名（auto 时会变成 COMx）
$script:lastRepairAt = [datetime]::MinValue
$script:repairCount  = 0

# ==================================================================
#  V1 原版代码（保留对照，已停用）
# ==================================================================
<#
$logFile = Join-Path $logDir ("watchdog-{0}.log" -f (Get-Date -Format 'yyyyMMdd'))   # ← 只在启动时算一次

function Get-SerialStatus-V1 {
    $ports = [System.IO.Ports.SerialPort]::GetPortNames()
    if ($ports -notcontains $PortName) { return 'missing' }
    $sp = $null
    try {
        $sp = New-Object System.IO.Ports.SerialPort($PortName, 115200, 'None', 8, 'One')
        $sp.ReadTimeout = 300
        $sp.DtrEnable = $false
        $sp.RtsEnable = $false
        $sp.Open()
        return 'ok'                       # ← 能打开就算好，从不读写，假死发现不了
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

function Test-Web-V1 {
    $r = Invoke-WebRequest -Uri ("http://{0}/api/state" -f $Ip) -TimeoutSec 6 -UseBasicParsing   # ← keep-alive 会拖死
    return ($r.Content | ConvertFrom-Json)
}
#>

# ==================================================================
#  V2 新增 —— 日志（按天自动切换 + 大小归档）
# ==================================================================
function Get-LogPath {
    $day = Get-Date -Format 'yyyyMMdd'
    if ($day -ne $script:logDay) {
        $script:logDay  = $day
        $script:logPath = Join-Path $LogDir ("watchdog-{0}.log" -f $day)
    }
    return $script:logPath
}

function Write-Log {
    param([string]$Level, [string]$Msg)
    $now = Get-Date
    $ts  = $now.ToString('HH:mm:ss')
    $color = switch ($Level) { 'OK' { 'Green' } 'WARN' { 'Yellow' } 'ERR' { 'Red' } default { 'Gray' } }
    Write-Host ("[{0}] {1}" -f $ts, $Msg) -ForegroundColor $color

    $path = Get-LogPath
    try {
        if ((Test-Path -LiteralPath $path) -and ((Get-Item -LiteralPath $path).Length -gt $script:logMaxBytes)) {
            $bak = [System.IO.Path]::Combine($LogDir, ("watchdog-{0}-{1}.bak.log" -f $script:logDay, $now.ToString('HHmmss')))
            Move-Item -LiteralPath $path -Destination $bak -Force
        }
    } catch { }

    $line = "{0} [{1}] [{2}] {3}" -f $now.ToString('yyyy-MM-dd'), $ts, $Level, $Msg
    try { Add-Content -LiteralPath $path -Value $line -Encoding utf8 } catch { }
}

# ==================================================================
#  V2 新增 —— 网页检查（短连接 + 立即重试）
# ==================================================================
function ConvertTo-WebText {
    param([string]$msg)
    if ($msg -match 'Timeout|timed out|取消|canceled') { return '请求超时：板子在这几秒内没回话（可能正在复位、供电不稳、或离路由器太远）' }
    if ($msg -match 'refused|拒绝|actively')           { return '连接被拒绝：这个 IP 上没有网页服务（板子没跑起来）' }
    if ($msg -match 'unreachable|No route|找不到')     { return '网络不可达：IP 不对，或电脑和板子不在同一个 WiFi' }
    if ($msg -match 'resolve|host')                    { return '地址解析失败：IP 写错了' }
    return $msg
}

function Test-Web {
    param([int]$TimeoutSec = 6)
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $client = $null; $resp = $null
    try {
        $hc = [System.Net.Http.HttpClientHandler]::new()
        $hc.UseProxy = $false
        $hc.AllowAutoRedirect = $false
        $hc.MaxConnectionsPerServer = 1
        $client = [System.Net.Http.HttpClient]::new($hc)
        $client.Timeout = [TimeSpan]::FromSeconds($TimeoutSec)

        $req = [System.Net.Http.HttpRequestMessage]::new([System.Net.Http.HttpMethod]::Get, ("http://{0}/api/state" -f $Ip))
        $req.Headers.ConnectionClose = $true          # 关键：不复用连接，ESP8266 才不会被拖死
        $resp = $client.SendAsync($req).GetAwaiter().GetResult()
        $body = $resp.Content.ReadAsStringAsync().GetAwaiter().GetResult()
        $sw.Stop()

        if (-not $resp.IsSuccessStatusCode) {
            return [pscustomobject]@{ Ok = $false; Ms = [int]$sw.ElapsedMilliseconds; State = $null; Err = ("HTTP {0}" -f [int]$resp.StatusCode) }
        }
        $j = $body | ConvertFrom-Json -ErrorAction Stop
        return [pscustomobject]@{ Ok = $true; Ms = [int]$sw.ElapsedMilliseconds; State = $j; Err = '' }
    } catch {
        $sw.Stop()
        $msg = $_.Exception.Message
        if ($_.Exception.InnerException) { $msg = $msg + ' ' + $_.Exception.InnerException.Message }
        return [pscustomobject]@{ Ok = $false; Ms = [int]$sw.ElapsedMilliseconds; State = $null; Err = (ConvertTo-WebText $msg) }
    } finally {
        if ($resp)   { try { $resp.Dispose() }   catch { } }
        if ($client) { try { $client.Dispose() } catch { } }
    }
}

# ==================================================================
#  V2 新增 —— 串口：找端口 / 开关 / 心跳 / 自愈
# ==================================================================
function Get-PortList { return @([System.IO.Ports.SerialPort]::GetPortNames()) }

# 按 USB 转串口芯片的 VID 找板子端口（CH340=1A86, CP210x=10C4, FTDI=0403, Arduino=2341）
function Find-BoardPort {
    try {
        $dev = Get-CimInstance -ClassName Win32_PnPEntity -ErrorAction Stop |
               Where-Object { $_.Name -match '\(COM\d+\)' -and $_.DeviceID -match 'VID_1A86|VID_10C4|VID_0403|VID_2341' } |
               Select-Object -First 1
        if ($dev -and $dev.Name -match '\((COM\d+)\)') { return $matches[1] }
    } catch { }
    $all = Get-PortList
    if ($all.Count -eq 1) { return $all[0] }      # 只有一路串口时就直接用它
    return $null
}

function Close-Port {
    if ($script:sp) {
        try { if ($script:sp.IsOpen) { $script:sp.Close() } } catch { }
        try { $script:sp.Dispose() } catch { }
    }
    $script:sp = $null
}

function Open-Port {
    param([string]$Name)
    $sp = [System.IO.Ports.SerialPort]::new($Name, $Baud, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
    $sp.ReadTimeout   = 500
    $sp.WriteTimeout  = 500
    $sp.DtrEnable     = $false     # DTR 接 GPIO0：保持高，别把板子弄进下载模式
    $sp.RtsEnable     = $false     # RTS 接 EN：保持高，别一直按着复位
    $sp.NewLine       = "`n"
    $sp.Open()
    try { $sp.DiscardInBuffer(); $sp.DiscardOutBuffer() } catch { }
    return $sp
}

# 串口转成一句人话
function ConvertTo-SerialText {
    param([string]$s)
    switch ($s) {
        'ok'      { '正常（能收到板子数据）' }
        'silent'  { '打得开但收不到任何数据（板子死机 / 没上电 / 线只通了电没通数据）' }
        'crashed' { '读写出错，驱动或 USB 层崩了' }
        'missing' { '系统里找不到这个串口（USB 掉线 / 驱动没加载 / 换了根线）' }
        'busy'    { '被其他程序占用（串口监视器 / 串口助手 / 正在烧录）' }
        'released' { '让给 Arduino IDE 了（烧录/监视器结束后自动接管）' }
        default   { '打开失败（驱动或权限问题）' }
    }
}

# 占用串口的嫌疑程序（只报线索，不动手杀）
function Get-OccupierHint {
    $keys = @('arduino', 'putty', 'xshell', 'securecrt', 'mobaxterm', 'comassistant', 'sscom', 'vofa', 'platformio', 'mixly', 'serial')
    $hits = @()
    foreach ($p in (Get-Process -ErrorAction SilentlyContinue)) {
        $n = $p.ProcessName.ToLower()
        foreach ($k in $keys) { if ($n -like "*$k*") { $hits += $p.ProcessName; break } }
    }
    if ($hits.Count -gt 0) {
        return ('疑似占用：' + (($hits | Select-Object -Unique) -join '、') + '（关掉它的串口监视器/串口助手即可）')
    }
    return ''
}

# 是否有人在烧录 / 开串口监视器：这时候主动让出串口，别跟 Arduino IDE 抢
function Get-UploaderName {
    $keys = @('arduino', 'arduino-cli', 'platformio', 'mixly', 'esptool', 'avrdude')
    foreach ($p in (Get-Process -ErrorAction SilentlyContinue)) {
        $n = $p.ProcessName.ToLower()
        foreach ($k in $keys) { if ($n -like "*$k*") { return $p.ProcessName } }
    }
    return $null
}

# 一轮串口检查：先用心跳判断常开的串口，没开就去打开
function Invoke-SerialCheck {
    if ($script:sp) {
        $sp = $script:sp
        $open = $false
        try { $open = $sp.IsOpen } catch { $open = $false }
        if ($open) {
            try {
                $n = $sp.BytesToRead
                if ($n -le 0) { Start-Sleep -Milliseconds 1200; $n = $sp.BytesToRead }   # 板子 1 秒打一行，等一下
                if ($n -gt 0) {
                    $txt = $sp.ReadExisting()
                    return [pscustomobject]@{ State = 'ok'; Detail = $script:port; Data = $txt.Trim() }
                }
                return [pscustomobject]@{ State = 'silent'; Detail = $script:port; Data = '' }
            } catch {
                $msg = $_.Exception.Message
                Close-Port
                return [pscustomobject]@{ State = 'crashed'; Detail = $msg; Data = '' }
            }
        }
        Close-Port     # IsOpen 变 false：对象已经废了，重建
    }

    # 没开着 -> 找端口
    if ($PortName -eq 'auto' -or -not $script:port -or $script:port -eq 'auto') {
        $found = Find-BoardPort
        if ($found) { $script:port = $found }
        elseif ($PortName -eq 'auto') { $script:port = $null }
    } else {
        $script:port = $PortName
    }
    if (-not $script:port) {
        return [pscustomobject]@{ State = 'missing'; Detail = '没识别到任何板子串口'; Data = '' }
    }
    if ((Get-PortList) -notcontains $script:port) {
        return [pscustomobject]@{ State = 'missing'; Detail = $script:port; Data = '' }
    }

    try {
        $script:sp = Open-Port $script:port
        Start-Sleep -Milliseconds 1200
        $txt = ''
        try { if ($script:sp.BytesToRead -gt 0) { $txt = $script:sp.ReadExisting() } } catch { }
        return [pscustomobject]@{ State = 'ok'; Detail = $script:port; Data = $txt.Trim() }
    } catch {
        $msg = $_.Exception.Message
        Close-Port
        if ($msg -match 'denied|拒绝|used|占用|busy') { return [pscustomobject]@{ State = 'busy'; Detail = $msg; Data = '' } }
        return [pscustomobject]@{ State = 'error'; Detail = $msg; Data = '' }
    }
}

# 串口自愈：关 -> 重新识别 -> 等枚举 -> 重开，最多 3 次；仍不行可选 USB 级重启
function Repair-Serial {
    param([string]$Reason)

    $cool = ((Get-Date) - $script:lastRepairAt).TotalSeconds
    if ($cool -lt 30) {
        Write-Log 'INFO' ("串口自愈冷却中（{0:N0} 秒后可再试），本次不重复折腾" -f (30 - $cool))
        return $false
    }
    $script:lastRepairAt = Get-Date
    $script:repairCount++

    Write-Log 'WARN' ("串口自愈开始：{0}" -f $Reason)
    Close-Port
    Start-Sleep -Milliseconds 300

    for ($i = 1; $i -le 3; $i++) {
        if ($PortName -eq 'auto') {
            $found = Find-BoardPort
            if ($found -and $found -ne $script:port) {
                Write-Log 'INFO' ("重新识别到串口：{0} -> {1}" -f $script:port, $found)
                $script:port = $found
            }
        }
        if ($script:port -and ((Get-PortList) -contains $script:port)) {
            try {
                $script:sp = Open-Port $script:port
                Write-Log 'OK' ("串口自愈成功：{0} 已重新打开（第 {1} 次尝试）" -f $script:port, $i)
                return $true
            } catch {
                Write-Log 'WARN' ("第 {0} 次重开 {1} 失败：{2}" -f $i, $script:port, $_.Exception.Message)
            }
        } else {
            Write-Log 'WARN' ("第 {0} 次：{1} 还没出现在系统里，等 USB 重新枚举…" -f $i, $(if ($script:port) { $script:port } else { '板子串口' }))
        }
        if ($i -lt 3) { Start-Sleep -Seconds 2 }
    }

    if ($AllowUsbReset) {
        Write-Log 'WARN' '重开仍失败，尝试重启这个 USB 串口设备（需要管理员权限）…'
        if (Reset-UsbDevice) {
            Start-Sleep -Seconds 4
            if ($PortName -eq 'auto') { $f = Find-BoardPort; if ($f) { $script:port = $f } }
            try {
                $script:sp = Open-Port $script:port
                Write-Log 'OK' ("USB 复位后串口 {0} 已恢复" -f $script:port)
                return $true
            } catch {
                Write-Log 'ERR' ("USB 复位后仍打不开：{0}" -f $_.Exception.Message)
            }
        }
    } else {
        Write-Log 'ERR' '串口无法自愈。按顺序查：换 USB 口/换数据线 → 设备管理器看 CH340 有没有黄色感叹号 → 加 -AllowUsbReset 用管理员重跑'
    }
    return $false
}

# USB 级抢救：让 Windows 把这个 USB 设备拔插一次（等价于手动拔插）
function Reset-UsbDevice {
    try {
        $dev = Get-CimInstance -ClassName Win32_PnPEntity -ErrorAction Stop |
               Where-Object { $_.Name -match 'COM\d+' -and $_.DeviceID -match 'VID_1A86|VID_10C4|VID_0403' } |
               Select-Object -First 1
        if (-not $dev) { Write-Log 'WARN' '没找到 CH340/CP210x 设备，跳过 USB 复位'; return $false }
        Write-Log 'INFO' ("重启 USB 设备：{0}" -f $dev.Name)
        $out = & pnputil.exe /restart-device "$($dev.DeviceID)" 2>&1
        Write-Log 'INFO' ("pnputil 返回：{0}" -f (($out | Out-String).Trim()))
        return $true
    } catch {
        Write-Log 'ERR' ("USB 复位失败（多半不是管理员）：{0}" -f $_.Exception.Message)
        return $false
    }
}

# 脉冲复位板子：复用已经打开的串口，不再另开一个（串口被占时也能复位）
function Reset-Board {
    if (-not ($script:sp -and $script:sp.IsOpen)) {
        Write-Log 'ERR' '复位需要串口处于打开状态，但当前串口没开'
        return $false
    }
    try {
        $sp = $script:sp
        $sp.DtrEnable = $false         # GPIO0 保持高 -> 复位后进正常运行
        $sp.RtsEnable = $true          # 拉低 EN -> 复位
        Start-Sleep -Milliseconds 250
        $sp.RtsEnable = $false         # 释放 -> 正常启动
        Start-Sleep -Milliseconds 200
        try { $sp.DiscardInBuffer() } catch { }
        return $true
    } catch {
        Write-Log 'ERR' ("复位失败：{0}" -f $_.Exception.Message)
        return $false
    }
}

# ==================================================================
#  V2 主循环
# ==================================================================
$mode = if ($Once) { '单次检查' } else { ("持续守护，每 {0} 秒一轮" -f $Interval) }
Write-Log 'INFO' ("=== 守护 V2 启动（{0}） ===" -f $mode)
Write-Log 'INFO' ("目标 http://{0}/  串口 {1}（{2}bps）  失败阈值 {3}  串口假死阈值 {4} 轮  自动复位 {5}  USB 抢救 {6}" -f `
    $Ip, $PortName, $Baud, $FailLimit, $SerialIdleLimit,
    $(if ($AllowReboot) { '开' } else { '关' }), $(if ($AllowUsbReset) { '开' } else { '关' }))

$cycle = 0
$webFail = 0; $webOk = 0; $webBad = 0
$serIdle = 0; $serState = 'unknown'

try {
    while ($true) {
        $cycle++
        try {
            # ---------------- 网页 ----------------
            $w = Test-Web -TimeoutSec $TimeoutSec
            # 失败且是"快速失败"（连接被拒/不可达，不是真超时）时立即重试 1 次，滤掉瞬时抖动；
            # 真超时就不重试了，否则一轮要等两个超时，守护节奏会被拖长
            if (-not $w.Ok -and $w.Ms -lt ($TimeoutSec * 1000 - 500)) { $w = Test-Web -TimeoutSec $TimeoutSec }

            if ($w.Ok) {
                $webOk++
                if ($webFail -ge $FailLimit) { Write-Log 'OK' ("网页已恢复响应（{0}ms）" -f $w.Ms) }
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
                $webFail++; $webBad++
                # 只在第 1 次、到阈值、以及每 30 次时记一条，避免刷屏
                if ($webFail -eq 1 -or $webFail -eq $FailLimit -or ($webFail % 30 -eq 0)) {
                    Write-Log 'WARN' ("网页无响应（连续 {0} 次）：{1}" -f $webFail, $w.Err)
                }
            }

            # ---------------- 串口（维护重点） ----------------
            $up = Get-UploaderName
            if ($up) {
                # 有人在烧录/开监视器：主动让出串口，避免抢占导致烧录失败
                if ($serState -ne 'released') {
                    Write-Log 'WARN' ("检测到 {0} 在运行，先让出串口（烧录/监视器结束后自动接管）" -f $up)
                    Close-Port
                    $serState = 'released'
                }
                $s = [pscustomobject]@{ State = 'released'; Detail = ''; Data = '' }
            }
            else {
                $s = Invoke-SerialCheck
            }
            switch ($s.State) {
                'ok' {
                    $serIdle = 0
                    if ($serState -ne 'ok') {
                        Write-Log 'OK' ("串口 {0} 正常（收到 {1} 字节数据）" -f $script:port, $s.Data.Length)
                    }
                    $serState = 'ok'
                    if ($Once) {
                        $one = if ($s.Data) { $s.Data -replace "`r?`n", ' / ' } else { '(这 1.2 秒内没有新行，属正常)  ' }
                        Write-Log 'INFO' ("串口 {0} 心跳：{1}" -f $script:port, $one)
                    }
                }
                'released' {
                    # 主动让给 Arduino IDE / 烧录工具，本轮不碰串口，也不告警
                    $serIdle = 0
                }
                'silent' {
                    $serIdle++
                    if ($serState -ne 'silent') {
                        Write-Log 'WARN' ("串口 {0} 打得开但没数据（{1}/{2}）：板子可能死机或没上电" -f $script:port, $serIdle, $SerialIdleLimit)
                    } elseif ($serIdle -eq $SerialIdleLimit) {
                        Write-Log 'WARN' ("串口 {0} 连续 {1} 轮无数据" -f $script:port, $serIdle)
                    }
                    $serState = 'silent'
                    if ($serIdle -ge $SerialIdleLimit) {
                        [void](Repair-Serial ("连续 {0} 轮读不到数据" -f $serIdle))
                        $serIdle = 0
                    }
                }
                'crashed' {
                    $serState = 'crashed'
                    Write-Log 'ERR' ("串口崩溃（读写出错）：{0}" -f $s.Detail)
                    [void](Repair-Serial ("读写出错：" + $s.Detail))
                    $serIdle = 0
                }
                'missing' {
                    if ($serState -ne 'missing') {
                        Write-Log 'WARN' ("系统里找不到串口（{0}）：USB 掉线 / 驱动没加载 / 换了根线" -f $s.Detail)
                    }
                    $serState = 'missing'
                    [void](Repair-Serial ("串口消失：" + $s.Detail))
                    $serIdle = 0
                }
                'busy' {
                    if ($serState -ne 'busy') {
                        $hint = Get-OccupierHint
                        Write-Log 'WARN' ("串口 {0} 被占用：{1}{2}" -f $script:port, $s.Detail, $(if ($hint) { " | $hint" } else { '' }))
                    } elseif ($cycle % 30 -eq 0) {
                        Write-Log 'WARN' ("串口 {0} 仍被占用（自愈无效，需要人工关掉占用程序）" -f $script:port)
                    }
                    $serState = 'busy'
                }
                default {
                    if ($serState -ne 'error') { Write-Log 'ERR' ("串口打开失败：{0}" -f $s.Detail) }
                    $serState = 'error'
                    [void](Repair-Serial ("打开失败：" + $s.Detail))
                    $serIdle = 0
                }
            }

            # ---------------- 网页挂了：用串口复位板子 ----------------
            if ($webFail -ge $FailLimit) {
                if ($AllowReboot) {
                    if ($serState -eq 'ok') {
                        Write-Log 'WARN' ("网页连续 {0} 次无响应，用串口脉冲复位板子…" -f $webFail)
                        if (Reset-Board) {
                            Write-Log 'INFO' '已发出复位，等 10 秒复查'
                            Start-Sleep -Seconds 10
                            $serIdle = 0
                            $w2 = Test-Web -TimeoutSec $TimeoutSec
                            if ($w2.Ok) { Write-Log 'OK' '复位后网页已恢复'; $webFail = 0 }
                            else        { Write-Log 'ERR' '复位后网页仍未恢复：查供电、接线、热点名、静态 IP' }
                        }
                    }
                    elseif ($serState -eq 'released') {
                        if ($webFail -eq $FailLimit) {
                            Write-Log 'WARN' '网页无响应，但串口正让给 Arduino IDE，本轮不复位（关掉 IDE 后自动接管再复位）'
                        }
                    }
                    elseif ($webFail -eq $FailLimit -or ($webFail % 60 -eq 0)) {
                        Write-Log 'ERR' ("网页无响应，串口也不可用（{0}），没法复位 —— 先把串口弄通" -f (ConvertTo-SerialText $serState))
                    }
                }
                elseif ($webFail -eq $FailLimit -or ($webFail % 60 -eq 0)) {
                    Write-Log 'ERR' '网页持续无响应（未开 -AllowReboot，不自动复位）。建议检查：板子是否断电、热点是否改名、IP 是否还是这个'
                }
            }
        }
        catch {
            Write-Log 'ERR' ("本轮异常，守护继续：{0}" -f $_.Exception.Message)
        }

        if ($Once) { break }
        Start-Sleep -Seconds $Interval
    }
}
finally {
    if ($Once) {
        Write-Log 'INFO' ("单次检查结束：网页成功 {0} / 失败 {1}；串口状态「{2}」；本次自愈 {3} 次" -f `
            $webOk, $webBad, (ConvertTo-SerialText $serState), $script:repairCount)
        Write-Log 'INFO' ("日志文件：{0}" -f (Get-LogPath))
    }
    Close-Port
    Write-Log 'INFO' '=== 守护退出，串口已释放 ==='
}
