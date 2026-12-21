<#
    智慧教室节点 · 数据采集器（独立运行，不修改板子固件）
    ------------------------------------------------------------------
    每隔 N 秒（默认 60 秒）访问一次 http://<板子IP>/api/state ：
        · 设备在线  -> 记一行：时间 / 温度 / 湿度 / 光照 / 亮度百分比 / 风扇 / 灯 / 信号
        · 设备离线  -> 也记一行，状态写“离线”并注明原因，方便你回头看出什么时候掉过线
    数据存成 CSV（UTF-8 带 BOM），Excel / WPS 双击就能打开，可直接拉折线图。

    用法：
      .\采集器.ps1                   # 每 60 秒采一次，Ctrl+C 停止
      .\采集器.ps1 -Interval 10      # 每 10 秒采一次（演示、写报告用）
      .\采集器.ps1 -Once             # 只采一次，验证能不能连上
      .\采集器.ps1 -SkipOffline      # 离线时不写行，只记在线数据
      .\采集器.ps1 -Ip 172.20.10.8 -Interval 30

    输出：本文件夹下 数据\采集-YYYY-MM-DD.csv（每天一个文件，自动换）
#>

param(
    [string]$Ip = '172.20.10.14',
    [int]$Interval = 60,
    [string]$OutDir = '',
    [double]$Minutes = 0,
    [switch]$SkipOffline,
    [switch]$Once
)

$ErrorActionPreference = 'Continue'

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path $scriptRoot '数据' }
if (-not (Test-Path -LiteralPath $OutDir)) { New-Item -ItemType Directory -Path $OutDir -Force | Out-Null }

$Header = '时间,温度(℃),湿度(%),光照(0-1023),亮度(%),风扇,灯,风扇模式,灯模式,信号(dBm),状态'

function Get-CsvPath {
    return (Join-Path $OutDir ("采集-{0}.csv" -f (Get-Date -Format 'yyyy-MM-dd')))
}

function Ensure-Csv {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) {
        # 带 BOM 建文件，Excel 才不会把中文表头显示成乱码
        [System.IO.File]::WriteAllText($Path, ($Header + "`r`n"), (New-Object System.Text.UTF8Encoding($true)))
    }
}

function Add-Row {
    param([string]$Path, [string]$Row)
    # 追加时不带 BOM，避免文件中间冒出乱码字符
    try {
        [System.IO.File]::AppendAllText($Path, ($Row + "`r`n"), (New-Object System.Text.UTF8Encoding($false)))
        return $true
    } catch {
        # 典型原因：这个 csv 正在 Excel / WPS 里打开着，被独占锁住了
        Write-Host ("   ⚠ 写不进表格：文件可能正被 Excel / WPS 打开占用。这一行没记下来。" ) -ForegroundColor Red
        Write-Host ("     处理办法：把表格关掉，采集会自动继续写。" ) -ForegroundColor Red
        return $false
    }
}

function Read-State {
    try {
        $r = Invoke-WebRequest -Uri ("http://{0}/api/state" -f $Ip) -TimeoutSec 5 -UseBasicParsing
        $j = $r.Content | ConvertFrom-Json
        return [pscustomobject]@{ Ok = $true; S = $j; Err = '' }
    } catch {
        $msg = $_.Exception.Message
        if ($msg -match 'Timeout|timed out|取消')      { $msg = '超时无响应' }
        elseif ($msg -match 'refused|拒绝')            { $msg = '连接被拒绝' }
        elseif ($msg -match 'unreachable|No route')    { $msg = '网络不可达' }
        return [pscustomobject]@{ Ok = $false; S = $null; Err = $msg }
    }
}

function Fmt {
    param($v, [string]$f)
    if ($null -eq $v) { return '' }
    return ([double]$v).ToString($f)
}

# ---------------- 主流程 ----------------
Write-Host ("=== 数据采集开始：http://{0}/  间隔 {1} 秒 ===" -f $Ip, $Interval) -ForegroundColor Cyan
Write-Host ("输出目录：{0}" -f $OutDir) -ForegroundColor Gray
Write-Host "按 Ctrl+C 停止（会打印本轮统计）" -ForegroundColor Gray
Write-Host ""

