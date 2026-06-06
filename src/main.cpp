#include <Arduino.h>
#include <TFT_eSPI.h>
#include <SPI.h>
#include <ESP8266WiFi.h>
#include <LittleFS.h>
// Screen dimensions (landscape via rotation)
#define SCREEN_WIDTH  320
#define SCREEN_HEIGHT 240

// --- Colors (RGB565) ---
#define COLOR_BG       0x0841
#define COLOR_WHITE    0xFFFF
#define COLOR_CYAN     0x07FF
#define COLOR_GREEN    0x07E0
#define COLOR_DGREEN   0x04A0   // Medium-dark green
#define COLOR_YELLOW   0xFFE0
#define COLOR_RED      0xF800
#define COLOR_BLUE     0x001F
#define COLOR_ORANGE   0xFD20
#define COLOR_PURPLE   0x8010
#define COLOR_DGRAY    0x4208

// --- Fonts (TFT_eSPI built-in smooth fonts) ---
#define FONT_KWH      7   // Large digits for kWh value
#define FONT_METRIC   4   // Medium smooth for metric values
#define FONT_LABEL    4   // Medium smooth for labels
#define FONT_SMALL    2   // Small smooth for info text
#define FONT_CB       4   // CB label (smooth, supports letters)
#define FONT_RELAY    4   // RELAY label (smooth, supports letters)
#define FONT_ONLINE   4   // ONLINE status

// Panel layout
#define LEFT_W     205
#define RIGHT_X    210
#define RIGHT_W    108

// Left panel Y positions
#define KWH_Y        0
#define KWH_H        72
#define BAR_Y        74
#define BAR_H        8
#define STAT_Y       86
#define STAT_H       36
#define STAT_GAP     4
#define GRID_Y       126
#define GRID_GAP     6
#define TIMESTAMP_Y  220

// Right panel
#define STATUS_Y     6
#define CB_Y         134
#define RELAY_Y      190
#define TOGGLE_W     48
#define TOGGLE_H     22

// Create TFT object
TFT_eSPI tft = TFT_eSPI();

// --- Data (realistic Vietnam grid: ~220V, 50Hz) ---
float energyKwh    = 1475.56;
float todayKwh     = 3.8;       // kWh consumed today
float monthKwh     = 127.4;     // kWh this month
float monthCost    = 241560;    // VND cost this month (avg ~1900 VND/kWh)
float voltage      = 220.4;
float frequency    = 50.02;
float currentA     = 0.28;
float powerW       = 60.8;
bool  cbState    = true;
bool  relayState = true;
char  ipAddr[20]  = "0.0.0.0";
char  wifiSSID[20] = "SmartHome";

// --- Realistic sensor simulation ---
// Targets drift slowly (like real grid/load changes)
float targetVoltage  = 220.4;
float targetFreq     = 50.02;
float targetCurrent  = 0.28;
// Noise amplitude (real ADC noise)
const float V_NOISE  = 0.5;   // ±0.5V noise on voltage
const float F_NOISE  = 0.03;  // ±0.03Hz noise on frequency
const float I_NOISE  = 0.02;  // ±0.02A noise on current
// EMA smoothing factor (higher = faster response)
const float EMA_ALPHA = 0.25;
// Simulation speed multiplier (1000x for demo)
const float SIM_SPEED = 1000.0;

// --- Previous values (flicker-free) ---
char prevKwh[16]     = "";
char prevVoltage[12] = "";
char prevFreq[12]    = "";
char prevCurrent[12] = "";
char prevPower[12]   = "";
char prevTime[32]    = "";

// --- Sensor box coords (set in drawDashboard, used in loop for border dot animation) ---
int gSenBoxX = 0, gSenBoxY = 0, gSenBoxW = 0, gSenBoxH = 0;

// --- WiFi ---
#define STA_SSID "Cindy"     // Home WiFi to connect to
#define STA_PASS "Cindy2001s"      // Home WiFi password
#define AP_SSID  "Smart_CBX"     // Fallback AP name
#define AP_PASS  "12345678"      // Fallback AP password
#define STA_TIMEOUT 10           // Seconds to wait for STA connection
WiFiServer server(80);

