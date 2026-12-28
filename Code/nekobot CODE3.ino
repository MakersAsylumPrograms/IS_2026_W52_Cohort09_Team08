// Neko bot, single file. ESP32-S3 + 2.4" ST7789 SPI screen. No extra libraries needed.
//
// Screen wiring:  VCC 3V3, LED 3V3, GND GND, CS 10, RESET 8, DC 9, MOSI 11, SCK 12, MISO 13
// Servos:         tilt (up/down) signal GPIO 5, pan (left/right) signal GPIO 6.
//                 Red to a separate 5V supply, brown to its GND AND to ESP32 GND.
// Touch wire:     one jumper on GPIO 4. Don't touch it while the board is starting.
//
// Serial Monitor (115200) keys:  i = swap light and dark   c = swap red and blue
//                                f = turn the picture upside down
//                                1-7 = preview a face for 4 seconds
//                                r = test the text reminder   R = restart the 20-minute timer

#include <Arduino.h>
#include <SPI.h>
#include <math.h>

enum Face { SLEEPY, SURPRISED, AWAKE, HAPPY, LOVE, GRUMPY, YAWN };

const int PIN_CS = 10, PIN_RST = 8, PIN_DC = 9, PIN_MOSI = 11, PIN_SCK = 12, PIN_MISO = 13;
const int TOUCH_PIN = 4;
const float TOUCH_ON = 1.20f, TOUCH_OFF = 1.10f;

// If the picture looks wrong, send i, c or f, then copy the working setting here
bool inverted = false, bgr = false, flipped = false;

const int W = 320, H = 240, STRIP = 40;
uint8_t buf[W * STRIP * 2];
int top = 0;                      // first screen row held in buf
SPISettings spiCfg(20000000, MSBFIRST, SPI_MODE0);
float baseline = 0;

// ---------- break reminder ----------
// First reminder: 20 minutes after startup. Repeats every 20 minutes.
// millis() works without Wi-Fi or an RTC and handles its normal rollover.
const uint32_t REMINDER_INTERVAL_MS = 20UL * 60UL * 1000UL;
const uint32_t REMINDER_DISPLAY_MS  = 10UL * 1000UL;
uint32_t lastReminderMs = 0;
uint32_t reminderStartedMs = 0;
bool reminderActive = false;
uint8_t reminderBackground = 0;

// ---------- servos ----------
const int TILT_PIN = 5, PAN_PIN = 6;
const float TILT_CENTRE = 90, PAN_CENTRE = 90;   // resting angles
const float TILT_SWING = 20, PAN_SWING = 10;     // degrees each way (0 = stay still)
const float NODS_PER_SECOND = 1.5f;
float tiltAngle = TILT_CENTRE, panAngle = PAN_CENTRE;

void servoWrite(int pin, int channel, float angle) {
  float us = 500 + constrain(angle, 0.0f, 180.0f) * 2000.0f / 180.0f;
  uint32_t duty = us / 20000.0f * 16383;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(pin, duty);
#else
  ledcWrite(channel, duty);
#endif
}

void servoBegin(int pin, int channel) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(pin, 50, 14);
#else
  ledcSetup(channel, 50, 14);
  ledcAttachPin(pin, channel);
#endif
}

// move towards a target gently, so the head never jerks
float approach(float from, float to, float step) {
  return from + constrain(to - from, -step, step);
}

void moveServos(bool happy) {
  static uint32_t last = millis();
  static float phase = 0;
  uint32_t ms = millis();
  float dt = min((ms - last) / 1000.0f, 0.05f);
  last = ms;

  if (happy) phase += dt * NODS_PER_SECOND * 2 * PI;
  else phase = 0;
  float tilt = TILT_CENTRE + TILT_SWING * sinf(phase);
  float pan = PAN_CENTRE + PAN_SWING * sinf(phase / 2);
  float step = (happy ? 220 : 60) * dt;          // degrees per second
  tiltAngle = approach(tiltAngle, tilt, step);
  panAngle = approach(panAngle, pan, step);
  servoWrite(TILT_PIN, 0, tiltAngle);
  servoWrite(PAN_PIN, 1, panAngle);
}

