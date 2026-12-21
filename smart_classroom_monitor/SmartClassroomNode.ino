/*
 * ============================================================================
 *  智慧教室环境监测 · ESP8266 节点固件 v2.0
 *  《Linux 网络编程》ESP8266 实训六 · 综合项目
 * ----------------------------------------------------------------------------
 *  功能：
 *    1. 采集温度/湿度（DHT11）、光照（光敏分压 A0）
 *    2. 自动控制：温度 ≥28℃ 开风扇（≤27℃ 关）；光照 ≤30% 开灯（≥45% 关）
 *       带回差防抖，本地闭环，断网也照常工作
 *    3. 0.96 寸 I2C OLED 本地显示全部状态
 *    4. UDP 5000 接收 DISCOVER 自动发现网关（不写死 IP）
 *    5. TCP 8000 自定义二进制协议：REGISTER / DATA(8B) / HEARTBEAT / CONTROL / ACK
 *    6. 5s 上报 + 5s 心跳，8s 无 ACK 判链路失效，3s 退避重连
 * ----------------------------------------------------------------------------
 *  三块板只改下面的「用户配置区」
 * ============================================================================
 */

#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>

/* ============================ 用户配置区 ============================ */
#define NODE_ID       1                      /* 1=主讲区 2=后排 3=窗边      */
#define NODE_LABEL    "主讲区"                /* 串口打印用（中文，UTF-8）    */
#define NODE_EN       "MAIN"                 /* OLED 用英文：MAIN/REAR/WINDOW */

#define WIFI_SSID     "Xiaomi 14 Pro"           /* ← 改成 2.4GHz 的 WiFi 名称   */
#define WIFI_PASS     "1234567890"           /* ← 改成密码                  */

/* 交换机做了端口隔离、收不到广播时，可在这里填网关 IP 兜底；留空表示只靠发现 */
#define GATEWAY_HINT  ""

/* ============================ 引脚定义 ============================ */
/*  NodeMCU: D1=GPIO5 D2=GPIO4 D5=GPIO14 D6=GPIO12 D7=GPIO13 A0=ADC        */
#define OLED_SDA      D2
#define OLED_SCL      D1
#define DHT_PIN       D5
#define LIGHT_PIN     D6                     /* 照明灯（继电器/LED）高电平有效 */
#define FAN_PIN       D7                     /* 风扇（三极管/继电器）高电平有效*/
#define LDR_PIN       A0

#define OLED_ADDR     0x3C                   /* 个别模块是 0x3D              */
#define SCREEN_W      128
#define SCREEN_H      64
#define DHT_TYPE      DHT11

/* ============================ 自动控制阈值 ============================ */
#define TEMP_FAN_ON    28.0f                 /* 温度 ≥ 28.0℃ 开风扇         */
#define TEMP_FAN_OFF   27.0f                 /* 温度 ≤ 27.0℃ 关风扇（回差）  */
#define LUX_LIGHT_ON   30                    /* 光照 ≤ 30% 开灯             */
#define LUX_LIGHT_OFF  45                    /* 光照 ≥ 45% 关灯（回差）      */

/* 心跳式的串口状态行间隔（ms）：没接网关时也能看到节点是活的 */
#define STATUS_INTERVAL  10000

/* ============================ 协议常量 ============================ */
#define PROTO_MAGIC0      0xAA
#define PROTO_MAGIC1      0x55
#define PROTO_VER         0x01
#define PROTO_HDR_LEN     8
#define PROTO_MAX_PAYLOAD 512

#define PKT_REGISTER      0x01
#define PKT_DATA          0x02
#define PKT_HEARTBEAT     0x03
#define PKT_CONTROL       0x04
#define PKT_ACK           0x05

#define CMD_TARGET_LIGHT  0x00
#define CMD_TARGET_FAN    0x01
#define CMD_TARGET_AUTO   0x02

