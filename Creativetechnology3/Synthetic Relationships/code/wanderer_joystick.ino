/*
 * 生物 A「Wanderer 漫游者」—— 摇杆 / 你的板子
 *
 * 对方：szhang31 的两个按钮（他账号下的 button1、button2 feed，已 Public）
 *
 * 世界观：Wanderer 只懂"空间"，对方只懂"时间"。
 * 听：Wanderer 一直在听 button1 / button2。每收到一次按下 → 松开，
 *     就把"哪个按钮、按了多久、之前停了多久"翻译成万花筒花纹，实时长出来：
 *       按钮1 = 花瓣，按钮2 = 圆环；按得越久越大；停顿越久，旋转越多。
 *     对方停手 2.5 秒 = 一句话说完，轮到 Wanderer。
 * 说：轮到 Wanderer 时用摇杆画；每 300ms 记录一个位置（方向 0-7 + 距离 0-9）。
 *     短按摇杆（或停手 4 秒）把画笔最终位置 "X,Y" 发到自己的 joystick-a feed。
 *     对方一按按钮就会打断，Wanderer 先把没说完的话发出去，然后开始听。
 *
 * 摇杆按键：短按 = 发送；长按 1.2 秒以上 = 清屏
 *
 * 需要的库：Adafruit IO Arduino（Install all）
 */

#include "AdafruitIO_WiFi.h"
#include <WebServer.h>

// ===== 1. 账号与网络 =====
#define IO_USERNAME "SWEETPAPER"
#define IO_KEY      "your-adafruit-io-key"     // 不要上传到 GitHub 或发给别人
#define WIFI_SSID   "your-wifi-name"
#define WIFI_PASS   "your-wifi-password"

// ===== 2. 对方 =====
#define FRIEND_USER "szhang31"
#define FRIEND_B1   "button1"
#define FRIEND_B2   "button2"
// 他的按钮只在按下时发 1、不发 0 → false：每收到一次 1 就算"短按一下"
// 如果以后他改成按下发 1、松开发 0 → 改成 true，就能测出按了多久
#define FRIEND_SENDS_RELEASE false
#define FRIEND_SERVO "servo"     // 她的舵机 feed（只读，显示在网页和串口）

// ===== 3. 引脚 =====
const int pinX   = 34;  // Xout 灰色
const int pinY   = 35;  // Yout 白色
const int pinBtn = 2;   // Sel  黑色（按下时接地）
const int pinLed = 12;  // LED：D12 → 220Ω 电阻 → LED 长腿，LED 短腿 → GND

// ===== 规则一：Follow the Servo（她停手 2.5 秒 = 一句话）=====
//   只有 ① = 左    只有 ② = 右    ① 和 ② 都有 = 中
//
// ===== 规则二：LED 怎么告诉我（循环播放，直到我推摇杆）=====
//   1. 嗒嗒嗒（快闪 3 下）= 注意
//   2. 长闪 N 下 = 方向：1 下 = 左，2 下 = 中，3 下 = 右（从左数到右）
//   快速乱闪 = 没听懂，摇杆别动
//
// 其他时候：她正在按 → 每按一下闪一下；开机还没指令 → 每 1.5 秒轻闪；其余 → 灭

AdafruitIO_WiFi io(IO_USERNAME, IO_KEY, WIFI_SSID, WIFI_PASS);
AdafruitIO_Feed *myJoy    = io.feed("joystick-a"); // 唯一发出去的数据："X,Y"（0–4095），要设成 Public
AdafruitIO_Feed *friendB1 = io.feed(FRIEND_B1, FRIEND_USER);
AdafruitIO_Feed *friendB2 = io.feed(FRIEND_B2, FRIEND_USER);
AdafruitIO_Feed *friendServo = io.feed(FRIEND_SERVO, FRIEND_USER);
WebServer server(80);

// ===== 画笔（以画布中心为原点）=====
const float R = 290;
float penX = 0, penY = -80;
int joyX = 2048, joyY = 2048;
unsigned long lastStep = 0;