// ---------- screen ----------
void command(uint8_t c, const uint8_t *data = nullptr, size_t n = 0) {
  SPI.beginTransaction(spiCfg);
  digitalWrite(PIN_CS, LOW);
  digitalWrite(PIN_DC, LOW);
  SPI.transfer(c);
  digitalWrite(PIN_DC, HIGH);
  if (n) SPI.writeBytes(data, n);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

void applySettings() {
  uint8_t m = (flipped ? 0xA0 : 0x60) | (bgr ? 0x08 : 0x00);
  command(0x36, &m, 1);
  command(inverted ? 0x21 : 0x20);
}

void screenBegin() {
  pinMode(PIN_CS, OUTPUT); pinMode(PIN_DC, OUTPUT); pinMode(PIN_RST, OUTPUT);
  digitalWrite(PIN_CS, HIGH);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, -1);
  digitalWrite(PIN_RST, LOW); delay(20);
  digitalWrite(PIN_RST, HIGH); delay(150);
  command(0x01); delay(150);      // software reset
  command(0x11); delay(120);      // wake up
  uint8_t fmt = 0x55;
  command(0x3A, &fmt, 1);         // 16-bit colour
  applySettings();
  command(0x29);                  // display on
}

void sendStrip() {
  uint8_t x[4] = {0, 0, (W - 1) >> 8, (W - 1) & 0xFF};
  uint8_t y[4] = {0, (uint8_t)top, 0, (uint8_t)(top + STRIP - 1)};
  command(0x2A, x, 4);
  command(0x2B, y, 4);
  command(0x2C, buf, sizeof(buf));
}

// ---------- drawing ----------
void span(int x1, int x2, int y, uint16_t c) {
  if (y < top || y >= top + STRIP) return;
  x1 = max(x1, 0); x2 = min(x2, W - 1);
  for (int x = x1; x <= x2; x++) {
    int i = ((y - top) * W + x) * 2;
    buf[i] = c >> 8; buf[i + 1] = c & 0xFF;
  }
}

void ellipse(int cx, int cy, int rx, int ry, uint16_t c, bool lowerHalf = false) {
  if (rx < 1 || ry < 1) return;
  int first = max(lowerHalf ? 0 : -ry, top - cy);          // only rows in this strip
  int last = min(ry, top + STRIP - 1 - cy);
  for (int dy = first; dy <= last; dy++) {
    int dx = rx * sqrtf(1.0f - (float)(dy * dy) / (ry * ry));
    span(cx - dx, cx + dx, cy + dy, c);
  }
}

// thick curve from (x0,y0) to (x1,y1), pulled towards (mx,my)
void curve(float x0, float y0, float mx, float my, float x1, float y1, int r, uint16_t c) {
  for (int i = 0; i <= 60; i++) {
    float t = i / 60.0f, u = 1 - t;
    ellipse(u * u * x0 + 2 * u * t * mx + t * t * x1,
            u * u * y0 + 2 * u * t * my + t * t * y1, r, r, c);
  }
}

void line(float x0, float y0, float x1, float y1, int r, uint16_t c) {
  curve(x0, y0, (x0 + x1) / 2, (y0 + y1) / 2, x1, y1, r, c);
}

void triangle(float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c) {
  float px[3] = {x0, x1, x2}, py[3] = {y0, y1, y2};
  for (int y = top; y < top + STRIP; y++) {
    float lo = 10000, hi = -10000;
    for (int i = 0; i < 3; i++) {
      int j = (i + 1) % 3;
      if (py[i] == py[j] || y < min(py[i], py[j]) || y > max(py[i], py[j])) continue;
      float x = px[i] + (px[j] - px[i]) * (y - py[i]) / (py[j] - py[i]);
      lo = min(lo, x); hi = max(hi, x);
    }
    if (lo <= hi) span(lo, hi, y, c);
  }
}

void fillRect(int x, int y, int w, int h, uint16_t c) {
  if (w <= 0 || h <= 0) return;
  int y1 = max(y, top);
  int y2 = min(y + h - 1, top + STRIP - 1);
  for (int row = y1; row <= y2; row++) span(x, x + w - 1, row, c);
}

void fillRoundRect(int x, int y, int w, int h, int r, uint16_t c) {
  r = min(r, min(w, h) / 2);
  fillRect(x + r, y, w - 2 * r, h, c);
  fillRect(x, y + r, w, h - 2 * r, c);
  ellipse(x + r, y + r, r, r, c);
  ellipse(x + w - r - 1, y + r, r, r, c);
  ellipse(x + r, y + h - r - 1, r, r, c);
  ellipse(x + w - r - 1, y + h - r - 1, r, r, c);
}

