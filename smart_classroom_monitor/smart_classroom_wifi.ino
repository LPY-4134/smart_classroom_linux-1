

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>

/* ===================== 引脚定义（和第一版一样，没动） ===================== */
#define DHTPIN        D4      // DHT11 数据线 -> GPIO2 (D4)
#define DHTTYPE       DHT11   // 温湿度传感器型号
#define LIGHTPIN      A0      // 光敏 AO -> ADC (A0)
#define FAN_FI        D7      // 风扇模块 A(FI 前进输入) -> GPIO13 (D7)
#define FAN_BI        D6      // 风扇模块 B(BI 后退输入) -> GPIO12 (D6)
#define LED_PIN       D3      // LED 灯信号 -> GPIO0 (D3)
#define OLED_SDA      D2      // OLED SDA -> GPIO4 (D2)
#define OLED_SCL      D1      // OLED SCL -> GPIO5 (D1)

/* ===================== 要连的 WiFi（手机热点） ===================== */
const char* WIFI_SSID     = "莲藕曲奇";
const char* WIFI_PASSWORD = "lpy616117";
const char* WIFI_HOSTNAME = "smart-classroom";   // mDNS 名，可省略

/* ===================== 固定 IP（关键） =====================
 * 热点网段是 172.20.10.0/28（掩码 255.255.255.240），
 *   网关          172.20.10.1
 *   可用主机地址  172.20.10.1 ~ 172.20.10.14（.15 是广播地址，不能用）
 * 这里占最后一个 172.20.10.14，避开手机自动分配的 .2 起的地址。
 * 如果以后换了别的热点/路由器，这段必须跟着改，或者把 USE_STATIC_IP 改成 false 回到自动获取。
 */
const bool USE_STATIC_IP = true;
const IPAddress STATIC_IP(172, 20, 10, 14);   // 板子的固定地址 -> http://172.20.10.14/
const IPAddress STATIC_GATEWAY(172, 20, 10, 1);
const IPAddress STATIC_SUBNET(255, 255, 255, 240);
const IPAddress STATIC_DNS(172, 20, 10, 1);

/* ===================== 阈值参数（可在这调整） ===================== */
#define TEMP_ON       28.0f   // 温度 > 28℃ 开风扇
#define TEMP_OFF      27.0f   // 温度 <= 27℃ 关风扇（回差，防止反复抖动）
#define LIGHT_DELTA_ON  100    // 偏离基准超过该幅度 -> 判暗，开灯
#define LIGHT_DELTA_OFF  60    // 回到基准附近（偏差小于该值）-> 判亮，关灯（回差防抖）
#define LIGHT_SAMPLES 10      // 上电采样次数，取平均作为"正常光照"基准
#define LIGHT_STABLE   2      // 连续多少次稳定满足条件才切换灯状态，防光敏抖动

/* ===================== 屏参 ===================== */
#define OLED_WIDTH    128
#define OLED_HEIGHT   64
#define OLED_ADDR     0x3C    // OLED I2C 地址，常见 0x3C / 0x3D

Adafruit_SSD1306 display(OLED_WIDTH, OLED_HEIGHT, &Wire, -1);
DHT dht(DHTPIN, DHTTYPE);
ESP8266WebServer server(80);

/* 控制状态记录（用于回差判断） */
bool fanOn = false;          // 自动逻辑算出来的风扇状态（第一版语义，保持不变）
bool ledOn = false;          // 自动逻辑算出来的灯状态

/* 新增：手动 / 自动 与最终输出 */
bool fanAuto      = true;    // true=自动，false=网页手动
bool ledAuto      = true;
bool fanManualOn  = false;   // 手动模式下希望风扇是开还是关
bool ledManualOn  = false;
bool fanOut       = false;   // 真正写到引脚的状态
bool ledOut       = false;

/* 排查用：临时强制驱动风扇，绕过自动/手动逻辑
 *   0 = 不接管，1 = 正转(FI 高/BI 低)，2 = 反转(FI 低/BI 高)
 *   触发后 8 秒自动失效，恢复正常逻辑，不会影响正常使用 */
int           testFan   = 0;
unsigned long testFanMs = 0;

/* 光敏基准：上电采样得到的正常光照值 */
int   lightBase = 0;        // 正常光照基准 ADC
bool  lightCalib = false;    // 基准是否已标定
int   lightStableCnt = 0;    // 灯状态切换的连续稳定计数

/* 新增：网页显示用的最近一次数据 */
float gTemp = 0, gHum = 0;
int   gLight = 0;
bool  gTempValid = false;

