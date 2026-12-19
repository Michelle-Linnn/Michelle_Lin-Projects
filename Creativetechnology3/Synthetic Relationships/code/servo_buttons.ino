/*
 * 同学的板子：Servo + 两个按钮（szhang31）
 * 按照《Interaction Rules》文档：
 *
 *   Rule 1  收到搭档 Joystick 的最终坐标 "X,Y"（0–4095）
 *           X 决定角度：0–1365 → 30°（左），1366–2730 → 90°（中），2731–4095 → 150°（右）
 *           Y 决定速度：0–1365 → 慢，1366–2730 → 正常，2731–4095 → 快
 *           舵机转到位后，把角度发到自己的 servo feed
 *
 *   Rule 2  Follow the Servo：舵机到位后，用户看它的方向按按钮
 *           舵机在左（30°）  → 按 Button 1 (GPIO14)          → button1 发 1
 *           舵机在右（150°） → 按 Button 2 (GPIO32)          → button2 发 1
 *           舵机在中（90°）  → Button 1 + Button 2 一起按    → 两个都发 1
 *           "一起"= 0.5 秒内两个都按到。每轮只回应一次，下一轮等新坐标
 *
 * Feeds：
 *   发：szhang31/button1、szhang31/button2、szhang31/servo
 *   收：搭档账号/joystick（内容 "X,Y"，搭档要设成 Public）
 *
 * 需要的库（库管理器）：
 *   Adafruit IO Arduino（Install all）
 *   ESP32Servo（作者 Kevin Harrington）
 */

#include "AdafruitIO_WiFi.h"
#include <ESP32Servo.h>

// ===== 1. 账号与网络 =====
#define IO_USERNAME "szhang31"
#define IO_KEY      "your-adafruit-io-key"   // 不要发给别人
#define WIFI_SSID   "your-wifi-name"
#define WIFI_PASS   "your-wifi-password"

// ===== 2. 搭档（Joystick 那位）=====
#define JOY_USER "SWEETPAPER"
#define JOY_FEED "joystick-a"

// ===== 3. 引脚 =====
const int pinB1    = 14;  // Button 1 · Accept（一脚接 GPIO14，一脚接 GND）
const int pinB2    = 32;  // Button 2 · Retry （一脚接 GPIO32，一脚接 GND）
const int pinServo = 21;  // SG92R 信号线（橙/黄）；红线接 5V 或 VIN，棕线接 GND

// 每轮只回应一次。测试按钮时可以临时改成 false
#define ONE_PRESS_PER_ROUND true
const unsigned long BOTH_WINDOW = 500;   // 两个按钮相差 0.5 秒内 = 一起按

AdafruitIO_WiFi io(IO_USERNAME, IO_KEY, WIFI_SSID, WIFI_PASS);
AdafruitIO_Feed *feedB1    = io.feed("button1");
AdafruitIO_Feed *feedB2    = io.feed("button2");
AdafruitIO_Feed *feedServo = io.feed("servo");
AdafruitIO_Feed *feedJoy   = io.feed(JOY_FEED, JOY_USER);

Servo servo;

// ===== 舵机状态 =====
int currentAngle = 90;
int targetAngle  = 90;
unsigned long stepDelay = 12;     // 每转 1° 等多少毫秒（越小越快）
unsigned long lastStepAt = 0;
bool moving = false;

// ===== 轮次状态 =====
bool awaitingResponse = false;    // 舵机到位后等用户按按钮
int pendingBtn = 0;               // 先按下的那个按钮，等 0.5 秒看另一个会不会也按
unsigned long pendingAt = 0;

// ===== 按钮（消抖）=====
struct Btn {
  int pin;
  bool raw, stable;
  unsigned long changedAt;
};
Btn b1 = { pinB1, HIGH, HIGH, 0 };
Btn b2 = { pinB2, HIGH, HIGH, 0 };

// ===== Rule 1：坐标 → 角度 + 速度 =====
int angleFromX(int x) {
  if (x <= 1365) return 30;    // 左
  if (x <= 2730) return 90;    // 中
  return 150;                  // 右
}

unsigned long delayFromY(int y) {
  if (y <= 1365) return 30;    // 慢：120° 大约 3.6 秒
  if (y <= 2730) return 12;    // 正常：大约 1.4 秒
  return 3;                    // 快：大约 0.4 秒
}