// Forward declarations for web handlers
String buildJsonData();
String serveFile(const char* path);

// ==================== HELPERS ====================

void drawToggle(int x, int y, int w, int h, bool state) {
  int r = h / 2;
  uint16_t trackColor = state ? COLOR_GREEN : COLOR_DGRAY;
  tft.fillRoundRect(x, y, w, h, r, trackColor);
  int knobR = r - 3;
  int knobX = state ? (x + w - r + 1) : (x + r - 1);
  tft.fillCircle(knobX, y + r, knobR, COLOR_WHITE);
}

// Animated scanning progress bar
void drawProgressBar(int x, int y, int w, int h) {
  // Background
  tft.fillRoundRect(x, y, w, h, h / 2, COLOR_DGRAY);
}

void updateProgressBar(int x, int y, int w, int h, int segW, int pos) {
  // Clear previous segment area (draw dark gray over it)
  int prevPos = pos - 2;
  if (prevPos < 0) prevPos = 0;
  tft.fillRoundRect(x, y, w, h, h / 2, COLOR_DGRAY);
  // Draw moving segment
  int sx = x + pos;
  int sw = segW;
  if (sx + sw > x + w) sw = x + w - sx;
  if (sw > 0 && sw >= h) {
    tft.fillRoundRect(sx, y, sw, h, h / 2, COLOR_CYAN);
  }
}

// Draw metric box border (once at setup)
void drawMetricBoxFrame(int x, int y, int w, int h, uint16_t borderColor) {
  // 2px thick border for visibility
  tft.drawRect(x, y, w, h, borderColor);
  tft.drawRect(x + 1, y + 1, w - 2, h - 2, borderColor);
  tft.fillRect(x + 2, y + 2, w - 4, h - 4, COLOR_BG);
}

// Draw a stat box: label on top, value below
// Call with drawBg=true only on first draw (setup), then drawBg=false for updates
void drawStatBox(int x, int y, int w, int h, uint16_t bgColor,
                 const char* label, const char* value, const char* unit,
                 bool drawBg = true) {
  if (drawBg) {
    tft.fillRoundRect(x, y, w, h, 3, bgColor);
    tft.setTextFont(2);
    tft.setTextColor(COLOR_WHITE, bgColor);
    int labelW = tft.textWidth(label);
    tft.drawString(label, x + (w - labelW) / 2, y + 4);
  }
  // Value + unit: overpaint with bg color (flicker-free)
  tft.setTextFont(FONT_SMALL);
  tft.setTextColor(COLOR_WHITE, bgColor);
  char combined[20];
  sprintf(combined, "%s %s", value, unit);
  int combW = tft.textWidth(combined);
  tft.drawString(combined, x + (w - combW) / 2, y + 19);
}

// Draw metric value inside box — flicker-free overpaint
void drawMetricValue(int x, int y, int w, int h,
                     const char* value, const char* unit) {
  int fontH;
  int ty;

  // Draw unit first (fixed position, left of right edge)
  tft.setTextFont(FONT_METRIC);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  fontH = tft.fontHeight();
  ty = y + (h - fontH) / 2;
  int unitW = tft.textWidth(unit);

  // Draw unit at fixed right area
  int unitX = x + w - unitW - 6;
  tft.drawString(unit, unitX, ty);

  // Draw value right-justified before unit — overpaints old text with bg
  tft.setTextDatum(TR_DATUM);   // Top-Right alignment
  tft.drawString(value, unitX - 4, ty);
  tft.setTextDatum(TL_DATUM);   // Reset to default

  // Clear any leftover old text to the left of the value
  int valW = tft.textWidth(value);
  int clearEnd = unitX - 4 - valW;
  if (clearEnd > x + 3) {
    tft.fillRect(x + 3, ty, clearEnd - x - 3, fontH, COLOR_BG);
  }
}

// ==================== DASHBOARD ====================

