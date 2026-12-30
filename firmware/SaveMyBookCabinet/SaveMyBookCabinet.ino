// SaveMyBookCabinet.ino — 救「舊」我的書 智慧書櫃韌體（單門原型）
// 板子：YD-ESP32-S3（ESP32S3 Dev Module），Arduino-ESP32 core 3.x，函式庫：U8g2
//
// 依系統手冊的書櫃作業流程改寫為現有原型硬體：
//   手冊：ESP32-S3 + 繼電器 + 12V 電磁鎖 + TFT + 門磁，HTTPS 輪詢伺服器
//   原型：ESP32-S3 + SG90 舵機鎖扣 + 0.96" OLED + 光敏模組（當門磁）+ 蜂鳴器，USB 序列埠連網頁
//
// 網頁（dist/device.js）透過 Web Serial 送出一行一個指令（115200 baud）：
//   HELLO              回報韌體資訊
//   STATUS             立即回報狀態
//   IDLE               螢幕顯示待機畫面
//   SHOW <碼> <門>     螢幕顯示兩位數比對數字，例如 SHOW 42 1
//   UNLOCK <門> [秒]   開鎖（舵機轉到開鎖位置），等待開門→關門後自動上鎖
//   LOCK               立即上鎖
//   BEEP               蜂鳴器提示
//   CAL <亮> <暗>      光敏門檻校準（亮的上限、暗的下限），例如 CAL 2650 2850
// 裝置回報（每行一個 JSON）：
//   {"evt":"hello"...} {"evt":"status"...} {"evt":"unlocked"...} {"evt":"door_open"...}
//   {"evt":"door_closed"...} {"evt":"locked"...} {"evt":"timeout"...} {"evt":"error"...}

#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <Preferences.h>

// ───────── 腳位（依實際接線） ─────────
constexpr int PIN_SERVO  = 4;   // 舵機橘色訊號線
constexpr int PIN_LIGHT  = 6;   // 光敏模組訊號（遮住時讀值升高）
constexpr int PIN_BUZZER = 7;   // 蜂鳴器
constexpr int PIN_SDA    = 8;   // OLED SDA
constexpr int PIN_SCL    = 9;   // OLED SCL

// ───────── 舵機位置（2026-12-09 實測校準） ─────────
constexpr int LOCK_US   = 1500; // 上鎖（原位）
constexpr int UNLOCK_US = 2400; // 開鎖（往左約 90°）；方向相反改成約 600
constexpr int STEP_US   = 10;   // 每步移動量
constexpr int STEP_MS   = 8;    // 每步間隔

// ───────── 光敏當門磁（2026-12-09 實測：亮 ≤2650、遮住 ≥2850） ─────────
int lightBrightMax = 2650;   // 可用 CAL 指令現場校準，存在快閃記憶體
int lightDarkMin   = 2850;
constexpr bool CLOSED_WHEN_DARK = true;   // 門關上時光敏被遮住＝暗；相反就改 false
constexpr unsigned long DOOR_DEBOUNCE_MS = 300;

// ───────── 時間（依手冊） ─────────
constexpr unsigned long DEFAULT_OPEN_WINDOW_S = 30;  // 開鎖後等待開門的時間
constexpr unsigned long CLOSE_WAIT_S          = 120; // 開門後等待關門的上限
constexpr unsigned long HEARTBEAT_IDLE_MS     = 2000;
constexpr unsigned long HEARTBEAT_ACTIVE_MS   = 1000;

const char* FW_VERSION = "1.0.0";

Preferences prefs;
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);

enum State { ST_IDLE, ST_CODE, ST_UNLOCKED, ST_DOOR_OPEN };
State state = ST_IDLE;

int  servoUs = LOCK_US;
int  activeDoor = 1;
String matchCode = "";
bool doorClosed = true;        // 去抖後的門狀態
bool rawClosed = true;
unsigned long rawSince = 0;
int  lightValue = 0;
unsigned long stateSince = 0, deadline = 0, lastBeat = 0;
String rxLine;

// ───────── 共用 ─────────
const char* stateName() {
  switch (state) {
    case ST_CODE:      return "code";
    case ST_UNLOCKED:  return "unlocked";
    case ST_DOOR_OPEN: return "door_open";
    default:           return "idle";
  }
}

void emit(const char* evt, const String& extra = "") {
  Serial.printf("{\"evt\":\"%s\",\"door\":%d,\"state\":\"%s\",\"closed\":%s,\"light\":%d,\"servo\":%d%s%s}\n",
                evt, activeDoor, stateName(), doorClosed ? "true" : "false",
                lightValue, servoUs, extra.length() ? "," : "", extra.c_str());
}