/* 新增：WiFi 连接状态 */
bool mdnsStarted = false;
bool wifiPrinted = false;
unsigned long lastReconnect = 0;

/* ===================== 输出 / 网页状态 ===================== */
void applyOutputs() {
  fanOut = fanAuto ? fanOn : fanManualOn;
  ledOut = ledAuto ? ledOn : ledManualOn;

  /* 测试通道：8 秒后自动失效，恢复原来的自动/手动逻辑 */
  if (testFan && (millis() - testFanMs > 8000)) testFan = 0;
  if (testFan) {
    digitalWrite(FAN_FI, testFan == 1 ? HIGH : LOW);
    digitalWrite(FAN_BI, testFan == 2 ? HIGH : LOW);
    digitalWrite(LED_PIN, ledOut ? HIGH : LOW);
    return;
  }

  /* SS6285L H桥真值表：前进=FI(H) BI(L)；停止=FI(L) BI(L) */
  digitalWrite(FAN_FI, fanOut ? HIGH : LOW);
  digitalWrite(FAN_BI, LOW);
  digitalWrite(LED_PIN, ledOut ? HIGH : LOW);
}

/* 统一的响应头（允许电脑上的监控台跨域读取） */
void corsHeader() {
  server.sendHeader(F("Access-Control-Allow-Origin"), F("*"));
  server.sendHeader(F("Access-Control-Allow-Methods"), F("GET,OPTIONS"));
  server.sendHeader(F("Cache-Control"), F("no-store"));
}

String stateJson() {
  String j = F("{\"fan\":");
  j += fanOut ? 1 : 0;
  j += F(",\"lamp\":");
  j += ledOut ? 1 : 0;
  j += F(",\"fanMode\":");
  j += fanAuto ? 0 : 1;
  j += F(",\"lampMode\":");
  j += ledAuto ? 0 : 1;
  j += F(",\"link\":1");
  j += F(",\"temp\":");
  j += gTempValid ? String(gTemp, 1) : String("0.0");
  j += F(",\"hum\":");
  j += gTempValid ? String(gHum, 1) : String("0.0");
  j += F(",\"light\":");
  j += gLight;
  j += F(",\"rssi\":");
  j += WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  j += F(",\"ssid\":\"");
  j += WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String("--");
  j += F("\",\"ip\":\"");
  j += WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("--");
  j += F("\"}");
  return j;
}