void drawDashboard() {
  tft.fillScreen(COLOR_BG);

  // ======== LEFT PANEL ========

  // kWh value (large smooth font) — flush left, tall area
  tft.setTextFont(FONT_KWH);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  int kwhFontH = tft.fontHeight();
  int kwhTextY = KWH_Y + (KWH_H - kwhFontH - 16) / 2;  // leave room for unit below
  tft.drawString("1475.56", 0, kwhTextY);

  // "kWh" label (smaller, directly below the number)
  tft.setTextFont(FONT_SMALL);
  tft.drawString("kWh", 0, kwhTextY + kwhFontH + 2);

  // Progress bar (flush left)
  drawProgressBar(0, BAR_Y, LEFT_W, BAR_H);

  // ---- 3 stat boxes (today kWh, monthly kWh, monthly cost) ----
  int statW = (LEFT_W - STAT_GAP * 2) / 3;
  drawStatBox(0, STAT_Y, statW, STAT_H, 0x0410, "Today", "3.8", "kWh");
  drawStatBox(statW + STAT_GAP, STAT_Y, statW, STAT_H, 0x0410, "Month", "127.4", "kWh");
  drawStatBox((statW + STAT_GAP) * 2, STAT_Y, statW, STAT_H, 0x0410, "Cost", "241.6k", "d");

  // Metric box frames (2x2 grid) — flush left
  int boxW = (LEFT_W - GRID_GAP) / 2;
  int availH = TIMESTAMP_Y - GRID_Y - 8;
  int boxH = (availH - GRID_GAP) / 2;
  int gx = 0, gy = GRID_Y;

  drawMetricBoxFrame(gx, gy, boxW, boxH, COLOR_GREEN);
  drawMetricBoxFrame(gx + boxW + GRID_GAP, gy, boxW, boxH, COLOR_ORANGE);
  drawMetricBoxFrame(gx, gy + boxH + GRID_GAP, boxW, boxH, COLOR_YELLOW);
  drawMetricBoxFrame(gx + boxW + GRID_GAP, gy + boxH + GRID_GAP, boxW, boxH, COLOR_CYAN);

  // Initial values (realistic)
  drawMetricValue(gx, gy, boxW, boxH, "220.4", "V");
  drawMetricValue(gx + boxW + GRID_GAP, gy, boxW, boxH, "50.0", "Hz");
  drawMetricValue(gx, gy + boxH + GRID_GAP, boxW, boxH, "0.3", "A");
  drawMetricValue(gx + boxW + GRID_GAP, gy + boxH + GRID_GAP, boxW, boxH, "60.8", "W");

  // Store initial prev
  strcpy(prevVoltage, "220.4");
  strcpy(prevFreq, "50.0");
  strcpy(prevCurrent, "0.3");
  strcpy(prevPower, "60.8");
  strcpy(prevKwh, "1475.56");

  // Timestamp
  tft.setTextFont(4);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  tft.drawString("25/05/31-08:30:20", 0, TIMESTAMP_Y);
  strcpy(prevTime, "25/05/31-08:30:20");

  // ======== DIVIDER ========
  tft.drawFastVLine(207, 0, SCREEN_HEIGHT, COLOR_DGRAY);

  // ======== RIGHT PANEL ========
  int rx = RIGHT_X;
  int rw = RIGHT_W;

  // ONLINE text (no circle)
  tft.setTextFont(FONT_ONLINE);
  tft.setTextColor(COLOR_GREEN, COLOR_BG);
  tft.drawString("ONLINE", rx + 4, STATUS_Y);

  // WiFi SSID
  tft.setTextFont(FONT_SMALL);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  char wifiLine[24];
  sprintf(wifiLine, "WiFi: %s", wifiSSID);
  tft.drawString(wifiLine, rx + 4, STATUS_Y + 28);

  // IP address
  tft.setTextFont(FONT_SMALL);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  tft.drawString(ipAddr, rx + 4, STATUS_Y + 44);

  // Sensor status (Font4, green bordered box) — centered between IP and CB
  int senBoxW = rw;           // same width as CB/RELAY
  int senBoxH = 50;           // same height as CB/RELAY
  int infoEndY = STATUS_Y + 58;
  int gapSpace = CB_Y - infoEndY;
  int senBoxY = infoEndY + (gapSpace - senBoxH) / 2;
  int senBoxX = rx;           // same x as CB/RELAY
  // Save to globals for dot animation
  gSenBoxX = senBoxX; gSenBoxY = senBoxY; gSenBoxW = senBoxW; gSenBoxH = senBoxH;
  tft.drawRoundRect(senBoxX, senBoxY, senBoxW, senBoxH, 4, COLOR_GREEN);
  tft.setTextFont(4);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  int senTextW = tft.textWidth("Sensor");
  tft.drawString("Sensor", senBoxX + (senBoxW - senTextW) / 2, senBoxY + (senBoxH - tft.fontHeight()) / 2);

  // ======== CB TOGGLE ========
  tft.fillRoundRect(rx, CB_Y, rw, 50, 5, COLOR_DGREEN);
  tft.setTextFont(FONT_CB);
  tft.setTextColor(COLOR_WHITE, COLOR_DGREEN);
  int cbTextW = tft.textWidth("CB");
  int cbFontH = tft.fontHeight();
  tft.drawString("CB", rx + (rw - cbTextW) / 2, CB_Y + (50 - cbFontH) / 2);

  // ======== RELAY TOGGLE ========
  tft.fillRoundRect(rx, RELAY_Y, rw, 50, 5, COLOR_DGREEN);
  tft.setTextFont(FONT_RELAY);
  tft.setTextColor(COLOR_WHITE, COLOR_DGREEN);
  int relayTextW = tft.textWidth("RELAY");
  int relayFontH = tft.fontHeight();
  tft.drawString("RELAY", rx + (rw - relayTextW) / 2, RELAY_Y + (50 - relayFontH) / 2);
}
// ==================== WEBSERVER HANDLERS ====================

