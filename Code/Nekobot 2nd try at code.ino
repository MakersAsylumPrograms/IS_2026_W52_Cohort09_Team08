// Neko bot, single file. ESP32-S3 + 2.4" ST7789 SPI screen. No extra libraries needed.
//
// Screen wiring:  VCC 3V3, LED 3V3, GND GND, CS 10, RESET 8, DC 9, MOSI 11, SCK 12, MISO 13
// Servos:         tilt (up/down) signal GPIO 5, pan (left/right) signal GPIO 6.
//                 Red to a separate 5V supply, brown to its GND AND to ESP32 GND.
// Touch wire:     one jumper on GPIO 4. Don't touch it while the board is starting.
//
// Serial Monitor (115200) keys:  i = swap light and dark   c = swap red and blue
//                                f = turn the picture upside down

#include <Arduino.h>
#include <SPI.h>
#include <math.h>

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
  for (int dy = lowerHalf ? 0 : -ry; dy <= ry; dy++) {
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

// ---------- face ----------
const uint16_t BLACK = 0x0000, WHITE = 0xFFFF, PINK = 0xFB56;

void whiskers() {
  for (int side = -1; side <= 1; side += 2) {
    line(160 + side * 105, 150, 160 + side * 148, 142, 2, WHITE);
    line(160 + side * 105, 168, 160 + side * 148, 176, 2, WHITE);
  }
}

void happyFace(float t) {
  int b = 5 * sinf(t * 8);        // little bounce
  curve(65, 105 + b, 95, 50 + b, 125, 105 + b, 7, WHITE);
  curve(195, 105 + b, 225, 50 + b, 255, 105 + b, 7, WHITE);
  ellipse(160, 145 + b, 38, 40, PINK, true);
  ellipse(65, 140 + b, 22, 11, PINK);
  ellipse(255, 140 + b, 22, 11, PINK);
  whiskers();
}

void sleepyFace(float t) {
  int b = 4 * sinf(t * 1.6f);     // slow breathing
  curve(65, 100 + b, 95, 128 + b, 125, 100 + b, 6, WHITE);
  curve(195, 100 + b, 225, 128 + b, 255, 100 + b, 6, WHITE);
  ellipse(160, 165 + b, 10 + b / 2, 10 + b / 2, PINK);
  whiskers();
  for (int i = 0; i < 3; i++) {   // floating Zzz
    float p = fmodf(t * 0.35f + i / 3.0f, 1.0f);
    int x = 240 + p * 50, y = 75 - p * 55, s = 5 + p * 9;
    line(x, y, x + s, y, 1, WHITE);
    line(x + s, y, x, y + s, 1, WHITE);
    line(x, y + s, x + s, y + s, 1, WHITE);
  }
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
}

void loop() {
  while (Serial.available()) {
    char k = Serial.read();
    if (k == 'i') inverted = !inverted;
    else if (k == 'c') bgr = !bgr;
    else if (k == 'f') flipped = !flipped;
    else continue;
    applySettings();
    Serial.printf("inverted %d, bgr %d, flipped %d\n", inverted, bgr, flipped);
  }

  float now = millis() / 1000.0f;
  bool touching = readTouch(now);

  for (top = 0; top < H; top += STRIP) {
    memset(buf, 0, sizeof(buf));
    if (touching) happyFace(now);
    else sleepyFace(now);
    sendStrip();
    moveServos(touching);       // between strips, for smooth movement
  }
  delay(1);
}
