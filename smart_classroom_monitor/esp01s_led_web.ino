#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>

// 来自工作目录 wifi.md；若 Wi-Fi 密码变更，在此修改并重新烧录。
const char* WIFI_SSID = "zhx";
const char* WIFI_PASSWORD = "12345678";
const char* HOSTNAME = "esp01s-led";

constexpr uint8_t LED_PIN = 2;  // GPIO2：低电平点亮外接 LED
ESP8266WebServer server(80);
bool ledOn = false;
bool mdnsStarted = false;
unsigned long lastReconnect = 0;

void setLed(bool on) {
  ledOn = on;
  digitalWrite(LED_PIN, on ? LOW : HIGH);
}

String page() {
  String html = F("<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>"
                  "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                  "<meta name='theme-color' content='#14213d'>"
                  "<title>ESP-01S LED</title><style>"
                  "body{font-family:-apple-system,BlinkMacSystemFont,sans-serif;background:#f3f6fa;"
                  "color:#14213d;margin:0;display:grid;place-items:center;min-height:100vh}"
                  "main{background:white;padding:28px;border-radius:20px;box-shadow:0 8px 30px #14213d18;"
                  "width:min(320px,calc(100vw - 56px));text-align:center}"
                  "h1{font-size:24px}p{font-size:18px}button{border:0;border-radius:12px;"
                  "padding:16px 28px;font-size:19px;color:white;background:#1769aa;width:100%;"
                  "margin:8px 0;cursor:pointer}.off{background:#58677a}</style></head><body><main>"
                  "<h1>ESP-01S LED 控制</h1><p>当前状态：<strong>");
  html += ledOn ? F("已点亮") : F("已关闭");
  html += F("</strong></p><form method='post' action='/on'><button type='submit'>点亮</button>"
            "</form><form method='post' action='/off'><button class='off' type='submit'>关闭</button>"
            "</form></main></body></html>");
  return html;
}

void showPage() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/html; charset=utf-8", page());
}

void changed(bool on) {
  setLed(on);
  server.sendHeader("Location", "/", true);
  server.send(303, "text/plain", "");
}

void setup() {
  digitalWrite(LED_PIN, HIGH); // 先设为高，再切换输出，避免启动时闪亮
  pinMode(LED_PIN, OUTPUT);
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  server.on("/", HTTP_GET, showPage);
  server.on("/on", HTTP_POST, []() { changed(true); });
  server.on("/off", HTTP_POST, []() { changed(false); });
  server.onNotFound([]() { server.send(404, "text/plain; charset=utf-8", "Not found"); });
  server.begin();
  Serial.println("\n等待 Wi-Fi 连接...");
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!mdnsStarted) {
      mdnsStarted = MDNS.begin(HOSTNAME);
      Serial.print("iPhone URL: http://esp01s-led.local/  备用: http://");
      Serial.print(WiFi.localIP());
      Serial.println("/");
    }
    if (mdnsStarted) MDNS.update();
  } else {
    mdnsStarted = false;
    if (millis() - lastReconnect > 10000) {
      lastReconnect = millis();
      WiFi.reconnect();
      Serial.println("Wi-Fi 未连接，正在重试");
    }
  }
  server.handleClient();
}