String buildJsonData() {
  char json[512];
  snprintf(json, sizeof(json),
    "{\"kwh\":\"%.2f\",\"today\":\"%.1f\",\"month\":\"%.1f\",\"cost\":\"%.1f\","
    "\"voltage\":\"%.1f\",\"frequency\":\"%.1f\",\"current\":\"%.1f\",\"power\":\"%.1f\","
    "\"load\":%.0f,\"time\":\"%04d/%02d/%02d-%02d:%02d:%02d\","
    "\"wifi\":\"%s\",\"ip\":\"%s\",\"cb\":%s,\"relay\":%s}",
    energyKwh, todayKwh, monthKwh, monthCost / 1000.0,
    voltage, frequency, currentA, powerW,
    (powerW / 300.0) * 100.0,
    2025, 5, 31, 8, 30, 21,
    AP_SSID, ipAddr,
    cbState ? "true" : "false", relayState ? "true" : "false"
  );
  return String(json);
}

void handleWebClient() {
  WiFiClient client = server.accept();
  if (!client) return;
  unsigned long timeout = millis() + 1000;
  while (!client.available() && millis() < timeout) delay(1);
  if (!client.available()) { client.stop(); return; }
  String request = client.readStringUntil('\r');
  client.flush();
  String path;
  if (request.startsWith("GET ")) {
    int p1 = request.indexOf(' ') + 1;
    int p2 = request.indexOf(' ', p1);
    path = request.substring(p1, p2);
  }
  if (path == "/" || path == "/index.html") {
    File f = LittleFS.open("/index.html", "r");
    if (f) {
      client.println("HTTP/1.1 200 OK");
      client.println("Content-Type: text/html; charset=utf-8");
      client.println("Connection: close");
      client.println();
      uint8_t buf[512];
      while (f.available()) {
        size_t len = f.read(buf, sizeof(buf));
        client.write(buf, len);
      }
      f.close();
    } else {
      client.println("HTTP/1.1 404 Not Found");
      client.println("Content-Type: text/plain");
      client.println("Connection: close");
      client.println();
      client.print("index.html not found in LittleFS");
    }
  }
  else if (path == "/api/data") {
    String json = buildJsonData();
    client.println("HTTP/1.1 200 OK");
    client.println("Content-Type: application/json");
    client.println("Connection: close");
    client.println();
    client.print(json);
  }
  else if (path.startsWith("/api/toggle")) {
    if (path.indexOf("sw=cb") >= 0) cbState = !cbState;
    else if (path.indexOf("sw=relay") >= 0) relayState = !relayState;
    client.println("HTTP/1.1 200 OK");
    client.println("Content-Type: application/json");
    client.println("Connection: close");
    client.println();
    client.print("{\"ok\":true}");
  }
  else {
    client.println("HTTP/1.1 404 Not Found");
    client.println("Connection: close");
    client.println();
  }
  delay(1);
  client.stop();
}

