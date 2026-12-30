// ServoCalib.ino  —  SG90 舵機手動校準（ESP32-S3，Arduino-ESP32 core 3.x，不需額外函式庫）
// 序列監控 115200 baud，行尾選「NL」或「Both NL & CR」
//
// 指令：
//   1500      直接輸入數字（500~2500 µs）→ 慢慢移到該位置並「持續保持」
//   + / -     微調 +20 / -20 µs
//   A         把目前位置存成 A（例如：原位 / 上鎖）
//   B         把目前位置存成 B（例如：開鎖）
//   t         測試 A → B → A（每段停 0.8 秒），結束後仍保持在 A
//   d         停止輸出脈波（舵機放鬆，可觀察是否被負載推回）
//   ?         顯示目前數值

const int SERVO_PIN = 4;     // 舵機橘色訊號線
const int PWM_FREQ  = 50;    // 50 Hz = 20 ms 週期
const int PWM_RES   = 14;    // 14-bit
const int STEP_US   = 10;    // 每步移動量
const int STEP_MS   = 15;    // 每步間隔 → 約 0.67 µs/ms，減少過衝

int curUs = 1500;
int posA  = 1500;
int posB  = 1500;
bool holding = false;

void outUs(int us) {
  us = constrain(us, 500, 2500);
  ledcWrite(SERVO_PIN, (uint32_t)us * ((1 << PWM_RES) - 1) / 20000);
  curUs = us;
  holding = true;
}

void moveTo(int target) {
  target = constrain(target, 500, 2500);
  if (!holding) { outUs(curUs); delay(100); }      // 先在原位置恢復保持力
  while (curUs != target) {
    int d = target - curUs;
    outUs(curUs + constrain(d, -STEP_US, STEP_US));
    delay(STEP_MS);
  }
  Serial.printf("POS %d us (holding)\n", curUs);
}

void release() {
  ledcWrite(SERVO_PIN, 0);   // 無脈波 → 舵機不出力
  holding = false;
  Serial.println("RELEASED (no pulse)");
}

void setup() {
  Serial.begin(115200);
  delay(300);
  ledcAttach(SERVO_PIN, PWM_FREQ, PWM_RES);
  outUs(1500);
  Serial.println("SERVO CALIB READY | GPIO4 | 輸入數字 / + / - / A / B / t / d / ?");
}

void loop() {
  if (!Serial.available()) return;
  String s = Serial.readStringUntil('\n');
  s.trim();
  if (s.length() == 0) return;

  if (isDigit(s[0]))      moveTo(s.toInt());
  else if (s == "+")      moveTo(curUs + 20);
  else if (s == "-")      moveTo(curUs - 20);
  else if (s == "A")    { posA = curUs; Serial.printf("A = %d\n", posA); }
  else if (s == "B")    { posB = curUs; Serial.printf("B = %d\n", posB); }
  else if (s == "t") {
    moveTo(posA); delay(800);
    moveTo(posB); delay(800);
    moveTo(posA);
    Serial.println("TEST DONE, holding at A");
  }
  else if (s == "d")      release();
  else if (s == "?")      Serial.printf("cur=%d A=%d B=%d holding=%d\n", curUs, posA, posB, holding);
  else                    Serial.println("?? 指令：數字 / + / - / A / B / t / d / ?");
}