/* ============================ 时间参数（毫秒） ============================ */
#define TCP_PORT        8000
#define UDP_PORT        5000
#define DATA_INTERVAL   5000                 /* 数据上报周期                 */
#define HB_INTERVAL     5000                 /* 心跳周期                     */
#define ACK_TIMEOUT     8000                 /* 无 ACK 判失效                */
#define RETRY_MS        3000                 /* 重连退避                     */
#define WIFI_RETRY_MS   5000
#define CTRL_INTERVAL   500                  /* 采样 + 自动控制节拍          */
#define DISPLAY_MS      500                  /* OLED 刷新                    */
#define RX_MAX          1024

/* ============================ 全局状态 ============================ */
WiFiClient   client;
WiFiUDP      udp;
IPAddress    gwIp;
bool         gwKnown = false;

float        lastTemp = NAN;
float        lastHumi = NAN;
int          lastLux  = 0;
bool         lightOn  = false;
bool         fanOn    = false;
bool         autoMode = true;

bool         registered = false;
uint32_t     lastData = 0, lastHb = 0, lastAck = 0;
uint32_t     lastTry = 0, lastWifiTry = 0, lastDisplay = 0, lastBlink = 0;
uint32_t     lastCtrl = 0;
bool         blinkOn = false;

uint8_t      rxBuf[RX_MAX];
size_t       rxLen = 0;

DHT               dht(DHT_PIN, DHT_TYPE);
Adafruit_SSD1306  oled(SCREEN_W, SCREEN_H, &Wire, -1);
bool              oledOk = false;

struct Frame {
  uint8_t  type;
  uint16_t dev_id;
  uint16_t len;
  uint8_t  payload[PROTO_MAX_PAYLOAD];
};

/* ============================ 协议实现 ============================ */
static uint8_t xorSum(const uint8_t *p, size_t n)
{
  uint8_t x = 0;
  for (size_t i = 0; i < n; i++)
    x ^= p[i];
  return x;
}

static size_t packFrame(uint8_t *out, size_t cap, uint8_t type,
                        const uint8_t *pl, uint16_t len)
{
  size_t total = PROTO_HDR_LEN + len + 1;
  if (total > cap || len > PROTO_MAX_PAYLOAD)
    return 0;

  out[0] = PROTO_MAGIC0;
  out[1] = PROTO_MAGIC1;
  out[2] = PROTO_VER;
  out[3] = type;
  out[4] = (uint8_t)(NODE_ID >> 8);
  out[5] = (uint8_t)(NODE_ID & 0xFF);
  out[6] = (uint8_t)(len >> 8);
  out[7] = (uint8_t)(len & 0xFF);
  if (len && pl)
    memcpy(out + PROTO_HDR_LEN, pl, len);
  out[PROTO_HDR_LEN + len] = xorSum(out, PROTO_HDR_LEN + len);
  return total;
}

/* 返回 1=取到完整帧 0=半包 -1=坏帧（已重同步） */
static int parseFrame(uint8_t *buf, size_t *len, Frame *out)
{
  size_t i = 0;

  while (i + 2 <= *len && !(buf[i] == PROTO_MAGIC0 && buf[i + 1] == PROTO_MAGIC1))
    i++;
  if (i)
    memmove(buf, buf + i, *len - i), *len -= i;

  if (*len < PROTO_HDR_LEN)
    return 0;
  if (buf[2] != PROTO_VER) {
    memmove(buf, buf + 1, *len - 1), (*len)--;
    return -1;
  }

  uint16_t plen = ((uint16_t)buf[6] << 8) | buf[7];
  if (plen > PROTO_MAX_PAYLOAD) {
    memmove(buf, buf + 2, *len - 2), *len -= 2;
    return -1;
  }

  size_t total = PROTO_HDR_LEN + plen + 1;
  if (*len < total)
    return 0;

  if (xorSum(buf, PROTO_HDR_LEN + plen) != buf[PROTO_HDR_LEN + plen]) {
    memmove(buf, buf + 2, *len - 2), *len -= 2;
    return -1;
  }

  out->type   = buf[3];
  out->dev_id = ((uint16_t)buf[4] << 8) | buf[5];
  out->len    = plen;
  if (plen)
    memcpy(out->payload, buf + PROTO_HDR_LEN, plen);

  memmove(buf, buf + total, *len - total);
  *len -= total;
  return 1;
}