// ==================== SETUP ====================

void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println("Smart CBX - Power Monitor");

  // Init WiFi: try STA first, fallback to AP
  tft.init();
  tft.setRotation(1);
  tft.setSwapBytes(true);
  tft.fillScreen(COLOR_BG);
  tft.setTextFont(FONT_SMALL);
  tft.setTextColor(COLOR_WHITE, COLOR_BG);
  tft.drawString("Connecting to WiFi...", 10, 100);

  WiFi.mode(WIFI_STA);
  WiFi.begin(STA_SSID, STA_PASS);
  Serial.print("Connecting to ");
  Serial.println(STA_SSID);

  bool staConnected = false;
  unsigned long wifiStart = millis();
  while (millis() - wifiStart < STA_TIMEOUT * 1000UL) {
    if (WiFi.status() == WL_CONNECTED) {
      staConnected = true;
      break;
    }
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (staConnected) {
    Serial.print("Connected! IP: ");
    Serial.println(WiFi.localIP());
    strncpy(ipAddr, WiFi.localIP().toString().c_str(), sizeof(ipAddr) - 1);
    strncpy(wifiSSID, STA_SSID, sizeof(wifiSSID) - 1);
    tft.drawString("Connected: " + String(ipAddr), 10, 120);
  } else {
    Serial.println("STA failed, starting AP...");
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.print("AP IP: ");
    Serial.println(WiFi.softAPIP());
    strncpy(ipAddr, WiFi.softAPIP().toString().c_str(), sizeof(ipAddr) - 1);
    strncpy(wifiSSID, AP_SSID, sizeof(wifiSSID) - 1);
    tft.drawString("AP: " + String(ipAddr), 10, 120);
  }
  delay(1000);

  // Init LittleFS
  LittleFS.begin();

  // Web server start
  server.begin();
  Serial.println("WebServer started");

  drawDashboard();
  Serial.println("Dashboard ready!");
}

// ==================== LOOP ====================

