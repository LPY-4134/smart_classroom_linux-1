(function () {
  'use strict';

  /* ================= 主题色（全部来自 CSS 变量） ================= */
  var css = getComputedStyle(document.documentElement);
  function v(name) { return css.getPropertyValue(name).trim(); }
  var C = {
    accent: v('--accent'),
    accent2: v('--accent2'),
    accent3: v('--accent3'),
    danger: v('--danger'),
    ink: v('--ink'),
    muted: v('--muted'),
    rule: v('--rule'),
    bg2: v('--bg2')
  };
  function rgba(hex, a) {
    var h = hex.replace('#', '');
    if (h.length === 3) { h = h[0] + h[0] + h[1] + h[1] + h[2] + h[2]; }
    var n = parseInt(h, 16);
    return 'rgba(' + ((n >> 16) & 255) + ',' + ((n >> 8) & 255) + ',' + (n & 255) + ',' + a + ')';
  }

  /* ================= 固件参数（与 smart_classroom.ino 一致） ================= */
  var CFG = {
    TEMP_ON: 28.0,
    TEMP_OFF: 27.0,
    DELTA_ON: 100,
    DELTA_OFF: 60,
    SAMPLES: 10,
    STABLE: 2,
    PERIOD: 1000,
    CALIB_PERIOD: 260,
    WINDOW: 60
  };

  /* ================= 状态 ================= */
  var S = {
    mode: 'sim',
    running: true,
    bootPhase: true,
    calibCnt: 0,
    calibSum: 0,
    base: 0,
    calibDone: false,
    temp: 25.4,
    hum: 60,
    light: 330,
    targetTemp: 25.4,
    targetLight: 330,
    fanOn: false,
    ledOn: false,
    stableCnt: 0,
    failNext: false,
    readError: false,
    labels: [],
    tempSeries: [],
    humSeries: [],
    lightSeries: []
  };

  function clamp(x, a, b) { return x < a ? a : (x > b ? b : x); }
  function pad2(n) { return (n < 10 ? '0' : '') + n; }
  function hhmmss(d) { return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds()); }

  var $ = function (id) { return document.getElementById(id); };

  /* ================= 事件日志 ================= */
  var logEl = $('log');
  var logCount = 0;
  function log(tag, msg) {
    var row = document.createElement('div');
    row.className = 'log-row';
    var cls = tag === '控制' ? 'ctrl' : (tag === '传感器' ? 'warn' : (tag === '异常' ? 'err' : ''));
    row.innerHTML = '<span class="log-time">' + hhmmss(new Date()) + '</span>' +
                    '<span class="log-tag ' + cls + '">' + tag + '</span>' +
                    '<span class="log-msg">' + msg + '</span>';
    logEl.insertBefore(row, logEl.firstChild);
    logCount++;
    $('logCount').textContent = logCount + ' 条';
    while (logEl.children.length > 60) { logEl.removeChild(logEl.lastChild); }
  }

  /* ================= 图表 ================= */
  var tempChart = echarts.init($('chart-temp'), null, { renderer: 'svg' });
  var lightChart = echarts.init($('chart-light'), null, { renderer: 'svg' });

  var axisCommon = {
    axisLine: { lineStyle: { color: C.rule } },
    axisTick: { show: false },
    axisLabel: { color: C.muted, fontSize: 10, fontFamily: 'JetBrains Mono, monospace' },
    splitLine: { lineStyle: { color: rgba(C.rule, 0.55), type: 'dashed' } }
  };

  function tempOption() {
    return {
      animation: false,
      grid: { left: 46, right: 46, top: 34, bottom: 28 },
      tooltip: {
        trigger: 'axis',
        appendToBody: true,
        backgroundColor: 'rgba(13,22,31,0.96)',
        borderColor: C.rule,
        textStyle: { color: C.ink, fontSize: 12 },
        axisPointer: { lineStyle: { color: rgba(C.accent, 0.4) } }
      },
      legend: {
        top: 0, right: 4, itemWidth: 14, itemHeight: 3, icon: 'roundRect',
        textStyle: { color: C.muted, fontSize: 11 }, data: ['温度', '湿度']
      },
      xAxis: Object.assign({ type: 'category', boundaryGap: false, data: [], axisLabel: { color: C.muted, fontSize: 10, interval: 9, fontFamily: 'JetBrains Mono, monospace' } }, { axisLine: axisCommon.axisLine, axisTick: axisCommon.axisTick, splitLine: { show: false } }),
      yAxis: [
        {
          type: 'value', name: '℃', min: 15, max: 40, nameTextStyle: { color: C.muted, fontSize: 10 },
          axisLine: { show: false }, axisTick: { show: false }, splitLine: axisCommon.splitLine,
          axisLabel: axisCommon.axisLabel
        },
        {
          type: 'value', name: '%RH', min: 0, max: 100, nameTextStyle: { color: C.muted, fontSize: 10 },
          axisLine: { show: false }, axisTick: { show: false }, splitLine: { show: false },
          axisLabel: axisCommon.axisLabel
        }
      ],
      series: [
        {
          name: '温度', type: 'line', smooth: true, symbol: 'none', yAxisIndex: 0,
          data: [],
          lineStyle: { color: C.accent, width: 2 },
          itemStyle: { color: C.accent },
          areaStyle: {
            color: new echarts.graphic.LinearGradient(0, 0, 0, 1, [
              { offset: 0, color: rgba(C.accent, 0.28) },
              { offset: 1, color: rgba(C.accent, 0) }
            ])
          },
          markLine: {
            silent: true, symbol: 'none',
            data: [
              { yAxis: CFG.TEMP_ON, lineStyle: { color: C.danger, type: 'dashed', width: 1, opacity: .75 }, label: { formatter: '28.0 开风扇', color: C.danger, fontSize: 10, position: 'insideEndTop' } },
              { yAxis: CFG.TEMP_OFF, lineStyle: { color: C.accent2, type: 'dashed', width: 1, opacity: .6 }, label: { formatter: '27.0 关风扇', color: C.accent2, fontSize: 10, position: 'insideEndBottom' } }
            ]
          }
        },
        {
          name: '湿度', type: 'line', smooth: true, symbol: 'none', yAxisIndex: 1,
          data: [],
          lineStyle: { color: C.accent3, width: 1.6, type: 'dashed', opacity: .85 },
          itemStyle: { color: C.accent3 }
        }
      ]
    };
  }

  function lightMarks() {
    return [
      { yAxis: S.base, lineStyle: { color: C.muted, type: 'dotted', width: 1, opacity: .8 }, label: { formatter: '基准 ' + S.base, color: C.muted, fontSize: 10, position: 'insideEndTop' } },
      { yAxis: S.base + CFG.DELTA_ON, lineStyle: { color: C.danger, type: 'dashed', width: 1, opacity: .8 }, label: { formatter: '开灯 +' + CFG.DELTA_ON, color: C.danger, fontSize: 10, position: 'insideEndTop' } },
      { yAxis: S.base + CFG.DELTA_OFF, lineStyle: { color: C.accent2, type: 'dashed', width: 1, opacity: .6 }, label: { formatter: '关灯 +' + CFG.DELTA_OFF, color: C.accent2, fontSize: 10, position: 'insideEndBottom' } }
    ];
  }

  function lightOption() {
    return {
      animation: false,
      grid: { left: 46, right: 18, top: 34, bottom: 28 },
      tooltip: {
        trigger: 'axis',
        appendToBody: true,
        backgroundColor: 'rgba(13,22,31,0.96)',
        borderColor: C.rule,
        textStyle: { color: C.ink, fontSize: 12 },
        axisPointer: { lineStyle: { color: rgba(C.accent, 0.4) } }
      },
      xAxis: {
        type: 'category', boundaryGap: false, data: [],
        axisLine: { lineStyle: { color: C.rule } }, axisTick: { show: false },
        axisLabel: { color: C.muted, fontSize: 10, interval: 9, fontFamily: 'JetBrains Mono, monospace' }
      },
      yAxis: {
        type: 'value', name: 'ADC', min: 0, max: 1023,
        nameTextStyle: { color: C.muted, fontSize: 10 },
        axisLine: { show: false }, axisTick: { show: false },
        splitLine: axisCommon.splitLine, axisLabel: axisCommon.axisLabel
      },
      series: [{
        name: '光照', type: 'line', smooth: true, symbol: 'none',
        data: [],
        lineStyle: { color: C.accent2, width: 2 },
        itemStyle: { color: C.accent2 },
        areaStyle: {
          color: new echarts.graphic.LinearGradient(0, 0, 0, 1, [
            { offset: 0, color: rgba(C.accent2, 0.26) },
            { offset: 1, color: rgba(C.accent2, 0) }
          ])
        },
        markLine: { silent: true, symbol: 'none', data: lightMarks() }
      }]
    };
  }

  tempChart.setOption(tempOption());
  lightChart.setOption(lightOption());
  window.addEventListener('resize', function () {
    tempChart.resize();
    lightChart.resize();
  });

  /* ================= OLED 镜像 ================= */
  function renderOled() {
    if (!S.calibDone) {
      $('oled0').textContent = 'Booting...';
      $('oled1').textContent = '';
      $('oled2').textContent = '';
      $('oled3').textContent = '';
      $('oled4').textContent = '';
      return;
    }
    $('oled0').textContent = 'Smart Classroom';
    $('oled1').textContent = 'Temp: ' + S.temp.toFixed(1) + ' C';
    $('oled2').textContent = 'Hum : ' + S.hum.toFixed(1) + ' %';
    $('oled3').textContent = 'Light: ' + S.light;
    $('oled4').textContent = 'Fan: ' + (S.fanOn ? 'ON ' : 'OFF') + '  Lamp: ' + (S.ledOn ? 'ON' : 'OFF');
  }

  /* ================= KPI 渲染 ================= */
  function setTag(el, text, cls) {
    el.textContent = text;
    el.className = 'tag' + (cls ? ' ' + cls : '');
  }

  function renderKpi() {
    var diff = S.light - S.base;

    $('tempVal').textContent = S.temp.toFixed(1);
    $('humVal').textContent = S.hum.toFixed(1);
    $('lightVal').textContent = S.readError ? '----' : String(S.light);
    $('lightSub').textContent = S.calibDone ? ('基准 ' + S.base) : '标定中';

    var tPct = clamp((S.temp - 15) / 25 * 100, 0, 100);
    var tMeter = $('tempMeter');
    tMeter.style.width = tPct + '%';
    tMeter.className = 'meter-fill' + (S.temp > CFG.TEMP_ON ? ' red' : (S.temp > CFG.TEMP_OFF ? ' amber' : ''));

    if (S.readError) {
      setTag($('tempTag'), '读取失败', 'danger');
      setTag($('humTag'), '读取失败', 'danger');
    } else if (S.temp > CFG.TEMP_ON) {
      setTag($('tempTag'), '偏高', 'danger');
      setTag($('humTag'), S.hum > 70 ? '偏湿' : (S.hum < 40 ? '偏干' : '适宜'), S.hum > 70 || S.hum < 40 ? 'warn' : 'ok');
    } else if (S.temp > CFG.TEMP_OFF) {
      setTag($('tempTag'), '回差区', 'warn');
      setTag($('humTag'), S.hum > 70 ? '偏湿' : (S.hum < 40 ? '偏干' : '适宜'), S.hum > 70 || S.hum < 40 ? 'warn' : 'ok');
    } else {
      setTag($('tempTag'), '正常', 'ok');
      setTag($('humTag'), S.hum > 70 ? '偏湿' : (S.hum < 40 ? '偏干' : '适宜'), S.hum > 70 || S.hum < 40 ? 'warn' : 'ok');
    }

    $('humMeter').style.width = clamp(S.hum, 0, 100) + '%';

    var lMeter = $('lightMeter');
    lMeter.style.width = clamp(S.light / 1023 * 100, 0, 100) + '%';
    lMeter.className = 'meter-fill' + (diff > CFG.DELTA_ON ? ' amber' : '');

    if (!S.calibDone) {
      setTag($('lightTag'), '标定中', 'warn');
    } else if (diff > CFG.DELTA_ON) {
      setTag($('lightTag'), '偏暗', 'warn');
    } else if (diff < CFG.DELTA_OFF) {
      setTag($('lightTag'), '亮度正常', 'ok');
    } else {
      setTag($('lightTag'), '临界', '');
    }

    $('lightFoot').innerHTML = '偏差 ' + (diff >= 0 ? '+' : '') + diff + ' &nbsp;·&nbsp; 阈值 +' + CFG.DELTA_ON + ' / +' + CFG.DELTA_OFF;
    $('lightNote').textContent = S.calibDone ? ('基准 ' + S.base + ' · 偏差 ' + (diff >= 0 ? '+' : '') + diff) : '基准标定中';

    /* 执行器 */
    $('fanMini').textContent = S.fanOn ? 'ON' : 'OFF';
    $('fanMini').style.color = S.fanOn ? C.accent : C.muted;
    $('lampMini').textContent = S.ledOn ? 'ON' : 'OFF';
    $('lampMini').style.color = S.ledOn ? C.accent : C.muted;
    $('fanState').textContent = S.fanOn ? 'ON' : 'OFF';
    $('lampState').textContent = S.ledOn ? 'ON' : 'OFF';
    $('fanDev').classList.toggle('on', S.fanOn);
    $('lampDev').classList.toggle('on', S.ledOn);
    $('runMeter').style.width = S.running ? '100%' : '0%';
    $('runMeter').className = 'meter-fill' + (S.running ? '' : ' amber');

    renderOled();
  }

  /* ================= 图表刷新 ================= */
  function pushAndRenderCharts() {
    S.labels.push(hhmmss(new Date()));
    S.tempSeries.push(+S.temp.toFixed(1));
    S.humSeries.push(+S.hum.toFixed(1));
    S.lightSeries.push(S.light);

    if (S.labels.length > CFG.WINDOW) {
      S.labels.shift(); S.tempSeries.shift(); S.humSeries.shift(); S.lightSeries.shift();
    }

    tempChart.setOption({
      xAxis: { data: S.labels },
      series: [{ data: S.tempSeries }, { data: S.humSeries }]
    });

    lightChart.setOption({
      xAxis: { data: S.labels },
      series: [{ data: S.lightSeries, markLine: { data: lightMarks() } }]
    });
  }

  /* ================= 采样与控制（复刻固件 loop） ================= */
  function bootTick() {
    var sample = clamp(Math.round(330 + (Math.random() - 0.5) * 16), 0, 1023);
    S.calibSum += sample;
    S.calibCnt++;
    S.light = sample;

    var bar = $('calib');
    bar.classList.remove('hide');
    bar.textContent = '光敏基准标定中 ' + S.calibCnt + ' / ' + CFG.SAMPLES;

    if (S.calibCnt >= CFG.SAMPLES) {
      S.base = Math.round(S.calibSum / S.calibCnt);
      S.calibDone = true;
      S.bootPhase = false;
      S.light = S.base;
      S.targetLight = S.base;
      bar.classList.add('hide');
      log('系统', '光敏基准标定完成，基准 <em>' + S.base + '</em>（采样 ' + CFG.SAMPLES + ' 次取平均）');
      log('系统', '节点开始采集：DHT11 / A0 光敏 · 周期 ' + CFG.PERIOD + ' ms');
    }
    renderKpi();
  }

  function sensorTick() {
    /* 1. 读传感器（含 NaN 容错） */
    if (S.failNext) {
      S.failNext = false;
      S.readError = true;
      log('异常', 'DHT read error, retry... <em>（本轮跳过控制，延时 1000 ms）</em>');
      renderKpi();
      return;
    }
    S.readError = false;

    S.temp = S.temp + (S.targetTemp - S.temp) * 0.2 + (Math.random() - 0.5) * 0.14;
    S.temp = clamp(S.temp, 12, 45);
    S.light = clamp(Math.round(S.light + (S.targetLight - S.light) * 0.24 + (Math.random() - 0.5) * 12), 0, 1023);
    S.hum = clamp(84 - (S.temp - 16) * 2.4 + (Math.random() - 0.5) * 1.4, 28, 92);

    /* 2. 风扇：温度回差 */
    if (!S.fanOn && S.temp > CFG.TEMP_ON) {
      S.fanOn = true;
      log('控制', '风扇启动 — 温度 <em>' + S.temp.toFixed(1) + '℃</em> &gt; 28.0℃（FI=HIGH 正转）');
    } else if (S.fanOn && S.temp <= CFG.TEMP_OFF) {
      S.fanOn = false;
      log('控制', '风扇停止 — 温度 <em>' + S.temp.toFixed(1) + '℃</em> ≤ 27.0℃（FI=LOW 停机）');
    }

    /* 3. 照明：双阈值 + 连续稳定计数 */
    var diff = S.light - S.base;
    var darkCandidate = S.light > S.base + CFG.DELTA_ON;
    var brightCandidate = S.light < S.base + CFG.DELTA_OFF;

    if (!S.ledOn && darkCandidate) {
      S.stableCnt++;
      if (S.stableCnt >= CFG.STABLE) {
        S.ledOn = true; S.stableCnt = 0;
        log('控制', '照明开启 — 光照 <em>' + S.light + '</em>，高出基准 ' + diff + '（&gt;100，连续 ' + CFG.STABLE + ' 次）');
      }
    } else if (S.ledOn && brightCandidate) {
      S.stableCnt++;
      if (S.stableCnt >= CFG.STABLE) {
        S.ledOn = false; S.stableCnt = 0;
        log('控制', '照明关闭 — 光照 <em>' + S.light + '</em>，偏差 ' + diff + '（&lt;60，连续 ' + CFG.STABLE + ' 次）');
      }
    } else {
      S.stableCnt = 0;
    }

    renderKpi();
    pushAndRenderCharts();
  }

  /* ================= 主循环 ================= */
  var timer = null;
  function schedule() {
    if (timer) { clearTimeout(timer); }
    if (S.mode !== 'sim' || !S.running) { return; }
    var delay = S.bootPhase ? CFG.CALIB_PERIOD : CFG.PERIOD;
    timer = setTimeout(function () {
      if (!S.running) { return; }
      if (S.bootPhase) { bootTick(); } else { sensorTick(); }
      schedule();
    }, delay);
  }

  /* ================= 交互 ================= */
  var toggleBtn = $('toggleBtn');
  var nodeChip = $('nodeChip');
  toggleBtn.addEventListener('click', function () {
    if (S.mode !== 'sim') { return; }
    S.running = !S.running;
    toggleBtn.textContent = S.running ? '暂停采集' : '继续采集';
    nodeChip.className = 'chip ' + (S.running ? 'live' : '');
    nodeChip.innerHTML = '<span class="dot"></span> ' + (S.running ? '节点运行中' : '采集已暂停');
    if (!S.running) { nodeChip.style.color = C.muted; nodeChip.style.borderColor = C.rule; nodeChip.style.background = C.bg2; }
    else { nodeChip.style.color = ''; nodeChip.style.borderColor = ''; nodeChip.style.background = ''; }
    if (S.running) { schedule(); }
    renderKpi();
  });

  document.querySelectorAll('[data-scenario]').forEach(function (btn) {
    btn.addEventListener('click', function () {
      if (S.mode !== 'sim') { return; }
      var s = btn.getAttribute('data-scenario');
      if (s === 'heat') {
        S.targetTemp = 30.6;
        log('系统', '模拟场景：升温至 30℃ 附近，观察风扇 28/27℃ 回差动作');
      } else if (s === 'cool') {
        S.targetTemp = 24.2;
        log('系统', '模拟场景：降温至 24℃ 附近，观察风扇停转');
      } else if (s === 'dark') {
        S.targetLight = S.base + 240;
        log('系统', '模拟场景：遮光变暗，光照向基准 +240 靠拢');
      } else if (s === 'bright') {
        S.targetLight = Math.max(0, S.base - 40);
        log('系统', '模拟场景：自然补光，光照回到基准附近');
      } else if (s === 'fault') {
        S.failNext = true;
        log('系统', '模拟场景：下一轮 DHT11 读数失败（NaN），触发固件容错分支');
      } else if (s === 'reset') {
        S.targetTemp = 25.2;
        S.targetLight = S.base;
        log('系统', '模拟场景：恢复默认教室环境（25℃ / 基准光照）');
      }
      if (!S.running) {
        S.running = true;
        toggleBtn.textContent = '暂停采集';
        schedule();
        renderKpi();
      }
    });
  });

  /* ================= Web Serial 直连 ================= */
  var serial = { port: null, reader: null, closed: null, keepReading: false, connected: false, lastAt: 0, staleWarned: false };
  var serialBtn = $('serialBtn');
  var srcChip = $('srcChip');

  function setSource(kind) {
    if (kind === 'serial') {
      srcChip.className = 'chip live';
      srcChip.textContent = '串口 · 115200 实时';
    } else if (kind === 'stale') {
      srcChip.className = 'chip warn';
      srcChip.textContent = '串口无数据';
    } else {
      srcChip.className = 'chip sim';
      srcChip.textContent = 'SIM 模拟数据源';
    }
  }

  function resetHistory() {
    S.labels.length = 0;
    S.tempSeries.length = 0;
    S.humSeries.length = 0;
    S.lightSeries.length = 0;
    tempChart.setOption({ xAxis: { data: [] }, series: [{ data: [] }, { data: [] }] });
    lightChart.setOption({ xAxis: { data: [] }, series: [{ data: [], markLine: { data: lightMarks() } }] });
  }

  function setScenarioEnabled(on) {
    document.querySelectorAll('[data-scenario]').forEach(function (b) { b.disabled = !on; });
    toggleBtn.disabled = !on;
  }

  /* 固件串口输出：
     Temp: 25.3 C  Hum: 62.1 %  Light: 337  Base: 331  Diff: 6  Fan: OFF  Lamp: OFF */
  var reReading = /Temp:\s*(-?\d+(?:\.\d+)?)\s*C\s+Hum:\s*(\d+(?:\.\d+)?)\s*%\s+Light:\s*(\d+)\s+Base:\s*(\d+)\s+Diff:\s*(-?\d+)\s+Fan:\s*(ON|OFF)\s+Lamp:\s*(ON|OFF)/i;

  function handleLine(line) {
    var m = reReading.exec(line);
    if (m) {
      applyReading({
        temp: parseFloat(m[1]),
        hum: parseFloat(m[2]),
        light: parseInt(m[3], 10),
        base: parseInt(m[4], 10),
        fanOn: m[6].toUpperCase() === 'ON',
        ledOn: m[7].toUpperCase() === 'ON'
      });
      return;
    }
    var b = /Light base=(\d+)/.exec(line);
    if (b) {
      S.base = parseInt(b[1], 10);
      S.calibDone = true;
      S.bootPhase = false;
      $('calib').classList.add('hide');
      log('系统', '设备端光敏基准标定完成，基准 <em>' + S.base + '</em>');
      renderKpi();
      return;
    }
    if (/DHT read error/i.test(line)) {
      S.readError = true;
      log('异常', 'DHT read error, retry... <em>（设备串口原文）</em>');
      renderKpi();
      return;
    }
    if (/Smart Classroom Node Boot/i.test(line)) {
      S.calibDone = false;
      S.readError = false;
      log('系统', '收到设备上电日志：FI/BI 已拉低，开始初始化');
      renderKpi();
      return;
    }
    if (/Setup done/i.test(line)) {
      log('系统', '设备初始化完成（Setup done），进入采集循环');
      return;
    }
    if (/OLED init failed/i.test(line)) {
      log('异常', '设备报告 OLED 初始化失败，检查 SDA/SCL 与 I2C 地址');
    }
  }

  function applyReading(r) {
    var prevFan = S.fanOn;
    var prevLed = S.ledOn;

    S.temp = r.temp;
    S.hum = r.hum;
    S.light = r.light;
    S.base = r.base;
    S.fanOn = r.fanOn;
    S.ledOn = r.ledOn;
    S.calibDone = true;
    S.bootPhase = false;
    S.readError = false;
    serial.lastAt = Date.now();
    if (serial.staleWarned) { serial.staleWarned = false; setSource('serial'); }

    if (!prevFan && S.fanOn) { log('控制', '（设备）风扇启动 — 温度 <em>' + S.temp.toFixed(1) + '℃</em> &gt; 28.0℃'); }
    if (prevFan && !S.fanOn) { log('控制', '（设备）风扇停止 — 温度 <em>' + S.temp.toFixed(1) + '℃</em> ≤ 27.0℃'); }
    if (!prevLed && S.ledOn) { log('控制', '（设备）照明开启 — 光照 <em>' + S.light + '</em>，偏差 +' + (S.light - S.base)); }
    if (prevLed && !S.ledOn) { log('控制', '（设备）照明关闭 — 光照 <em>' + S.light + '</em>，回到基准附近'); }

    renderKpi();
    pushAndRenderCharts();
  }

  async function readLoop() {
    var decoder = new TextDecoderStream();
    var closed = serial.port.readable.pipeTo(decoder.writable).catch(function () {});
    serial.closed = closed;
    var reader = decoder.readable.getReader();
    serial.reader = reader;
    var buf = '';

    try {
      while (serial.keepReading) {
        var res = await reader.read();
        if (res.done) { break; }
        buf += res.value;
        var idx;
        while ((idx = buf.indexOf('\n')) >= 0) {
          var line = buf.slice(0, idx).replace(/\r$/, '').trim();
          buf = buf.slice(idx + 1);
          if (line) { handleLine(line); }
        }
      }
    } catch (e) {
      if (serial.keepReading) {
        log('异常', '串口读取中断：' + (e && e.message ? e.message : e));
      }
    }
    try { reader.releaseLock(); } catch (e) { /* 已释放 */ }
    await closed;

    /* 被动断开（拔线 / 设备复位）时自动收尾 */
    if (serial.keepReading) {
      log('异常', '串口连接已中断，返回本地模拟数据源');
      closeSerial(false);
    }
  }

  async function connectSerial() {
    if (!('serial' in navigator)) {
      log('异常', '当前浏览器不支持 Web Serial：请使用 Chrome / Edge，并通过 http://localhost 或 https 打开本页');
      return;
    }

    var port;
    try {
      port = await navigator.serial.requestPort();
    } catch (e) {
      if (e && e.name === 'NotFoundError') { log('系统', '已取消选择串口'); }
      else { log('异常', '无法获取串口：' + (e && e.message ? e.message : e) + '<em>（如为安全上下文限制，请改用 http://localhost 打开）</em>'); }
      return;
    }

    try {
      await port.open({ baudRate: 115200, dataBits: 8, stopBits: 1, parity: 'none', bufferSize: 4096 });
    } catch (e) {
      log('异常', '串口打开失败：' + (e && e.message ? e.message : e) + '<em>（可能被 Arduino 串口监视器占用，请先关闭）</em>');
      return;
    }

    serial.port = port;
    serial.connected = true;
    serial.keepReading = true;
    serial.lastAt = Date.now();
    serial.staleWarned = false;

    S.mode = 'serial';
    if (timer) { clearTimeout(timer); timer = null; }
    S.running = true;
    S.calibDone = false;
    S.readError = false;
    $('calib').classList.add('hide');
    resetHistory();

    setSource('serial');
    serialBtn.textContent = '断开串口';
    serialBtn.classList.add('on');
    setScenarioEnabled(false);
    toggleBtn.textContent = '串口模式';
    nodeChip.className = 'chip live';
    nodeChip.innerHTML = '<span class="dot"></span> 节点运行中';
    nodeChip.style.cssText = '';
    log('系统', '串口已连接（115200 8N1），数据源切换为设备实时上报');
    renderKpi();

    readLoop();
  }

  async function closeSerial(userInitiated) {
    if (!serial.connected) { return; }
    serial.connected = false;
    serial.keepReading = false;

    try { if (serial.reader) { await serial.reader.cancel(); } } catch (e) { /* 已释放 */ }
    try { if (serial.closed) { await serial.closed; } } catch (e) { /* 已结束 */ }
    try { if (serial.port) { await serial.port.close(); } } catch (e) { /* 已关闭 */ }
    serial.reader = null;
    serial.closed = null;
    serial.port = null;

    S.mode = 'sim';
    S.bootPhase = true;
    S.calibCnt = 0;
    S.calibSum = 0;
    S.calibDone = false;
    S.base = 0;
    S.temp = 25.4;
    S.hum = 60;
    S.light = 330;
    S.targetTemp = 25.4;
    S.targetLight = 330;
    S.fanOn = false;
    S.ledOn = false;
    S.stableCnt = 0;
    S.readError = false;
    S.running = true;
    resetHistory();

    setSource('sim');
    serialBtn.textContent = '连接串口';
    serialBtn.classList.remove('on');
    setScenarioEnabled(true);
    toggleBtn.textContent = '暂停采集';
    nodeChip.className = 'chip live';
    nodeChip.innerHTML = '<span class="dot"></span> 节点运行中';
    nodeChip.style.cssText = '';

    if (userInitiated) { log('系统', '串口已断开，返回本地模拟数据源'); }
    renderKpi();
    schedule();
  }

  serialBtn.addEventListener('click', function () {
    serialBtn.disabled = true;
    var done = function () { serialBtn.disabled = false; };
    if (!serial.connected) { connectSerial().then(done, done); }
    else { closeSerial(true).then(done, done); }
  });

  /* 串口暂无数据看门狗（上电标定阶段静默约 10 s，故放宽阈值） */
  setInterval(function () {
    if (!serial.connected) { return; }
    var limit = S.calibDone ? 4000 : 15000;
    if (Date.now() - serial.lastAt > limit && !serial.staleWarned) {
      serial.staleWarned = true;
      setSource('stale');
      log('异常', '串口长时间未收到数据：检查 USB 线、波特率 115200 与设备供电');
    }
  }, 1000);

  /* ================= 板载 WiFi 远程控制（HTTP 直连主板网页服务器） ================= */
  var remote = { base: '', on: false, timer: null };
  var rIpEl = $('espIp'), rBtnEl = $('espConnBtn'), rNoteEl = $('remoteNote'), rHintEl = $('remoteHint');

  try {
    var savedIp = localStorage.getItem('esp01sIp');
    rIpEl.value = savedIp || '172.20.10.14';
  } catch (e) { /* file:// 或隐私模式下可能被禁用，忽略即可 */ }

  function rHint(html) { rHintEl.innerHTML = html; }

  function rEnableButtons(on) {
    document.querySelectorAll('[data-rdev]').forEach(function (b) { b.disabled = !on; });
  }

  function rPaint(s) {
    var fanOn = !!s.fan, lampOn = !!s.lamp;
    $('rFanState').textContent = fanOn ? 'ON' : 'OFF';
    $('rLampState').textContent = lampOn ? 'ON' : 'OFF';
    $('rFanMode').textContent = s.fanMode ? '网页手动' : '自动 28/27℃';
    $('rLampMode').textContent = s.lampMode ? '网页手动' : '自动 双阈值';
    $('rFanDev').classList.toggle('on', fanOn);
    $('rLampDev').classList.toggle('on', lampOn);

    if (!s.link) {
      rNoteEl.textContent = '模块在线 · 主控无回传';
      rHint('主板网页正常，但状态数据为空：确认主控已上电、DHT11 与光敏接线正常。');
      return;
    }
    rNoteEl.textContent = '模块在线';
    rHint('温度 <b>' + (s.temp > 0 ? s.temp.toFixed(1) : '--') + '℃</b> · 湿度 <b>' +
          (s.hum > 0 ? s.hum.toFixed(1) : '--') + '%</b> · 光照 <b>' + (s.light || '--') + '</b><br>' +
          remote.base + '/');
  }

  function rOffline(msg) {
    remote.on = false;
    if (remote.timer) { clearInterval(remote.timer); remote.timer = null; }
    rEnableButtons(false);
    rBtnEl.textContent = '连接';
    rBtnEl.classList.remove('on');
    rNoteEl.textContent = '未连接';
    rHint('<b class="bad">' + msg + '</b>');
  }

  function rFetch(path) {
    return fetch(remote.base + path).then(function (res) {
      if (!res.ok) { throw new Error('HTTP ' + res.status); }
      return res.json();
    });
  }

  function rStart() {
    var ip = rIpEl.value.trim().replace(/^https?:\/\//i, '').replace(/\/+$/, '');
    if (!ip) { rHint('<b class="bad">先填主板的 IP 地址</b>'); return; }

    remote.base = 'http://' + ip;
    remote.on = true;
    try { localStorage.setItem('esp01sIp', ip); } catch (e) { /* 忽略 */ }
    rBtnEl.textContent = '断开';
    rBtnEl.classList.add('on');
    rEnableButtons(true);
    rNoteEl.textContent = '连接中…';
    log('系统', '远程控制指向 <em>' + remote.base + '</em>');

    var poll = function () {
      if (!remote.on) { return; }
      rFetch('/api/state').then(rPaint).catch(function () {
        var base = remote.base;
        rOffline('连不上 ' + base + '：确认电脑和主板在同一个 WiFi，IP 没变');
        log('异常', '远程控制断开：' + base);
      });
    };
    poll();
    if (remote.timer) { clearInterval(remote.timer); }
    remote.timer = setInterval(poll, 1500);
  }

  rBtnEl.addEventListener('click', function () {
    if (remote.on) {
      rOffline('已断开远程控制');
      log('系统', '远程控制已断开');
    } else {
      rStart();
    }
  });

  rIpEl.addEventListener('keydown', function (e) {
    if (e.key === 'Enter' && !remote.on) { rStart(); }
  });

  document.querySelectorAll('[data-rdev]').forEach(function (btn) {
    btn.addEventListener('click', function () {
      if (!remote.on) { return; }
      var dev = btn.getAttribute('data-rdev');
      var act = btn.getAttribute('data-ract');
      var devCn = dev === 'fan' ? '风扇' : '照明';
      var actCn = act === 'on' ? '开' : (act === 'off' ? '关' : '自动');

      rFetch('/api/set?dev=' + dev + '&act=' + act).then(function (s) {
        rPaint(s);
        log('控制', '网页下发：' + devCn + ' → <em>' + actCn + '</em>');
      }).catch(function () {
        rOffline('指令发送失败：连接已断开');
      });
    });
  });

  /* ================= 启动 ================= */
  $('clock').textContent = hhmmss(new Date());
  setInterval(function () { $('clock').textContent = hhmmss(new Date()); }, 1000);

  log('系统', '节点上电：FI/BI 已拉低，OLED / DHT11 初始化完成');
  renderKpi();
  schedule();
})();
