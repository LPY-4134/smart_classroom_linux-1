/*
 * 智慧教室环境监测 —— ESP8266 节点固件（第一版：本地采集 + 自动控制）
 * 功能：
 *   1. DHT11 采集温度、湿度
 *   2. 光敏传感器采集光照亮度（A0 模拟口）
 *   3. 0.96 寸 I2C OLED 本地显示温湿度、光照、风扇/灯状态
 *   4. 温度 > 28℃ 自动开风扇；光线偏暗自动开灯
 * 说明：
 *   本版先跑通硬件本地逻辑；联网上报（UDP 发现 / TCP 心跳 / 远程控制）在下一版加入。
 * 适用板卡：NodeMCU ESP8266 V3（esp8266:esp8266 核心）
 */

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>

/* ===================== 引脚定义（按接线表对应） ===================== */
#define DHTPIN        D4      // DHT11 数据线 -> GPIO2 (D4)
#define DHTTYPE       DHT11   // 温湿度传感器型号
#define LIGHTPIN      A0      // 光敏 AO -> ADC (A0)
#define FAN_FI        D7      // 风扇模块 A(FI 前进输入) -> GPIO13 (D7)
#define FAN_BI        D6      // 风扇模块 B(BI 后退输入) -> GPIO12 (D6)
#define LED_PIN       D3      // LED 灯信号 -> GPIO0 (D3)
#define OLED_SDA      D2      // OLED SDA -> GPIO4 (D2)
#define OLED_SCL      D1      // OLED SCL -> GPIO5 (D1)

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

/* 控制状态记录（用于回差判断） */
bool fanOn = false;
bool ledOn = false;

/* 光敏基准：上电采样得到的正常光照值 */
int   lightBase = 0;        // 正常光照基准 ADC
bool  lightCalib = false;    // 基准是否已标定
int   lightStableCnt = 0;    // 灯状态切换的连续稳定计数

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

  Serial.println(F("Setup done."));
}

void loop() {
  /* ---------- 1. 读传感器 ---------- */
  float hum  = dht.readHumidity();
  float temp = dht.readTemperature();
  int   light = analogRead(LIGHTPIN);   // 0~1023

  /* DHT11 偶尔会读失败，做容错 */
  if (isnan(hum) || isnan(temp)) {
    Serial.println(F("DHT read error, retry..."));
    delay(1000);
    return;
  }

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
    delay(1000);
    return;
  }

  /* 判断当前是否偏暗：本模块为"越暗数值越大"，数值高于基准判暗 */
  int diff = light - lightBase;
  // 开灯：明显高于基准；关灯：回到基准附近（回差防抖）
  bool darkCandidate   = (light > lightBase + LIGHT_DELTA_ON);
  bool brightCandidate = (light < lightBase + LIGHT_DELTA_OFF);

  /* ---------- 2. 自动控制（带回差，防抖动） ---------- */
  // 风扇：高温开，降温到阈值以下再关
  // SS6285L H桥真值表：前进=FI(H) BI(L)；停止=FI(L) BI(L)
  if (!fanOn && temp > TEMP_ON)      fanOn = true;
  else if (fanOn && temp <= TEMP_OFF) fanOn = false;
  digitalWrite(FAN_FI, fanOn ? HIGH : LOW);   // A(FI)：开=HIGH，关=LOW
  digitalWrite(FAN_BI, LOW);                  // B(BI)：保持 LOW，只做正转/停止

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
  digitalWrite(LED_PIN, ledOn ? HIGH : LOW);

  /* ---------- 3. 串口打印（调试用） ---------- */
  Serial.printf("Temp: %.1f C  Hum: %.1f %%  Light: %d  Base: %d  Diff: %d  Fan: %s  Lamp: %s\n",
                temp, hum, light, lightBase, diff,
                fanOn ? "ON" : "OFF",
                ledOn ? "ON" : "OFF");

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

  display.setCursor(0, 50);
  display.print(F("Fan: "));
  display.print(fanOn ? "ON " : "OFF");
  display.print(F("  Lamp: "));
  display.print(ledOn ? "ON" : "OFF");

  display.display();

  delay(1000);   // 1 秒采集刷新一次
}