/* ============================ 执行器 ============================ */
static void setLight(bool on)
{
  lightOn = on;
  digitalWrite(LIGHT_PIN, on ? HIGH : LOW);
}

static void setFan(bool on)
{
  fanOn = on;
  digitalWrite(FAN_PIN, on ? HIGH : LOW);
}

/* 自动模式：阈值 + 回差，落在带内保持原状态 */
static void applyAutoControl()
{
  if (!autoMode)
    return;

  if (!isnan(lastTemp)) {
    if (!fanOn && lastTemp >= TEMP_FAN_ON) {
      setFan(true);
      Serial.printf("[自动] 温度 %.1f >= %.1f，开风扇\n", lastTemp, TEMP_FAN_ON);
    } else if (fanOn && lastTemp <= TEMP_FAN_OFF) {
      setFan(false);
      Serial.printf("[自动] 温度 %.1f <= %.1f，关风扇\n", lastTemp, TEMP_FAN_OFF);
    }
  }

  if (!lightOn && lastLux <= LUX_LIGHT_ON) {
    setLight(true);
    Serial.printf("[自动] 光照 %d%% <= %d%%，开灯\n", lastLux, LUX_LIGHT_ON);
  } else if (lightOn && lastLux >= LUX_LIGHT_OFF) {
    setLight(false);
    Serial.printf("[自动] 光照 %d%% >= %d%%，关灯\n", lastLux, LUX_LIGHT_OFF);
  }
}

/* ============================ OLED 显示 ============================ */
static void drawDisplay()
{
  if (!oledOk)
    return;

  char l0[22], l1[22], l2[22], l3[22], l4[22];

  snprintf(l0, sizeof l0, "ROOM %d  %s", NODE_ID, NODE_EN);
  snprintf(l1, sizeof l1, "T:%.1fC  H:%.1f%%",
           isnan(lastTemp) ? 0.0f : lastTemp,
           isnan(lastHumi) ? 0.0f : lastHumi);
  snprintf(l2, sizeof l2, "LUX:%3d%%  %s", lastLux, autoMode ? "AUTO" : "MANUAL");
  snprintf(l3, sizeof l3, "LAMP:%-3s FAN:%-3s",
           lightOn ? "ON" : "OFF", fanOn ? "ON" : "OFF");
  if (WiFi.status() != WL_CONNECTED)
    snprintf(l4, sizeof l4, "no-wifi");
  else if (!client.connected())
    snprintf(l4, sizeof l4, "%s no-srv", WiFi.localIP().toString().c_str());
  else
    snprintf(l4, sizeof l4, "%s", WiFi.localIP().toString().c_str());

  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);

  oled.setCursor(0, 0);  oled.print(l0);
  oled.drawLine(0, 9, SCREEN_W, 9, SSD1306_WHITE);
  oled.setCursor(0, 12); oled.print(l1);
  oled.setCursor(0, 24); oled.print(l2);
  oled.setCursor(0, 36); oled.print(l3);
  oled.setCursor(0, 48); oled.print(l4);
  oled.display();
}

/* ============================ 发送 ============================ */
static void sendFrame(uint8_t type, const uint8_t *pl, uint16_t len)
{
  uint8_t out[PROTO_HDR_LEN + PROTO_MAX_PAYLOAD + 1];
  if (!client.connected())
    return;

  size_t n = packFrame(out, sizeof out, type, pl, len);
  if (n == 0)
    return;

  if (client.write(out, n) != n) {
    client.stop();
    registered = false;
    return;
  }
  lastAck = millis();   /* 发出即刷新计时，等待对端 ACK */
}