const char *speedName(unsigned long d) {
  return d >= 30 ? "慢" : (d >= 12 ? "正常" : "快");
}

void handleJoystick(AdafruitIO_Data *data) {
  String s = String(data->value());
  int comma = s.indexOf(',');
  if (comma < 0) {
    Serial.println("收到格式不对的坐标: " + s + "（应该是 X,Y）");
    return;
  }
  int x = constrain(s.substring(0, comma).toInt(), 0, 4095);
  int y = constrain(s.substring(comma + 1).toInt(), 0, 4095);

  targetAngle = angleFromX(x);
  stepDelay   = delayFromY(y);
  moving = true;
  awaitingResponse = false;      // 新一轮开始，先等舵机到位
  Serial.printf("收到坐标 (%d, %d) → 转到 %d°，速度：%s\n",
                x, y, targetAngle, speedName(stepDelay));
}

// 一度一度地转，不卡住 io.run()
void updateServo() {
  if (!moving || millis() - lastStepAt < stepDelay) return;
  lastStepAt = millis();

  if (currentAngle < targetAngle) currentAngle++;
  else if (currentAngle > targetAngle) currentAngle--;
  servo.write(currentAngle);

  if (currentAngle == targetAngle) {
    moving = false;
    awaitingResponse = true;
    feedServo->save(currentAngle);
    const char *hint = currentAngle < 90 ? "左 → 按 Button 1"
                     : currentAngle > 90 ? "右 → 按 Button 2"
                     : "中 → Button 1 + Button 2 一起按";
    Serial.printf("舵机到位：%d°（%s）\n", currentAngle, hint);
  }
}

// ===== Rule 2：按钮 → 回应 =====
void finishRound() {
  pendingBtn = 0;
  if (ONE_PRESS_PER_ROUND) awaitingResponse = false;   // 这一轮回应完了，等下一个坐标
}

void onPress(int id) {
  if (ONE_PRESS_PER_ROUND && !awaitingResponse) {
    Serial.printf("按钮%d：现在不能按（舵机还没到位，或这一轮已经回应过）\n", id);
    return;
  }
  if (pendingBtn == 0) {               // 第一个按下：先等等另一个
    pendingBtn = id;
    pendingAt = millis();
  } else if (pendingBtn != id) {       // 0.5 秒内另一个也按了 → 中
    feedB1->save(1);
    feedB2->save(1);
    Serial.println("发送 中：button1 = 1 + button2 = 1");
    finishRound();
  }
}

// 0.5 秒内另一个没按 → 只发先按的那个
void updatePending() {
  if (pendingBtn == 0 || millis() - pendingAt < BOTH_WINDOW) return;
  if (pendingBtn == 1) {
    feedB1->save(1);
    Serial.println("发送 左：button1 = 1");
  } else {
    feedB2->save(1);
    Serial.println("发送 右：button2 = 1");
  }
  finishRound();
}

void updateBtn(Btn &b, int id) {
  bool r = digitalRead(b.pin);
  if (r != b.raw) {
    b.raw = r;
    b.changedAt = millis();
  }
  if (millis() - b.changedAt > 30 && r != b.stable) {
    b.stable = r;
    if (r == LOW) onPress(id);   // 按下那一刻触发
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== Servo + Buttons 启动 ===");

  pinMode(pinB1, INPUT_PULLUP);
  pinMode(pinB2, INPUT_PULLUP);

  servo.setPeriodHertz(50);
  servo.attach(pinServo, 500, 2400);
  servo.write(currentAngle);     // 开机回到中间 90°

  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // 降低发射功率，防止反复重启

  Serial.print("连接 Adafruit IO");
  io.connect();
  feedJoy->onMessage(handleJoystick);
  while (io.status() < AIO_CONNECTED) {
    Serial.print(".");
    delay(500);
  }
  Serial.println();
  Serial.println(io.statusText());
  // 不调用 get()：开机时不执行搭档的旧坐标
  Serial.println("等待搭档的 Joystick 坐标…");
}

void loop() {
  io.run();
  updateServo();
  updateBtn(b1, 1);
  updateBtn(b2, 2);
  updatePending();
}