// ===== 轮流状态 =====
bool myTurn = true;          // 对方没有轮次概念，所以一开机你就可以先画

// ===== 自己的一句话 =====
const unsigned long REC_INTERVAL = 300;   // 每 300ms 记一个位置
const unsigned long DRAW_TIME    = 10000; // 从开始推算起，最多画 10 秒，时间到立刻发送
const unsigned long IDLE_END     = 2000;  // 中途停手 2 秒也会提前发送
const int MAX_SAMPLES = 40;
unsigned long recStartAt = 0;
String recording = "";
bool recStarted = false, movedSinceSample = false;
int lastMoveLen = 0;
unsigned long lastRecSample = 0, lastMoveAt = 0;
String lastSent = "";

// ===== 正在听的对方的一句话 =====
const unsigned long PHRASE_END = 2500;    // 对方停手 2.5 秒 = 说完了
const unsigned long MAX_HOLD   = 3000;    // 收不到"松开"时，最多当作按了 3 秒
const int MAX_EVENTS = 40;
bool phraseActive = false;
unsigned long phraseId = 0;
String incoming = "";                     // 编码：a-j/A-J（按钮+时长）+ 0-9（之前的停顿）
unsigned long lastActivityAt = 0, lastReleaseAt = 0;

struct Remote {
  bool held;
  unsigned long downAt, gapBefore;
};
Remote rb[3] = { {false, 0, 0}, {false, 0, 0}, {false, 0, 0} };   // 用 rb[1]、rb[2]

// ===== LED 指令播放 =====
struct Step { uint8_t level; uint16_t ms; };
Step seq[40];
int seqLen = 0, seqIdx = 0;
bool msgActive = false;
unsigned long stepEnd = 0, flashUntil = 0;
String meaning = "";      // 例："左 · 推到底"
String servoVal = "";     // 她的舵机最新值

// ===== 摇杆按键 =====
bool btnRaw = HIGH, btnStable = HIGH;
unsigned long btnChangedAt = 0, btnDownAt = 0;
unsigned long clearSeq = 0;