/* ===================== 网页（存在 Flash 里，省内存） ===================== */
static const char PAGE[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="theme-color" content="#0b1117">
<title>智慧教室 · 远程控制</title>
<style>
*{box-sizing:border-box}
body{margin:0;min-height:100vh;padding:18px 16px 28px;color:#e7eff7;font-family:-apple-system,BlinkMacSystemFont,"Microsoft YaHei",sans-serif;background:radial-gradient(700px 420px at 15% -10%,rgba(75,227,200,.13),transparent 70%),#0b1117}
.wrap{max-width:460px;margin:0 auto}
h1{font-size:19px;margin:0 0 5px;letter-spacing:.02em}
.sub{margin:0 0 16px;font-size:11.5px;color:#7b90a3;font-family:ui-monospace,Consolas,monospace;word-break:break-all}
.stats{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-bottom:14px}
.stat{background:linear-gradient(180deg,#121f2b,#0d161f);border:1px solid #1c2b3a;border-radius:12px;padding:10px 12px}
.stat span{display:block;font-size:10px;color:#7b90a3;letter-spacing:.12em;text-transform:uppercase;font-family:ui-monospace,monospace}
.stat b{font-size:21px;font-family:ui-monospace,Consolas,monospace;font-weight:700;font-variant-numeric:tabular-nums}
.stat i{font-style:normal;font-size:11px;color:#7b90a3;margin-left:2px}
.dev{background:linear-gradient(180deg,#121f2b,#0d161f);border:1px solid #1c2b3a;border-radius:14px;padding:14px;margin-bottom:12px;transition:border-color .25s,background .25s}
.dev.on{border-color:rgba(75,227,200,.45);background:rgba(75,227,200,.07)}
.head{display:flex;align-items:center;gap:9px;margin-bottom:8px}
.name{font-size:14.5px;flex:1}
.badge{font-family:ui-monospace,monospace;font-size:11px;letter-spacing:.08em;padding:3px 9px;border-radius:999px;border:1px solid #1c2b3a;color:#7b90a3}
.dev.on .badge{color:#4be3c8;border-color:rgba(75,227,200,.4);background:rgba(75,227,200,.1)}
.pin{font-family:ui-monospace,monospace;font-size:10.5px;color:#7b90a3;margin:0 0 12px}
.btns{display:grid;grid-template-columns:repeat(3,1fr);gap:8px}
button{appearance:none;border:1px solid #1c2b3a;background:rgba(255,255,255,.03);color:#e7eff7;font-size:14px;padding:11px 0;border-radius:9px;font-family:inherit;cursor:pointer;transition:border-color .2s,color .2s,background .2s}
button:active{transform:translateY(1px)}
button.on-b{border-color:rgba(75,227,200,.5);color:#4be3c8;background:rgba(75,227,200,.12)}
button.off-b{border-color:rgba(255,107,107,.45);color:#ff6b6b;background:rgba(255,107,107,.1)}
button.auto-b{border-color:rgba(111,157,255,.45);color:#6f9dff;background:rgba(111,157,255,.1)}
.foot{font-size:11.5px;color:#7b90a3;font-family:ui-monospace,monospace;margin:6px 0 0;line-height:1.75}
.foot b{color:#4be3c8;font-weight:600}
</style>
</head>
<body>
<div class="wrap">
  <h1>智慧教室 · 远程控制</h1>
  <p class="sub" id="sub">NodeMCU · 读取状态中…</p>

  <div class="stats">
    <div class="stat"><span>Temp</span><b id="vT">--</b><i>&#8451;</i></div>
    <div class="stat"><span>Hum</span><b id="vH">--</b><i>%</i></div>
    <div class="stat"><span>Light</span><b id="vL">--</b><i>ADC</i></div>
  </div>

  <div class="dev" id="dFan">
    <div class="head"><span class="name">风扇</span><span class="badge" id="bFan">OFF</span></div>
    <p class="pin" id="pFan">模式：--</p>
    <div class="btns">
      <button class="on-b" data-dev="fan" data-act="on">开</button>
      <button class="off-b" data-dev="fan" data-act="off">关</button>
      <button class="auto-b" data-dev="fan" data-act="auto">自动</button>
    </div>
  </div>

  <div class="dev" id="dLamp">
    <div class="head"><span class="name">照明灯</span><span class="badge" id="bLamp">OFF</span></div>
    <p class="pin" id="pLamp">模式：--</p>
    <div class="btns">
      <button class="on-b" data-dev="lamp" data-act="on">开</button>
      <button class="off-b" data-dev="lamp" data-act="off">关</button>
      <button class="auto-b" data-dev="lamp" data-act="auto">自动</button>
    </div>
  </div>

  <p class="foot" id="foot">WiFi 连接中…</p>
</div>
<script>
function $(i){return document.getElementById(i);}
function paint(s){
  $('vT').textContent = s.temp > 0 ? s.temp.toFixed(1) : '--';
  $('vH').textContent = s.hum  > 0 ? s.hum.toFixed(1)  : '--';
  $('vL').textContent = s.light > 0 ? s.light : '--';
  $('bFan').textContent = s.fan ? 'ON' : 'OFF';
  $('dFan').className = 'dev' + (s.fan ? ' on' : '');
  $('pFan').textContent = '模式：' + (s.fanMode ? '手动' : '自动（28 / 27℃ 回差）');
  $('bLamp').textContent = s.lamp ? 'ON' : 'OFF';
  $('dLamp').className = 'dev' + (s.lamp ? ' on' : '');
  $('pLamp').textContent = '模式：' + (s.lampMode ? '手动' : '自动（光照双阈值）');
  $('sub').textContent = 'NodeMCU · WiFi ' + (s.ssid || '--') + ' · ' + (s.ip || '--');
  $('foot').innerHTML = 'WiFi <b>已连接</b> · 信号 ' + s.rssi + ' dBm · 每秒同步';
}
function get(u){return fetch(u).then(function(r){if(!r.ok)throw 0;return r.json();});}
function refresh(){get('/api/state').then(paint).catch(function(){$('foot').textContent='网页与主板断开，请刷新重试';});}
var bs=document.querySelectorAll('button[data-dev]');
for(var i=0;i<bs.length;i++){bs[i].onclick=function(){
  var d=this.getAttribute('data-dev'), a=this.getAttribute('data-act');
  get('/api/set?dev='+d+'&act='+a).then(paint).catch(function(){$('foot').textContent='指令发送失败，请重试';});
};}
refresh();
setInterval(refresh,1000);
</script>
</body>
</html>)rawliteral";

void showPage() {
  corsHeader();
  /* 页面存在 Flash 里，用 send_P 直接发，不占 RAM */
  server.send_P(200, PSTR("text/html; charset=utf-8"), PAGE);
}

void apiState() {
  corsHeader();
  server.send(200, "application/json; charset=utf-8", stateJson());
}

/* act：0=关 1=开 2=自动 */
void webControl(bool isFan, int act) {
  if (act == 2) {
    if (isFan) fanAuto = true;
    else       ledAuto = true;
  } else {
    bool on = (act == 1);
    if (isFan) { fanAuto = false; fanManualOn = on; }
    else       { ledAuto = false; ledManualOn = on; }
  }
  applyOutputs();
  Serial.printf("[WiFi] 网页指令：%s -> %s\n",
                isFan ? "风扇" : "灯", act == 2 ? "自动" : (act == 1 ? "开" : "关"));
}

void apiSet() {
  String dev = server.arg("dev");
  String act = server.arg("act");
  int a = -1;
  if      (act == "on")   a = 1;
  else if (act == "off")  a = 0;
  else if (act == "auto") a = 2;

  if (a >= 0) {
    if      (dev == "fan")  webControl(true, a);
    else if (dev == "lamp") webControl(false, a);
  }
  apiState();
}

/* 排查风扇/接线用：/api/test?dev=fan&act=fwd | rev | stop （8 秒后自动恢复） */
void apiTest() {
  String dev = server.arg("dev");
  String act = server.arg("act");
  if (dev == "fan") {
    if      (act == "fwd") testFan = 1;
    else if (act == "rev") testFan = 2;
    else                   testFan = 0;
    testFanMs = millis();
    Serial.printf("[TEST] 风扇强制驱动: %s\n", act.c_str());
  }
  corsHeader();
  server.send(200, "text/plain; charset=utf-8",
              testFan == 1 ? "fan FWD 8s" : (testFan == 2 ? "fan REV 8s" : "fan test off"));
}

/* ===================== WiFi 连接与重连 ===================== */
void wifiLoop() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiPrinted) {
      wifiPrinted = true;
      Serial.print(F("[WiFi] 已连上 "));
      Serial.print(WiFi.SSID());
      Serial.print(F("，网页地址 http://"));
      Serial.print(WiFi.localIP());
      Serial.println(F("/"));
      mdnsStarted = MDNS.begin(WIFI_HOSTNAME);
      if (mdnsStarted) Serial.println(F("[WiFi] 也可以用 http://smart-classroom.local/"));
    }
    if (mdnsStarted) MDNS.update();
  } else {
    wifiPrinted = false;
    mdnsStarted = false;
    if (millis() - lastReconnect > 5000) {
      lastReconnect = millis();
      WiFi.reconnect();
      Serial.println(F("[WiFi] 未连接，正在重试..."));
    }
  }
}

/* ===================== 带“顺手处理网页请求”的延时 =====================
 * 原程序的 delay(1000) 换成本函数：边等边处理浏览器请求，
 * 这样采样间隔、控制节奏和第一版完全一样，网页也不会卡住。
 */
void waitWithServer(uint32_t ms) {
  uint32_t start = millis();
  while (millis() - start < ms) {
    server.handleClient();
    if (mdnsStarted) MDNS.update();
    delay(5);
  }
}

/* ===================== 初始化 / 主循环 ===================== */
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println(F("=== Smart Classroom Node Boot ==="));

  /* 输出引脚初始化：先把风扇两脚拉低，避免复位瞬间弱上拉导致误转 */
  pinMode(FAN_FI, OUTPUT);
  pinMode(FAN_BI, OUTPUT);
  digitalWrite(FAN_FI, LOW);
  digitalWrite(FAN_BI, LOW);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  /* I2C 初始化（OLED） */
  Wire.begin(OLED_SDA, OLED_SCL);

  /* OLED 初始化 */
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println(F("OLED init failed, check SDA/SCL/addr"));
  }
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println(F("Booting..."));
  display.display();

  /* DHT11 初始化 */
  dht.begin();

  /* WiFi + 网页服务器（板载 ESP8266，不需要额外模块） */
  WiFi.mode(WIFI_STA);
  WiFi.hostname(WIFI_HOSTNAME);
  WiFi.setAutoReconnect(true);
  if (USE_STATIC_IP) {
    WiFi.config(STATIC_IP, STATIC_GATEWAY, STATIC_SUBNET, STATIC_DNS);
    Serial.print(F("固定 IP: "));
    Serial.println(STATIC_IP);
  } else {
    Serial.println(F("IP: DHCP 自动获取"));
  }
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print(F("WiFi connecting to "));
  Serial.println(WIFI_SSID);

  server.on("/", HTTP_GET, showPage);
  server.on("/api/state", HTTP_GET, apiState);
  server.on("/api/set", HTTP_GET, apiSet);
  server.on("/api/test", HTTP_GET, apiTest);
  server.on("/", HTTP_OPTIONS, []() { corsHeader(); server.send(204); });
  server.on("/api/state", HTTP_OPTIONS, []() { corsHeader(); server.send(204); });
  server.on("/api/set", HTTP_OPTIONS, []() { corsHeader(); server.send(204); });
  server.onNotFound([]() {
    corsHeader();
    server.send(404, "text/plain; charset=utf-8", "Not found");
  });
  server.begin();

  Serial.println(F("Setup done."));
}

void loop() {
  /* ---------- 0. WiFi / 网页 ---------- */
  wifiLoop();

  /* ---------- 1. 读传感器 ---------- */
  float hum  = dht.readHumidity();
  float temp = dht.readTemperature();
  int   light = analogRead(LIGHTPIN);   // 0~1023

  /* DHT11 偶尔会读失败，做容错 */
  if (isnan(hum) || isnan(temp)) {
    gTempValid = false;
    Serial.println(F("DHT read error, retry..."));
    waitWithServer(1000);
    return;
  }
  gTemp = temp;
  gHum  = hum;
  gLight = light;
  gTempValid = true;

  /* ---------- 1.5 光敏方向标定（上电先采若干次求基准） ---------- */
  static int  calibSum = 0;
  static int  calibCnt = 0;
  if (!lightCalib) {
    calibSum += light;
    calibCnt++;
    if (calibCnt >= LIGHT_SAMPLES) {
      lightBase = calibSum / calibCnt;
      lightCalib = true;
      Serial.printf("Light base=%d\n", lightBase);
    }
    waitWithServer(1000);
    return;
  }

  /* 判断当前是否偏暗：本模块为"越暗数值越大"，数值高于基准判暗 */
  int diff = light - lightBase;
  // 开灯：明显高于基准；关灯：回到基准附近（回差防抖）
  bool darkCandidate   = (light > lightBase + LIGHT_DELTA_ON);
  bool brightCandidate = (light < lightBase + LIGHT_DELTA_OFF);

  /* ---------- 2. 自动控制（带回差，防抖动）—— 逻辑与第一版完全一致 ---------- */
  // 风扇：高温开，降温到阈值以下再关
  if (!fanOn && temp > TEMP_ON)      fanOn = true;
  else if (fanOn && temp <= TEMP_OFF) fanOn = false;

  // 灯：连续 LIGHT_STABLE 次满足条件才切换，避免光敏瞬时抖动误亮
  if (!ledOn && darkCandidate) {
    lightStableCnt++;
    if (lightStableCnt >= LIGHT_STABLE) { ledOn = true; lightStableCnt = 0; }
  } else if (ledOn && brightCandidate) {
    lightStableCnt++;
    if (lightStableCnt >= LIGHT_STABLE) { ledOn = false; lightStableCnt = 0; }
  } else {
    lightStableCnt = 0;
  }

  /* 自动结果 + 手动结果合成最终输出：手动优先 */
  applyOutputs();

  /* ---------- 3. 串口打印（格式与第一版一致，末尾追加模式说明） ---------- */
  Serial.printf("Temp: %.1f C  Hum: %.1f %%  Light: %d  Base: %d  Diff: %d  Fan: %s  Lamp: %s\n",
                temp, hum, light, lightBase, diff,
                fanOut ? "ON" : "OFF",
                ledOut ? "ON" : "OFF");
  Serial.printf("Ctrl: Fan=%s/%s  Lamp=%s/%s\n",
                fanAuto ? "AUTO" : "MANUAL", fanOut ? "ON" : "OFF",
                ledAuto ? "AUTO" : "MANUAL", ledOut ? "ON" : "OFF");

  /* ---------- 4. OLED 显示 ---------- */
  display.clearDisplay();

  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println(F("Smart Classroom"));

  display.setCursor(0, 14);
  display.print(F("Temp: "));
  display.print(temp, 1);
  display.print(F(" C"));

  display.setCursor(0, 26);
  display.print(F("Hum : "));
  display.print(hum, 1);
  display.print(F(" %"));

  display.setCursor(0, 38);
  display.print(F("Light: "));
  display.print(light);

  /* 星号表示这一路已被网页手动接管 */
  display.setCursor(0, 50);
  display.print(F("Fan:"));
  display.print(fanOut ? "ON" : "OFF");
  if (!fanAuto) display.print('*');
  display.print(F(" Lamp:"));
  display.print(ledOut ? "ON" : "OFF");
  if (!ledAuto) display.print('*');

  display.display();

  waitWithServer(1000);   // 1 秒采集刷新一次（期间继续响应网页）
}