void loop() {
  handleWebClient();  // Handle web requests

  static unsigned long lastUpdate = 0;
  static int counter = 0;

  if (millis() - lastUpdate >= 1000) {
    lastUpdate = millis();
    counter++;

    // ---- Realistic sensor simulation ----
    // Periodic target changes (simulate appliances on/off, grid fluctuation)
    if (counter % 5 == 0) {
      // Voltage: drift 218-224V (Vietnam grid range)
      targetVoltage = 218.0 + (random(0, 60) / 10.0);
      // Frequency: drift 49.8-50.2 Hz
      targetFreq = 49.8 + (random(0, 40) / 100.0);
    }

    // Load changes every 10s (simulate appliances turning on/off)
    if (counter % 10 == 0) {
      // Current jumps between low/medium/high loads
      int loadLevel = random(0, 4);  // 0-3
      switch (loadLevel) {
        case 0: targetCurrent = 0.20 + (random(0, 10) / 100.0); break;  // Light load ~0.2A
        case 1: targetCurrent = 0.50 + (random(0, 20) / 100.0); break;  // Medium ~0.5A
        case 2: targetCurrent = 1.20 + (random(0, 30) / 100.0); break;  // Heavy ~1.2A
        case 3: targetCurrent = 0.35 + (random(0, 15) / 100.0); break;  // Standby ~0.35A
      }
    }

    // Small noise on every reading
    float vNoise = ((random(-100,100)/100.0) + (random(-100,100)/100.0) + (random(-100,100)/100.0)) / 3.0 * V_NOISE;
    float fNoise = ((random(-100,100)/100.0) + (random(-100,100)/100.0) + (random(-100,100)/100.0)) / 3.0 * F_NOISE;
    float iNoise = ((random(-100,100)/100.0) + (random(-100,100)/100.0) + (random(-100,100)/100.0)) / 3.0 * I_NOISE;

    // EMA smoothing
    voltage   = EMA_ALPHA * (targetVoltage + vNoise) + (1.0 - EMA_ALPHA) * voltage;
    frequency = EMA_ALPHA * (targetFreq    + fNoise) + (1.0 - EMA_ALPHA) * frequency;
    currentA  = EMA_ALPHA * (targetCurrent + iNoise) + (1.0 - EMA_ALPHA) * currentA;
    if (currentA < 0.01) currentA = 0.01;

    // Power = V x I x power factor
    powerW = voltage * currentA * 0.97;
    energyKwh += powerW / 3600000.0 * SIM_SPEED;

    // ---- kWh: update only if changed ----
    char kwhBuf[16];
    dtostrf(energyKwh, 7, 2, kwhBuf);
    if (strcmp(kwhBuf, prevKwh) != 0) {
      tft.setTextFont(FONT_KWH);
      tft.setTextColor(COLOR_WHITE, COLOR_BG);
      // Clear number + unit area
      int oldW = tft.textWidth(prevKwh);
      int kwhFontH = tft.fontHeight();
      int kwhTextY = KWH_Y + (KWH_H - kwhFontH - 16) / 2;
      tft.fillRect(0, kwhTextY, oldW + 4, kwhFontH + 20, COLOR_BG);
      tft.drawString(kwhBuf, 0, kwhTextY);
      // Redraw "kWh" unit below
      tft.setTextFont(FONT_SMALL);
      tft.drawString("kWh", 0, kwhTextY + kwhFontH + 2);
      strcpy(prevKwh, kwhBuf);
    }

    // ---- Progress bar (animated, handled below in fast loop) ----

    // ---- Stat boxes: accumulate and update ----
    float kwhThisSecond = powerW / 3600000.0 * SIM_SPEED;
    todayKwh += kwhThisSecond;
    monthKwh += kwhThisSecond;
    monthCost = monthKwh * 1900;  // ~1900 VND/kWh

    int statW = (LEFT_W - STAT_GAP * 2) / 3;
    static char prevToday[12] = "", prevMonth[12] = "", prevCost[12] = "";
    char buf2[12];

    // Today kWh
    dtostrf(todayKwh, 4, 1, buf2);
    if (strcmp(buf2, prevToday) != 0) {
      drawStatBox(0, STAT_Y, statW, STAT_H, 0x0410, "Today", buf2, "kWh", false);
      strcpy(prevToday, buf2);
    }

    // Monthly kWh
    dtostrf(monthKwh, 5, 1, buf2);
    if (strcmp(buf2, prevMonth) != 0) {
      drawStatBox(statW + STAT_GAP, STAT_Y, statW, STAT_H, 0x0410, "Month", buf2, "kWh", false);
      strcpy(prevMonth, buf2);
    }

    // Monthly cost
    char costBuf[12];
    float costK = monthCost / 1000.0;
    dtostrf(costK, 5, 1, costBuf);
    if (strcmp(costBuf, prevCost) != 0) {
      drawStatBox((statW + STAT_GAP) * 2, STAT_Y, statW, STAT_H, 0x0410, "Cost", costBuf, "kd", false);
      strcpy(prevCost, costBuf);
    }

    // ---- Metric boxes: update only if changed ----
    int boxW = (LEFT_W - GRID_GAP) / 2;
    int availH = TIMESTAMP_Y - GRID_Y - 8;
    int boxH = (availH - GRID_GAP) / 2;
    int gx = 0, gy = GRID_Y;
    char buf[12];

    dtostrf(voltage, 4, 1, buf);
    if (strcmp(buf, prevVoltage) != 0) {
      drawMetricValue(gx, gy, boxW, boxH, buf, "V");
      strcpy(prevVoltage, buf);
    }

    dtostrf(frequency, 4, 1, buf);
    if (strcmp(buf, prevFreq) != 0) {
      drawMetricValue(gx + boxW + GRID_GAP, gy, boxW, boxH, buf, "Hz");
      strcpy(prevFreq, buf);
    }

    dtostrf(currentA, 4, 1, buf);
    if (strcmp(buf, prevCurrent) != 0) {
      drawMetricValue(gx, gy + boxH + GRID_GAP, boxW, boxH, buf, "A");
      strcpy(prevCurrent, buf);
    }

    dtostrf(powerW, 4, 1, buf);
    if (strcmp(buf, prevPower) != 0) {
      drawMetricValue(gx + boxW + GRID_GAP, gy + boxH + GRID_GAP, boxW, boxH, buf, "W");
      strcpy(prevPower, buf);
    }

    // ---- Timestamp: update only if changed ----
    int h = 8 + counter / 3600;
    int m = 30 + (counter / 60) % 60;
    int s = counter % 60;
    char timeBuf[32];
    sprintf(timeBuf, "25/05/31-%02d:%02d:%02d", h % 24, m % 60, s);
    if (strcmp(timeBuf, prevTime) != 0) {
      tft.setTextFont(4);
      tft.setTextColor(COLOR_WHITE, COLOR_BG);
      int oldW = tft.textWidth(prevTime);
      tft.fillRect(0, TIMESTAMP_Y - 2, oldW + 2, 28, COLOR_BG);
      tft.drawString(timeBuf, 0, TIMESTAMP_Y);
      strcpy(prevTime, timeBuf);
    }

    Serial.print("Uptime: ");
    Serial.print(counter);
    Serial.println("s");
  }

  // ---- Animated progress bar (runs every 30ms) ----
  static int barPos = 0;
  static unsigned long lastBarUpdate = 0;
  int segWidth = LEFT_W / 4;

  // Sensor border dot animation state
  static int dotPos = -1;  // -1 = inactive, 0..perimeter = active
  static int prevDotX = -1, prevDotY = -1;
  int perimeter = 2 * (gSenBoxW + gSenBoxH);
  int dotSpeed = perimeter / 40;  // complete one loop in ~40 frames
  if (dotSpeed < 2) dotSpeed = 2;

  if (millis() - lastBarUpdate >= 30) {
    lastBarUpdate = millis();
    updateProgressBar(0, BAR_Y, LEFT_W, BAR_H, segWidth, barPos);
    barPos += 3;

    // Trigger sensor dot when bar reaches end
    if (barPos >= LEFT_W) {
      barPos = -segWidth;
      if (dotPos < 0) dotPos = 0;  // start dot animation
    }

    // ---- Sensor border dot animation ----
    if (dotPos >= 0) {
      // Erase previous dot
      if (prevDotX >= 0) {
        tft.fillCircle(prevDotX, prevDotY, 3, COLOR_BG);
        // Redraw border segment at previous position
        tft.drawRoundRect(gSenBoxX, gSenBoxY, gSenBoxW, gSenBoxH, 4, COLOR_GREEN);
      }

      // Calculate dot x,y from perimeter position
      int p = dotPos % perimeter;
      int dx, dy;
      if (p < gSenBoxW) {
        // Top edge
        dx = gSenBoxX + p;
        dy = gSenBoxY;
      } else if (p < gSenBoxW + gSenBoxH) {
        // Right edge
        dx = gSenBoxX + gSenBoxW;
        dy = gSenBoxY + (p - gSenBoxW);
      } else if (p < 2 * gSenBoxW + gSenBoxH) {
        // Bottom edge
        dx = gSenBoxX + gSenBoxW - (p - gSenBoxW - gSenBoxH);
        dy = gSenBoxY + gSenBoxH;
      } else {
        // Left edge
        dx = gSenBoxX;
        dy = gSenBoxY + gSenBoxH - (p - 2 * gSenBoxW - gSenBoxH);
      }

      // Draw green dot
      tft.fillCircle(dx, dy, 3, COLOR_GREEN);
      prevDotX = dx;
      prevDotY = dy;

      dotPos += dotSpeed;
      if (dotPos >= perimeter) {
        // Animation complete — clean up
        dotPos = -1;
        tft.fillCircle(prevDotX, prevDotY, 3, COLOR_BG);
        tft.drawRoundRect(gSenBoxX, gSenBoxY, gSenBoxW, gSenBoxH, 4, COLOR_GREEN);
        prevDotX = -1;
        prevDotY = -1;
      }
    }
  }
}