$n = 0; $nOk = 0; $nLost = 0; $sumT = 0.0; $sumH = 0.0; $first = $null; $last = $null; $lastCsv = ''
$startTime = Get-Date
if ($Minutes -gt 0) {
    Write-Host ("自动运行 {0} 分钟后停止" -f $Minutes) -ForegroundColor Gray
}

try {
    while ($true) {
        $csv = Get-CsvPath
        Ensure-Csv -Path $csv
        $lastCsv = $csv

        $st = Read-State
        $now = Get-Date
        $ts = $now.ToString('yyyy-MM-dd HH:mm:ss')
        $n++

        if ($st.Ok) {
            $j = $st.S
            $nOk++
            if ($null -eq $first) { $first = $now }
            $last = $now
            $sumT += [double]$j.temp
            $sumH += [double]$j.hum

            $bright = [math]::Round(([double]$j.light / 1023.0) * 100, 1)
            if ($bright -gt 100) { $bright = 100 }   # ADC 读数偶尔会到 1024，百分比封顶 100
            $fanTxt  = if ($j.fan  -eq 1) { '开' } else { '关' }
            $lampTxt = if ($j.lamp -eq 1) { '开' } else { '关' }
            $fanMode  = if ($j.fanMode  -eq 1) { '手动' } else { '自动' }
            $lampMode = if ($j.lampMode -eq 1) { '手动' } else { '自动' }

            $row = '{0},{1},{2},{3},{4},{5},{6},{7},{8},{9},在线' -f `
                $ts, (Fmt $j.temp '0.0'), (Fmt $j.hum '0.0'), $j.light, $bright,
                $fanTxt, $lampTxt, $fanMode, $lampMode, $j.rssi
            $wrote = Add-Row -Path $csv -Row $row
            if (-not $wrote) { $nLost++ }

            Write-Host ("[{0}] 温度 {1}℃  湿度 {2}%  光照 {3}（{4}%）  风扇 {5}  灯 {6}  信号 {7}dBm" -f `
                $now.ToString('HH:mm:ss'), (Fmt $j.temp '0.0'), (Fmt $j.hum '0.0'), $j.light, $bright, $fanTxt, $lampTxt, $j.rssi) -ForegroundColor Green
        } else {
            if (-not $SkipOffline) {
                $row = '{0},,,,,,,,,,离线：{1}' -f $ts, $st.Err
                $wrote = Add-Row -Path $csv -Row $row
                if (-not $wrote) { $nLost++ }
            }
            Write-Host ("[{0}] 设备未连接：{1}" -f $now.ToString('HH:mm:ss'), $st.Err) -ForegroundColor Yellow
        }

        if ($Once) { break }
        if ($Minutes -gt 0 -and ((Get-Date) - $startTime).TotalMinutes -ge $Minutes) {
            Write-Host ("已运行 {0} 分钟，自动停止" -f $Minutes) -ForegroundColor Gray
            break
        }
        Start-Sleep -Seconds $Interval
    }
}
finally {
    Write-Host ""
    Write-Host "=== 本轮统计 ===" -ForegroundColor Cyan
    Write-Host ("采样次数：{0}   在线：{1}   离线：{2}" -f $n, $nOk, ($n - $nOk))
    if ($nLost -gt 0) {
        Write-Host ("其中有 {0} 条因为表格被 Excel/WPS 占着没写进去（想看完整数据，采集时别打开表格）" -f $nLost) -ForegroundColor Yellow
    }
    if ($nOk -gt 0) {
        Write-Host ("平均温度：{0}℃   平均湿度：{1}%" -f ([math]::Round($sumT / $nOk, 1)), ([math]::Round($sumH / $nOk, 1)))
        if ($first -and $last) {
            Write-Host ("在线时段：{0} ~ {1}" -f $first.ToString('HH:mm:ss'), $last.ToString('HH:mm:ss'))
        }
    }
    if ($lastCsv) { Write-Host ("数据文件：{0}" -f $lastCsv) -ForegroundColor Gray }
}