/* ============================ WiFi / 发现 ============================ */
static bool     wifiTried = false;
static uint32_t wifiTriedAt = 0;
static uint32_t wifiReportAt = 0;

static void maintainWifi()
{
  if (WiFi.status() == WL_CONNECTED) {
    wifiTried = false;
    return;
  }

  uint32_t now = millis();

  if (!wifiTried) {
    wifiTried = true;
    wifiTriedAt = now;
    wifiReportAt = now;
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.printf("[WiFi] 正在连接 \"%s\"（密码 %u 位）...\n",
                  WIFI_SSID, (unsigned)strlen(WIFI_PASS));
    return;
  }

  /* 每 3s 报一次状态码：1=扫不到该 WiFi，4=连接失败，7=断开 */
  if (now - wifiReportAt >= 3000) {
    wifiReportAt = now;
    int st = (int)WiFi.status();
    const char *why;
    switch (st) {
      case 0:  why = "空闲/正在尝试"; break;
      case 1:  why = "扫不到这个 WiFi：名字不对 / 热点没开 / 只开了 5G 频段"; break;
      case 4:  why = "连接失败：密码错或热点拒绝"; break;
      case 5:  why = "连接丢失"; break;
      case 6:  why = "WiFi 已关闭"; break;
      case 7:  why = "已断开，等待重连"; break;
      default: why = "其它"; break;
    }
    Serial.printf("[WiFi] 状态=%d（%s）当前信道=%d RSSI=%d\n",
                  st, why, WiFi.channel(), WiFi.RSSI());
  }

  if (now - wifiTriedAt > 15000) {          /* 15s 没连上，彻底重来 */
    wifiTried = false;
    WiFi.disconnect();
    Serial.println("[WiFi] 15s 未连上，重新发起连接");
  }
}

static void pollDiscover()
{
  int sz = udp.parsePacket();
  if (sz <= 0)
    return;

  char buf[64];
  int n = udp.read(buf, sizeof buf - 1);
  if (n <= 0)
    return;
  buf[n] = '\0';

  if (strncmp(buf, "DISCOVER", 8) == 0) {
    IPAddress src = udp.remoteIP();      /* 源地址就是网关地址，不写死 */
    if (!gwKnown || gwIp != src) {
      gwIp = src;
      gwKnown = true;
      Serial.printf("[发现] 学习到网关地址 %s:%d\n",
                    gwIp.toString().c_str(), TCP_PORT);
      if (client.connected())
        client.stop(), registered = false;   /* 网关换了，重建连接 */
    }
    udp.beginPacket(udp.remoteIP(), udp.remotePort());
    udp.printf("HERE id=%d ip=%s fw=2.0", NODE_ID, WiFi.localIP().toString().c_str());
    udp.endPacket();
  }
}

/* ============================ TCP ============================ */
static void maintainTcp()
{
  if (client.connected())
    return;

  if (gwKnown) {
    uint32_t now = millis();
    if (now - lastTry < RETRY_MS)
      return;
    lastTry = now;

    Serial.printf("[TCP] 连接网关 %s:%d ...\n", gwIp.toString().c_str(), TCP_PORT);
    client.setTimeout(3000);            /* 连接超时 3s（ESP8266 的 connect 只有两参） */
    if (client.connect(gwIp, TCP_PORT)) {
      registered = false;
      rxLen = 0;
      sendFrame(PKT_REGISTER, NULL, 0);
      Serial.println("[TCP] 已连接，发送 REGISTER");
    } else {
      Serial.println("[TCP] 连接失败，稍后重试");
    }
  } else if (strlen(GATEWAY_HINT) > 2) {
    IPAddress hint;
    if (hint.fromString(GATEWAY_HINT)) {
      gwIp = hint;
      gwKnown = true;
    }
  }
}