void servoWrite(int us) {
  us = constrain(us, 500, 2500);
  ledcWrite(PIN_SERVO, (uint32_t)us * 16383UL / 20000UL);
  servoUs = us;
}

void servoMove(int target) {          // 平滑移動，並持續保持出力
  while (servoUs != target) {
    int d = target - servoUs;
    servoWrite(servoUs + constrain(d, -STEP_US, STEP_US));
    delay(STEP_MS);
  }
}

void beep(int times = 1, int ms = 80) {
  for (int i = 0; i < times; i++) {
    tone(PIN_BUZZER, 2700, ms);
    delay(ms + 70);
  }
  noTone(PIN_BUZZER);
  digitalWrite(PIN_BUZZER, LOW);
}

// ───────── 螢幕 ─────────
void drawCentered(const char* s, int y) {
  oled.drawStr((128 - oled.getStrWidth(s)) / 2, y, s);
}

void screenIdle() {
  oled.clearBuffer();
  oled.setFont(u8g2_font_helvB12_tr);
  drawCentered("SaveMyBook", 22);
  oled.setFont(u8g2_font_6x12_tr);
  drawCentered("Smart Bookcase", 38);
  drawCentered("Scan QR in the App", 58);
  oled.sendBuffer();
}

void screenCode() {
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x12_tr);
  char head[24];
  snprintf(head, sizeof head, "A%02d  MATCH CODE", activeDoor);
  drawCentered(head, 10);
  oled.setFont(u8g2_font_logisoso42_tn);
  drawCentered(matchCode.c_str(), 60);
  oled.sendBuffer();
}

void screenMessage(const char* l1, const char* l2) {
  oled.clearBuffer();
  oled.setFont(u8g2_font_helvB12_tr);
  drawCentered(l1, 28);
  oled.setFont(u8g2_font_6x12_tr);
  drawCentered(l2, 50);
  oled.sendBuffer();
}

// ───────── 動作 ─────────
void enterIdle() {
  state = ST_IDLE;
  stateSince = millis();
  matchCode = "";
  screenIdle();
}

void lockNow(const char* reason) {
  servoMove(LOCK_US);
  char extra[40];
  snprintf(extra, sizeof extra, "\"reason\":\"%s\"", reason);
  state = ST_IDLE;
  emit("locked", extra);
  enterIdle();
}

void unlockDoor(int door, unsigned long windowS) {
  activeDoor = door;
  servoMove(UNLOCK_US);
  state = ST_UNLOCKED;
  stateSince = millis();
  deadline = stateSince + windowS * 1000UL;
  char l1[16];
  snprintf(l1, sizeof l1, "A%02d OPEN", activeDoor);
  screenMessage(l1, "Open, then close door");
  beep(2);
  emit("unlocked");
  if (!doorClosed) {                   // 門本來就是開的：直接進入等待關門
    state = ST_DOOR_OPEN;
    deadline = millis() + CLOSE_WAIT_S * 1000UL;
    emit("door_open");
  }
}

// ───────── 門狀態（光敏） ─────────
void readDoor() {
  long sum = 0;
  for (int i = 0; i < 8; i++) sum += analogRead(PIN_LIGHT);
  lightValue = sum / 8;
  bool dark = rawClosed == CLOSED_WHEN_DARK;   // 先沿用上一個，落在中間區不變（遲滯）
  if (lightValue >= lightDarkMin)   dark = true;
  else if (lightValue <= lightBrightMax) dark = false;
  bool closedNow = (dark == CLOSED_WHEN_DARK);

  if (closedNow != rawClosed) { rawClosed = closedNow; rawSince = millis(); }
  if (rawClosed != doorClosed && millis() - rawSince >= DOOR_DEBOUNCE_MS) {
    doorClosed = rawClosed;
    if (!doorClosed) {
      if (state == ST_UNLOCKED) {
        state = ST_DOOR_OPEN;
        stateSince = millis();
        deadline = stateSince + CLOSE_WAIT_S * 1000UL;
        screenMessage("DOOR OPEN", "Take / put book, close");
      }
      emit("door_open");
    } else {
      emit("door_closed");
      if (state == ST_DOOR_OPEN) {
        beep(1);
        lockNow("door_closed");
      }
    }
  }
}