// Small built-in 3x5 uppercase font, so reminders need no extra library.
uint8_t fontRow3x5(char ch, int row) {
  static const uint8_t letters[26][5] = {
    {2,5,7,5,5}, // A
    {6,5,6,5,6}, // B
    {3,4,4,4,3}, // C
    {6,5,5,5,6}, // D
    {7,4,6,4,7}, // E
    {7,4,6,4,4}, // F
    {3,4,5,5,3}, // G
    {5,5,7,5,5}, // H
    {7,2,2,2,7}, // I
    {1,1,1,5,2}, // J
    {5,5,6,5,5}, // K
    {4,4,4,4,7}, // L
    {5,7,7,5,5}, // M
    {5,7,7,7,5}, // N
    {2,5,5,5,2}, // O
    {6,5,6,4,4}, // P
    {2,5,5,3,1}, // Q
    {6,5,6,5,5}, // R
    {3,4,2,1,6}, // S
    {7,2,2,2,2}, // T
    {5,5,5,5,7}, // U
    {5,5,5,5,2}, // V
    {5,5,7,7,5}, // W
    {5,5,2,5,5}, // X
    {5,5,2,2,2}, // Y
    {7,1,2,4,7}  // Z
  };
  if (row < 0 || row >= 5) return 0;
  if (ch >= 'a' && ch <= 'z') ch -= ('a' - 'A');
  if (ch >= 'A' && ch <= 'Z') return letters[ch - 'A'][row];
  if (ch == '!') {
    const uint8_t exclamation[5] = {2,2,2,0,2};
    return exclamation[row];
  }
  if (ch == '.') {
    const uint8_t period[5] = {0,0,0,0,2};
    return period[row];
  }
  return 0;
}

void drawTextCentered(const char *message, int y, int scale, uint16_t colour) {
  int length = 0;
  while (message[length]) length++;
  if (length == 0) return;
  int x = (W - (length * 4 * scale - scale)) / 2;
  for (int i = 0; i < length; i++) {
    for (int row = 0; row < 5; row++) {
      uint8_t bits = fontRow3x5(message[i], row);
      for (int col = 0; col < 3; col++) {
        if (bits & (1 << (2 - col))) {
          fillRect(x + col * scale, y + row * scale, scale, scale, colour);
        }
      }
    }
    x += 4 * scale;
  }
}