const char MAIN_page[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Wanderer</title>
  <style>
    body { text-align:center; font-family:sans-serif; background:#1e1e1e; color:#fff; margin-top:16px; }
    canvas { background:#111; border:2px solid #555; border-radius:50%; max-width:95vw; }
    #status { font-size:18px; margin:10px auto; padding:8px 16px; border-radius:20px; display:inline-block; background:#333; }
    #status.speak { background:#ff0055; }
    #status.listen { background:#2e8b57; }
    .keys span { display:inline-block; padding:4px 12px; margin:4px; border-radius:12px; background:#333; font-size:13px; }
    .keys span.on { background:#44dd66; color:#000; }
    .row { color:#aaa; font-size:14px; margin-top:6px; word-break:break-all; padding:0 16px; }
    .btn { padding:8px 14px; font-size:14px; background:#00ffcc; border:none; border-radius:4px; cursor:pointer; margin:10px 4px 0; font-weight:bold; }
  </style>
</head>
<body>
  <h2>Wanderer</h2>
  <div id="status">Connecting…</div>
  <div class="keys">Partner: <span id="k1">Button 1</span><span id="k2">Button 2</span></div>
  <canvas id="c" width="600" height="600"></canvas>
  <div>
    <button class="btn" onclick="clearCanvas()">Clear</button>
    <button class="btn" onclick="cycleSym()">Symmetry: <b id="sym">8</b></button>
    <button class="btn" onclick="fetch('/turn')">My turn</button>
  </div>
  <div style="font-size:22px;margin-top:10px;">Partner says: <b id="mean" style="color:#44dd66">—</b></div>
  <div class="row">Buttons heard: <span id="heard">—</span></div>
  <div class="row">Partner's servo: <span id="sv">—</span></div>
  <div class="row" style="margin-top:10px;color:#777">Light: 3 quick blinks → N long blinks (1 Left · 2 Center · 3 Right)</div>
  <div class="row">My last path (encoded): <span id="out">—</span></div>
  <div class="row" id="info"></div>

  <script>
    const canvas = document.getElementById('c');
    const ctx = canvas.getContext('2d');
    const W = 600, H = 600, CX = 300, CY = 300;

    const buf = document.createElement('canvas');
    buf.width = W; buf.height = H;
    const b = buf.getContext('2d');
    b.lineCap = 'round'; b.lineJoin = 'round';

    const SYMS = [4, 6, 8, 12];
    let symN = 8;
    let pen = null, hue = 0, busy = false, lastCs = null;
    let lastPid = null, done = 0, ang = Math.random() * Math.PI * 2;
    let flash = null;

    // 把一个绘制动作重复成万花筒：旋转 symN 次 × 镜像 2 次
    function each(fn) {
      for (let i = 0; i < symN; i++) {
        for (const m of [1, -1]) {
          b.save();
          b.translate(CX, CY);
          b.rotate(i * 2 * Math.PI / symN);
          b.scale(1, m);
          fn();
          b.restore();
        }
      }
    }
    function kLine(x0, y0, x1, y1, color, w) {
      b.strokeStyle = color; b.lineWidth = w;
      each(() => { b.beginPath(); b.moveTo(x0, y0); b.lineTo(x1, y1); b.stroke(); });
    }
    function kDot(x, y, r, color) {
      b.fillStyle = color;
      each(() => { b.beginPath(); b.arc(x, y, r, 0, Math.PI * 2); b.fill(); });
    }
    function ring(r, color, w) {
      b.strokeStyle = color; b.lineWidth = w;
      b.beginPath(); b.arc(CX, CY, r, 0, Math.PI * 2); b.stroke();
    }

    function setSym(n) { symN = n; document.getElementById('sym').innerText = n; }
    function cycleSym() { setSym(SYMS[(SYMS.indexOf(symN) + 1) % SYMS.length]); }
    function clearCanvas() { b.clearRect(0, 0, W, H); }

    // 每个事件 2 个字符：a-j = 按钮1 / A-J = 按钮2（越靠后按得越久），0-9 = 之前停顿多久
    function parsePulse(s) {
      const ev = [];
      for (let i = 0; i + 1 < s.length; i += 2) {
        const c = s[i], g = +s[i + 1];
        const btn = (c >= 'a' && c <= 'j') ? 1 : 2;
        const lv = c.charCodeAt(0) - (btn === 1 ? 97 : 65);
        ev.push({ btn, lv, g, dur: lv * 100 + 80 });
      }
      return ev;
    }

    function drawPulseEvent(e, a) {
      const g = `hsl(${110 + Math.random() * 50},90%,${55 + e.lv * 2}%)`;
      if (e.btn === 1) {                     // 按钮1 → 花瓣
        const len = 50 + e.lv * 24;
        const x = Math.cos(a) * len, y = Math.sin(a) * len;
        kLine(Math.cos(a) * 20, Math.sin(a) * 20, x, y, g, 2 + e.lv * 0.3);
        kDot(x, y, 3 + e.lv * 0.6, g);
        flash = { until: performance.now() + 400, color: g, r: len };
      } else {                               // 按钮2 → 圆环
        const r = 30 + e.lv * 24;
        ring(r, g, 1.5 + e.lv * 0.3);
        kDot(Math.cos(a) * r, Math.sin(a) * r, 4 + e.lv * 0.5, g);
        flash = { until: performance.now() + 400, color: g, r: r };
      }
    }

    function render(d) {
      ctx.fillStyle = '#111'; ctx.fillRect(0, 0, W, H);
      ctx.drawImage(buf, 0, 0);
      // 对方正按着按钮：中心一圈绿光在"呼吸"
      if (d.h1 || d.h2) {
        const r = 20 + 10 * Math.sin(performance.now() / 120);
        ctx.globalAlpha = 0.6; ctx.fillStyle = d.h1 ? '#44dd66' : '#aaff44';
        ctx.beginPath(); ctx.arc(CX, CY, Math.abs(r), 0, Math.PI * 2); ctx.fill();
        ctx.globalAlpha = 1;
      }
      if (flash && performance.now() < flash.until) {
        ctx.globalAlpha = 0.5; ctx.strokeStyle = flash.color; ctx.lineWidth = 8;
        ctx.beginPath(); ctx.arc(CX, CY, flash.r, 0, Math.PI * 2); ctx.stroke();
        ctx.globalAlpha = 1;
      }
      if (pen) {
        ctx.globalAlpha = (d.turn && !d.listen) ? 1 : 0.3;
        ctx.beginPath(); ctx.arc(CX + pen.x, CY + pen.y, 6, 0, Math.PI * 2);
        ctx.fillStyle = '#ff0055'; ctx.fill();
        ctx.strokeStyle = '#fff'; ctx.lineWidth = 2; ctx.stroke();
        ctx.globalAlpha = 1;
      }
    }

    function setStatus(d) {
      const s = document.getElementById('status');
      if (d.listen) { s.className = 'listen'; s.innerText = 'Listening to partner…'; }
      else if (d.turn && d.rec > 0) { s.className = 'speak'; s.innerText = `Drawing… ${d.left}s left · press joystick to send now`; }
      else if (d.turn) { s.className = 'speak'; s.innerText = 'Your turn: move the joystick'; }
      else { s.className = ''; s.innerText = 'Waiting for partner…'; }
    }

    function tick() {
      if (busy) return;
      busy = true;
      fetch('/data')
        .then(r => r.json())
        .then(d => {
          if (lastCs !== null && d.cs !== lastCs) clearCanvas();
          lastCs = d.cs;

          // ---- 听：对方每完成一下按键，就立刻长出一笔 ----
          if (d.pid !== lastPid) { lastPid = d.pid; done = 0; }
          const ev = parsePulse(d.in);
          while (done < ev.length) {
            const e = ev[done++];
            ang += (e.g * 15 + 10) * Math.PI / 180;   // 停顿越久，转得越多
            drawPulseEvent(e, ang);
          }
          document.getElementById('heard').innerText =
            ev.length ? ev.map(e => (e.btn === 1 ? '①' : '②') + (e.lv >= 4 ? ' long' : '')).join(' ') : '—';

          // ---- 说：画笔位置由 ESP32 计算，网页只负责画 ----
          const np = { x: d.px, y: d.py };
          if (pen && (np.x !== pen.x || np.y !== pen.y) && d.turn && !d.listen) {
            hue = (hue + 1.5) % 120;
            kLine(pen.x, pen.y, np.x, np.y, `hsl(${300 + hue},100%,62%)`, 3);
          }
          pen = np;

          document.getElementById('k1').className = d.h1 ? 'on' : '';
          document.getElementById('k2').className = d.h2 ? 'on' : '';
          document.getElementById('out').innerText = d.out || '—';
          document.getElementById('mean').innerText = d.mean ? d.mean + (d.msg ? ' (light is signaling)' : '') : '—';
          document.getElementById('sv').innerText = d.sv || '—';
          document.getElementById('info').innerText =
            `Joystick X:${d.x} Y:${d.y} | Button: ${d.b ? 'pressed' : 'released'} | Last received: ${d.raw || '—'}`;
          setStatus(d);
          render(d);
        })
        .catch(err => console.log(err))
        .finally(() => { busy = false; });
    }

    setInterval(tick, 30);
  </script>
</body>
</html>
)rawliteral";

// ===== 工具函数 =====
String lastRaw = "";   // 最近收到的原始值，网页上显示，方便调试

bool canDraw() {
  return myTurn && !phraseActive;
}

void sendPhrase() {
  recording = recording.substring(0, lastMoveLen);   // 去掉最后停手的那段
  if (recording.length() > 0) {
    lastSent = recording;   // 只在网页上显示，不再发到 feed

    // 画笔停下的位置 → 0–4095 的 "X,Y"（右 = X 大，上 = Y 大）
    // 摇杆松手会弹回中间，所以发的是画笔的最终位置，而不是摇杆此刻的读数
    int jx = constrain((int)((penX / R + 1) / 2 * 4095), 0, 4095);
    int jy = constrain((int)((-penY / R + 1) / 2 * 4095), 0, 4095);
    String xy = String(jx) + "," + String(jy);
    myJoy->save(xy);
    Serial.println("发送最终坐标: " + xy);

    myTurn = false;
  }
  recording = "";
  recStarted = false;
}

// ===== 对方按钮 → 节奏事件 =====
void startListening() {
  if (!phraseActive) {
    if (recStarted) sendPhrase();     // 被打断：先把没说完的话发出去
    msgActive = false;                // 对方开口了，停止播放上一条指令
    phraseActive = true;
    phraseId++;
    incoming = "";
    myTurn = false;
    Serial.println("对方开始说话");
  }
  lastActivityAt = millis();
}

void remoteRelease(int id) {
  if (!rb[id].held) return;
  rb[id].held = false;
  unsigned long dur = millis() - rb[id].downAt;
  int d = min(9, (int)(dur / 100));
  int g = min(9, (int)(rb[id].gapBefore / 200));
  if ((int)incoming.length() / 2 < MAX_EVENTS) {
    incoming += char((id == 1 ? 'a' : 'A') + d);
    incoming += char('0' + g);
  }
  lastReleaseAt = millis();
  lastActivityAt = millis();
  flashUntil = millis() + 400;        // 听到一下 → LED 闪一下
  Serial.printf("对方按钮%d：按了 %lums，之前停了 %lums\n", id, dur, rb[id].gapBefore);
}

void remotePress(int id) {
  startListening();
  if (rb[id].held) remoteRelease(id);   // 没收到上一次的"松开"，先结束它
  rb[id].held = true;
  rb[id].downAt = millis();
  rb[id].gapBefore = (incoming.length() == 0) ? 0 : millis() - lastReleaseAt;
  if (!FRIEND_SENDS_RELEASE) {
    rb[id].downAt = millis() - 150;   // 当作按了 150ms 的短按，立刻结束
    remoteRelease(id);
  }
}

// 把 feed 的值判断成"按下"还是"松开"，兼容 1/0、ON/OFF、true/false
int parseValue(const char *raw) {
  String v = String(raw);
  v.trim();
  v.toLowerCase();
  if (v == "1" || v == "on" || v == "true" || v == "high" || v == "pressed") return 1;
  if (v == "0" || v == "off" || v == "false" || v == "low" || v == "released") return 0;
  return v.toInt() > 0 ? 1 : 0;
}

void handleFriendB1(AdafruitIO_Data *data) {
  lastRaw = "button1=" + String(data->value());
  Serial.println("收到 " + lastRaw);
  if (parseValue(data->value())) remotePress(1); else remoteRelease(1);
}

void handleFriendB2(AdafruitIO_Data *data) {
  lastRaw = "button2=" + String(data->value());
  Serial.println("收到 " + lastRaw);
  if (parseValue(data->value())) remotePress(2); else remoteRelease(2);
}

// ===== 她的舵机 =====
void handleServo(AdafruitIO_Data *data) {
  servoVal = String(data->value());
  servoVal.replace("\"", "");
  servoVal.replace("\\", "");
  Serial.println("她的舵机: " + servoVal);
}

// ===== 规则二：把意思编成一串 LED 步骤 =====
void addStep(uint8_t level, uint16_t ms) {
  if (seqLen < 40) seq[seqLen++] = { level, ms };
}

void buildMessage(int dir) {   // dir: 1 左 2 中 3 右，0 = 没听懂
  seqLen = 0;
  if (dir == 0) {
    for (int i = 0; i < 10; i++) { addStep(255, 50); addStep(0, 50); }   // 快速乱闪
    addStep(0, 2000);
  } else {
    for (int i = 0; i < 3; i++) { addStep(255, 100); addStep(0, 100); }  // 嗒嗒嗒
    addStep(0, 900);
    for (int i = 0; i < dir; i++) { addStep(255, 600); addStep(0, 400); } // 长闪 N 下
    addStep(0, 2500);                                                     // 停一下再重复
  }
  seqIdx = 0;
  stepEnd = 0;
  msgActive = true;
}

// ===== 规则一：理解她的一句话 =====
void interpret() {
  int n = incoming.length() / 2;
  bool has1 = false, has2 = false;
  for (int i = 0; i < n; i++) {
    char c = incoming[i * 2];
    if (c >= 'a' && c <= 'j') has1 = true; else has2 = true;
  }

  int dir;
  if (has1 && has2) dir = 2;        // ① + ② = 中
  else if (has1)    dir = 1;        // 只有 ① = 左
  else if (has2)    dir = 3;        // 只有 ② = 右
  else              dir = 0;        // 什么都没有 = 没听懂

  const char *names[] = { "Not understood", "Left", "Center", "Right" };
  meaning = String(names[dir]);
  Serial.printf("理解：%s → %s\n", incoming.c_str(), meaning.c_str());

  buildMessage(dir);
}

void updateListening() {
  for (int id = 1; id <= 2; id++) {
    if (rb[id].held && millis() - rb[id].downAt > MAX_HOLD) remoteRelease(id);
  }
  if (phraseActive && !rb[1].held && !rb[2].held && millis() - lastActivityAt > PHRASE_END) {
    phraseActive = false;
    myTurn = true;
    Serial.println("对方说完了: " + incoming + " → 轮到我");
    interpret();
  }
}

// ===== 网页 =====
void handleRoot() {
  server.send(200, "text/html", MAIN_page);
}

void handleData() {
  String json = "{";
  json += "\"x\":"      + String(joyX) + ",";
  json += "\"y\":"      + String(joyY) + ",";
  json += "\"b\":"      + String(btnStable == LOW ? 1 : 0) + ",";
  json += "\"px\":"     + String((int)penX) + ",";
  json += "\"py\":"     + String((int)penY) + ",";
  json += "\"turn\":"   + String(myTurn ? 1 : 0) + ",";
  json += "\"listen\":" + String(phraseActive ? 1 : 0) + ",";
  json += "\"rec\":"    + String(recording.length() / 2) + ",";
  long left = recStarted ? ((long)DRAW_TIME - (long)(millis() - recStartAt) + 999) / 1000 : 0;
  json += "\"left\":"   + String(max(0L, left)) + ",";
  json += "\"in\":\""   + incoming + "\",";
  json += "\"pid\":"    + String(phraseId) + ",";
  json += "\"h1\":"     + String(rb[1].held ? 1 : 0) + ",";
  json += "\"h2\":"     + String(rb[2].held ? 1 : 0) + ",";
  json += "\"out\":\""  + lastSent + "\",";
  json += "\"raw\":\""  + lastRaw + "\",";
  json += "\"mean\":\"" + meaning + "\",";
  json += "\"msg\":"    + String(msgActive ? 1 : 0) + ",";
  json += "\"sv\":\""   + servoVal + "\",";
  json += "\"cs\":"     + String(clearSeq);
  json += "}";
  server.send(200, "application/json", json);
}

void handleTurn() {   // 调试用：强制轮到自己
  myTurn = true;
  phraseActive = false;
  rb[1].held = rb[2].held = false;
  recording = "";
  recStarted = false;
  server.send(200, "text/plain", "ok");
}

// ===== 摇杆按键：短按发送，长按清屏 =====
void checkButton() {
  bool r = digitalRead(pinBtn);
  if (r != btnRaw) {
    btnRaw = r;
    btnChangedAt = millis();
  }
  if (millis() - btnChangedAt > 40 && r != btnStable) {
    btnStable = r;
    if (r == LOW) {
      btnDownAt = millis();
    } else {
      unsigned long held = millis() - btnDownAt;
      if (held >= 1200) {
        clearSeq++;
        Serial.println("长按 → 清屏");
      } else if (canDraw() && recStarted) {
        sendPhrase();
      } else {
        Serial.println("短按：现在还不能发送（没轮到你，或还没画）");
      }
    }
  }
}

// ===== 每 30ms：移动画笔 + 录制 =====
void stepPen() {
  joyX = analogRead(pinX);
  joyY = analogRead(pinY);
  float dx = (joyX - 2048) / 2048.0;
  float dy = (joyY - 2048) / 2048.0;
  bool moving = fabs(dx) > 0.15 || fabs(dy) > 0.15;

  if (!canDraw()) return;

  if (moving) {
    if (msgActive) {                  // 我开始推了 → 指令停止播放
      msgActive = false;
      analogWrite(pinLed, 0);
    }
    penX += dx * 8;
    penY -= dy * 8;
    float d = sqrt(penX * penX + penY * penY);
    if (d > R) { penX *= R / d; penY *= R / d; }
    lastMoveAt = millis();
    movedSinceSample = true;
    if (!recStarted) {
      recStarted = true;
      recStartAt = millis();
      recording = "";
      lastMoveLen = 0;
      lastRecSample = 0;
    }
  }

  if (recStarted && millis() - lastRecSample >= REC_INTERVAL) {
    lastRecSample = millis();
    float a = atan2(penY, penX);
    int sector = ((int)((a + PI) / (2 * PI) * 8)) % 8;                   // 方向 0-7
    int dist = min(9, (int)(sqrt(penX * penX + penY * penY) / R * 10));  // 距离 0-9
    recording += char('0' + sector);
    recording += char('0' + dist);
    if (movedSinceSample) lastMoveLen = recording.length();
    movedSinceSample = false;
  }

  if (recStarted && (millis() - recStartAt >= DRAW_TIME ||
                     millis() - lastMoveAt > IDLE_END ||
                     (int)recording.length() / 2 >= MAX_SAMPLES)) {
    sendPhrase();
  }
}

// ===== LED 逻辑 =====
void updateLed() {
  unsigned long now = millis();

  if (phraseActive) {                                 // 她正在按：每听到一下闪一下
    analogWrite(pinLed, now < flashUntil ? 255 : 0);
    return;
  }

  if (msgActive) {                                    // 循环播放指令
    if (now >= stepEnd) {
      analogWrite(pinLed, seq[seqIdx].level);
      stepEnd = now + seq[seqIdx].ms;
      seqIdx = (seqIdx + 1) % seqLen;
    }
    return;
  }

  if (canDraw() && !recStarted && meaning.length() == 0) {   // 开机还没指令：轻闪
    analogWrite(pinLed, (now % 1500) < 100 ? 120 : 0);
    return;
  }

  analogWrite(pinLed, 0);                             // 其余：灭
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== Wanderer 启动 ===");
  Serial.flush();

  pinMode(pinBtn, INPUT_PULLUP);
  pinMode(pinLed, OUTPUT);

  // LED 自检：开机闪 3 下。不闪 = 接线问题
  Serial.println("LED 自检：闪 3 下");
  for (int i = 0; i < 3; i++) {
    digitalWrite(pinLed, HIGH); delay(200);
    digitalWrite(pinLed, LOW);  delay(200);
  }

  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // 降低发射功率，防止反复重启

  Serial.print("连接 Adafruit IO");
  io.connect();
  friendB1->onMessage(handleFriendB1);
  friendB2->onMessage(handleFriendB2);
  friendServo->onMessage(handleServo);
  while (io.status() < AIO_CONNECTED) {
    Serial.print(".");
    delay(500);
  }
  Serial.println();
  Serial.println(io.statusText());
  friendServo->get();   // 舵机可以先拿一次当前值（不影响轮次）
  // 按钮不调用 get()：开机时不重放对方的旧按键

  server.on("/", handleRoot);
  server.on("/data", handleData);
  server.on("/turn", handleTurn);
  server.begin();

  Serial.print("用浏览器打开: http://");
  Serial.println(WiFi.localIP());
}

void loop() {
  io.run();
  server.handleClient();
  checkButton();
  updateListening();
  updateLed();

  // 每 30 秒提醒一次网址
  static unsigned long lastIpPrint = 0;
  if (millis() - lastIpPrint > 30000) {
    lastIpPrint = millis();
    Serial.print("网页: http://");
    Serial.println(WiFi.localIP());
  }
  if (millis() - lastStep >= 30) {
    lastStep = millis();
    stepPen();
  }
}