// ───────── 指令 ─────────
void handleCommand(String line) {
  line.trim();
  if (!line.length()) return;
  String cmd = line, rest = "";
  int sp = line.indexOf(' ');
  if (sp > 0) { cmd = line.substring(0, sp); rest = line.substring(sp + 1); rest.trim(); }
  cmd.toUpperCase();

  if (cmd == "HELLO") {
    char extra[96];
    snprintf(extra, sizeof extra, "\"fw\":\"%s\",\"doors\":1,\"lock\":\"servo\",\"sensor\":\"light\"", FW_VERSION);
    emit("hello", extra);
  } else if (cmd == "STATUS") {
    emit("status");
  } else if (cmd == "IDLE") {
    if (state == ST_UNLOCKED || state == ST_DOOR_OPEN) lockNow("idle");
    else { enterIdle(); emit("status"); }
  } else if (cmd == "SHOW") {
    int sp2 = rest.indexOf(' ');
    String code = sp2 > 0 ? rest.substring(0, sp2) : rest;
    int door = sp2 > 0 ? rest.substring(sp2 + 1).toInt() : 1;
    if (code.length() != 2 || !isDigit(code[0]) || !isDigit(code[1])) { emit("error", "\"msg\":\"bad_code\""); return; }
    if (state == ST_UNLOCKED || state == ST_DOOR_OPEN) servoMove(LOCK_US);
    matchCode = code;
    activeDoor = door > 0 ? door : 1;
    state = ST_CODE;
    stateSince = millis();
    screenCode();
    beep(1, 50);
    emit("showing", "\"code\":\"" + matchCode + "\"");
  } else if (cmd == "UNLOCK") {
    int sp2 = rest.indexOf(' ');
    int door = (sp2 > 0 ? rest.substring(0, sp2) : rest).toInt();
    unsigned long win = sp2 > 0 ? (unsigned long)rest.substring(sp2 + 1).toInt() : DEFAULT_OPEN_WINDOW_S;
    if (win == 0 || win > 300) win = DEFAULT_OPEN_WINDOW_S;
    unlockDoor(door > 0 ? door : activeDoor, win);
  } else if (cmd == "LOCK") {
    lockNow("command");
  } else if (cmd == "CAL") {          // CAL <亮的上限> <暗的下限>，例如 CAL 2650 2850
    int sp2 = rest.indexOf(' ');
    int b = sp2 > 0 ? rest.substring(0, sp2).toInt() : 0;
    int d = sp2 > 0 ? rest.substring(sp2 + 1).toInt() : 0;
    if (b <= 0 || d <= b || d > 4095) { emit("error", "\"msg\":\"bad_cal\""); return; }
    lightBrightMax = b; lightDarkMin = d;
    prefs.putInt("bright", b); prefs.putInt("dark", d);
    emit("calibrated", "\"bright_max\":" + String(b) + ",\"dark_min\":" + String(d));
  } else if (cmd == "BEEP") {
    beep(1);
    emit("status");
  } else {
    emit("error", "\"msg\":\"unknown_command\"");
  }
}

// ───────── 主程式 ─────────
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
  analogReadResolution(12);
  prefs.begin("cabinet", false);
  lightBrightMax = prefs.getInt("bright", lightBrightMax);
  lightDarkMin   = prefs.getInt("dark", lightDarkMin);

  ledcAttach(PIN_SERVO, 50, 14);
  servoWrite(LOCK_US);                 // 開機一律上鎖（手冊：故障時櫃門維持上鎖）

  Wire.begin(PIN_SDA, PIN_SCL);
  oled.setBusClock(100000);
  oled.begin();

  lightValue = analogRead(PIN_LIGHT);
  rawClosed = doorClosed = ((lightValue >= lightDarkMin) == CLOSED_WHEN_DARK);

  enterIdle();
  delay(200);
  char extra[96];
  snprintf(extra, sizeof extra, "\"fw\":\"%s\",\"doors\":1,\"lock\":\"servo\",\"sensor\":\"light\",\"boot\":true", FW_VERSION);
  emit("hello", extra);
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') { if (rxLine.length()) { handleCommand(rxLine); rxLine = ""; } }
    else if (rxLine.length() < 64) rxLine += c;
  }

  readDoor();

  if ((state == ST_UNLOCKED || state == ST_DOOR_OPEN) && (long)(millis() - deadline) >= 0) {
    emit("timeout");
    beep(3, 60);
    lockNow("timeout");
  }

  unsigned long beatEvery = state == ST_IDLE ? HEARTBEAT_IDLE_MS : HEARTBEAT_ACTIVE_MS;
  if (millis() - lastBeat >= beatEvery) {
    lastBeat = millis();
    emit("status");
  }
  delay(10);
}