// ---------- colours ----------
constexpr uint16_t rgb(int r, int g, int b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
const uint16_t WHITE = 0xFFFF;
const uint16_t INK = rgb(74, 40, 48), PINK = rgb(255, 110, 160), BLUSH = rgb(255, 150, 165);
const uint16_t TONGUE = rgb(255, 125, 135), HEART = rgb(240, 40, 100), GOLD = rgb(255, 190, 40);
const uint16_t NIGHT_LINE = rgb(225, 215, 255), TEAR = rgb(110, 195, 255);

void background(int r0, int g0, int b0, int r1, int g1, int b1) {
  for (int y = top; y < top + STRIP; y++)
    span(0, W - 1, y, rgb(r0 + (r1 - r0) * y / H, g0 + (g1 - g0) * y / H, b0 + (b1 - b0) * y / H));
}

// ---------- decorations ----------
void heart(int x, int y, int s, uint16_t c) {
  if (s < 3) return;
  ellipse(x - s / 2, y - s / 4, s / 2 + 1, s / 2 + 1, c);
  ellipse(x + s / 2, y - s / 4, s / 2 + 1, s / 2 + 1, c);
  triangle(x - s, y, x + s, y, x, y + s, c);
}

void sparkle(int x, int y, int s, uint16_t c) {
  triangle(x - s, y, x, y - s / 4, x + s, y, c);
  triangle(x - s, y, x, y + s / 4, x + s, y, c);
  triangle(x, y - s, x - s / 4, y, x, y + s, c);
  triangle(x, y - s, x + s / 4, y, x, y + s, c);
}

void ears(uint16_t outer, uint16_t inner, int droop) {
  for (int side = -1; side <= 1; side += 2) {
    triangle(160 + side * 148, 72 + droop, 160 + side * 132, 2 + droop * 2, 160 + side * 62, 30 + droop, outer);
    triangle(160 + side * 135, 59 + droop, 160 + side * 126, 16 + droop * 2, 160 + side * 83, 32 + droop, inner);
  }
}

void whiskers(uint16_t c, int lift) {
  for (int side = -1; side <= 1; side += 2) {
    line(160 + side * 108, 154, 160 + side * 152, 146 - lift, 1, c);
    line(160 + side * 108, 170, 160 + side * 152, 178 - lift, 1, c);
  }
}

void blush(int y, int size) {
  for (int side = -1; side <= 1; side += 2) ellipse(160 + side * 88, y, size, size / 2, BLUSH);
}

void nose(int y) {
  triangle(151, y - 4, 169, y - 4, 160, y + 6, PINK);
  ellipse(154, y - 3, 3, 3, PINK);
  ellipse(166, y - 3, 3, 3, PINK);
}

void catMouth(int y, uint16_t c) {
  curve(160, y, 151, y + 16, 136, y + 3, 3, c);
  curve(160, y, 169, y + 16, 184, y + 3, 3, c);
}

// big glossy eye. open: 1 = wide, 0 = shut.  lx, ly = where it is looking
void eye(int x, int y, float open, int lx, int ly, int pupil) {
  int ry = 42 * open;
  if (ry < 7) { curve(x - 32, y, x, y + 14, x + 32, y, 4, INK); return; }
  ellipse(x, y, 37, ry + 3, INK);
  ellipse(x, y, 33, ry - 1, WHITE);
  int ix = x + lx, iy = y + ly * open;
  ellipse(ix, iy, 27, min(34, ry - 3), rgb(30, 120, 135));
  ellipse(ix, iy + ry / 6, 22, min(27, ry * 2 / 3), rgb(70, 200, 180));
  ellipse(ix, iy, pupil, min(pupil + 6, ry - 6), rgb(20, 20, 35));
  if (ry > 20) {
    ellipse(ix - 10, iy - ry / 3, 9, 9, WHITE);
    ellipse(ix + 10, iy + ry / 4, 4, 4, WHITE);
  }
}

// ---------- expressions ----------

void sleepyFace(float t) {
  int b = 4 * sinf(t * 1.6f);     // slow breathing
  background(18, 20, 55, 70, 45, 100);
  for (int i = 0; i < 9; i++) {   // twinkling stars
    int s = 3 + 3 * fabsf(sinf(t * 1.3f + i * 2.1f));
    const int SX[9] = {70, 98, 124, 141, 166, 188, 204, 222, 305};
    const int SY[9] = {22, 54, 14, 68, 36, 12, 58, 30, 96};
    sparkle(SX[i], SY[i], s, rgb(255, 240, 180));
  }
  ellipse(30, 30, 17, 17, rgb(255, 232, 150));                       // crescent moon
  ellipse(39, 24, 15, 15, rgb(22, 22, 60));
  for (int side = -1; side <= 1; side += 2)
    curve(160 + side * 97, 108 + b, 160 + side * 65, 134 + b, 160 + side * 33, 108 + b, 5, NIGHT_LINE);
  blush(148 + b, 20);
  nose(152 + b);
  catMouth(160 + b, NIGHT_LINE);
  whiskers(NIGHT_LINE, b);
  float bubble = 0.5f + 0.5f * sinf(t * 1.6f);                       // sleepy nose bubble
  int r = 6 + 13 * bubble;
  ellipse(180 + r / 2, 156 + b + r / 2, r, r, rgb(150, 205, 255));
  ellipse(180 + r / 2, 156 + b + r / 2, r - 3, r - 3, rgb(95, 120, 190));
  ellipse(176 + r / 2, 152 + b + r / 2, r / 4, r / 4, WHITE);
  for (int i = 0; i < 3; i++) {   // floating Zzz
    float p = fmodf(t * 0.35f + i / 3.0f, 1.0f);
    int x = 235 + p * 55, y = 75 - p * 55, s = 6 + p * 10;
    line(x, y, x + s, y, 2, WHITE);
    line(x + s, y, x, y + s, 2, WHITE);
    line(x, y + s, x + s, y + s, 2, WHITE);
  }
}

void surprisedFace(float t) {
  background(190, 230, 255, 255, 240, 220);
  ears(rgb(245, 160, 90), PINK, -2);
  eye(95, 105, 1.1f, 0, 0, 11);
  eye(225, 105, 1.1f, 0, 0, 11);
  nose(160);
  ellipse(160, 193, 15, 19, INK);
  ellipse(160, 199, 10, 10, TONGUE);
  whiskers(INK, 8);
  line(160, 12, 160, 36, 6, HEART);      // !
  ellipse(160, 52, 6, 6, HEART);
}

void awakeFace(float t) {
  background(255, 244, 222, 255, 208, 180);
  ears(rgb(245, 160, 90), PINK, 0);
  float blinkAt = fmodf(t, 3.7f);
  float open = blinkAt < 0.3f ? fabsf(blinkAt - 0.15f) / 0.15f : 1;
  const int LOOKS[6][2] = {{0, 0}, {-8, 0}, {0, 0}, {8, -3}, {0, 0}, {0, 7}};
  int k = (int)(t / 1.9f) % 6;
  eye(95, 108, open, LOOKS[k][0], LOOKS[k][1], 15);
  eye(225, 108, open, LOOKS[k][0], LOOKS[k][1], 15);
  blush(162, 22);
  nose(160);
  if (fmodf(t, 11.0f) > 9.5f) ellipse(160, 178, 9, 13, TONGUE, true);   // blep
  catMouth(168, INK);
  whiskers(INK, 0);
}

void happyFace(float t) {
  int b = 5 * sinf(t * 8);        // little bounce
  background(255, 235, 150, 255, 165, 170);
  ears(rgb(245, 145, 80), PINK, b / 2);
  curve(62, 112 + b, 95, 58 + b, 128, 112 + b, 7, INK);
  curve(192, 112 + b, 225, 58 + b, 258, 112 + b, 7, INK);
  blush(142 + b, 27);
  nose(142 + b);
  ellipse(160, 158 + b, 39, 46, INK, true);
  ellipse(160, 160 + b, 33, 40, rgb(170, 45, 75), true);
  ellipse(160, 187 + b, 21, 13, TONGUE);
  whiskers(INK, b);
  for (int i = 0; i < 4; i++) {
    int s = 4 + 9 * fabsf(sinf(t * 4 + i * 1.7f));
    sparkle(i < 2 ? 28 + i * 80 : 132 + i * 60, i % 2 ? 42 : 100 - 60 * (i == 0 || i == 3), s, WHITE);
  }
}

void loveFace(float t) {
  int b = 3 * sinf(t * 5);
  background(255, 215, 232, 255, 135, 180);
  ears(rgb(245, 145, 80), rgb(255, 80, 140), 0);
  int s = 30 + 5 * fabsf(sinf(t * 6));       // beating heart eyes
  for (int x = 95; x <= 225; x += 130) {
    heart(x, 101 + b, s + 4, WHITE);
    heart(x, 102 + b, s, HEART);
    ellipse(x - 14, 90 + b, 6, 6, WHITE);
  }
  blush(160 + b, 27);
  nose(156 + b);
  catMouth(166 + b, INK);
  whiskers(INK, b);
  for (int i = 0; i < 6; i++) {              // rising hearts
    float p = fmodf(t * 0.4f + i / 6.0f, 1.0f);
    int x = (i % 2 ? 286 : 34) + 16 * sinf(t * 2 + i);
    if (i > 3) x = 125 + (i - 4) * 70;
    heart(x, (i > 3 ? 62 : 235) - p * (i > 3 ? 55 : 190), 6 + 7 * (1 - p), i % 2 ? WHITE : HEART);
  }
}

void grumpyFace(float t) {
  int shake = 3 * sinf(t * 30);
  background(255, 180, 130, 225, 85, 80);
  ears(rgb(200, 100, 60), rgb(210, 70, 110), 8);
  for (int side = -1; side <= 1; side += 2) {
    int x = 160 + side * 65 + shake;
    ellipse(x, 117, 30, 22, INK, true);
    ellipse(x, 119, 22, 14, rgb(255, 205, 60), true);
    ellipse(x, 124, 6, 8, INK);
    line(x + side * 36, 82, x - side * 30, 108, 6, INK);       // angry brows
  }
  nose(155);
  curve(136 + shake, 190, 160 + shake, 164, 184 + shake, 190, 4, INK);
  whiskers(INK, -10);
  int s = 13 + 3 * fabsf(sinf(t * 7));       // anger mark
  for (int sx = -1; sx <= 1; sx += 2)
    for (int sy = -1; sy <= 1; sy += 2)
      curve(160 + sx * s, 42 + sy * 4, 160 + sx * 4, 42 + sy * 4, 160 + sx * 4, 42 + sy * s, 3, WHITE);
}

void yawnFace(float age) {
  float open = sinf(min(age / 2.5f, 1.0f) * PI);
  background(185, 170, 230, 255, 190, 185);
  ears(rgb(225, 145, 100), PINK, 9 * open);
  for (int side = -1; side <= 1; side += 2)
    curve(160 + side * 96, 100, 160 + side * 65, 112 - 24 * open, 160 + side * 34, 100, 5, INK);
  blush(146, 22);
  nose(138);
  int ry = 6 + 36 * open;
  ellipse(160, 150 + ry, 14 + 16 * open, ry, INK);
  if (open > 0.3f) {
    ellipse(160, 150 + ry * 3 / 2, 17 * open, ry / 3, TONGUE);
    ellipse(52, 118 + 8 * open, 6, 9 * open, TEAR);                // sleepy tear
  }
  whiskers(INK, 6 * open);
}

void drawFace(Face f, float t, float age) {
  switch (f) {
    case SLEEPY:    sleepyFace(t); break;
    case SURPRISED: surprisedFace(t); break;
    case AWAKE:     awakeFace(t); break;
    case HAPPY:     happyFace(t); break;
    case LOVE:      loveFace(t); break;
    case GRUMPY:    grumpyFace(t); break;
    case YAWN:      yawnFace(age); break;
  }
}

// One text-only reminder. Its pastel gradient changes each time it appears.
// The colours are taken from the same palette family as Neko's face animations.
void drawReminder(uint8_t palette) {
  const uint16_t ink = rgb(74, 40, 48);
  const uint16_t accent = (palette % 4 == 0) ? rgb(170, 65, 105) :
                          (palette % 4 == 1) ? rgb(35, 115, 145) :
                          (palette % 4 == 2) ? rgb(125, 85, 165) :
                                               rgb(165, 90, 55);
  const uint16_t softInk = (palette % 4 == 1) ? rgb(55, 105, 125) :
                           (palette % 4 == 2) ? rgb(105, 75, 140) : ink;

  // Rotate through Neko's existing pastel animation palettes.
  switch (palette % 4) {
    case 0: background(255, 215, 232, 255, 150, 180); break; // pink
    case 1: background(190, 230, 255, 255, 240, 220); break; // sky blue
    case 2: background(185, 170, 230, 255, 190, 185); break; // lavender
    default: background(255, 244, 222, 255, 208, 180); break; // peach
  }

  // A simple typographic layout: no icons, characters or illustrations.
  // Larger title first, then a small label and a clearly spaced checklist.
  drawTextCentered("TIME TO RESET!",       31, 4, ink);
  drawTextCentered("YOUR MINI CHECK-IN",   76, 2, accent);

  drawTextCentered("TAKE A BREAK",        108, 3, softInk);
  drawTextCentered("DRINK SOME WATER",    132, 3, accent);
  drawTextCentered("STRETCH A LITTLE",    156, 3, softInk);
  drawTextCentered("LOOK AT A RANDOM",    180, 3, accent);
  drawTextCentered("OBJECT FOR A FEW SECONDS", 200, 3, softInk);
}

// ---------- mood: decides which face to show ----------
const float SURPRISE_TIME = 0.6f;   // startled when woken up
const float LOVE_AFTER = 4.0f;      // hold this long for heart eyes
const float AWAKE_TIME = 20.0f;     // stays up this long after the last touch
const float YAWN_TIME = 2.5f;
const int   ANNOY_TAPS = 5;         // this many taps...
const float ANNOY_WINDOW = 5.0f;    // ...within this many seconds = grumpy
const float GRUMPY_TIME = 4.0f;

Face previewFace = SLEEPY;
float previewUntil = 0;

Face chooseFace(bool touching, float now) {
  static Face face = SLEEPY;
  static bool was = false;
  static float since = 0, touchStart = 0, lastTouch = 0, firstTap = 0, grumpyUntil = 0;
  static int taps = 0;

  if (touching && !was) {             // a new touch
    touchStart = now;
    if (taps == 0 || now - firstTap > ANNOY_WINDOW) { taps = 0; firstTap = now; }
    if (++taps >= ANNOY_TAPS) { grumpyUntil = now + GRUMPY_TIME; taps = 0; }
  }
  was = touching;
  if (touching) lastTouch = now;

  Face next = face;
  if (now < grumpyUntil) next = GRUMPY;
  else if (face == SLEEPY) { if (touching) next = SURPRISED; }
  else if (face == SURPRISED && now - since < SURPRISE_TIME) next = SURPRISED;
  else if (touching) next = now - touchStart > LOVE_AFTER ? LOVE : HAPPY;
  else if (face == YAWN) { if (now - since > YAWN_TIME) next = SLEEPY; }
  else if (now - lastTouch > AWAKE_TIME) next = YAWN;
  else next = AWAKE;

  if (next != face) { face = next; since = now; }
  return face;
}

float faceAge(Face f, float now) {    // seconds since this face appeared
  static Face last = SLEEPY;
  static float start = 0;
  if (f != last) { last = f; start = now; }
  return now - start;
}

// ---------- touch ----------
bool readTouch(float now) {
  static bool touching = false, raw = false;
  static float changed = 0;
  uint32_t v = touchRead(TOUCH_PIN);
  bool r = v > baseline * (raw ? TOUCH_OFF : TOUCH_ON);
  if (r != raw) { raw = r; changed = now; }
  if (raw != touching && now - changed > (raw ? 0.03f : 0.25f)) touching = raw;
  if (!raw && !touching) baseline += (v - baseline) * 0.005f;

  static float lastPrint = 0;
  if (now - lastPrint > 2) {
    lastPrint = now;
    Serial.printf("Touch now %lu, normal %.0f\n", (unsigned long)v, baseline);
  }
  return touching;
}

void triggerReminder(bool manual) {
  uint32_t nowMs = millis();
  reminderActive = true;
  reminderStartedMs = nowMs;
  lastReminderMs = nowMs;       // next automatic reminder is due 20 minutes later
  reminderBackground++;         // change the pastel background every time
  Serial.println(manual ? "Reminder triggered manually." : "20-minute break reminder triggered.");
}

void updateReminderTimer() {
  uint32_t nowMs = millis();

  // Keep the reminder visible for 10 seconds.
  if (reminderActive &&
      (uint32_t)(nowMs - reminderStartedMs) >= REMINDER_DISPLAY_MS) {
    reminderActive = false;
    Serial.println("Reminder finished. Back to NekoBot.");
  }

  // Checked continuously by loop(); triggers as soon as 20 minutes have elapsed.
  if (!reminderActive &&
      (uint32_t)(nowMs - lastReminderMs) >= REMINDER_INTERVAL_MS) {
    triggerReminder(false);
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\nNeko bot starting");
  screenBegin();
  servoBegin(TILT_PIN, 0);
  servoBegin(PAN_PIN, 1);
  servoWrite(TILT_PIN, 0, TILT_CENTRE);
  servoWrite(PAN_PIN, 1, PAN_CENTRE);
  delay(500);
  float sum = 0;
  for (int i = 0; i < 32; i++) { sum += touchRead(TOUCH_PIN); delay(10); }
  baseline = sum / 32;
  lastReminderMs = millis();  // begin the 20-minute countdown after setup is complete
  Serial.println("Ready. First reminder in 20 minutes.");
  Serial.println("Serial keys: r = test the reminder now, R = restart the 20-minute timer.");
}

void loop() {
  while (Serial.available()) {
    char k = Serial.read();
    if (k == '\r' || k == '\n') continue;
    if (k == 'r') {
      triggerReminder(true);
      continue;
    }
    if (k == 'R') {
      lastReminderMs = millis();
      reminderActive = false;
      Serial.println("20-minute reminder timer restarted. Reminder will appear in 20 minutes.");
      continue;
    }
    if (k >= '1' && k <= '7') {
      previewFace = (Face)(k - '1');
      previewUntil = millis() / 1000.0f + 4;
      continue;
    }
    if (k == 'i') inverted = !inverted;
    else if (k == 'c') bgr = !bgr;
    else if (k == 'f') flipped = !flipped;
    else continue;
    applySettings();
    Serial.printf("inverted %d, bgr %d, flipped %d\n", inverted, bgr, flipped);
  }

  updateReminderTimer();
  float now = millis() / 1000.0f;
  bool touching = readTouch(now);
  Face face = chooseFace(touching, now);
  if (now < previewUntil) face = previewFace;
  float age = faceAge(face, now);

  for (top = 0; top < H; top += STRIP) {
    if (reminderActive) drawReminder(reminderBackground);
    else drawFace(face, now, age);
    sendStrip();
    moveServos(touching);       // between strips, for smooth movement
  }
  delay(1);
}