static void handleFrame(const Frame &f)
{
  switch (f.type) {
    case PKT_CONTROL: {
      if (f.len < 2)
        break;
      uint8_t target = f.payload[0];
      uint8_t value  = f.payload[1] ? 1 : 0;

      if (target == CMD_TARGET_LIGHT) {
        setLight(value);
        autoMode = false;                       /* 手动接管 */
        Serial.printf("[控制] 照明 -> %s（手动接管）\n", value ? "ON" : "OFF");
      } else if (target == CMD_TARGET_FAN) {
        setFan(value);
        autoMode = false;
        Serial.printf("[控制] 风扇 -> %s（手动接管）\n", value ? "ON" : "OFF");
      } else if (target == CMD_TARGET_AUTO) {
        autoMode = value;
        Serial.printf("[控制] 自动模式 -> %s\n", value ? "ON" : "OFF");
      }

      uint8_t ack[2] = { 0, PKT_CONTROL };
      sendFrame(PKT_ACK, ack, 2);
      break;
    }

    case PKT_ACK:
      if (!registered && f.len >= 2 && f.payload[1] == PKT_REGISTER) {
        registered = true;
        Serial.println("[TCP] 注册成功，开始上报");
      }
      break;

    default:
      break;
  }
}

static void pollTcp()
{
  if (!client.connected()) {
    if (registered) {
      registered = false;
      Serial.println("[TCP] 连接已断开");
    }
    return;
  }

  while (client.available()) {
    int room = (int)sizeof(rxBuf) - (int)rxLen;
    if (room <= 0) {
      rxLen = 0;                        /* 防御：缓冲区塞满直接丢 */
      break;
    }
    int n = client.read(rxBuf + rxLen, room);
    if (n <= 0)
      break;
    rxLen += n;
  }

  Frame f;
  int guard = 0;
  int rc;
  while ((rc = parseFrame(rxBuf, &rxLen, &f)) == 1 && guard++ < 16)
    handleFrame(f);

  /* 8s 没收到 ACK -> 认为链路半死，主动断开重连 */
  if (registered && millis() - lastAck > ACK_TIMEOUT) {
    Serial.println("[TCP] 8s 无响应，主动断开重连");
    client.stop();
    registered = false;
  }
}

/* ============================ 采集与上报 ============================ */
static void sampleSensors()
{
  static uint32_t lastDht = 0;
  uint32_t now = millis();

  /* DHT11 手册要求两次读取间隔 ≥1s，这里取 2s，读太勤会返回 NaN */
  if (now - lastDht >= 2000) {
    lastDht = now;
    float t = dht.readTemperature();
    float h = dht.readHumidity();

    if (!isnan(t) && t > -20 && t < 80)
      lastTemp = t;
    if (!isnan(h) && h >= 0 && h <= 100)
      lastHumi = h;
  }

  int raw = analogRead(LDR_PIN);
  lastLux = map(constrain(raw, 0, 1023), 0, 1023, 0, 100);
}

static void sendData()
{
  if (isnan(lastTemp) || isnan(lastHumi)) {
    Serial.println("[数据] DHT11 读取失败，本次跳过（检查 D5 接线与上拉电阻）");
    return;
  }

  int16_t  rt = (int16_t)lroundf(lastTemp * 10.0f);
  uint16_t rh = (uint16_t)lroundf(lastHumi * 10.0f);

  /* 8 字节：温度2 + 湿度2 + 光照1 + 灯1 + 风扇1 + 自动1 */
  uint8_t pl[8];
  pl[0] = (uint8_t)(rt >> 8);
  pl[1] = (uint8_t)(rt & 0xFF);
  pl[2] = (uint8_t)(rh >> 8);
  pl[3] = (uint8_t)(rh & 0xFF);
  pl[4] = (uint8_t)lastLux;
  pl[5] = lightOn ? 1 : 0;
  pl[6] = fanOn ? 1 : 0;
  pl[7] = autoMode ? 1 : 0;

  sendFrame(PKT_DATA, pl, sizeof pl);
  Serial.printf("[数据] T=%.1fC H=%.1f%% LUX=%d%% LAMP=%d FAN=%d AUTO=%d\n",
                lastTemp, lastHumi, lastLux,
                (int)lightOn, (int)fanOn, (int)autoMode);
}

/* ============================ setup / loop ============================ */
void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("==============================================");
  Serial.printf(" 智慧教室环境监测节点 #%d（%s） v2.0\n", NODE_ID, NODE_LABEL);
  Serial.println("==============================================");

  pinMode(LIGHT_PIN, OUTPUT);
  pinMode(FAN_PIN, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);
  pinMode(LDR_PIN, INPUT);
  setLight(false);
  setFan(false);
  digitalWrite(LED_BUILTIN, HIGH);       /* 板载灯低电平亮，先灭 */

  dht.begin();
  delay(1000);

  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.setClock(400000);
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOk) {
    Serial.println("[OLED] SSD1306 初始化成功");
    oled.clearDisplay();
    oled.setTextSize(1);
    oled.setTextColor(SSD1306_WHITE);
    oled.setCursor(0, 0);
    oled.print("Smart Classroom");
    oled.setCursor(0, 16);
    char boot[22];
    snprintf(boot, sizeof boot, "Node %d  %s", NODE_ID, NODE_EN);
    oled.print(boot);
    oled.setCursor(0, 32);
    oled.print("Connecting WiFi");
    oled.display();
  } else {
    Serial.println("[OLED] 初始化失败，继续运行（检查 SDA=D2 SCL=D1 与地址 0x3C）");
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  Serial.printf("[WiFi] 正在连接 %s ...\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  udp.begin(UDP_PORT);
  lastWifiTry = millis();
}

void loop()
{
  uint32_t now = millis();

  maintainWifi();

  if (WiFi.status() == WL_CONNECTED) {
    static bool udpReady = false;
    static IPAddress lastLocal;

    if (!udpReady || lastLocal != WiFi.localIP()) {
      udp.stop();
      if (udp.begin(UDP_PORT)) {
        udpReady = true;
        lastLocal = WiFi.localIP();
        Serial.printf("[UDP] 监听 %d，本机 IP %s\n",
                      UDP_PORT, WiFi.localIP().toString().c_str());
      }
    }
    if (udpReady)
      pollDiscover();

    maintainTcp();
    pollTcp();

    if (client.connected() && registered) {
      if (now - lastData >= DATA_INTERVAL) {
        lastData = now;
        sendData();
      }
      if (now - lastHb >= HB_INTERVAL) {
        lastHb = now;
        sendFrame(PKT_HEARTBEAT, NULL, 0);
      }
    }
  }

  /* 采样 + 自动控制：固定 0.5s 节拍，与是否联网无关，断网也能保护设备 */
  if (now - lastCtrl >= CTRL_INTERVAL) {
    lastCtrl = now;
    sampleSensors();
    applyAutoControl();
  }

  if (now - lastDisplay >= DISPLAY_MS) {
    lastDisplay = now;
    drawDisplay();
  }

  /* 板载灯当网络状态灯：在线常亮，断开慢闪 */
  if (client.connected()) {
    digitalWrite(LED_BUILTIN, LOW);
  } else if (now - lastBlink >= 500) {
    lastBlink = now;
    blinkOn = !blinkOn;
    digitalWrite(LED_BUILTIN, blinkOn ? LOW : HIGH);
  }

  /* 每 10s 打一行状态，没接网关时也能确认节点活着 */
  static uint32_t lastStatus = 0;
  if (now - lastStatus >= STATUS_INTERVAL) {
    lastStatus = now;
    Serial.printf("[状态] WiFi=%d IP=%s 注册=%d T=%.1fC H=%.1f%% LUX=%d%% 灯=%d 风扇=%d 自动=%d\n",
                  (int)WiFi.status(),
                  WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "-",
                  (int)registered, lastTemp, lastHumi, lastLux,
                  (int)lightOn, (int)fanOn, (int)autoMode);
  }

  delay(10);
  yield();
}
